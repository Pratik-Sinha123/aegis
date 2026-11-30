#include "aegis/orderbook.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace aegis {
namespace {

OrderNode& node_ref(OrderLocator& loc) {
  if (auto* b = std::get_if<BidLocator>(&loc)) return *b->order_it;
  return *std::get<AskLocator>(loc).order_it;
}

[[noreturn]] void throw_invariant(const char* where, OrderId id) {
  throw std::logic_error(std::string("OrderBook lifecycle invariant violated (") +
                         where + ", order " + std::to_string(id) + ")");
}

}  // namespace

OrderBook::OrderBook(const InstrumentMeta& meta, bool keep_history)
    : meta_(meta), keep_history_(keep_history) {
  if (meta_.min_price_ticks <= 0 || meta_.min_quantity_lots <= 0) {
    throw std::invalid_argument(
        "InstrumentMeta minimums must be positive integers");
  }
}

Result<OrderId, SubmitError> OrderBook::submit(OrderId id, OwnerId owner,
                                               Side side, OrderType type,
                                               PriceTicks price,
                                               QuantityLots quantity_lots) {
  if (quantity_lots < meta_.min_quantity_lots) {
    return Fail{SubmitError::InvalidQuantity,
                "quantity below instrument minimum"};
  }
  // Limit orders must carry a valid price. Market orders carry no limit
  // price at all: the price argument is ignored and normalized to 0.
  // Market orders never rest beyond the MatchingEngine::place() call that
  // submitted them (residual is always cancelled there), so a transient
  // price-0 level exists only inside that call. (M2 contract.)
  if (type == OrderType::Limit) {
    if (price < meta_.min_price_ticks) {
      return Fail{SubmitError::InvalidPrice, "price below instrument minimum"};
    }
  } else {
    price = 0;
  }
  if (index_.count(id) != 0 ||
      (keep_history_ && history_.count(id) != 0)) {
    return Fail{SubmitError::DuplicateOrderId, "order id already used"};
  }

  OrderNode node;
  node.id = id;
  node.owner = owner;
  node.side = side;
  node.type = type;
  node.price = price;
  node.arrival = next_arrival_++;
  node.life.submitted_lots = quantity_lots;
  node.life.remaining_lots = quantity_lots;
  if (!node.life.invariant()) throw_invariant("submit-init", id);

  if (side == Side::Buy) {
    auto em = bids_.try_emplace(price);
    const auto lit = em.first;
    const bool new_level = em.second;
    OrderQueue::iterator oit;
    try {
      oit = lit->second.fifo.emplace(lit->second.fifo.end(), std::move(node));
    } catch (...) {
      if (new_level) bids_.erase(lit);  // rollback: never leave an empty level
      throw;
    }
    try {
      index_.emplace(id, OrderLocator(BidLocator{lit, oit}));
    } catch (...) {
      lit->second.fifo.erase(oit);
      if (new_level) bids_.erase(lit);
      throw;
    }
    lit->second.aggregate_lots += quantity_lots;
    side_totals_[static_cast<std::size_t>(Side::Buy)] += quantity_lots;
  } else {
    auto em = asks_.try_emplace(price);
    const auto lit = em.first;
    const bool new_level = em.second;
    OrderQueue::iterator oit;
    try {
      oit = lit->second.fifo.emplace(lit->second.fifo.end(), std::move(node));
    } catch (...) {
      if (new_level) asks_.erase(lit);
      throw;
    }
    try {
      index_.emplace(id, OrderLocator(AskLocator{lit, oit}));
    } catch (...) {
      lit->second.fifo.erase(oit);
      if (new_level) asks_.erase(lit);
      throw;
    }
    lit->second.aggregate_lots += quantity_lots;
    side_totals_[static_cast<std::size_t>(Side::Sell)] += quantity_lots;
  }

  if (keep_history_) {
    OrderLifecycle h{};
    h.submitted_lots = quantity_lots;
    h.remaining_lots = quantity_lots;
    history_[id] = h;
  }
  return id;
}

Result<QuantityLots, CancelError> OrderBook::cancel(OrderId id,
                                                    CancelReason reason) {
  auto it = index_.find(id);
  if (it == index_.end()) {
    return Fail{CancelError::NotFound, "unknown or terminal order id"};
  }
  const OrderLocator loc = it->second;  // copy while valid
  OrderNode& node = node_ref(const_cast<OrderLocator&>(loc));
  if (node.life.remaining_lots <= 0) {
    return Fail{CancelError::ZeroRemaining, "no remaining quantity to cancel"};
  }

  const QuantityLots q = node.life.remaining_lots;
  node.life.cancelled_lots += q;
  node.life.reason_cancelled_lots[static_cast<std::size_t>(reason)] += q;
  node.life.remaining_lots = 0;
  if (!node.life.invariant()) throw_invariant("cancel", id);
  if (keep_history_) history_[id] = node.life;

  side_totals_[static_cast<std::size_t>(node.side)] -= q;
  index_.erase(it);  // index entry first (amendment, mutation order)

  if (auto* b = std::get_if<BidLocator>(&const_cast<OrderLocator&>(loc))) {
    b->level_it->second.aggregate_lots -= q;
    b->level_it->second.fifo.erase(b->order_it);
    if (b->level_it->second.fifo.empty()) bids_.erase(b->level_it);
  } else if (auto* a = std::get_if<AskLocator>(&const_cast<OrderLocator&>(loc))) {
    a->level_it->second.aggregate_lots -= q;
    a->level_it->second.fifo.erase(a->order_it);
    if (a->level_it->second.fifo.empty()) asks_.erase(a->level_it);
  }
  return q;
}

namespace {

// Shared implementation for fill/STP bookkeeping.
template <bool IsStp>
Result<QuantityLots, MutationError> apply_mutation(
    std::unordered_map<OrderId, OrderLocator>& index,
    std::unordered_map<OrderId, OrderLifecycle>& history, bool keep_history,
    QuantityLots side_totals[2], BidLevels& bids, AskLevels& asks, OrderId id,
    QuantityLots lots) {
  if (lots <= 0) {
    return Fail{MutationError::InvalidQuantity,
                "mutation quantity must be positive"};
  }
  auto it = index.find(id);
  if (it == index.end()) {
    return Fail{MutationError::NotFound, "unknown or terminal order id"};
  }
  const OrderLocator loc = it->second;
  OrderNode& node = node_ref(const_cast<OrderLocator&>(loc));
  if (lots > node.life.remaining_lots) {
    return Fail{MutationError::Overfill, "quantity exceeds remaining"};
  }

  if constexpr (IsStp) {
    node.life.stp_cancelled_lots += lots;
  } else {
    node.life.filled_lots += lots;
  }
  node.life.remaining_lots -= lots;
  if (!node.life.invariant()) {
    throw std::logic_error(std::string("OrderBook lifecycle invariant violated (") +
                           (IsStp ? "stp" : "fill") + ", order " +
                           std::to_string(id) + ")");
  }
  if (keep_history) history[id] = node.life;

  side_totals[static_cast<std::size_t>(node.side)] -= lots;

  const bool terminal = (node.life.remaining_lots == 0);
  if (auto* b = std::get_if<BidLocator>(&const_cast<OrderLocator&>(loc))) {
    b->level_it->second.aggregate_lots -= lots;
    if (terminal) {
      index.erase(it);
      b->level_it->second.fifo.erase(b->order_it);
      if (b->level_it->second.fifo.empty()) bids.erase(b->level_it);
    }
  } else if (auto* a = std::get_if<AskLocator>(&const_cast<OrderLocator&>(loc))) {
    a->level_it->second.aggregate_lots -= lots;
    if (terminal) {
      index.erase(it);
      a->level_it->second.fifo.erase(a->order_it);
      if (a->level_it->second.fifo.empty()) asks.erase(a->level_it);
    }
  }
  return lots;
}

}  // namespace

Result<QuantityLots, MutationError> OrderBook::record_fill(OrderId id,
                                                          QuantityLots lots) {
  return apply_mutation<false>(index_, history_, keep_history_, side_totals_,
                               bids_, asks_, id, lots);
}

Result<QuantityLots, MutationError> OrderBook::record_stp(OrderId id,
                                                          QuantityLots lots) {
  return apply_mutation<true>(index_, history_, keep_history_, side_totals_,
                              bids_, asks_, id, lots);
}

const OrderNode* OrderBook::find(OrderId id) const {
  auto it = index_.find(id);
  if (it == index_.end()) return nullptr;
  if (auto* b = std::get_if<BidLocator>(&it->second)) return &*b->order_it;
  return &*std::get<AskLocator>(it->second).order_it;
}

const OrderLifecycle* OrderBook::history(OrderId id) const {
  auto it = history_.find(id);
  return it == history_.end() ? nullptr : &it->second;
}

std::vector<std::pair<OrderId, OrderLifecycle>>
OrderBook::history_sorted() const {
  std::vector<std::pair<OrderId, OrderLifecycle>> out(history_.begin(),
                                                      history_.end());
  std::sort(out.begin(), out.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  return out;
}

std::vector<OrderId> OrderBook::level_order_ids(Side side,
                                                PriceTicks price) const {
  std::vector<OrderId> out;
  if (side == Side::Buy) {
    auto it = bids_.find(price);
    if (it == bids_.end()) return out;
    for (const auto& n : it->second.fifo) out.push_back(n.id);
  } else {
    auto it = asks_.find(price);
    if (it == asks_.end()) return out;
    for (const auto& n : it->second.fifo) out.push_back(n.id);
  }
  return out;
}

std::optional<PriceTicks> OrderBook::best_bid_price() const {
  if (bids_.empty()) return std::nullopt;
  return bids_.begin()->first;
}

std::optional<PriceTicks> OrderBook::best_ask_price() const {
  if (asks_.empty()) return std::nullopt;
  return asks_.begin()->first;
}

QuantityLots OrderBook::total_quantity(Side side) const {
  return side_totals_[static_cast<std::size_t>(side)];
}

std::size_t OrderBook::active_order_count() const { return index_.size(); }

std::size_t OrderBook::level_count(Side side) const {
  return side == Side::Buy ? bids_.size() : asks_.size();
}

std::vector<OrderBook::LevelInfo> OrderBook::snapshot(
    std::size_t max_levels_per_side) const {
  std::vector<LevelInfo> out;
  // Reserve only what can actually be emitted. Callers may pass huge
  // sentinels meaning "all levels"; reserving 2*sentinel overflows the
  // vector's max_size() and throws (observed with the M2 engine).
  out.reserve(bids_.size() + asks_.size());
  std::size_t n = 0;
  for (const auto& [price, level] : bids_) {
    if (n++ >= max_levels_per_side) break;
    out.push_back(LevelInfo{Side::Buy, price, level.aggregate_lots,
                            level.fifo.size()});
  }
  n = 0;
  for (const auto& [price, level] : asks_) {
    if (n++ >= max_levels_per_side) break;
    out.push_back(LevelInfo{Side::Sell, price, level.aggregate_lots,
                            level.fifo.size()});
  }
  return out;
}

OrderBook::InvariantReport OrderBook::check_full_invariants() const {
  std::size_t node_count = 0;

  auto scan_side = [&](const auto& levels, Side side,
                       const char* name) -> std::optional<std::string> {
    QuantityLots side_total = 0;
    for (const auto& [price, level] : levels) {
      if (level.fifo.empty()) {
        return std::string(name) + ": empty level at price " +
               std::to_string(price);
      }
      if (level.aggregate_lots < 0) {
        return std::string(name) + ": negative aggregate at price " +
               std::to_string(price);
      }
      QuantityLots agg = 0;
      for (const auto& node : level.fifo) {
        ++node_count;
        agg += node.life.remaining_lots;
        if (node.life.remaining_lots <= 0) {
          return std::string(name) + ": zero-remaining order " +
                 std::to_string(node.id) + " still resting";
        }
        if (!node.life.invariant()) {
          return std::string(name) + ": lifecycle invariant violated for " +
                 std::to_string(node.id);
        }
        const auto idx = index_.find(node.id);
        if (idx == index_.end()) {
          return std::string(name) + ": resting order " +
                 std::to_string(node.id) + " missing from index";
        }
        const OrderLocator& loc = idx->second;
        bool side_ok = false, price_ok = false, ptr_ok = false;
        if (const auto* b = std::get_if<BidLocator>(&loc)) {
          side_ok = (side == Side::Buy);
          price_ok = (b->level_it->first == price);
          ptr_ok = (&*b->order_it == &node);
        } else if (const auto* a = std::get_if<AskLocator>(&loc)) {
          side_ok = (side == Side::Sell);
          price_ok = (a->level_it->first == price);
          ptr_ok = (&*a->order_it == &node);
        }
        if (!(side_ok && price_ok && ptr_ok)) {
          return std::string(name) + ": locator mismatch for order " +
                 std::to_string(node.id);
        }
      }
      if (agg != level.aggregate_lots) {
        return std::string(name) + ": aggregate mismatch at price " +
               std::to_string(price) + " (stored " +
               std::to_string(level.aggregate_lots) + ", actual " +
               std::to_string(agg) + ")";
      }
      side_total += agg;
    }
    if (side_total != side_totals_[static_cast<std::size_t>(side)]) {
      return std::string(name) + ": side total mismatch (stored " +
             std::to_string(side_totals_[static_cast<std::size_t>(side)]) +
             ", actual " + std::to_string(side_total) + ")";
    }
    return std::nullopt;
  };

  if (auto err = scan_side(bids_, Side::Buy, "bids")) {
    return InvariantReport{false, *err};
  }
  if (auto err = scan_side(asks_, Side::Sell, "asks")) {
    return InvariantReport{false, *err};
  }
  if (node_count != index_.size()) {
    return InvariantReport{false, "index size " + std::to_string(index_.size()) +
                                    " != resting node count " +
                                    std::to_string(node_count)};
  }
  return InvariantReport{true, ""};
}

}  // namespace aegis
