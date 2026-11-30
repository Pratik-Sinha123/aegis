// Seeded property-based stress test for AEGIS Order Book Refactor v1.
//
// Usage:
//   aegis_property_tests [seed] [ops] [full_scan_every] [op_log] [final_state]
// Defaults: seed=42, ops=1,000,000, full scan every 128 ops, no logs.
//
// Verification strategy (per frozen Definition of Done):
//   - cheap checks on EVERY operation: result agrees with an independent
//     generator-side tracking model; a random live order is spot-checked for
//     lifecycle invariant + tracked remaining quantity;
//   - full O(N) structural invariant scan every `full_scan_every` operations
//     (active orders capped at 512 to keep the scan affordable);
//   - on failure: seed, failing op index and a trace of the last 64 ops are
//     dumped to stderr for reproduction.

#include "aegis/orderbook.hpp"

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

}  // namespace

int main(int argc, char** argv) {
  const std::uint64_t seed =
      (argc > 1) ? std::strtoull(argv[1], nullptr, 10) : 42;
  const std::uint64_t ops =
      (argc > 2) ? std::strtoull(argv[2], nullptr, 10) : 1000000;
  const std::uint64_t scan_every =
      (argc > 3) ? std::strtoull(argv[3], nullptr, 10) : 128;
  const char* log_path = (argc > 4) ? argv[4] : nullptr;
  const char* final_path = (argc > 5) ? argv[5] : nullptr;

  OrderBook book{InstrumentMeta{1, 1}, log_path != nullptr};
  std::mt19937_64 rng(seed);

  // Generator-side reference tracking (independent of the engine's internals).
  std::unordered_map<OrderId, QuantityLots> live_remaining;
  std::vector<OrderId> active;
  OrderId next_id = 1;

  std::FILE* log = nullptr;
  if (log_path != nullptr) {
    log = std::fopen(log_path, "w");
    if (log == nullptr) {
      std::perror("op log");
      return 2;
    }
  }

  std::deque<std::string> trace;
  bool failed = false;
  std::string failure;
  std::uint64_t fail_op = 0;

  auto remember = [&](const std::string& s) {
    if (trace.size() >= kTraceDepth) trace.pop_front();
    trace.push_back(s);
  };
  auto die = [&](std::uint64_t op_index, const std::string& msg) {
    failed = true;
    failure = msg;
    fail_op = op_index;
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

  for (std::uint64_t i = 0; i < ops && !failed; ++i) {
    const bool book_full = (active.size() >= kMaxActiveOrders);
    const std::uint64_t r = rng() % 100;

    if (r < 50 && !book_full) {  // ---- submit ----
      const OrderId id = next_id++;
      const Side side = (rng() % 2 == 0) ? Side::Buy : Side::Sell;
      const PriceTicks price =
          1000 + static_cast<PriceTicks>(rng() % 101) - 50;
      const QuantityLots qty = 1 + static_cast<QuantityLots>(rng() % 25);
      const OwnerId owner = 1 + rng() % 8;
      const auto res =
          book.submit(id, owner, side, OrderType::Limit, price, qty);
      if (!res.is_ok()) {
        die(i, std::string("submit rejected: ") + res.error_message());
        break;
      }
      live_remaining[id] = qty;
      active.push_back(id);
      remember("S id=" + std::to_string(id) + " px=" + std::to_string(price) +
               " qty=" + std::to_string(qty));
      if (log != nullptr) {
        std::fprintf(log, "S\t%llu\t%llu\t%d\t0\t%lld\t%lld\n",
                     static_cast<unsigned long long>(id),
                     static_cast<unsigned long long>(owner),
                     side == Side::Buy ? 0 : 1, static_cast<long long>(price),
                     static_cast<long long>(qty));
      }
    } else if (r < 80 || book_full) {  // ---- cancel ----
      const bool want_bogus = (!active.empty()) && (rng() % 100 >= 85);
      OrderId id;
      if (want_bogus) {
        id = next_id + 1000 + rng() % 100;  // strictly beyond all used ids
      } else if (!active.empty()) {
        id = active[rng() % active.size()];
      } else {
        continue;  // empty book, no bogus cancel requested this op
      }
      const auto reason = static_cast<CancelReason>(rng() % 6);
      const auto res = book.cancel(id, reason);
      if (want_bogus) {
        if (res.is_ok()) {
          die(i, "bogus cancel unexpectedly succeeded for id " +
                     std::to_string(id));
          break;
        }
      } else {
        if (!res.is_ok()) {
          die(i, "cancel of live order " + std::to_string(id) +
                     " failed: " + res.error_message());
          break;
        }
        const auto it = live_remaining.find(id);
        if (it == live_remaining.end() || res.value() != it->second) {
          die(i, "cancelled quantity != tracked remaining for " +
                     std::to_string(id));
          break;
        }
        live_remaining.erase(it);
        drop_active(id);
        remember("C id=" + std::to_string(id) + " reason=" +
                 std::to_string(static_cast<int>(reason)) + " qty=" +
                 std::to_string(res.value()));
        if (log != nullptr) {
          std::fprintf(log, "C\t%llu\t%d\t%lld\n",
                       static_cast<unsigned long long>(id),
                       static_cast<int>(reason),
                       static_cast<long long>(res.value()));
        }
      }
    } else if (r < 92) {  // ---- fill ----
      if (active.empty()) continue;
      const OrderId id = active[rng() % active.size()];
      const QuantityLots cap = live_remaining[id];
      const QuantityLots q =
          1 + static_cast<QuantityLots>(rng() %
                                        static_cast<std::uint64_t>(cap));
      const auto res = book.record_fill(id, q);
      if (!res.is_ok()) {
        die(i, "fill rejected for " + std::to_string(id));
        break;
      }
      live_remaining[id] -= q;
      if (live_remaining[id] == 0) {
        live_remaining.erase(id);
        drop_active(id);
      }
      remember("F id=" + std::to_string(id) + " qty=" + std::to_string(q));
      if (log != nullptr) {
        std::fprintf(log, "R\t%llu\t0\t%lld\n",
                     static_cast<unsigned long long>(id),
                     static_cast<long long>(q));
      }
    } else {  // ---- STP ----
      if (active.empty()) continue;
      const OrderId id = active[rng() % active.size()];
      const QuantityLots cap = live_remaining[id];
      const QuantityLots q =
          1 + static_cast<QuantityLots>(rng() %
                                        static_cast<std::uint64_t>(cap));
      const auto res = book.record_stp(id, q);
      if (!res.is_ok()) {
        die(i, "stp rejected for " + std::to_string(id));
        break;
      }
      live_remaining[id] -= q;
      if (live_remaining[id] == 0) {
        live_remaining.erase(id);
        drop_active(id);
      }
      remember("T id=" + std::to_string(id) + " qty=" + std::to_string(q));
      if (log != nullptr) {
        std::fprintf(log, "R\t%llu\t1\t%lld\n",
                     static_cast<unsigned long long>(id),
                     static_cast<long long>(q));
      }
    }

    // Cheap per-op check: spot-check one random live order against tracking.
    if (!failed && !active.empty()) {
      const OrderId cid = active[rng() % active.size()];
      const OrderNode* n = book.find(cid);
      if (n == nullptr || !n->life.invariant() ||
          n->life.remaining_lots != live_remaining[cid]) {
        die(i, "spot-check failed for order " + std::to_string(cid));
        break;
      }
    }
    // Full O(N) structural scan every `scan_every` ops.
    if (!failed && scan_every != 0 && (i % scan_every) == 0) {
      const auto rep = book.check_full_invariants();
      if (!rep.ok) {
        die(i, "full invariant scan: " + rep.detail);
        break;
      }
    }
  }

  if (!failed) {
    const auto rep = book.check_full_invariants();
    if (!rep.ok) {
      failed = true;
      failure = rep.detail;
    }
  }

  if (failed) {
    std::fprintf(stderr, "PROPERTY TEST FAILURE: %s\n", failure.c_str());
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
    for (const auto& l : book.snapshot(1000000000ull)) {
      std::fprintf(f, "L\t%d\t%lld\t%lld\t%zu\n", static_cast<int>(l.side),
                   static_cast<long long>(l.price),
                   static_cast<long long>(l.aggregate_lots), l.order_count);
    }
    for (const auto& [id, h] : book.history_sorted()) {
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
      "property: seed=%llu ops=%llu active=%zu levels(B/S)=%zu/%zu "
      "totals=%lld/%lld full_invariants=OK\n",
      static_cast<unsigned long long>(seed),
      static_cast<unsigned long long>(ops), active.size(),
      book.level_count(Side::Buy), book.level_count(Side::Sell),
      static_cast<long long>(book.total_quantity(Side::Buy)),
      static_cast<long long>(book.total_quantity(Side::Sell)));
  return 0;
}
