#include "aegis/matching.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>

namespace aegis {
namespace {

// Sentinel limits that make crossable_quantity() span the whole side for
// market orders. Prices are non-negative integers in the engine.
constexpr PriceTicks kBuyEverything = std::numeric_limits<PriceTicks>::max();
constexpr PriceTicks kSellEverything = 0;

}  // namespace

MatchingEngine::MatchingEngine(const InstrumentMeta& meta, FeeSchedule fees,
                               SelfTradePolicy stp, bool keep_history)
    : book_(meta, keep_history), fees_(fees), stp_(stp) {
  if (fees_.maker_bps < 0 || fees_.taker_bps < 0) {
    throw std::invalid_argument("fee basis points must be non-negative");
  }
}

Result<QuantityLots, CancelError> MatchingEngine::cancel(OrderId id,
                                                          CancelReason reason) {
  return book_.cancel(id, reason);
}

std::int64_t MatchingEngine::fee_units(PriceTicks price, QuantityLots lots,
                                       std::int64_t bps) {
  if (bps <= 0 || price <= 0 || lots <= 0) return 0;
  if (price > std::numeric_limits<PriceTicks>::max() / lots) {
    throw std::logic_error("fee notional overflow (price*lots)");
  }
  const std::int64_t notional = price * lots;
  if (notional > std::numeric_limits<std::int64_t>::max() / bps) {
    throw std::logic_error("fee notional overflow (notional*bps)");
  }
  return (notional * bps) / 10000;
}

bool MatchingEngine::crosses(Side aggressor_side, bool is_market,
                             PriceTicks limit,
                             std::optional<PriceTicks> best_opposite) const {
  if (!best_opposite.has_value()) return false;  // nothing to cross
  if (is_market) return true;
  if (aggressor_side == Side::Buy) return limit >= *best_opposite;
  return limit <= *best_opposite;
}

QuantityLots MatchingEngine::crossable_quantity(Side opposite_side,
                                                PriceTicks limit) const {
  QuantityLots total = 0;
  // snapshot() lists bids descending then asks ascending — both best-first,
  // so walking until the cross condition fails is correct.
  const auto levels = book_.snapshot(std::numeric_limits<std::size_t>::max());
  for (const auto& l : levels) {
    if (l.side != opposite_side) continue;
    const bool crossable = (opposite_side == Side::Sell)
                               ? (l.price <= limit)    // asks a buy may lift
                               : (l.price >= limit);   // bids a sell may hit
    if (!crossable) continue;
    total += l.aggregate_lots;
  }
  return total;
}

bool MatchingEngine::stp_pre_sweep(OrderId aggressor_id, OwnerId owner,
                                   Side side, PriceTicks limit,
                                   MatchResult& mr) {
  if (stp_ == SelfTradePolicy::Allow) return false;

  // Collect self-crossing resting orders on the opposite side (best-first,
  // deterministic). No mutation while iterating.
  const Side opposite = (side == Side::Buy) ? Side::Sell : Side::Buy;
  std::vector<OrderId> victims;
  const auto levels = book_.snapshot(std::numeric_limits<std::size_t>::max());
  for (const auto& l : levels) {
    if (l.side != opposite) continue;
    const bool crossable = (opposite == Side::Sell)
                               ? (l.price <= limit)
                               : (l.price >= limit);
    if (!crossable) continue;
    for (OrderId rid : book_.level_order_ids(opposite, l.price)) {
      const OrderNode* node = book_.find(rid);
      if (node != nullptr && node->owner == owner) victims.push_back(rid);
    }
  }

  if (victims.empty()) return false;

  if (stp_ == SelfTradePolicy::CancelAggressor ||
      stp_ == SelfTradePolicy::CancelBoth) {
    // The aggressor's entire remaining (still the full submitted quantity
    // here — the sweep runs before any fill) is STP-cancelled.
    const OrderNode* agg = book_.find(aggressor_id);
    const QuantityLots rem = agg->life.remaining_lots;
    const auto res = book_.record_stp(aggressor_id, rem);
    if (!res.is_ok()) {
      throw std::logic_error("FOK STP pre-sweep: aggressor STP rejected " +
                             std::to_string(aggressor_id));
    }
    mr.stp_cancelled_lots += rem;
  }
  if (stp_ == SelfTradePolicy::CancelResting ||
      stp_ == SelfTradePolicy::CancelBoth) {
    for (OrderId rid : victims) {
      const OrderNode* node = book_.find(rid);
      const QuantityLots rem = node->life.remaining_lots;
      const auto res = book_.record_stp(rid, rem);
      if (!res.is_ok()) {
        throw std::logic_error("FOK STP pre-sweep: resting STP rejected " +
                               std::to_string(rid));
      }
      mr.stp_resting_orders.emplace_back(rid, rem);
    }
  }
  return stp_ == SelfTradePolicy::CancelAggressor ||
         stp_ == SelfTradePolicy::CancelBoth;
}

MatchResult MatchingEngine::place(OrderId id, OwnerId owner, Side side,
                                 OrderType type, PriceTicks price,
                                 QuantityLots lots, TimeInForce tif) {
  MatchResult mr;
  mr.order_id = id;
  const bool is_market = (type == OrderType::Market);
  const PriceTicks px = is_market ? 0 : price;

  const auto submitted = book_.submit(id, owner, side, type, px, lots);
  if (!submitted.is_ok()) return mr;  // rejected pre-acceptance; book clean
  mr.accepted = true;

  const Side opposite = (side == Side::Buy) ? Side::Sell : Side::Buy;
  const PriceTicks cross_limit =
      is_market ? (side == Side::Buy ? kBuyEverything : kSellEverything) : px;

  QuantityLots rem = lots;  // aggressor remaining, mirrored locally

  // FOK: STP pre-sweep, then all-or-nothing executability check.
  if (tif == TimeInForce::FOK) {
    if (stp_pre_sweep(id, owner, side, cross_limit, mr)) {
      // Aggressor STP-cancelled outright (always the full quantity here:
      // the sweep runs before any fill).
      if (!mr.four_term_identity(lots)) {
        throw std::logic_error("aggressor identity violated (FOK STP) for " +
                               std::to_string(id));
      }
      return mr;
    }
    if (crossable_quantity(opposite, cross_limit) < lots) {
      const auto res = book_.cancel(id, CancelReason::Expired);
      if (!res.is_ok() || res.value() != lots) {
        throw std::logic_error("FOK cancel rejected for " + std::to_string(id));
      }
      mr.cancelled_lots = lots;
      mr.residual_reason = CancelReason::Expired;
      if (!mr.four_term_identity(lots)) {
        throw std::logic_error("aggressor identity violated (FOK kill) for " +
                               std::to_string(id));
      }
      return mr;
    }
  }

  // Matching loop: consume the opposite book best-first, price-time priority.
  while (rem > 0) {
    const auto best = (opposite == Side::Sell) ? book_.best_ask_price()
                                             : book_.best_bid_price();
    if (!crosses(side, is_market, px, best)) break;

    const auto ids = book_.level_order_ids(opposite, *best);
    if (ids.empty()) break;  // defensive: cannot happen with sound state
    const OrderId head_id = ids.front();
    const OrderNode* head = book_.find(head_id);
    if (head == nullptr) break;  // defensive

    // STP check-before-match.
    if (stp_ != SelfTradePolicy::Allow && head->owner == owner) {
      if (stp_ == SelfTradePolicy::CancelResting ||
          stp_ == SelfTradePolicy::CancelBoth) {
        const QuantityLots hrem = head->life.remaining_lots;
        const auto res = book_.record_stp(head_id, hrem);
        if (!res.is_ok()) {
          throw std::logic_error("STP of resting order rejected " +
                                 std::to_string(head_id));
        }
        mr.stp_resting_orders.emplace_back(head_id, hrem);
        if (stp_ == SelfTradePolicy::CancelBoth) {
          const auto ares = book_.record_stp(id, rem);
          if (!ares.is_ok()) {
            throw std::logic_error("STP of aggressor rejected " +
                                   std::to_string(id));
          }
          mr.stp_cancelled_lots += rem;
          rem = 0;
        }
        if (rem == 0) break;
        continue;  // matching continues past the STP-cancelled order
      }
      // CancelAggressor: aggressor's remaining is STP-cancelled; stop.
      const auto ares = book_.record_stp(id, rem);
      if (!ares.is_ok()) {
        throw std::logic_error("STP of aggressor rejected " +
                               std::to_string(id));
      }
      mr.stp_cancelled_lots += rem;
      rem = 0;
      break;
    }

    // Ordinary fill against the resting head, at the resting price.
    // Capture everything needed from `head` BEFORE the mutations below:
    // record_fill may erase the node from its list, invalidating `head`.
    const PriceTicks fill_price = head->price;
    const QuantityLots q = std::min(rem, head->life.remaining_lots);
    const auto rf = book_.record_fill(head_id, q);
    const auto af = book_.record_fill(id, q);
    if (!rf.is_ok() || !af.is_ok()) {
      throw std::logic_error("fill bookkeeping rejected for " +
                             std::to_string(id) + " vs " +
                             std::to_string(head_id));
    }
    const std::int64_t maker_fee = fee_units(fill_price, q, fees_.maker_bps);
    const std::int64_t taker_fee = fee_units(fill_price, q, fees_.taker_bps);
    maker_fee_total_ += maker_fee;
    taker_fee_total_ += taker_fee;
    mr.fills.push_back(
        FillRecord{id, head_id, side, fill_price, q, maker_fee, taker_fee});
    mr.filled_lots += q;
    rem -= q;
  }

  // Residual handling.
  if (rem > 0) {
    if (is_market) {
      const auto res = book_.cancel(id, CancelReason::NoLiquidity);
      if (!res.is_ok() || res.value() != rem) {
        throw std::logic_error("market residual cancel rejected for " +
                               std::to_string(id));
      }
      mr.cancelled_lots = rem;
      mr.residual_reason = CancelReason::NoLiquidity;
    } else if (tif != TimeInForce::GTC) {
      // IOC residual (and a defensive FOK path: FOK should have been fully
      // resolved above; if STP consumed needed liquidity mid-loop this still
      // keeps the book sound and the identity exact).
      const auto res = book_.cancel(id, CancelReason::Expired);
      if (!res.is_ok() || res.value() != rem) {
        throw std::logic_error("IOC/FOK residual cancel rejected for " +
                               std::to_string(id));
      }
      mr.cancelled_lots = rem;
      mr.residual_reason = CancelReason::Expired;
    } else {
      mr.rested = true;
      mr.remaining_lots = rem;
    }
  }

  if (!mr.four_term_identity(lots)) {
    throw std::logic_error("aggressor four-term identity violated for " +
                           std::to_string(id));
  }
  return mr;
}

}  // namespace aegis
