// AEGIS playground CLI — a thin, read-only JSON binding over the frozen
// engines (aegis_core: M1 order book + M2 matching + M3 L2 sync + T2 trade
// sequencer; aegis_sim: T3 scheduler + latency model).
//
// Contract: reads ONE JSON request object from stdin, writes ONE JSON
// response object to stdout. Exit codes: 0 = ok, 2 = bad request,
// 3 = execution error. This file adds NO engine semantics: it only calls
// the existing public APIs and converts results to JSON. The frozen
// contracts (SPEC v1.2, M3 sync rules, T2/T3 docs) remain authoritative.
//
// Request JSON uses non-negative integers only (the aegis JSON parser is
// the strict integer subset); the backend validates and shapes requests
// before invoking this binary.

#include "aegis/latency.hpp"
#include "aegis/matching.hpp"
#include "aegis/sched.hpp"
#include "aegis/sync.hpp"
#include "aegis/trade.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <memory>
#include <queue>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using aegis::JsonValue;
using aegis::OrderId;
using aegis::PriceTicks;
using aegis::QuantityLots;
using aegis::Side;

// ------------------------------------------------------------------ errors

[[noreturn]] void bad(const std::string& msg) { throw std::runtime_error(msg); }

// ------------------------------------------------------------ json reading

const JsonValue* jget(const JsonValue& o, const std::string& key) {
  for (const auto& [k, v] : o.obj) {
    if (k == key) return &v;
  }
  return nullptr;
}

const JsonValue* req_obj(const JsonValue& o, const std::string& key) {
  const JsonValue* v = jget(o, key);
  if (v == nullptr || v->type != JsonValue::Type::Object)
    bad("missing object field '" + key + "'");
  return v;
}

const JsonValue* req_arr(const JsonValue& o, const std::string& key) {
  const JsonValue* v = jget(o, key);
  if (v == nullptr || v->type != JsonValue::Type::Array)
    bad("missing array field '" + key + "'");
  return v;
}

const JsonValue* opt_arr(const JsonValue& o, const std::string& key) {
  const JsonValue* v = jget(o, key);
  if (v == nullptr || v->type != JsonValue::Type::Array) return nullptr;
  return v;
}

std::uint64_t req_num(const JsonValue& o, const std::string& key) {
  const JsonValue* v = jget(o, key);
  if (v == nullptr || v->type != JsonValue::Type::Number)
    bad("missing integer field '" + key + "'");
  return v->num_v;
}

std::uint64_t opt_num(const JsonValue& o, const std::string& key,
                      std::uint64_t dflt) {
  const JsonValue* v = jget(o, key);
  if (v == nullptr || v->type != JsonValue::Type::Number) return dflt;
  return v->num_v;
}

std::int64_t checked_i64(std::uint64_t v, const std::string& key) {
  if (v > static_cast<std::uint64_t>(INT64_MAX))
    bad("field '" + key + "' exceeds int64 range");
  return static_cast<std::int64_t>(v);
}

std::int64_t req_i64(const JsonValue& o, const std::string& key) {
  return checked_i64(req_num(o, key), key);
}

std::int64_t opt_i64(const JsonValue& o, const std::string& key,
                     std::int64_t dflt) {
  const JsonValue* v = jget(o, key);
  if (v == nullptr || v->type != JsonValue::Type::Number) return dflt;
  return checked_i64(v->num_v, key);
}

std::string req_str(const JsonValue& o, const std::string& key) {
  const JsonValue* v = jget(o, key);
  if (v == nullptr || v->type != JsonValue::Type::String)
    bad("missing string field '" + key + "'");
  return v->str_v;
}

std::string opt_str(const JsonValue& o, const std::string& key,
                    const std::string& dflt) {
  const JsonValue* v = jget(o, key);
  if (v == nullptr || v->type != JsonValue::Type::String) return dflt;
  return v->str_v;
}

bool opt_bool(const JsonValue& o, const std::string& key, bool dflt) {
  const JsonValue* v = jget(o, key);
  if (v == nullptr || v->type != JsonValue::Type::Bool) return dflt;
  return v->bool_v;
}

// ------------------------------------------------------------ enum parsing

Side parse_side(const std::string& s) {
  if (s == "buy") return Side::Buy;
  if (s == "sell") return Side::Sell;
  bad("side must be 'buy' or 'sell'");
}

aegis::OrderType parse_type(const std::string& s) {
  if (s == "limit") return aegis::OrderType::Limit;
  if (s == "market") return aegis::OrderType::Market;
  bad("type must be 'limit' or 'market'");
}

aegis::TimeInForce parse_tif(const std::string& s) {
  if (s == "gtc") return aegis::TimeInForce::GTC;
  if (s == "ioc") return aegis::TimeInForce::IOC;
  if (s == "fok") return aegis::TimeInForce::FOK;
  bad("tif must be 'gtc', 'ioc' or 'fok'");
}

aegis::SelfTradePolicy parse_stp(const std::string& s) {
  if (s == "allow") return aegis::SelfTradePolicy::Allow;
  if (s == "cancel_aggressor") return aegis::SelfTradePolicy::CancelAggressor;
  if (s == "cancel_resting") return aegis::SelfTradePolicy::CancelResting;
  if (s == "cancel_both") return aegis::SelfTradePolicy::CancelBoth;
  bad("stp must be allow|cancel_aggressor|cancel_resting|cancel_both");
}

aegis::CancelReason parse_reason(const std::string& s) {
  if (s == "user") return aegis::CancelReason::User;
  if (s == "book_invalid") return aegis::CancelReason::BookInvalid;
  if (s == "no_liquidity") return aegis::CancelReason::NoLiquidity;
  if (s == "replaced") return aegis::CancelReason::Replaced;
  if (s == "expired") return aegis::CancelReason::Expired;
  if (s == "other") return aegis::CancelReason::Other;
  bad("reason must be user|book_invalid|no_liquidity|replaced|expired|other");
}

const char* cancel_reason_name(aegis::CancelReason r) {
  switch (r) {
    case aegis::CancelReason::User: return "user";
    case aegis::CancelReason::BookInvalid: return "book_invalid";
    case aegis::CancelReason::NoLiquidity: return "no_liquidity";
    case aegis::CancelReason::Replaced: return "replaced";
    case aegis::CancelReason::Expired: return "expired";
    case aegis::CancelReason::Other: return "other";
  }
  return "other";
}

aegis::sim::Coupling parse_coupling(const std::string& s) {
  if (s == "independent") return aegis::sim::Coupling::independent;
  if (s == "comonotonic") return aegis::sim::Coupling::comonotonic;
  bad("coupling must be 'independent' or 'comonotonic'");
}

aegis::sim::EventClass parse_class(const std::string& s) {
  aegis::sim::EventClass c;
  if (!aegis::sim::event_class_from_name(s, &c))
    bad("unknown event class '" + s +
        "' (market_data|decision|order_arrival|ack|fill_notification|internal)");
  return c;
}

// ------------------------------------------------------------- json writer

struct JOut {
  enum class T { Null, Bool, Num, SNum, Str, Arr, Obj };
  T t = T::Null;
  bool b = false;
  std::uint64_t u = 0;
  std::int64_t i = 0;
  std::string s;
  std::vector<JOut> arr;
  std::vector<std::pair<std::string, JOut>> obj;

  static JOut boolean(bool v) {
    JOut j;
    j.t = T::Bool;
    j.b = v;
    return j;
  }
  static JOut num(std::uint64_t v) {
    JOut j;
    j.t = T::Num;
    j.u = v;
    return j;
  }
  static JOut sint(std::int64_t v) {
    JOut j;
    j.t = T::SNum;
    j.i = v;
    return j;
  }
  static JOut str(std::string v) {
    JOut j;
    j.t = T::Str;
    j.s = std::move(v);
    return j;
  }
  static JOut array() {
    JOut j;
    j.t = T::Arr;
    return j;
  }
  static JOut object() {
    JOut j;
    j.t = T::Obj;
    return j;
  }
  static void add(JOut& o, const std::string& k, JOut v) {
    o.obj.emplace_back(k, std::move(v));
  }
  static void push(JOut& a, JOut v) { a.arr.push_back(std::move(v)); }

  static std::string esc(const std::string& v) {
    std::string out;
    for (char c : v) {
      switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
          if (static_cast<unsigned char>(c) < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x",
                          static_cast<unsigned>(static_cast<unsigned char>(c)));
            out += buf;
          } else {
            out += c;
          }
      }
    }
    return out;
  }

  void dump(std::string& out) const {
    switch (t) {
      case T::Null: out += "null"; break;
      case T::Bool: out += b ? "true" : "false"; break;
      case T::Num: out += std::to_string(u); break;
      case T::SNum: out += std::to_string(i); break;
      case T::Str:
        out += '"';
        out += esc(s);
        out += '"';
        break;
      case T::Arr: {
        out += '[';
        bool first = true;
        for (const auto& e : arr) {
          if (!first) out += ',';
          first = false;
          e.dump(out);
        }
        out += ']';
        break;
      }
      case T::Obj: {
        out += '{';
        bool first = true;
        for (const auto& [k, v] : obj) {
          if (!first) out += ',';
          first = false;
          out += '"';
          out += esc(k);
          out += "\":";
          v.dump(out);
        }
        out += '}';
        break;
      }
    }
  }
};

// ------------------------------------------------------------ small helpers

std::size_t pct_index(std::size_t n, std::size_t permille) {
  if (n <= 1) return 0;
  return (permille * (n - 1) + 999) / 1000;
}

JOut stats_object(const std::vector<std::int64_t>& v) {
  JOut s = JOut::object();
  if (v.empty()) {
    JOut::add(s, "count", JOut::num(0));
    return s;
  }
  std::vector<std::int64_t> sorted(v);
  std::sort(sorted.begin(), sorted.end());
  std::int64_t sum = 0;
  for (std::int64_t x : sorted) sum += x;
  const auto p = [&](std::size_t permille) {
    return sorted[pct_index(sorted.size(), permille)];
  };
  JOut::add(s, "count", JOut::num(sorted.size()));
  JOut::add(s, "min_ns", JOut::sint(sorted.front()));
  JOut::add(s, "p50_ns", JOut::sint(p(500)));
  JOut::add(s, "p90_ns", JOut::sint(p(900)));
  JOut::add(s, "p99_ns", JOut::sint(p(990)));
  JOut::add(s, "p999_ns", JOut::sint(p(999)));
  JOut::add(s, "max_ns", JOut::sint(sorted.back()));
  JOut::add(s, "mean_ns", JOut::sint(sum / static_cast<std::int64_t>(sorted.size())));
  return s;
}

JOut histogram_array(const std::vector<std::int64_t>& v, std::size_t buckets) {
  JOut h = JOut::array();
  if (v.empty() || buckets == 0) return h;
  std::int64_t lo = v.front();
  std::int64_t hi = v.front();
  for (std::int64_t x : v) {
    if (x < lo) lo = x;
    if (x > hi) hi = x;
  }
  if (hi == lo) {
    JOut b = JOut::object();
    JOut::add(b, "lo_ns", JOut::sint(lo));
    JOut::add(b, "hi_ns", JOut::sint(hi));
    JOut::add(b, "count", JOut::num(v.size()));
    JOut::push(h, std::move(b));
    return h;
  }
  const std::int64_t nb = static_cast<std::int64_t>(buckets);
  const std::int64_t width = (hi - lo + nb - 1) / nb;
  std::vector<std::uint64_t> counts(buckets, 0);
  for (std::int64_t x : v) {
    std::int64_t idx = (x - lo) / width;
    if (idx >= nb) idx = nb - 1;
    ++counts[static_cast<std::size_t>(idx)];
  }
  for (std::size_t k = 0; k < buckets; ++k) {
    const std::int64_t blo = lo + static_cast<std::int64_t>(k) * width;
    const std::int64_t bhi_raw = blo + width - 1;
    JOut b = JOut::object();
    JOut::add(b, "lo_ns", JOut::sint(blo));
    JOut::add(b, "hi_ns", JOut::sint(bhi_raw > hi ? hi : bhi_raw));
    JOut::add(b, "count", JOut::num(counts[k]));
    JOut::push(h, std::move(b));
  }
  return h;
}

std::vector<aegis::L2Level> parse_levels(const JsonValue& arr, const char* what) {
  std::vector<aegis::L2Level> out;
  out.reserve(arr.arr.size());
  for (const JsonValue& e : arr.arr) {
    if (e.type != JsonValue::Type::Object)
      bad(std::string(what) + " level must be an object");
    aegis::L2Level lvl;
    lvl.price = req_i64(e, "price");
    lvl.qty = req_i64(e, "qty");
    out.push_back(lvl);
  }
  return out;
}

std::string hex64(std::uint64_t v) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "0x%016llX",
                static_cast<unsigned long long>(v));
  return std::string(buf);
}

// ------------------------------------------------------------------ match

JOut cmd_match(const JsonValue& req) {
  aegis::InstrumentMeta meta;
  if (const JsonValue* inst = jget(req, "instrument"); inst != nullptr) {
    meta.min_price_ticks = req_i64(*inst, "min_price_ticks");
    meta.min_quantity_lots = req_i64(*inst, "min_quantity_lots");
  }
  aegis::FeeSchedule fees;
  if (const JsonValue* f = jget(req, "fees"); f != nullptr) {
    fees.maker_bps = req_i64(*f, "maker_bps");
    fees.taker_bps = req_i64(*f, "taker_bps");
  }
  const aegis::SelfTradePolicy stp =
      parse_stp(opt_str(req, "stp", "allow"));

  const JsonValue& orders = *req_arr(req, "orders");
  if (orders.arr.size() > 100000) bad("too many orders (max 100000)");

  aegis::MatchingEngine engine(meta, fees, stp, /*keep_history=*/true);

  JOut results = JOut::array();
  for (std::size_t idx = 0; idx < orders.arr.size(); ++idx) {
    const JsonValue& o = orders.arr[idx];
    if (o.type != JsonValue::Type::Object) bad("order entry must be an object");
    const std::string op = req_str(o, "op");
    JOut r = JOut::object();
    JOut::add(r, "index", JOut::num(idx));
    if (op == "place") {
      const OrderId id = req_num(o, "id");
      const aegis::OwnerId owner = opt_num(o, "owner", 0);
      const Side side = parse_side(req_str(o, "side"));
      const aegis::OrderType type = parse_type(opt_str(o, "type", "limit"));
      const PriceTicks price = opt_i64(o, "price", 0);
      const QuantityLots lots = req_i64(o, "lots");
      const aegis::TimeInForce tif = parse_tif(opt_str(o, "tif", "gtc"));
      JOut::add(r, "op", JOut::str("place"));
      JOut::add(r, "order_id", JOut::num(id));
      try {
        const aegis::MatchResult mr =
            engine.place(id, owner, side, type, price, lots, tif);
        JOut::add(r, "accepted", JOut::boolean(mr.accepted));
        if (!mr.accepted) {
          JOut::add(r, "outcome", JOut::str("rejected_pre_acceptance"));
          JOut::add(
              r, "note",
              JOut::str("rejected by OrderBook::submit validation: quantity "
                        "below instrument minimum, limit price below "
                        "instrument minimum, or duplicate order id"));
        } else {
          JOut jf = JOut::array();
          for (const auto& fill : mr.fills) {
            JOut f2 = JOut::object();
            JOut::add(f2, "aggressor_id", JOut::num(fill.aggressor_id));
            JOut::add(f2, "resting_id", JOut::num(fill.resting_id));
            JOut::add(f2, "aggressor_side",
                      JOut::str(fill.aggressor_side == Side::Buy ? "buy" : "sell"));
            JOut::add(f2, "price", JOut::sint(fill.price));
            JOut::add(f2, "lots", JOut::sint(fill.lots));
            JOut::add(f2, "maker_fee", JOut::sint(fill.maker_fee));
            JOut::add(f2, "taker_fee", JOut::sint(fill.taker_fee));
            JOut::push(jf, std::move(f2));
          }
          JOut stp_rest = JOut::array();
          for (const auto& [rid, rem] : mr.stp_resting_orders) {
            JOut e = JOut::object();
            JOut::add(e, "resting_id", JOut::num(rid));
            JOut::add(e, "stp_lots", JOut::sint(rem));
            JOut::push(stp_rest, std::move(e));
          }
          JOut::add(r, "outcome", JOut::str("accepted"));
          JOut::add(r, "fills", std::move(jf));
          JOut::add(r, "stp_resting_orders", std::move(stp_rest));
          JOut::add(r, "filled_lots", JOut::sint(mr.filled_lots));
          JOut::add(r, "stp_cancelled_lots", JOut::sint(mr.stp_cancelled_lots));
          JOut::add(r, "cancelled_lots", JOut::sint(mr.cancelled_lots));
          JOut::add(r, "remaining_lots", JOut::sint(mr.remaining_lots));
          JOut::add(r, "rested", JOut::boolean(mr.rested));
          if (mr.cancelled_lots > 0) {
            JOut::add(r, "residual_reason",
                      JOut::str(cancel_reason_name(mr.residual_reason)));
          }
          JOut::add(r, "four_term_identity_ok",
                    JOut::boolean(mr.four_term_identity(lots)));
          JOut::add(r, "fill_prices_monotonic_ok",
                    JOut::boolean(mr.fill_prices_monotonic()));
        }
      } catch (const std::logic_error& e) {
        bad(std::string("engine invariant violation at order index ") +
            std::to_string(idx) + ": " + e.what());
      }
    } else if (op == "cancel") {
      const OrderId id = req_num(o, "id");
      const aegis::CancelReason reason =
          parse_reason(opt_str(o, "reason", "user"));
      JOut::add(r, "op", JOut::str("cancel"));
      JOut::add(r, "order_id", JOut::num(id));
      const auto res = engine.cancel(id, reason);
      if (res.is_ok()) {
        JOut::add(r, "outcome", JOut::str("cancelled"));
        JOut::add(r, "cancelled_lots", JOut::sint(res.value()));
      } else {
        JOut::add(r, "outcome",
                  JOut::str(res.error() == aegis::CancelError::NotFound
                                ? "not_found"
                                : "zero_remaining"));
      }
    } else {
      bad("op must be 'place' or 'cancel'");
    }
    JOut::push(results, std::move(r));
  }

  const aegis::OrderBook& book = engine.book();

  JOut levels = JOut::array();
  for (const auto& l : book.snapshot(SIZE_MAX)) {
    JOut e = JOut::object();
    JOut::add(e, "side", JOut::str(l.side == Side::Buy ? "bid" : "ask"));
    JOut::add(e, "price", JOut::sint(l.price));
    JOut::add(e, "aggregate_lots", JOut::sint(l.aggregate_lots));
    JOut::add(e, "order_count", JOut::num(l.order_count));
    JOut::push(levels, std::move(e));
  }

  JOut history = JOut::array();
  for (const auto& [id, life] : book.history_sorted()) {
    JOut h = JOut::object();
    JOut::add(h, "order_id", JOut::num(id));
    JOut::add(h, "submitted_lots", JOut::sint(life.submitted_lots));
    JOut::add(h, "filled_lots", JOut::sint(life.filled_lots));
    JOut::add(h, "cancelled_lots", JOut::sint(life.cancelled_lots));
    JOut::add(h, "stp_cancelled_lots", JOut::sint(life.stp_cancelled_lots));
    JOut::add(h, "remaining_lots", JOut::sint(life.remaining_lots));
    JOut reasons = JOut::object();
    static const char* kReasonNames[aegis::kCancelReasonCount] = {
        "user", "book_invalid", "no_liquidity", "replaced", "expired",
        "other"};
    for (std::size_t k = 0; k < aegis::kCancelReasonCount; ++k) {
      JOut::add(reasons, kReasonNames[k],
                JOut::sint(life.reason_cancelled_lots[k]));
    }
    JOut::add(h, "cancel_reason_lots", std::move(reasons));
    JOut::add(h, "invariant_ok", JOut::boolean(life.invariant()));
    JOut::push(history, std::move(h));
  }

  JOut res = JOut::object();
  JOut::add(res, "engine", JOut::str("aegis_core: M1 order book + M2 matching (SPEC v1.2, frozen)"));
  JOut::add(res, "stp_policy", JOut::str(opt_str(req, "stp", "allow")));
  JOut::add(res, "order_results", std::move(results));
  JOut::add(res, "final_levels", std::move(levels));
  const auto bb = book.best_bid_price();
  const auto ba = book.best_ask_price();
  JOut::add(res, "best_bid",
            bb.has_value() ? JOut::sint(*bb) : JOut::str("none"));
  JOut::add(res, "best_ask",
            ba.has_value() ? JOut::sint(*ba) : JOut::str("none"));
  JOut totals = JOut::object();
  JOut::add(totals, "bid_lots", JOut::sint(book.total_quantity(Side::Buy)));
  JOut::add(totals, "ask_lots", JOut::sint(book.total_quantity(Side::Sell)));
  JOut::add(res, "side_totals", std::move(totals));
  JOut counts = JOut::object();
  JOut::add(counts, "active_orders", JOut::num(book.active_order_count()));
  JOut::add(counts, "bid_levels", JOut::num(book.level_count(Side::Buy)));
  JOut::add(counts, "ask_levels", JOut::num(book.level_count(Side::Sell)));
  JOut::add(res, "level_counts", std::move(counts));
  JOut::add(res, "order_history", std::move(history));
  JOut::add(res, "maker_fee_total", JOut::sint(engine.maker_fee_total()));
  JOut::add(res, "taker_fee_total", JOut::sint(engine.taker_fee_total()));
  const auto rep = book.check_full_invariants();
  const auto [inv_ok, inv_msg] = rep;
  JOut::add(res, "book_invariants_ok", JOut::boolean(inv_ok));
  if (!inv_msg.empty())
    JOut::add(res, "book_invariants_detail", JOut::str(inv_msg));
  return res;
}

// -------------------------------------------------------------------- l2

class StreamSnapshotSource final : public aegis::SnapshotSource {
 public:
  explicit StreamSnapshotSource(PriceTicks min_price)
      : min_price_(min_price) {}

  void push(aegis::FeedSnapshot snap) { queue_.push(std::move(snap)); }

  aegis::FeedSnapshot fetch_snapshot() override {
    if (!queue_.empty()) {
      aegis::FeedSnapshot s = queue_.front();
      queue_.pop();
      return s;
    }
    // No snapshot available at this point in the stream: fail closed.
    // A zero-quantity level fails snapshot validation (qty > 0 required),
    // so apply_snapshot() rejects and the sequencer enters Invalid.
    aegis::FeedSnapshot fail;
    fail.bids.push_back(aegis::L2Level{min_price_, 0});
    return fail;
  }

 private:
  std::queue<aegis::FeedSnapshot> queue_;
  PriceTicks min_price_;
};

JOut cmd_l2(const JsonValue& req) {
  const PriceTicks min_price = opt_i64(req, "min_price_ticks", 1);
  const JsonValue& events = *req_arr(req, "events");
  if (events.arr.size() > 50000) bad("too many events (max 50000)");

  aegis::L2Book book(min_price);
  StreamSnapshotSource src(min_price);
  aegis::DiffSequencer seq(book, &src);

  JOut outcomes = JOut::array();
  bool started = false;
  bool first_snapshot = true;
  for (std::size_t idx = 0; idx < events.arr.size(); ++idx) {
    const JsonValue& e = events.arr[idx];
    if (e.type != JsonValue::Type::Object) bad("event entry must be an object");
    const std::string kind = req_str(e, "kind");
    JOut r = JOut::object();
    JOut::add(r, "index", JOut::num(idx));
    if (kind == "snapshot") {
      aegis::FeedSnapshot snap;
      snap.last_update_id = req_num(e, "last_update_id");
      snap.bids = parse_levels(*req_arr(e, "bids"), "snapshot bid");
      snap.asks = parse_levels(*req_arr(e, "asks"), "snapshot ask");
      src.push(std::move(snap));
      const std::uint64_t before = seq.counters().snapshots_applied;
      if (!started) {
        seq.start();
        started = true;
      } else {
        seq.force_resync();
      }
      const bool applied = seq.counters().snapshots_applied > before;
      JOut::add(r, "kind", JOut::str("snapshot"));
      JOut::add(
          r, "outcome",
          JOut::str(applied ? (first_snapshot ? "started" : "resync_applied")
                            : "invalid_snapshot_rejected"));
      first_snapshot = false;
    } else if (kind == "diff") {
      const std::uint64_t U = req_num(e, "U");
      const std::uint64_t u = req_num(e, "u");
      auto bids = parse_levels(*req_arr(e, "bids"), "diff bid");
      auto asks = parse_levels(*req_arr(e, "asks"), "diff ask");
      const aegis::SyncCounters before = seq.counters();
      const aegis::SyncState st_before = seq.state();
      seq.on_diff(U, u, bids, asks);
      const aegis::SyncCounters after = seq.counters();
      std::string outcome;
      if (after.diffs_applied > before.diffs_applied) {
        outcome = (after.resyncs > before.resyncs) ? "resynced_then_applied"
                                                   : "applied";
      } else if (st_before == aegis::SyncState::Invalid) {
        outcome = "dropped_invalid_state";
      } else if (after.malformed > before.malformed) {
        outcome = "malformed_resync";
      } else if (after.stale_dropped > before.stale_dropped) {
        outcome = "stale_dropped";
      } else if (after.resync_exhausted > before.resync_exhausted) {
        outcome = "dropped_after_resync";
      } else if (after.resyncs > before.resyncs) {
        // A gap triggered a resync but no snapshot was available in the
        // stream at this point: the sequencer failed closed (Invalid).
        outcome = "gap_resync_failed_invalid";
      } else {
        outcome = "no_change";
      }
      JOut::add(r, "kind", JOut::str("diff"));
      JOut::add(r, "U", JOut::num(U));
      JOut::add(r, "u", JOut::num(u));
      JOut::add(r, "outcome", JOut::str(outcome));
    } else {
      bad("kind must be 'snapshot' or 'diff'");
    }
    JOut::push(outcomes, std::move(r));
  }

  JOut bids = JOut::array();
  for (const auto& l : book.levels(Side::Buy)) {
    JOut e = JOut::object();
    JOut::add(e, "price", JOut::sint(l.price));
    JOut::add(e, "qty", JOut::sint(l.qty));
    JOut::push(bids, std::move(e));
  }
  JOut asks = JOut::array();
  for (const auto& l : book.levels(Side::Sell)) {
    JOut e = JOut::object();
    JOut::add(e, "price", JOut::sint(l.price));
    JOut::add(e, "qty", JOut::sint(l.qty));
    JOut::push(asks, std::move(e));
  }

  JOut counters = JOut::object();
  JOut::add(counters, "snapshots_applied",
            JOut::num(seq.counters().snapshots_applied));
  JOut::add(counters, "diffs_applied", JOut::num(seq.counters().diffs_applied));
  JOut::add(counters, "stale_dropped", JOut::num(seq.counters().stale_dropped));
  JOut::add(counters, "resyncs", JOut::num(seq.counters().resyncs));
  JOut::add(counters, "malformed", JOut::num(seq.counters().malformed));
  JOut::add(counters, "resync_exhausted",
            JOut::num(seq.counters().resync_exhausted));

  const auto cks = book.checksum();
  const auto state_name = [](aegis::SyncState s) -> const char* {
    switch (s) {
      case aegis::SyncState::Syncing: return "syncing";
      case aegis::SyncState::Synced: return "synced";
      case aegis::SyncState::Invalid: return "invalid";
    }
    return "?";
  };

  JOut res = JOut::object();
  JOut::add(res, "engine", JOut::str("aegis_core: M3 L2 diff sequencer (frozen sync rules)"));
  JOut::add(res, "event_outcomes", std::move(outcomes));
  JOut::add(res, "final_state", JOut::str(state_name(seq.state())));
  JOut::add(res, "last_update_id", JOut::num(seq.last_update_id()));
  JOut::add(res, "counters", std::move(counters));
  JOut::add(res, "final_bids", std::move(bids));
  JOut::add(res, "final_asks", std::move(asks));
  JOut cksj = JOut::object();
  JOut::add(cksj, "bid_pxq", JOut::num(cks.bid_pxq));
  JOut::add(cksj, "ask_pxq", JOut::num(cks.ask_pxq));
  JOut::add(cksj, "n_bids", JOut::num(cks.n_bids));
  JOut::add(cksj, "n_asks", JOut::num(cks.n_asks));
  JOut::add(res, "checksums", std::move(cksj));
  JOut::add(res, "invariant_ok", JOut::boolean(book.invariant_ok()));
  return res;
}

// ---------------------------------------------------------------- trades

class PoolGapSource final : public aegis::TradeGapSource {
 public:
  explicit PoolGapSource(std::vector<aegis::TradeEvent> pool)
      : pool_(std::move(pool)) {
    std::sort(pool_.begin(), pool_.end(),
              [](const aegis::TradeEvent& a, const aegis::TradeEvent& b) {
                return a.a < b.a;
              });
  }

  bool fetch_from(std::uint64_t from_id, std::uint32_t limit,
                  std::vector<aegis::TradeEvent>* out) override {
    out->clear();
    std::size_t i = 0;
    while (i < pool_.size() && pool_[i].a < from_id) ++i;
    for (; i < pool_.size() && out->size() < limit; ++i) {
      out->push_back(pool_[i]);
    }
    return !out->empty();
  }

 private:
  std::vector<aegis::TradeEvent> pool_;
};

class CollectorSink final : public aegis::TradeSink {
 public:
  void on_accepted(const aegis::TradeEvent& ev) override {
    accepted_.push_back(ev);
  }
  const std::vector<aegis::TradeEvent>& accepted() const { return accepted_; }

 private:
  std::vector<aegis::TradeEvent> accepted_;
};

aegis::TradeEvent parse_trade_event(const JsonValue& o, const char* what) {
  if (o.type != JsonValue::Type::Object)
    bad(std::string(what) + " must be an object");
  aegis::TradeEvent ev;
  ev.a = req_num(o, "a");
  ev.p = req_i64(o, "p");
  ev.q = req_i64(o, "q");
  ev.f = req_num(o, "f");
  ev.l = req_num(o, "l");
  ev.T = req_num(o, "T");
  ev.E = opt_num(o, "E", 0);
  ev.m = opt_bool(o, "m", false);
  ev.from_ws = opt_bool(o, "from_ws", true);
  if (ev.f > ev.l) bad(std::string(what) + ": f must be <= l");
  return ev;
}

JOut cmd_trades(const JsonValue& req) {
  const std::uint32_t page_limit = static_cast<std::uint32_t>(
      std::min<std::uint64_t>(opt_num(req, "page_limit", 500), 5000));
  const std::uint32_t max_gap_pages = static_cast<std::uint32_t>(
      std::min<std::uint64_t>(opt_num(req, "max_gap_pages", 200), 10000));
  const JsonValue& events = *req_arr(req, "events");
  if (events.arr.size() > 50000) bad("too many events (max 50000)");

  std::vector<aegis::TradeEvent> pool;
  if (const JsonValue* bf = opt_arr(req, "backfill")) {
    if (bf->arr.size() > 50000) bad("too many backfill rows (max 50000)");
    pool.reserve(bf->arr.size());
    for (const JsonValue& row : bf->arr) {
      pool.push_back(parse_trade_event(row, "backfill row"));
    }
  }

  PoolGapSource gaps(std::move(pool));
  CollectorSink sink;
  aegis::TradeSequencer::Options sopt;
  sopt.page_limit = page_limit;
  sopt.max_gap_pages = max_gap_pages;
  aegis::TradeSequencer seq(&sink, &gaps, sopt);

  JOut outcomes = JOut::array();
  for (std::size_t idx = 0; idx < events.arr.size(); ++idx) {
    const aegis::TradeEvent ev =
        parse_trade_event(events.arr[idx], "trade event");
    const aegis::TradeCounters before = seq.counters();
    const std::size_t acc_before = sink.accepted().size();
    seq.on_trade(ev);
    const aegis::TradeCounters after = seq.counters();
    const bool accepted_now = sink.accepted().size() > acc_before;
    const bool backfilled = after.rest_accepted > before.rest_accepted;

    std::string outcome;
    if (accepted_now && backfilled) {
      outcome = "accepted_with_backfill";
    } else if (accepted_now) {
      outcome = "accepted";
    } else if (after.duplicates > before.duplicates) {
      outcome = "duplicate";
    } else if (after.gaps_opened > before.gaps_opened) {
      if (after.discontinuities > before.discontinuities) {
        outcome = "gap_discontinuity_invalid";
      } else if (after.recovery_bounds > before.recovery_bounds) {
        outcome = "gap_recovery_bounds_invalid";
      } else if (after.fetch_failures > before.fetch_failures) {
        outcome = "gap_fetch_failure_invalid";
      } else {
        outcome = "gap_backfilled";
      }
    } else if (after.invalid_dropped > before.invalid_dropped) {
      outcome = "dropped_invalid_state";
    } else {
      outcome = "no_change";
    }

    JOut r = JOut::object();
    JOut::add(r, "index", JOut::num(idx));
    JOut::add(r, "a", JOut::num(ev.a));
    JOut::add(r, "outcome", JOut::str(outcome));
    JOut::push(outcomes, std::move(r));
  }

  JOut ledger = JOut::array();
  for (const aegis::TradeEvent& ev : sink.accepted()) {
    JOut t = JOut::object();
    JOut::add(t, "a", JOut::num(ev.a));
    JOut::add(t, "p", JOut::sint(ev.p));
    JOut::add(t, "q", JOut::sint(ev.q));
    JOut::add(t, "f", JOut::num(ev.f));
    JOut::add(t, "l", JOut::num(ev.l));
    JOut::add(t, "T", JOut::num(ev.T));
    JOut::add(t, "E", JOut::num(ev.E));
    JOut::add(t, "m", JOut::boolean(ev.m));
    JOut::add(t, "source", JOut::str(ev.from_ws ? "ws" : "rest"));
    JOut::push(ledger, std::move(t));
  }

  JOut counters = JOut::object();
  const aegis::TradeCounters& c = seq.counters();
  JOut::add(counters, "ws_events", JOut::num(c.ws_events));
  JOut::add(counters, "rest_rows", JOut::num(c.rest_rows));
  JOut::add(counters, "ws_accepted", JOut::num(c.ws_accepted));
  JOut::add(counters, "rest_accepted", JOut::num(c.rest_accepted));
  JOut::add(counters, "duplicates", JOut::num(c.duplicates));
  JOut::add(counters, "gaps_opened", JOut::num(c.gaps_opened));
  JOut::add(counters, "gap_pages", JOut::num(c.gap_pages));
  JOut::add(counters, "overshoot_dropped", JOut::num(c.overshoot_dropped));
  JOut::add(counters, "discontinuities", JOut::num(c.discontinuities));
  JOut::add(counters, "fetch_failures", JOut::num(c.fetch_failures));
  JOut::add(counters, "recovery_bounds", JOut::num(c.recovery_bounds));
  JOut::add(counters, "invalid_dropped", JOut::num(c.invalid_dropped));

  const auto state_name = [](aegis::TradeSeqState s) -> const char* {
    switch (s) {
      case aegis::TradeSeqState::Init: return "init";
      case aegis::TradeSeqState::Live: return "live";
      case aegis::TradeSeqState::Invalid: return "invalid";
    }
    return "?";
  };

  JOut res = JOut::object();
  JOut::add(res, "engine",
            JOut::str("aegis_core: T2 aggTrade sequencer (fail-closed backfill recovery)"));
  JOut::add(res, "event_outcomes", std::move(outcomes));
  JOut::add(res, "final_state", JOut::str(state_name(seq.state())));
  JOut::add(res, "counters", std::move(counters));
  JOut::add(res, "ledger", std::move(ledger));
  JOut::add(
      res, "note",
      JOut::str("input ids not present in the ledger were duplicates, "
                "overshoot backfill rows, or dropped while the sequencer "
                "was Invalid; the counters object explains each case"));
  return res;
}

// ------------------------------------------------------------------ sched

struct ChildDef {
  aegis::sim::SimNs delay = 0;
  aegis::sim::EventClass cls = aegis::sim::EventClass::internal;
  aegis::sim::EventDef def;
};

struct RootDef {
  aegis::sim::SimNs at = 0;
  aegis::sim::EventClass cls = aegis::sim::EventClass::internal;
  aegis::sim::EventDef def;
  std::vector<ChildDef> children;
};

struct SchedRunResult {
  std::vector<std::string> lines;
  std::uint64_t digest = 0;
  aegis::sim::SchedCounters counters;
  aegis::sim::SimNs now = 0;
  std::uint64_t pending = 0;
  std::uint64_t heap = 0;
  std::vector<std::pair<std::size_t, std::string>> rejected_roots;
  std::string stop_code = "none";
  std::string final_code = "ok";
};

SchedRunResult run_schedule(const std::vector<RootDef>& roots,
                            aegis::sim::Scheduler::Options so,
                            const std::string& mode,
                            aegis::sim::SimNs until) {
  using aegis::sim::ExecEvent;
  using aegis::sim::Scheduler;
  using aegis::sim::SchedCode;

  SchedRunResult out;
  Scheduler sch(so);
  sch.set_trace([&out](const char* line) { out.lines.emplace_back(line); });

  for (std::size_t i = 0; i < roots.size(); ++i) {
    const RootDef& root = roots[i];
    auto kids =
        std::make_shared<const std::vector<ChildDef>>(root.children);
    const SchedCode code = sch.schedule_at(
        root.at, root.cls, root.def,
        [kids](Scheduler& s, const ExecEvent&) {
          for (const ChildDef& k : *kids) {
            s.schedule_after(k.delay, k.cls, k.def,
                             [](Scheduler&, const ExecEvent&) {});
          }
        },
        nullptr);
    if (code != SchedCode::ok) {
      out.rejected_roots.emplace_back(i, aegis::sim::sched_code_name(code));
    }
  }

  if (mode == "until") {
    const SchedCode c = sch.run_until(until);
    if (c != SchedCode::ok) out.stop_code = aegis::sim::sched_code_name(c);
  } else {
    for (;;) {
      const SchedCode c = sch.run_next(nullptr);
      if (c == SchedCode::ok) continue;
      if (c != SchedCode::empty) out.stop_code = aegis::sim::sched_code_name(c);
      break;
    }
  }

  const SchedCode fc = sch.emit_final();
  out.final_code = aegis::sim::sched_code_name(fc);
  out.digest = sch.digest();
  out.counters = sch.counters();
  out.now = sch.now();
  out.pending = sch.pending();
  out.heap = sch.heap_size();
  return out;
}

JOut counters_json(const aegis::sim::SchedCounters& c) {
  JOut j = JOut::object();
  JOut::add(j, "scheduled", JOut::num(c.scheduled));
  JOut::add(j, "executed", JOut::num(c.executed));
  JOut::add(j, "cancelled", JOut::num(c.cancelled));
  JOut::add(j, "skipped_cancelled", JOut::num(c.skipped_cancelled));
  JOut::add(j, "rejected_past", JOut::num(c.rejected_past));
  JOut::add(j, "rejected_overflow", JOut::num(c.rejected_overflow));
  JOut::add(j, "rejected_seq", JOut::num(c.rejected_seq));
  JOut::add(j, "rejected_limit", JOut::num(c.rejected_limit));
  JOut::add(j, "rejected_budget", JOut::num(c.rejected_budget));
  JOut::add(j, "rejected_reentrant", JOut::num(c.rejected_reentrant));
  JOut::add(j, "rejected_internal", JOut::num(c.rejected_internal));
  JOut::add(j, "cancel_not_found", JOut::num(c.cancel_not_found));
  JOut::add(j, "cancel_final", JOut::num(c.cancel_final));
  JOut::add(j, "seq_next", JOut::num(c.seq_next));
  JOut::add(j, "now_ns", JOut::sint(c.now));
  JOut::add(j, "max_pending_observed", JOut::num(c.max_pending_observed));
  return j;
}

JOut cmd_sched(const JsonValue& req) {
  aegis::sim::Scheduler::Options so;
  so.start_ns = opt_i64(req, "start_ns", 0);
  so.max_pending = std::min<std::uint64_t>(opt_num(req, "max_pending", 1000000), 2000000);
  so.max_executed = std::min<std::uint64_t>(opt_num(req, "max_executed", 1000000), 2000000);

  const std::string mode = opt_str(req, "run_mode", "all");
  if (mode != "all" && mode != "until") bad("run_mode must be 'all' or 'until'");
  const aegis::sim::SimNs until = opt_i64(req, "until_ns", 0);

  const JsonValue& events = *req_arr(req, "events");
  if (events.arr.size() > 20000) bad("too many events (max 20000)");

  std::vector<RootDef> roots;
  roots.reserve(events.arr.size());
  for (const JsonValue& e : events.arr) {
    if (e.type != JsonValue::Type::Object) bad("event entry must be an object");
    RootDef r;
    r.at = req_i64(e, "at");
    r.cls = parse_class(opt_str(e, "class", "internal"));
    r.def.id = opt_num(e, "id", 0);
    r.def.payload = opt_num(e, "payload", 0);
    if (const JsonValue* kids = opt_arr(e, "children"); kids != nullptr) {
      if (kids->arr.size() > 64) bad("too many children per event (max 64)");
      for (const JsonValue& k : kids->arr) {
        if (k.type != JsonValue::Type::Object)
          bad("child entry must be an object");
        ChildDef c;
        c.delay = req_i64(k, "delay");
        c.cls = parse_class(opt_str(k, "class", "internal"));
        c.def.id = opt_num(k, "id", 0);
        c.def.payload = opt_num(k, "payload", 0);
        r.children.push_back(c);
      }
    }
    roots.push_back(std::move(r));
  }

  SchedRunResult run1 = run_schedule(roots, so, mode, until);

  bool replay_identical = true;
  std::string digest2_hex;
  if (opt_bool(req, "replay_check", true)) {
    SchedRunResult run2 = run_schedule(roots, so, mode, until);
    replay_identical =
        (run1.digest == run2.digest) && (run1.lines == run2.lines);
    digest2_hex = hex64(run2.digest);
  }

  JOut trace = JOut::array();
  bool truncated = false;
  const std::size_t line_cap = 20000;
  for (std::size_t i = 0; i < run1.lines.size(); ++i) {
    if (i >= line_cap) {
      truncated = true;
      break;
    }
    JOut::push(trace, JOut::str(run1.lines[i]));
  }

  JOut rejected = JOut::array();
  for (const auto& [idx, code] : run1.rejected_roots) {
    JOut e = JOut::object();
    JOut::add(e, "index", JOut::num(idx));
    JOut::add(e, "code", JOut::str(code));
    JOut::push(rejected, std::move(e));
  }

  JOut res = JOut::object();
  JOut::add(res, "engine",
            JOut::str("aegis_sim: T3 EventScheduler (total order (sim_ns, class_rank, seq), frozen)"));
  JOut::add(res, "run_mode", JOut::str(mode));
  JOut::add(res, "rejected_roots", std::move(rejected));
  if (!run1.stop_code.empty() && run1.stop_code != "none") {
    JOut::add(res, "run_stop_code", JOut::str(run1.stop_code));
  }
  JOut::add(res, "final_code", JOut::str(run1.final_code));
  JOut::add(res, "trace_lines", std::move(trace));
  JOut::add(res, "trace_truncated", JOut::boolean(truncated));
  JOut::add(res, "digest_hex", JOut::str(hex64(run1.digest)));
  JOut::add(res, "digest_decimal", JOut::num(run1.digest));
  JOut::add(res, "counters", counters_json(run1.counters));
  JOut::add(res, "now_ns", JOut::sint(run1.now));
  JOut::add(res, "pending_live", JOut::num(run1.pending));
  JOut::add(res, "heap_size", JOut::num(run1.heap));
  JOut replay = JOut::object();
  JOut::add(replay, "identical", JOut::boolean(replay_identical));
  if (!digest2_hex.empty()) {
    JOut::add(replay, "digest2_hex", JOut::str(digest2_hex));
  }
  JOut::add(res, "replay_check", std::move(replay));
  JOut::add(
      res, "note",
      JOut::str("trace and digest are pure functions of (events, options): "
                "the replay_check re-executed the same schedule and "
                "byte-compared the trace and FNV-1a digest"));
  return res;
}

// ---------------------------------------------------------------- latency

JOut cmd_latency(const JsonValue& req) {
  using aegis::sim::LatencyConfig;
  using aegis::sim::LatencyLeg;
  using aegis::sim::LatencyModel;
  using aegis::sim::LatencySpec;

  LatencyConfig cfg;
  cfg.seed = opt_num(req, "seed", 0);
  cfg.coupling = parse_coupling(opt_str(req, "coupling", "independent"));
  cfg.provenance = opt_str(req, "provenance", "synthetic-unconfigured");

  const JsonValue& legs = *req_obj(req, "legs");
  const auto parse_leg = [&](const char* name) {
    const JsonValue& l = *req_obj(legs, name);
    LatencySpec spec;
    const std::string mode = req_str(l, "mode");
    if (mode == "fixed") {
      spec.discrete = false;
      spec.fixed_ns = req_i64(l, "ns");
    } else if (mode == "dist") {
      spec.discrete = true;
      const JsonValue& pts = *req_arr(l, "points");
      if (pts.arr.size() > 4096) bad("too many distribution points (max 4096)");
      for (const JsonValue& p : pts.arr) {
        if (p.type != JsonValue::Type::Array || p.arr.size() != 2)
          bad("distribution point must be [delay_ns, weight]");
        if (p.arr[0].type != JsonValue::Type::Number ||
            p.arr[1].type != JsonValue::Type::Number)
          bad("distribution point values must be integers");
        const std::int64_t delay = checked_i64(p.arr[0].num_v, "delay_ns");
        if (p.arr[1].num_v == 0) bad("distribution weight must be >= 1");
        spec.dist.points.emplace_back(delay, p.arr[1].num_v);
      }
    } else {
      bad("leg mode must be 'fixed' or 'dist'");
    }
    return spec;
  };

  cfg.feed = parse_leg("feed");
  cfg.decision = parse_leg("decision");
  cfg.outbound = parse_leg("outbound");
  cfg.exchange = parse_leg("exchange");

  LatencyModel model(cfg);
  if (!model.ok()) {
    bad(std::string("invalid latency configuration: ") +
        aegis::sim::latency_code_name(model.code()));
  }

  const std::uint64_t samples = opt_num(req, "samples", 20000);
  if (samples == 0 || samples > 200000) bad("samples must be 1..200000");

  std::vector<std::int64_t> feed, outbound, exchange, decision;
  feed.reserve(samples);
  outbound.reserve(samples);
  exchange.reserve(samples);
  decision.reserve(samples);
  for (std::uint64_t i = 0; i < samples; ++i) {
    std::int64_t f = 0, o = 0, e = 0, d = 0;
    if (model.sample_joint(&f, &o, &e) != aegis::sim::LatencyCode::ok)
      bad("latency sampling failed (joint)");
    if (model.sample(LatencyLeg::decision, &d) != aegis::sim::LatencyCode::ok)
      bad("latency sampling failed (decision)");
    feed.push_back(f);
    outbound.push_back(o);
    exchange.push_back(e);
    decision.push_back(d);
  }

  JOut first_draws = JOut::array();
  const std::size_t head = static_cast<std::size_t>(
      std::min<std::uint64_t>(samples, 8));
  for (std::size_t i = 0; i < head; ++i) {
    JOut d = JOut::object();
    JOut::add(d, "i", JOut::num(i));
    JOut::add(d, "feed_ns", JOut::sint(feed[i]));
    JOut::add(d, "outbound_ns", JOut::sint(outbound[i]));
    JOut::add(d, "exchange_ns", JOut::sint(exchange[i]));
    JOut::add(d, "decision_ns", JOut::sint(decision[i]));
    JOut::push(first_draws, std::move(d));
  }

  JOut res = JOut::object();
  JOut::add(res, "engine",
            JOut::str("aegis_sim: T3 LatencyModel (splitmix64 + Lemire, frozen draw order)"));
  JOut::add(res, "seed", JOut::num(cfg.seed));
  JOut::add(res, "coupling",
            JOut::str(cfg.coupling == aegis::sim::Coupling::independent
                          ? "independent"
                          : "comonotonic"));
  JOut::add(res, "provenance", JOut::str(cfg.provenance));
  JOut::add(res, "samples", JOut::num(samples));
  JOut stats = JOut::object();
  JOut::add(stats, "feed", stats_object(feed));
  JOut::add(stats, "outbound", stats_object(outbound));
  JOut::add(stats, "exchange", stats_object(exchange));
  JOut::add(stats, "decision", stats_object(decision));
  JOut::add(res, "stats", std::move(stats));
  JOut hists = JOut::object();
  JOut::add(hists, "feed", histogram_array(feed, 24));
  JOut::add(hists, "outbound", histogram_array(outbound, 24));
  JOut::add(hists, "exchange", histogram_array(exchange, 24));
  JOut::add(hists, "decision", histogram_array(decision, 24));
  JOut::add(res, "histograms", std::move(hists));
  JOut::add(res, "first_draws", std::move(first_draws));
  JOut::add(res, "draws_consumed", JOut::num(model.draws()));
  JOut::add(res, "simulated", JOut::boolean(true));
  JOut::add(
      res, "note",
      JOut::str("synthetic discrete distributions — configuration-declared, "
                "NOT wall-clock measurements and NOT calibrated market "
                "latencies; identical (config, seed) reproduces the exact "
                "draw sequence"));
  return res;
}

}  // namespace

int main(int argc, char** argv) {
  const auto emit = [](const JOut& j) {
    std::string d;
    j.dump(d);
    std::cout << d << "\n";
  };
  const auto fail_json = [&](const std::string& msg) {
    JOut e = JOut::object();
    JOut::add(e, "ok", JOut::boolean(false));
    JOut::add(e, "error", JOut::str(msg));
    emit(e);
  };

  try {
    if (argc != 2) {
      fail_json("usage: aegis_play <match|l2|trades|sched|latency>");
      return 2;
    }
    const std::string command = argv[1];
    if (command != "match" && command != "l2" && command != "trades" &&
        command != "sched" && command != "latency") {
      fail_json("unknown command '" + command + "'");
      return 2;
    }

    std::string input;
    {
      char buf[65536];
      while (std::cin) {
        std::cin.read(buf, sizeof(buf));
        input.append(buf, static_cast<std::size_t>(std::cin.gcount()));
        if (std::cin.eof()) break;
      }
    }
    JsonValue req;
    std::string err;
    if (!aegis::json_parse(input, &req, &err)) {
      fail_json("invalid request JSON: " + err);
      return 2;
    }
    if (req.type != JsonValue::Type::Object) {
      fail_json("request must be a JSON object");
      return 2;
    }

    JOut result;
    if (command == "match") {
      result = cmd_match(req);
    } else if (command == "l2") {
      result = cmd_l2(req);
    } else if (command == "trades") {
      result = cmd_trades(req);
    } else if (command == "sched") {
      result = cmd_sched(req);
    } else {
      result = cmd_latency(req);
    }

    JOut out = JOut::object();
    JOut::add(out, "ok", JOut::boolean(true));
    JOut::add(out, "command", JOut::str(command));
    JOut::add(out, "result", std::move(result));
    emit(out);
    return 0;
  } catch (const std::exception& e) {
    fail_json(e.what());
    return 3;
  }
}
