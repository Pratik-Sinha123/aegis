#pragma once

#include <cstdint>

namespace aegis {

// Integer domain (frozen contract): prices in ticks, quantities in lots.
// No floating-point prices or quantities anywhere in the engine.
using PriceTicks = std::int64_t;
using QuantityLots = std::int64_t;
using OrderId = std::uint64_t;
using OwnerId = std::uint64_t;
using ArrivalSeq = std::uint64_t;

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };
enum class OrderType : std::uint8_t { Limit = 0, Market = 1 };

// Time-in-force for aggressing orders (M2 matching contract).
//   GTC  — limit: unmatched residual rests on the book.
//   IOC  — limit: unmatched residual is cancelled (Expired).
//   FOK  — limit: all-or-nothing; if not fully executable (after the STP
//          pre-sweep), the entire order is cancelled (Expired), no fills.
// Market orders always behave fill-what-is-available; residual is
// cancelled (NoLiquidity) regardless of the GTC/IOC flag.
enum class TimeInForce : std::uint8_t { GTC = 0, IOC = 1, FOK = 2 };

// Self-trade prevention policy, checked before each fill (check-before-match).
//   Allow           — self-trades execute as ordinary fills (synthetic L3 only).
//   CancelAggressor  — the aggressor's remaining quantity is STP-cancelled;
//                      the resting order stays untouched.
//   CancelResting   — the self-crossing resting order is STP-cancelled
//                      (full remaining) and matching continues past it.
//   CancelBoth      — both.
enum class SelfTradePolicy : std::uint8_t {
  Allow = 0,
  CancelAggressor = 1,
  CancelResting = 2,
  CancelBoth = 3,
};

// Non-STP cancellation reasons. Reason subtotals are mutually exclusive and
// sum to cancelled_lots; STP is deliberately NOT a member of this enum
// (frozen lifecycle contract v1.1).
enum class CancelReason : std::uint8_t {
  User = 0,
  BookInvalid,
  NoLiquidity,
  Replaced,
  Expired,
  Other,
};
constexpr std::size_t kCancelReasonCount = 6;

struct InstrumentMeta {
  PriceTicks min_price_ticks = 1;     // prices must be >= this (in ticks)
  QuantityLots min_quantity_lots = 1; // quantities must be >= this (in lots)
};

}  // namespace aegis
