#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "aegis/result.hpp"
#include "aegis/types.hpp"

namespace aegis {

enum class L2Error : std::uint8_t {
  InvalidPrice = 0,    // price below the instrument minimum (in ticks)
  InvalidQuantity = 1, // negative quantity
};

// One aggregated venue level: absolute quantity at a price.
struct L2Level {
  PriceTicks price;
  QuantityLots qty;
  bool operator==(const L2Level&) const = default;
};

// Venue-side aggregated L2 book (the MARKET's book). One quantity per price
// level, integer ticks/lots, no floating point. Deliberately separate from
// the synthetic-L3 OrderBook used for our own simulated orders: the
// four-term lifecycle identity applies to OUR orders, never to venue levels
// (M3 design, docs/M3_DESIGN.md §1 rule 5).
//
// Application is atomic: an event validates in full before any mutation,
// so a malformed level leaves the book untouched.
class L2Book {
 public:
  using BidsMap = std::map<PriceTicks, QuantityLots, std::greater<PriceTicks>>;
  using AsksMap = std::map<PriceTicks, QuantityLots, std::less<PriceTicks>>;

  explicit L2Book(PriceTicks min_price_ticks = 1);

  void clear();

  // Replace the whole book with snapshot levels. Atomic; qty must be > 0.
  // Value on success: number of level mutations applied.
  Result<int, L2Error> apply_snapshot(const std::vector<L2Level>& bids,
                                       const std::vector<L2Level>& asks);

  // Apply absolute diff levels; qty == 0 erases the level (idempotent).
  // Duplicate price within one event: last occurrence wins. Atomic.
  // Value on success: number of level mutations applied.
  Result<int, L2Error> apply_diff(const std::vector<L2Level>& bids,
                                   const std::vector<L2Level>& asks);

  std::optional<PriceTicks> best_bid_price() const;  // O(1)
  std::optional<PriceTicks> best_ask_price() const;  // O(1)
  std::optional<QuantityLots> quantity_at(Side side, PriceTicks price) const;
  QuantityLots total_quantity(Side side) const;
  std::size_t level_count(Side side) const;

  // Canonical order: bids descending, asks ascending.
  std::vector<L2Level> levels(Side side) const;

  // Deterministic cross-language checksum: unsigned wraparound is exact in
  // C++ (uint64) and Python (masked 2^64 arithmetic).
  struct Checksum {
    std::uint64_t bid_pxq = 0;
    std::uint64_t ask_pxq = 0;
    std::size_t n_bids = 0;
    std::size_t n_asks = 0;
    bool operator==(const Checksum&) const = default;
  };
  Checksum checksum() const;

  // O(L): no empty levels, qty > 0, prices >= min, counters consistent.
  bool invariant_ok() const;

 private:
  static bool validate_(const std::vector<L2Level>& levels,
                        PriceTicks min_price, bool snapshot_mode);
  template <typename MapT>
  static int apply_side_(MapT& side, const std::vector<L2Level>& levels,
                         QuantityLots& total, bool snapshot_mode);

  PriceTicks min_price_;
  BidsMap bids_;
  AsksMap asks_;
  QuantityLots bid_total_ = 0;
  QuantityLots ask_total_ = 0;
};

}  // namespace aegis
