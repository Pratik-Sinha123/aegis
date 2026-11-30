#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "aegis/orderbook.hpp"
#include "aegis/result.hpp"
#include "aegis/types.hpp"

namespace aegis {

// ---------------------------------------------------------------------------
// Matching engine (Milestone 2)
//
// Owns an OrderBook and decides crossing for aggressing orders. The OrderBook
// remains a pure resting-order store: every mutation the engine performs goes
// through submit / cancel / record_fill / record_stp, so the frozen lifecycle
// accounting and the four-term identity are enforced on the exact same paths
// as Milestone 1.
//
// Frozen matching rules (SPEC v1.2 §5):
//   1. Price-time priority; FIFO within a level.
//   2. Fills execute at the RESTING order's price.
//   3. Partial fills allowed; resting orders leave the book at remaining==0.
//   4. Market residual cancelled (NoLiquidity); never rests.
//   5. IOC residual expires; FOK is all-or-nothing (Expired), with the STP
//      pre-sweep applied BEFORE the executability check.
//   6. STP check-before-match, policy-configurable (types.hpp).
//   7. Fees at fill: integer tick-lot notional, floor division.
// ---------------------------------------------------------------------------

// Deterministic fee schedule. bps = basis points (10 bps = 0.10%).
// fee_units = floor(price_ticks * lots * bps / 10000). No floating point.
struct FeeSchedule {
  std::int64_t maker_bps = 0;  // charged to the resting side
  std::int64_t taker_bps = 0;  // charged to the aggressor
};

struct FillRecord {
  OrderId aggressor_id = 0;
  OrderId resting_id = 0;
  Side aggressor_side = Side::Buy;
  PriceTicks price = 0;      // always the resting order's price
  QuantityLots lots = 0;
  std::int64_t maker_fee = 0;  // resting side
  std::int64_t taker_fee = 0;  // aggressor side
};

struct MatchResult {
  OrderId order_id = 0;
  bool accepted = false;      // passed submit() validation
  bool rested = false;        // limit GTC residual resting in the book
  QuantityLots filled_lots = 0;          // aggressor filled quantity
  QuantityLots stp_cancelled_lots = 0;   // aggressor STP (CancelAggressor/Both)
  QuantityLots cancelled_lots = 0;       // non-STP cancel (IOC/FOK/market)
  QuantityLots remaining_lots = 0;       // resting residual; nonzero iff rested
  CancelReason residual_reason = CancelReason::Other;  // iff cancelled_lots>0
  std::vector<FillRecord> fills;  // in execution order
  // Resting orders STP-cancelled by this aggressor (CancelResting/Both).
  std::vector<std::pair<OrderId, QuantityLots>> stp_resting_orders;

  // Aggressor four-term identity: submitted == filled + STP + cancelled
  // + remaining, with remaining nonzero only for rested orders.
  bool four_term_identity(QuantityLots submitted) const {
    if (submitted !=
        filled_lots + stp_cancelled_lots + cancelled_lots + remaining_lots) {
      return false;
    }
    if (rested) return remaining_lots > 0;
    return remaining_lots == 0;
  }

  // Fill prices must move monotonically away from the touch (buy consumes
  // asks at non-decreasing prices, sell consumes bids at non-increasing).
  bool fill_prices_monotonic() const {
    for (std::size_t i = 1; i < fills.size(); ++i) {
      if (fills[i].aggressor_side == Side::Buy) {
        if (fills[i].price < fills[i - 1].price) return false;
      } else {
        if (fills[i].price > fills[i - 1].price) return false;
      }
    }
    return true;
  }
};

class MatchingEngine {
 public:
  MatchingEngine(const InstrumentMeta& meta, FeeSchedule fees,
                  SelfTradePolicy stp, bool keep_history = false);
  MatchingEngine(const MatchingEngine&) = delete;
  MatchingEngine& operator=(const MatchingEngine&) = delete;

  // Aggressing order entry point. `price` is the limit price for Limit
  // orders and is IGNORED for Market orders. Rejections (invalid quantity,
  // duplicate id, limit price below minimum) return accepted=false with the
  // engine and book untouched.
  MatchResult place(OrderId id, OwnerId owner, Side side, OrderType type,
                    PriceTicks price, QuantityLots lots, TimeInForce tif);

  // Cancellation of a resting order (book passthrough; used for user
  // cancels and modify-as-cancel+replace, which loses queue priority).
  Result<QuantityLots, CancelError> cancel(OrderId id, CancelReason reason);

  const OrderBook& book() const { return book_; }
  std::int64_t maker_fee_total() const { return maker_fee_total_; }
  std::int64_t taker_fee_total() const { return taker_fee_total_; }

  // Deterministic integer fee: floor(notional_bps / 10000). Throws on
  // int64 overflow (a configuration/programming error, not market state).
  static std::int64_t fee_units(PriceTicks price, QuantityLots lots,
                                std::int64_t bps);

 private:
  // True if the aggressor may consume the given best opposite price.
  bool crosses(Side aggressor_side, bool is_market, PriceTicks limit,
               std::optional<PriceTicks> best_opposite) const;

  // Resting quantity on `opposite_side` crossable by an aggressor with the
  // given limit (market: whole side). Best-first walk; O(levels).
  QuantityLots crossable_quantity(Side opposite_side, PriceTicks limit) const;

  // FOK pre-sweep: collects self-crossing resting orders on the opposite
  // side within the crossable range and applies the STP policy. Returns true
  // if the aggressor was STP-cancelled outright (CancelAggressor/CancelBoth).
  bool stp_pre_sweep(OrderId aggressor_id, OwnerId owner, Side side,
                     PriceTicks limit, MatchResult& mr);

  OrderBook book_;
  FeeSchedule fees_;
  SelfTradePolicy stp_;
  std::int64_t maker_fee_total_ = 0;
  std::int64_t taker_fee_total_ = 0;
};

}  // namespace aegis
