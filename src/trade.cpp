// M4 T2 — aggregate-trade adapter implementation. See trade.hpp for the
// contract and docs/T2_PROTOCOL_NOTE.md for the verified protocol facts.

#include "aegis/trade.hpp"

#include <chrono>
#include <cstdlib>
#include <limits>

namespace aegis {

namespace {

const JsonValue* json_has(const JsonValue& o, const std::string& key) {
  for (const auto& [k, v] : o.obj) {
    if (k == key) return &v;
  }
  return nullptr;
}

const JsonValue* get_num(const JsonValue& o, const char* key) {
  const JsonValue* v = json_has(o, key);
  if (v == nullptr || v->type != JsonValue::Type::Number) return nullptr;
  return v;
}

std::uint64_t now_ns() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

// Strict unsigned decimal (no sign, no leading zeros, overflow checked).
bool parse_u64(const char* s, std::uint64_t* out) {
  if (s == nullptr || *s == '\0') return false;
  if (*s == '0' && s[1] != '\0') return false;  // leading zero
  std::uint64_t v = 0;
  for (const char* p = s; *p != '\0'; ++p) {
    if (*p < '0' || *p > '9') return false;
    const std::uint64_t d = static_cast<std::uint64_t>(*p - '0');
    if (v > (std::numeric_limits<std::uint64_t>::max() - d) / 10) return false;
    v = v * 10 + d;
  }
  *out = v;
  return true;
}

// Strict non-negative decimal for T-log fields (no sign, no leading
// zeros, int64 overflow checked). Canonical T records are non-negative
// by construction: the parser enforces min_price/min_qty >= 1.
bool parse_i64(const char* s, std::int64_t* out) {
  if (s == nullptr || *s == '\0') return false;
  if (*s == '0' && s[1] != '\0') return false;  // leading zero
  if (*s == '-') return false;                  // never negative
  std::uint64_t v = 0;
  for (const char* p = s; *p != '\0'; ++p) {
    if (*p < '0' || *p > '9') return false;
    const std::uint64_t d = static_cast<std::uint64_t>(*p - '0');
    if (v > (std::numeric_limits<std::uint64_t>::max() - d) / 10) return false;
    v = v * 10 + d;
  }
  if (v > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    return false;
  *out = static_cast<std::int64_t>(v);
  return true;
}

// Shared row core (WS frame object / REST row object). All-or-nothing;
// instrument numeric constraints enforced here — never silently rounded.
TradeFrameError parse_row_(const JsonValue& o, const BinanceConfig& cfg,
                           const TradeInstrument& inst, bool require_E,
                           TradeEvent* out) {
  const JsonValue* a = get_num(o, "a");
  const JsonValue* f = get_num(o, "f");
  const JsonValue* l = get_num(o, "l");
  const JsonValue* t = get_num(o, "T");
  if (a == nullptr || f == nullptr || l == nullptr || t == nullptr)
    return TradeFrameError::MissingField;
  const JsonValue* e = nullptr;
  if (require_E) {
    e = get_num(o, "E");
    if (e == nullptr) return TradeFrameError::MissingField;
  }
  const JsonValue* pj = json_has(o, "p");
  if (pj == nullptr || pj->type != JsonValue::Type::String)
    return TradeFrameError::MissingField;
  const JsonValue* qj = json_has(o, "q");
  if (qj == nullptr || qj->type != JsonValue::Type::String)
    return TradeFrameError::MissingField;
  const JsonValue* mj = json_has(o, "m");
  if (mj == nullptr || mj->type != JsonValue::Type::Bool)
    return TradeFrameError::MissingField;

  TradeEvent ev;
  ev.a = a->num_v;
  ev.f = f->num_v;
  ev.l = l->num_v;
  ev.T = t->num_v;
  ev.E = (e != nullptr) ? e->num_v : 0;  // 0 = REST sentinel (documented)

  bool ok = false;
  const std::int64_t px =
      parse_decimal_scaled(pj->str_v.c_str(), cfg.price_scale, &ok);
  if (!ok) return TradeFrameError::BadPrice;
  if (px < inst.min_price || px > inst.max_price) return TradeFrameError::BadPrice;
  if (px % inst.tick_size != 0) return TradeFrameError::BadPrice;

  const std::int64_t qty =
      parse_decimal_scaled(qj->str_v.c_str(), cfg.qty_scale, &ok);
  if (!ok) return TradeFrameError::BadQty;
  if (qty < inst.min_qty || qty > inst.max_qty) return TradeFrameError::BadQty;
  if (qty % inst.lot_step != 0) return TradeFrameError::BadQty;

  if (ev.f > ev.l) return TradeFrameError::BadRange;

  ev.p = px;
  ev.q = qty;
  ev.m = mj->bool_v;
  *out = ev;
  return TradeFrameError::Ok;
}

}  // namespace

const char* trade_frame_error_name(TradeFrameError e) {
  switch (e) {
    case TradeFrameError::Ok: return "Ok";
    case TradeFrameError::BadJson: return "BadJson";
    case TradeFrameError::NotAggTrade: return "NotAggTrade";
    case TradeFrameError::WrongSymbol: return "WrongSymbol";
    case TradeFrameError::MissingField: return "MissingField";
    case TradeFrameError::BadPrice: return "BadPrice";
    case TradeFrameError::BadQty: return "BadQty";
    case TradeFrameError::BadRange: return "BadRange";
  }
  return "?";
}

const char* trade_seq_state_name(TradeSeqState s) {
  switch (s) {
    case TradeSeqState::Init: return "Init";
    case TradeSeqState::Live: return "Live";
    case TradeSeqState::Invalid: return "Invalid";
  }
  return "?";
}

// ------------------------------------------------------------------ parse

TradeFrameError parse_aggtrade_ws_message(std::string_view raw,
                                         const BinanceConfig& cfg,
                                         const TradeInstrument& inst,
                                         TradeEvent* out) {
  JsonValue root;
  std::string err;
  if (!json_parse(raw, &root, &err)) return TradeFrameError::BadJson;
  if (root.type != JsonValue::Type::Object) return TradeFrameError::BadJson;

  const JsonValue* e = json_has(root, "e");
  if (e == nullptr || e->type != JsonValue::Type::String ||
      e->str_v != "aggTrade")
    return TradeFrameError::NotAggTrade;
  const JsonValue* s = json_has(root, "s");
  if (s == nullptr || s->type != JsonValue::Type::String ||
      s->str_v != cfg.symbol)
    return TradeFrameError::WrongSymbol;

  const TradeFrameError st = parse_row_(root, cfg, inst, /*require_E=*/true, out);
  if (st == TradeFrameError::Ok) out->from_ws = true;
  return st;
}

TradeFrameError parse_aggtrade_rest_body(std::string_view raw,
                                         const BinanceConfig& cfg,
                                         const TradeInstrument& inst,
                                         std::vector<TradeEvent>* out) {
  out->clear();
  JsonValue root;
  std::string err;
  if (!json_parse(raw, &root, &err)) return TradeFrameError::BadJson;
  if (root.type != JsonValue::Type::Array) return TradeFrameError::BadJson;
  std::vector<TradeEvent> parsed;  // all-or-nothing: commit only if every
  parsed.reserve(root.arr.size());  // row passes validation
  for (const JsonValue& el : root.arr) {
    if (el.type != JsonValue::Type::Object) return TradeFrameError::BadJson;
    TradeEvent ev;
    const TradeFrameError st =
        parse_row_(el, cfg, inst, /*require_E=*/false, &ev);
    if (st != TradeFrameError::Ok) return st;
    ev.from_ws = false;
    parsed.push_back(ev);
  }
  out->swap(parsed);
  return TradeFrameError::Ok;
}

// -------------------------------------------------------------- sequencer

TradeSequencer::TradeSequencer(TradeSink* sink, TradeGapSource* gaps,
                               Options opt)
    : sink_(sink), gaps_(gaps), opt_(opt) {}

void TradeSequencer::accept_(const TradeEvent& ev) {
  if (ev.from_ws) ++counters_.ws_accepted;
  else ++counters_.rest_accepted;
  if (state_ == TradeSeqState::Init) {
    first_a_ = ev.a;
    state_ = TradeSeqState::Live;
  }
  last_a_ = ev.a;
  next_ = ev.a + 1;
  if (sink_ != nullptr) sink_->on_accepted(ev);
}

void TradeSequencer::on_trade(const TradeEvent& ev) {
  if (ev.from_ws) ++counters_.ws_events;

  if (state_ == TradeSeqState::Invalid) {
    ++counters_.invalid_dropped;
    return;
  }
  if (state_ == TradeSeqState::Init) {
    accept_(ev);  // the anchor: any id, no history assumption
    return;
  }
  if (ev.a == next_) {
    accept_(ev);
    return;
  }
  if (ev.a < next_) {
    // Invariant: every id in [first_a, next) was accepted exactly once,
    // so a below-water id is unambiguously a duplicate delivery.
    ++counters_.duplicates;
    return;
  }
  recover_(ev);
}

void TradeSequencer::recover_(const TradeEvent& trigger) {
  ++counters_.gaps_opened;
  const std::uint64_t trigger_a = trigger.a;
  std::vector<TradeEvent> rows;
  while (next_ < trigger_a) {
    if (counters_.gap_pages >= opt_.max_gap_pages) {
      ++counters_.recovery_bounds;
      state_ = TradeSeqState::Invalid;
      return;
    }
    rows.clear();
    if (!gaps_->fetch_from(next_, opt_.page_limit, &rows)) {
      ++counters_.fetch_failures;
      state_ = TradeSeqState::Invalid;
      return;
    }
    ++counters_.gap_pages;
    if (rows.empty()) {
      // fromId < trigger_a yet the venue has no ids >= fromId at all:
      // contradicts the observed trigger → integrity anomaly, fail closed.
      ++counters_.discontinuities;
      state_ = TradeSeqState::Invalid;
      return;
    }
    if (rows.front().a > next_) {
      // fromId returns the smallest existing id >= fromId: a larger first
      // id proves the venue itself skipped [next_, rows[0].a).
      ++counters_.discontinuities;
      state_ = TradeSeqState::Invalid;
      return;
    }
    for (const TradeEvent& r : rows) {
      ++counters_.rest_rows;
      if (r.a < next_) {
        ++counters_.duplicates;  // page overlap with already-accepted ids
        continue;
      }
      if (r.a >= trigger_a) {
        ++counters_.overshoot_dropped;  // WS delivers these; never log twice
        continue;
      }
      if (r.a != next_) {
        // Hole inside (next_, trigger_a): the page jumped ids — the
        // venue itself skipped [next_, r.a).
        ++counters_.discontinuities;
        state_ = TradeSeqState::Invalid;
        return;
      }
      accept_(r);  // from_ws == false → REST-sourced canonical record
    }
  }
  accept_(trigger);
}

// ------------------------------------------------------------ canonical T

TradeLogWriter::TradeLogWriter(const std::string& path) {
  f_ = std::fopen(path.c_str(), "w");
}

TradeLogWriter::~TradeLogWriter() {
  if (f_ != nullptr) std::fclose(f_);
}

void TradeLogWriter::trade(const TradeEvent& ev) {
  std::fprintf(f_, "T\t%llu\t%lld\t%lld\t%llu\t%llu\t%llu\t%llu\t%d\n",
               static_cast<unsigned long long>(ev.a),
               static_cast<long long>(ev.p), static_cast<long long>(ev.q),
               static_cast<unsigned long long>(ev.f),
               static_cast<unsigned long long>(ev.l),
               static_cast<unsigned long long>(ev.T),
               static_cast<unsigned long long>(ev.E), ev.m ? 1 : 0);
  ++headers_;
}

bool read_trades_log(const std::string& path, std::vector<TradeEvent>* out,
                     std::string* err) {
  out->clear();
  if (err != nullptr) err->clear();
  std::FILE* f = std::fopen(path.c_str(), "r");
  if (f == nullptr) {
    if (err != nullptr) *err = "cannot open " + path;
    return false;
  }
  std::string line;
  char buf[256];
  std::size_t line_no = 0;
  while (std::fgets(buf, sizeof(buf), f) != nullptr) {
    line.append(buf);
    if (line.size() > 0 && line.back() == '\n') {
      ++line_no;
      // Strip EOL before splitting: the m field must be exactly "0"/"1".
      if (!line.empty() && line.back() == '\n') line.pop_back();
      if (!line.empty() && line.back() == '\r') line.pop_back();
      // fields: T a p q f l T E m
      std::vector<std::string> fl;
      std::size_t pos = 0;
      while (true) {
        const std::size_t tab = line.find('\t', pos);
        if (tab == std::string::npos) {
          fl.push_back(line.substr(pos));
          break;
        }
        fl.push_back(line.substr(pos, tab - pos));
        pos = tab + 1;
      }
      const auto fail = [&](const std::string& why) {
        return "line " + std::to_string(line_no) + ": " + why;
      };
      bool bad = false;
      do {
        if (fl.size() != 9 || fl[0] != "T") {
          if (err != nullptr) *err = fail("expected 9 tab fields, tag T");
          bad = true;
          break;
        }
        TradeEvent ev;
        if (!parse_u64(fl[1].c_str(), &ev.a) ||
            !parse_i64(fl[2].c_str(), &ev.p) ||
            !parse_i64(fl[3].c_str(), &ev.q) ||
            !parse_u64(fl[4].c_str(), &ev.f) ||
            !parse_u64(fl[5].c_str(), &ev.l) ||
            !parse_u64(fl[6].c_str(), &ev.T) ||
            !parse_u64(fl[7].c_str(), &ev.E)) {
          if (err != nullptr) *err = fail("bad integer field");
          bad = true;
          break;
        }
        if (fl[8] != "0" && fl[8] != "1") {
          if (err != nullptr) *err = fail("m must be 0 or 1");
          bad = true;
          break;
        }
        ev.m = (fl[8] == "1");
        if (ev.f > ev.l) {
          if (err != nullptr) *err = fail("f > l");
          bad = true;
          break;
        }
        out->push_back(ev);
      } while (false);
      if (bad) {
        std::fclose(f);
        return false;
      }
      line.clear();
    } else if (line.size() > 200) {
      if (err != nullptr) *err = "line " + std::to_string(line_no) + " too long";
      std::fclose(f);
      return false;
    }
  }
  std::fclose(f);
  if (!line.empty()) {
    if (err != nullptr) *err = "truncated final line (no newline)";
    return false;
  }
  return true;
}

// --------------------------------------------------------------- adapter

TradeAdapter::TradeAdapter(const BinanceConfig& cfg, const TradeInstrument& inst,
                           TradeGapSource* gaps, const Options& opt)
    : cfg_(cfg),
      inst_(inst),
      log_(opt.log_path),
      final_path_(opt.final_path),
      seq_(this,
           gaps,
           TradeSequencer::Options{opt.backfill_page_limit,
                                   opt.max_backfill_pages}) {
  if (!opt.trace_path.empty()) trace_ = std::fopen(opt.trace_path.c_str(), "w");
  if (!opt.raw_path.empty()) raw_ = std::fopen(opt.raw_path.c_str(), "w");
  if (!opt.sidecar_path.empty())
    sidecar_ = std::fopen(opt.sidecar_path.c_str(), "w");
}

TradeAdapter::~TradeAdapter() {
  if (trace_ != nullptr) std::fclose(trace_);
  if (raw_ != nullptr) std::fclose(raw_);
  if (sidecar_ != nullptr) std::fclose(sidecar_);
}

bool TradeAdapter::artifacts_ok() const { return log_.ok() && trace_ != nullptr; }

void TradeAdapter::on_ws_connected() {
  sidecar_line_("conn\tconnected");
}

void TradeAdapter::on_ws_disconnected() {
  sidecar_line_("conn\tdisconnected");
}

void TradeAdapter::on_accepted(const TradeEvent& ev) { log_.trade(ev); }

void TradeAdapter::sidecar_line_(const std::string& line) {
  if (sidecar_ != nullptr) {
    std::fwrite(line.data(), 1, line.size(), sidecar_);
    std::fputc('\n', sidecar_);
  }
}

void TradeAdapter::on_ws_message(std::string_view raw) {
  const std::uint64_t recv = (sidecar_ != nullptr) ? now_ns() : 0;
  std::uint64_t line_no = 0;
  if (raw_ != nullptr) {
    std::fwrite(raw.data(), 1, raw.size(), raw_);
    std::fputc('\n', raw_);
    ++raw_lines_;
    line_no = raw_lines_;
  }
  TradeEvent ev;
  const TradeFrameError st =
      parse_aggtrade_ws_message(raw, cfg_, inst_, &ev);
  if (st == TradeFrameError::Ok) {
    sidecar_line_("ws\t" + std::to_string(line_no) + "\t" +
                  std::to_string(recv) + "\t0\t" + std::to_string(ev.a));
    seq_.on_trade(ev);
  } else {
    ++rejected_;
    sidecar_line_("ws\t" + std::to_string(line_no) + "\t" +
                  std::to_string(recv) + "\t" +
                  std::to_string(static_cast<int>(st)) + "\t0");
    // No T record, no sequencer call: the id the frame would have carried
    // is unknown. The next good frame's gap detection self-heals the id
    // space through the backfill path (deterministic, ledger-visible).
  }
  const std::string w = w_line_();
  if (trace_ != nullptr) {
    std::fwrite(w.data(), 1, w.size(), trace_);
  }
}

void TradeAdapter::note_backfill_page(std::uint64_t from_id, std::uint32_t limit,
                                      std::string_view body) {
  std::uint64_t line_no = 0;
  if (raw_ != nullptr) {
    std::fwrite(body.data(), 1, body.size(), raw_);
    std::fputc('\n', raw_);
    ++raw_lines_;
    line_no = raw_lines_;
  }
  sidecar_line_("rest\t" + std::to_string(line_no) + "\t" +
                std::to_string(from_id) + "\t" + std::to_string(limit));
}

std::string TradeAdapter::w_line_() const {
  const TradeCounters& c = seq_.counters();
  std::string s;
  s.reserve(160);
  s += "W\t";
  s += std::to_string(static_cast<int>(seq_.state()));
  s += "\t" + std::to_string(seq_.first_a());
  s += "\t" + std::to_string(seq_.last_a());
  s += "\t" + std::to_string(seq_.next_a());
  s += "\t" + std::to_string(c.ws_events);
  s += "\t" + std::to_string(c.rest_rows);
  s += "\t" + std::to_string(c.ws_accepted);
  s += "\t" + std::to_string(c.rest_accepted);
  s += "\t" + std::to_string(c.duplicates);
  s += "\t" + std::to_string(c.gaps_opened);
  s += "\t" + std::to_string(c.gap_pages);
  s += "\t" + std::to_string(c.overshoot_dropped);
  s += "\t" + std::to_string(c.discontinuities);
  s += "\t" + std::to_string(c.fetch_failures);
  s += "\t" + std::to_string(c.recovery_bounds);
  s += "\t" + std::to_string(c.invalid_dropped);
  s += "\t" + std::to_string(rejected_);
  s += '\n';
  return s;
}

void TradeAdapter::flush_artifacts() {
  log_.flush();
  if (trace_ != nullptr) std::fflush(trace_);
  if (raw_ != nullptr) std::fflush(raw_);
  if (sidecar_ != nullptr) std::fflush(sidecar_);
}

void TradeAdapter::finalize() {
  // Z final state: the same field layout as W, so the independent ledger
  // reuses one comparator for per-event and end-state reconciliation.
  const std::string w = w_line_();
  std::string z = w;
  z[0] = 'Z';
  std::FILE* f = std::fopen(final_path_.c_str(), "w");
  if (f == nullptr) {
    std::fprintf(stderr, "FATAL: cannot write final state %s\n",
                 final_path_.c_str());
    std::abort();
  }
  std::fwrite(z.data(), 1, z.size(), f);
  std::fclose(f);
  flush_artifacts();
}

}  // namespace aegis
