// AEGIS M2 matching-engine property tests.
//
// Usage:
//   aegis_matching_property_tests [seed] [ops] [scan_every] [policy]
//                                [maker_bps] [taker_bps] [op_log] [final_state]
// Defaults: seed=42, ops=200000, scan_every=128, policy=2 (CancelResting),
//           10 bps maker / 25 bps taker, no logs.
//
// Verification strategy (Definition of Done, M2):
//   - per-op: MatchResult four-term identity, fill-price monotonicity,
//     fill-vs-tracking consistency, exact fee arithmetic, expected side
//     totals (independently maintained) vs engine counters, spot-check of a
//     random live order, rejected ops leave the book unchanged;
//   - full O(N) structural invariant scan every `scan_every` ops;
//   - op log (canonical event order: P, SR*, SA?, F*, RC?) is replayed by
//     python/independent_matching_ledger.py, a full independent reference
//     model that re-derives every match decision and reconciles final state;
//   - active orders capped at 512 to keep scans affordable; on failure the
//     seed, failing op index and last 64 ops are dumped to stderr.

#include "aegis/matching.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

using namespace aegis;

namespace {

constexpr std::size_t kMaxActiveOrders = 512;
constexpr std::size_t kTraceDepth = 64;

struct Tracked {
  QuantityLots rem;
  Side side;
  PriceTicks price;
};

}  // namespace

int main(int argc, char** argv) {
  const std::uint64_t seed = (argc > 1) ? std::strtoull(argv[1], nullptr, 10) : 42;
  const std::uint64_t ops = (argc > 2) ? std::strtoull(argv[2], nullptr, 10) : 200000;
  const std::uint64_t scan_every = (argc > 3) ? std::strtoull(argv[3], nullptr, 10) : 128;
  const auto policy = static_cast<SelfTradePolicy>(
      (argc > 4) ? std::strtoul(argv[4], nullptr, 10) : 2);
  const std::int64_t maker_bps = (argc > 5) ? std::strtoll(argv[5], nullptr, 10) : 10;
  const std::int64_t taker_bps = (argc > 6) ? std::strtoll(argv[6], nullptr, 10) : 25;
  const char* log_path = (argc > 7) ? argv[7] : nullptr;
  const char* final_path = (argc > 8) ? argv[8] : nullptr;

  MatchingEngine engine{InstrumentMeta{1, 1}, FeeSchedule{maker_bps, taker_bps},
                        policy, /*keep_history=*/true};
  std::mt19937_64 rng(seed);

  // Generator-side independent tracking.
  std::unordered_map<OrderId, Tracked> live;  // resting (or transient) orders
  std::vector<OrderId> active;               // ids currently resting
  OrderId next_id = 1;
  QuantityLots exp_total[2] = {0, 0};        // expected book side totals
  std::int64_t exp_maker_fee = 0;
  std::int64_t exp_taker_fee = 0;

  auto fee = [&](PriceTicks px, QuantityLots q, std::int64_t bps) {
    return (bps <= 0 || px <= 0 || q <= 0) ? 0 : (px * q * bps) / 10000;
  };

  std::FILE* log = nullptr;
  if (log_path != nullptr) {
    log = std::fopen(log_path, "w");
    if (log == nullptr) {
      std::perror("op log");
      return 2;
    }
    std::fprintf(log, "H\t%u\t%lld\t%lld\n", static_cast<unsigned>(policy),
                 static_cast<long long>(maker_bps),
                 static_cast<long long>(taker_bps));
  }

  std::deque<std::string> trace;
  auto remember = [&](const std::string& s) {
    if (trace.size() >= kTraceDepth) trace.pop_front();
    trace.push_back(s);
  };
  bool failed = false;
  std::string failure;
  std::uint64_t fail_op = 0;
  auto die = [&](std::uint64_t i, const std::string& msg) {
    if (failed) return;
    failed = true;
    failure = msg;
    fail_op = i;
  };
  auto drop_active = [&](OrderId id) {
    for (std::size_t k = 0; k < active.size(); ++k) {
      if (active[k] == id) {
        active[k] = active.back();
        active.pop_back();
        return;
      }
    }
  };
  auto verify_totals = [&](std::uint64_t i) {
    if (engine.book().total_quantity(Side::Buy) != exp_total[0] ||
        engine.book().total_quantity(Side::Sell) != exp_total[1]) {
      die(i, "side totals disagree with independent tracking");
    }
  };
  auto verify_fees = [&](std::uint64_t i) {
    if (engine.maker_fee_total() != exp_maker_fee ||
        engine.taker_fee_total() != exp_taker_fee) {
      die(i, "cumulative fees disagree with independent arithmetic");
    }
  };

  for (std::uint64_t i = 0; i < ops && !failed; ++i) {
    const bool full = (active.size() >= kMaxActiveOrders);
    const std::uint64_t r = rng() % 100;

    if (r < 55 && !full) {  // ---- place (aggressor) ----
      const OrderId id = next_id++;
      const OwnerId owner = 1 + rng() % 3;  // few owners -> frequent STP hits
      const Side side = (rng() % 2 == 0) ? Side::Buy : Side::Sell;
      const bool is_market = (rng() % 100 < 20);
      const auto type = is_market ? OrderType::Market : OrderType::Limit;
      const auto tif = static_cast<TimeInForce>(rng() % 3);
      const PriceTicks price = is_market ? 0 : 950 + rng() % 101;
      const QuantityLots qty = 1 + rng() % 25;
      const auto mr =
          engine.place(id, owner, side, type, price, qty, tif);
      if (!mr.accepted) {
        die(i, "fresh-id place unexpectedly rejected");
        break;
      }
      if (!mr.four_term_identity(qty)) {
        die(i, "aggressor four-term identity violated");
        break;
      }
      if (!mr.fill_prices_monotonic()) {
        die(i, "fill prices not monotonic");
        break;
      }
      exp_total[static_cast<std::size_t>(side)] += qty;
      live[id] = Tracked{qty, side, is_market ? 0 : price};
      // STP of resting orders (canonical order: engine reports them first).
      for (const auto& [rid, lots] : mr.stp_resting_orders) {
        auto it = live.find(rid);
        if (it == live.end() || it->second.rem != lots) {
          die(i, "STP resting quantity mismatch");
          break;
        }
        exp_total[static_cast<std::size_t>(it->second.side)] -= lots;
        it->second.rem = 0;
        drop_active(rid);
        live.erase(it);
      }
      if (failed) break;
      // Fills (each decrement BOTH the resting counterparty and the
      // aggressor, mirroring the engine's record_fill calls).
      QuantityLots fill_sum = 0;
      for (const auto& f : mr.fills) {
        auto it = live.find(f.resting_id);
        if (it == live.end() || it->second.rem < f.lots ||
            it->second.price != f.price) {
          die(i, "fill disagrees with tracked resting order");
          break;
        }
        if (f.maker_fee != fee(f.price, f.lots, maker_bps) ||
            f.taker_fee != fee(f.price, f.lots, taker_bps)) {
          die(i, "fill fee arithmetic mismatch");
          break;
        }
        exp_maker_fee += f.maker_fee;
        exp_taker_fee += f.taker_fee;
        exp_total[static_cast<std::size_t>(it->second.side)] -= f.lots;
        exp_total[static_cast<std::size_t>(side)] -= f.lots;
        it->second.rem -= f.lots;
        if (it->second.rem == 0) {
          drop_active(f.resting_id);
          live.erase(it);
        }
        auto agg_it = live.find(id);
        if (agg_it == live.end() || agg_it->second.rem < f.lots) {
          die(i, "aggressor tracked remaining underflows on fill");
          break;
        }
        agg_it->second.rem -= f.lots;
        fill_sum += f.lots;
      }
      if (failed) break;
      if (fill_sum != mr.filled_lots) {
        die(i, "fill lots sum != filled_lots");
        break;
      }
      // Aggressor STP (SA): terminal, removes the remaining quantity.
      auto agg = live.find(id);
      if (mr.stp_cancelled_lots > 0) {
        if (agg == live.end() ||
            agg->second.rem != mr.stp_cancelled_lots) {
          die(i, "aggressor STP bookkeeping mismatch");
          break;
        }
        exp_total[static_cast<std::size_t>(side)] -= mr.stp_cancelled_lots;
        agg->second.rem = 0;
      }
      // Residual.
      agg = live.find(id);
      if (mr.rested) {
        if (agg == live.end() || agg->second.rem != mr.remaining_lots) {
          die(i, "rested aggressor tracking mismatch");
          break;
        }
        active.push_back(id);
        remember("P id=" + std::to_string(id) + " rest=" +
                 std::to_string(mr.remaining_lots));
      } else {
        if (mr.cancelled_lots > 0) {
          if (agg == live.end() || agg->second.rem != mr.cancelled_lots) {
            die(i, "residual cancel tracking mismatch");
            break;
          }
          exp_total[static_cast<std::size_t>(side)] -= mr.cancelled_lots;
          agg->second.rem = 0;
        }
        if (agg != live.end() && agg->second.rem != 0) {
          die(i, "non-rested aggressor left nonzero tracked remaining");
          break;
        }
        if (agg != live.end()) live.erase(agg);
        drop_active(id);
        remember("P id=" + std::to_string(id) + " filled=" +
                 std::to_string(mr.filled_lots) + " canc=" +
                 std::to_string(mr.cancelled_lots));
      }
      if (log != nullptr) {
        std::fprintf(log, "P\t%llu\t%llu\t%d\t%d\t%d\t%lld\t%lld\n",
                    static_cast<unsigned long long>(id),
                    static_cast<unsigned long long>(owner),
                    side == Side::Buy ? 0 : 1, is_market ? 1 : 0,
                    static_cast<int>(tif), static_cast<long long>(price),
                    static_cast<long long>(qty));
        for (const auto& [rid, lots] : mr.stp_resting_orders) {
          std::fprintf(log, "SR\t%llu\t%lld\n",
                       static_cast<unsigned long long>(rid),
                       static_cast<long long>(lots));
        }
        if (mr.stp_cancelled_lots > 0) {
          std::fprintf(log, "SA\t%llu\t%lld\n",
                       static_cast<unsigned long long>(id),
                       static_cast<long long>(mr.stp_cancelled_lots));
        }
        for (const auto& f : mr.fills) {
          std::fprintf(log, "F\t%llu\t%llu\t%lld\t%lld\t%lld\t%lld\n",
                       static_cast<unsigned long long>(f.aggressor_id),
                       static_cast<unsigned long long>(f.resting_id),
                       static_cast<long long>(f.price),
                       static_cast<long long>(f.lots),
                       static_cast<long long>(f.maker_fee),
                       static_cast<long long>(f.taker_fee));
        }
        if (mr.cancelled_lots > 0) {
          std::fprintf(log, "RC\t%llu\t%d\t%lld\n",
                       static_cast<unsigned long long>(id),
                       static_cast<int>(mr.residual_reason),
                       static_cast<long long>(mr.cancelled_lots));
        }
      }
    } else if (r < 80 || full) {  // ---- cancel a resting order ----
      if (active.empty()) continue;
      const OrderId id = active[rng() % active.size()];
      const auto reason = static_cast<CancelReason>(rng() % 6);
      const auto res = engine.cancel(id, reason);
      if (!res.is_ok()) {
        die(i, "cancel of live order " + std::to_string(id) + " failed");
        break;
      }
      auto it = live.find(id);
      if (it == live.end() || it->second.rem != res.value()) {
        die(i, "cancelled qty != tracked remaining for " +
                   std::to_string(id));
        break;
      }
      exp_total[static_cast<std::size_t>(it->second.side)] -= res.value();
      live.erase(it);
      drop_active(id);
      remember("C id=" + std::to_string(id) + " qty=" +
               std::to_string(res.value()));
      if (log != nullptr) {
        std::fprintf(log, "C\t%llu\t%d\t%lld\n",
                     static_cast<unsigned long long>(id),
                     static_cast<int>(reason),
                     static_cast<long long>(res.value()));
      }
    } else if (r < 85) {  // ---- bogus cancel: id beyond all used ids ----
      const OrderId id = next_id + 1000 + rng() % 100;
      const auto res = engine.cancel(id, CancelReason::User);
      if (res.is_ok()) {
        die(i, "bogus cancel unexpectedly succeeded for " +
                   std::to_string(id));
        break;
      }
    } else {  // ---- duplicate-id place: expect rejection ----
      if (next_id < 2) continue;
      const OrderId id = 1 + rng() % (next_id - 1);  // some used id
      const auto mr = engine.place(id, 9, Side::Buy, OrderType::Limit, 1000,
                                   5, TimeInForce::GTC);
      if (mr.accepted) {
        die(i, "duplicate-id place unexpectedly accepted (id " +
                   std::to_string(id) + ")");
        break;
      }
      if (log != nullptr) {
        std::fprintf(log, "X\t%llu\n", static_cast<unsigned long long>(id));
      }
    }

    if (failed) break;
    verify_totals(i);
    verify_fees(i);
    if (failed) break;

    // Spot-check one random live order.
    if (!active.empty()) {
      const OrderId cid = active[rng() % active.size()];
      const auto it = live.find(cid);
      const OrderNode* n = engine.book().find(cid);
      if (it == live.end() || n == nullptr || !n->life.invariant() ||
          n->life.remaining_lots != it->second.rem) {
        die(i, "spot-check failed for order " + std::to_string(cid));
        break;
      }
    }
    // Full O(N) structural scan every `scan_every` ops.
    if (scan_every != 0 && (i % scan_every) == 0) {
      const auto rep = engine.book().check_full_invariants();
      if (!rep.ok) {
        die(i, "full invariant scan: " + rep.detail);
        break;
      }
    }
  }

  if (!failed) {
    const auto rep = engine.book().check_full_invariants();
    if (!rep.ok) {
      failed = true;
      failure = rep.detail;
    }
    verify_totals(ops);
    verify_fees(ops);
  }

  if (failed) {
    std::fprintf(stderr, "MATCHING PROPERTY TEST FAILURE: %s\n", failure.c_str());
    std::fprintf(stderr, "seed=%llu op_index=%llu ops=%llu\n",
                 static_cast<unsigned long long>(seed),
                 static_cast<unsigned long long>(fail_op),
                 static_cast<unsigned long long>(ops));
    for (const std::string& t : trace) {
      std::fprintf(stderr, "  %s\n", t.c_str());
    }
    if (log != nullptr) std::fclose(log);
    return 1;
  }

  if (log != nullptr) std::fclose(log);

  if (final_path != nullptr) {
    std::FILE* f = std::fopen(final_path, "w");
    if (f == nullptr) {
      std::perror("final state");
      return 2;
    }
    std::fprintf(f, "F\t%lld\t%lld\n", static_cast<long long>(engine.maker_fee_total()),
                 static_cast<long long>(engine.taker_fee_total()));
    for (const auto& l : engine.book().snapshot(
             std::numeric_limits<std::size_t>::max())) {
      std::fprintf(f, "L\t%d\t%lld\t%lld\t%zu\n", static_cast<int>(l.side),
                   static_cast<long long>(l.price),
                   static_cast<long long>(l.aggregate_lots), l.order_count);
    }
    for (const auto& [id, h] : engine.book().history_sorted()) {
      std::fprintf(
          f,
          "O\t%llu\t%lld\t%lld\t%lld\t%lld\t%lld\t%lld\t%lld\t%lld\t%lld\t%lld\t%lld\n",
          static_cast<unsigned long long>(id),
          static_cast<long long>(h.submitted_lots),
          static_cast<long long>(h.filled_lots),
          static_cast<long long>(h.cancelled_lots),
          static_cast<long long>(h.stp_cancelled_lots),
          static_cast<long long>(h.remaining_lots),
          static_cast<long long>(h.reason_cancelled_lots[0]),
          static_cast<long long>(h.reason_cancelled_lots[1]),
          static_cast<long long>(h.reason_cancelled_lots[2]),
          static_cast<long long>(h.reason_cancelled_lots[3]),
          static_cast<long long>(h.reason_cancelled_lots[4]),
          static_cast<long long>(h.reason_cancelled_lots[5]));
    }
    std::fclose(f);
  }

  std::printf(
      "matching property: seed=%llu policy=%u ops=%llu active=%zu "
      "levels(B/S)=%zu/%zu totals=%lld/%lld fills-fees(m/t)=%lld/%lld "
      "full_invariants=OK\n",
      static_cast<unsigned long long>(seed), static_cast<unsigned>(policy),
      static_cast<unsigned long long>(ops), active.size(),
      engine.book().level_count(Side::Buy),
      engine.book().level_count(Side::Sell),
      static_cast<long long>(engine.book().total_quantity(Side::Buy)),
      static_cast<long long>(engine.book().total_quantity(Side::Sell)),
      static_cast<long long>(engine.maker_fee_total()),
      static_cast<long long>(engine.taker_fee_total()));
  return 0;
}
