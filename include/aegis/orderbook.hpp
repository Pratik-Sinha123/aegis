#pragma once

#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "aegis/result.hpp"
#include "aegis/types.hpp"

namespace aegis {

// ---------------------------------------------------------------------------
// Lifecycle accounting (frozen contract v1.1)
//
// Four mutually exclusive top-level buckets per accepted order:
//   submitted_lots == filled_lots + cancelled_lots
//                     + stp_cancelled_lots + remaining_lots
// cancelled_lots is the aggregate of six mutually exclusive non-STP reason
// subtotals (sum(reason_cancelled_lots) == cancelled_lots).
// stp_cancelled_lots is deliberately OUTSIDE cancelled_lots.
// ---------------------------------------------------------------------------
struct OrderLifecycle {
  QuantityLots submitted_lots = 0;
  QuantityLots filled_lots = 0;
  QuantityLots cancelled_lots = 0;
  QuantityLots stp_cancelled_lots = 0;
  QuantityLots remaining_lots = 0;
  QuantityLots reason_cancelled_lots[kCancelReasonCount] = {};

  bool four_term_identity() const {
    return submitted_lots ==
           filled_lots + cancelled_lots + stp_cancelled_lots + remaining_lots;
  }
  bool reason_subtotals_consistent() const {
    QuantityLots sum = 0;
    for (std::size_t i = 0; i < kCancelReasonCount; ++i) {
      if (reason_cancelled_lots[i] < 0) return false;
      sum += reason_cancelled_lots[i];
    }
    return sum == cancelled_lots;
  }
  bool non_negative() const {
    return submitted_lots >= 0 && filled_lots >= 0 && cancelled_lots >= 0 &&
           stp_cancelled_lots >= 0 && remaining_lots >= 0;
  }
  bool invariant() const {
    return non_negative() && four_term_identity() &&
           reason_subtotals_consistent();
  }
};

struct OrderNode {
  OrderId id = 0;
  OwnerId owner = 0;  // non-zero for strategy-owned orders; used later for STP
  Side side = Side::Buy;
  OrderType type = OrderType::Limit;
  PriceTicks price = 0;
  ArrivalSeq arrival = 0;  // price-time priority tie-break (monotonic)
  OrderLifecycle life;
};

struct PriceLevel {
  std::list<OrderNode> fifo;       // price-time priority: FIFO within level
  QuantityLots aggregate_lots = 0;  // maintained on every add/fill/cancel
};

using OrderQueue = std::list<OrderNode>;
using BidLevels = std::map<PriceTicks, PriceLevel, std::greater<PriceTicks>>;
using AskLevels = std::map<PriceTicks, PriceLevel, std::less<PriceTicks>>;

// A locator must hold BOTH the price-level map iterator and the FIFO node
// iterator. A locator of {side, price, list_iterator} alone leaves cancel at
// O(log L) because it still needs levels.find(price). (Amendment, section 2.)
struct BidLocator {
  BidLevels::iterator level_it;
  OrderQueue::iterator order_it;
};
struct AskLocator {
  AskLevels::iterator level_it;
  OrderQueue::iterator order_it;
};
using OrderLocator = std::variant<BidLocator, AskLocator>;

// ---------------------------------------------------------------------------
// OrderBook: synthetic-L3 resting-order store with O(1)-expected cancel.
// The matching engine (later milestone) consumes submit/cancel/record_fill /
// record_stp. This class does not decide matching; it maintains structure,
// aggregates, and the frozen lifecycle accounting.
// ---------------------------------------------------------------------------
class OrderBook {
 public:
  explicit OrderBook(const InstrumentMeta& meta, bool keep_history = false);
  OrderBook(const OrderBook&) = delete;
  OrderBook& operator=(const OrderBook&) = delete;

  // Accepted orders get a lifecycle record; pre-acceptance rejections do not
  // (separate audit trail is the caller's responsibility). Order IDs must be
  // unique among ACTIVE orders always, and unique over the book's lifetime
  // when history is retained (venue-style no-reuse).
  Result<OrderId, SubmitError> submit(OrderId id, OwnerId owner, Side side,
                                     OrderType type, PriceTicks price,
                                     QuantityLots quantity_lots);

  // Cancels the remaining quantity; increments cancelled_lots and exactly
  // one reason subtotal. Already-filled quantity is immutable.
  Result<QuantityLots, CancelError> cancel(OrderId id, CancelReason reason);

  // Fill / STP bookkeeping hooks used by the matching engine and by tests to
  // drive lifecycle transitions. Terminal orders (remaining == 0) are removed
  // from the book and the index.
  Result<QuantityLots, MutationError> record_fill(OrderId id, QuantityLots lots);
  Result<QuantityLots, MutationError> record_stp(OrderId id, QuantityLots lots);

  // -- Read-only views -------------------------------------------------------
  const OrderNode* find(OrderId id) const;  // nullptr if absent or terminal
  const OrderLifecycle* history(OrderId id) const;  // requires keep_history
  std::vector<std::pair<OrderId, OrderLifecycle>> history_sorted() const;

  // FIFO order of order IDs resting at (side, price); empty if no such level.
  std::vector<OrderId> level_order_ids(Side side, PriceTicks price) const;

  std::optional<PriceTicks> best_bid_price() const;  // O(1)
  std::optional<PriceTicks> best_ask_price() const;  // O(1)
  QuantityLots total_quantity(Side side) const;     // O(1) maintained counters
  std::size_t active_order_count() const;            // index size
  std::size_t level_count(Side side) const;

  struct LevelInfo {
    Side side;
    PriceTicks price;
    QuantityLots aggregate_lots;
    std::size_t order_count;
  };
  // Canonical snapshot: bids first (descending), then asks (ascending).
  std::vector<LevelInfo> snapshot(std::size_t max_levels_per_side) const;

  // -- Invariants ------------------------------------------------------------
  struct InvariantReport {
    bool ok;
    std::string detail;
  };
  // Full O(N) structural + lifecycle scan: per-order four-term identity and
  // reason subtotals, index <-> queue <-> locator consistency (side, price,
  // node identity), per-level aggregates, side totals, no zero-remaining
  // resting orders, no empty levels, index size == resting node count.
  InvariantReport check_full_invariants() const;

 private:
  InstrumentMeta meta_;
  bool keep_history_;
  BidLevels bids_;
  AskLevels asks_;
  std::unordered_map<OrderId, OrderLocator> index_;
  std::unordered_map<OrderId, OrderLifecycle> history_;
  QuantityLots side_totals_[2] = {};
  ArrivalSeq next_arrival_ = 1;
};

}  // namespace aegis
