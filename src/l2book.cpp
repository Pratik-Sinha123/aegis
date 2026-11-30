#include "aegis/l2book.hpp"

namespace aegis {

// Shared mutation core (header template). The event has already been
// validated, so there are no failure paths here. qty == 0 erases
// (idempotent); duplicate prices: last wins (map assignment in arrival
// order). Returns the number of level mutations.
template <typename MapT>
int L2Book::apply_side_(MapT& side, const std::vector<L2Level>& levels,
                        QuantityLots& total, bool snapshot_mode) {
  int mutations = 0;
  if (snapshot_mode) {
    side.clear();
    total = 0;
  }
  for (const L2Level& lvl : levels) {
    const auto it = side.find(lvl.price);
    if (snapshot_mode) {
      side[lvl.price] = lvl.qty;
      total += lvl.qty;
      ++mutations;
    } else if (lvl.qty == 0) {
      if (it != side.end()) {
        total -= it->second;
        side.erase(it);
        ++mutations;
      }
    } else if (it != side.end()) {
      total += lvl.qty - it->second;
      it->second = lvl.qty;
      ++mutations;
    } else {
      side.emplace(lvl.price, lvl.qty);
      total += lvl.qty;
      ++mutations;
    }
  }
  return mutations;
}

L2Book::L2Book(PriceTicks min_price_ticks) : min_price_(min_price_ticks) {}

void L2Book::clear() {
  bids_.clear();
  asks_.clear();
  bid_total_ = 0;
  ask_total_ = 0;
}

bool L2Book::validate_(const std::vector<L2Level>& levels, PriceTicks min_price,
                       bool snapshot_mode) {
  for (const L2Level& lvl : levels) {
    if (lvl.price < min_price) return false;      // InvalidPrice
    if (lvl.qty < 0) return false;                 // InvalidQuantity
    if (snapshot_mode && lvl.qty == 0) return false; // snapshots carry qty > 0
  }
  return true;
}

Result<int, L2Error> L2Book::apply_snapshot(
    const std::vector<L2Level>& bids, const std::vector<L2Level>& asks) {
  if (!validate_(bids, min_price_, true) || !validate_(asks, min_price_, true)) {
    return Fail<L2Error>{L2Error::InvalidPrice, "snapshot level invalid"};
  }
  const int m = apply_side_(bids_, bids, bid_total_, true) +
                apply_side_(asks_, asks, ask_total_, true);
  return m;
}

Result<int, L2Error> L2Book::apply_diff(const std::vector<L2Level>& bids,
                                         const std::vector<L2Level>& asks) {
  if (!validate_(bids, min_price_, false) || !validate_(asks, min_price_, false)) {
    return Fail<L2Error>{L2Error::InvalidPrice, "diff level invalid"};
  }
  const int m = apply_side_(bids_, bids, bid_total_, false) +
                apply_side_(asks_, asks, ask_total_, false);
  return m;
}

std::optional<PriceTicks> L2Book::best_bid_price() const {
  if (bids_.empty()) return std::nullopt;
  return bids_.begin()->first;
}

std::optional<PriceTicks> L2Book::best_ask_price() const {
  if (asks_.empty()) return std::nullopt;
  return asks_.begin()->first;
}

std::optional<QuantityLots> L2Book::quantity_at(Side side,
                                                 PriceTicks price) const {
  if (side == Side::Buy) {
    const auto it = bids_.find(price);
    return it == bids_.end() ? std::nullopt : std::optional(it->second);
  }
  const auto it = asks_.find(price);
  return it == asks_.end() ? std::nullopt : std::optional(it->second);
}

QuantityLots L2Book::total_quantity(Side side) const {
  return side == Side::Buy ? bid_total_ : ask_total_;
}

std::size_t L2Book::level_count(Side side) const {
  return side == Side::Buy ? bids_.size() : asks_.size();
}

std::vector<L2Level> L2Book::levels(Side side) const {
  std::vector<L2Level> out;
  if (side == Side::Buy) {
    out.reserve(bids_.size());  // bids_ already sorted descending
    for (const auto& [px, qty] : bids_) out.push_back(L2Level{px, qty});
  } else {
    out.reserve(asks_.size());  // asks_ already sorted ascending
    for (const auto& [px, qty] : asks_) out.push_back(L2Level{px, qty});
  }
  return out;
}

L2Book::Checksum L2Book::checksum() const {
  Checksum c;
  for (const auto& [px, qty] : bids_) {
    c.bid_pxq += static_cast<std::uint64_t>(px) * static_cast<std::uint64_t>(qty);
    ++c.n_bids;
  }
  for (const auto& [px, qty] : asks_) {
    c.ask_pxq += static_cast<std::uint64_t>(px) * static_cast<std::uint64_t>(qty);
    ++c.n_asks;
  }
  return c;
}

bool L2Book::invariant_ok() const {
  QuantityLots bsum = 0, asum = 0;
  for (const auto& [px, qty] : bids_) {
    if (px < min_price_ || qty <= 0) return false;
    bsum += qty;
  }
  for (const auto& [px, qty] : asks_) {
    if (px < min_price_ || qty <= 0) return false;
    asum += qty;
  }
  return bsum == bid_total_ && asum == ask_total_;
}

}  // namespace aegis
