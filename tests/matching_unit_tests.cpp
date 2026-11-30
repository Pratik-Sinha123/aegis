// AEGIS M2 matching-engine unit tests. Every frozen rule in SPEC v1.2 §5
// ("M2 frozen matching rules") has at least one dedicated case here.

#include "aegis/matching.hpp"

#include "test_harness.hpp"

using namespace aegis;

namespace {

constexpr FeeSchedule kFees{10, 25};  // maker 10 bps, taker 25 bps

// Fresh engine with history retained (venue-style no-reuse) and default
// STP policy, for the majority of tests.
struct Eng {
  MatchingEngine e{InstrumentMeta{1, 1}, kFees, SelfTradePolicy::Allow, true};
  Eng() = default;
  explicit Eng(SelfTradePolicy p)
      : e{InstrumentMeta{1, 1}, kFees, p, true} {}
};

}  // namespace

AEGIS_TEST(LimitGtcRestsWhenNotCrossing) {
  Eng e;
  auto mr = e.e.place(1, 10, Side::Buy, OrderType::Limit, 100, 10,
                       TimeInForce::GTC);
  CHECK(mr.accepted);
  CHECK(mr.rested);
  CHECK(mr.remaining_lots == 10);
  CHECK(mr.fills.empty());
  CHECK(e.e.book().active_order_count() == 1);
  CHECK(e.e.book().best_bid_price().has_value());
  CHECK(*e.e.book().best_bid_price() == 100);
}

AEGIS_TEST(BuyLimitCrossesFillsAtRestingPrice) {
  Eng e;
  CHECK(e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 10,
                  TimeInForce::GTC).accepted);
  auto mr = e.e.place(2, 11, Side::Buy, OrderType::Limit, 105, 10,
                       TimeInForce::GTC);
  CHECK(mr.accepted);
  CHECK(!mr.rested);
  CHECK(mr.filled_lots == 10);
  CHECK(mr.fills.size() == 1);
  CHECK(mr.fills[0].price == 100);  // resting price, not the 105 limit
  CHECK(mr.fills[0].resting_id == 1);
  CHECK(mr.fills[0].maker_fee == 10 * 100 * 10 / 10000);
  CHECK(mr.fills[0].taker_fee == 10 * 100 * 25 / 10000);
  CHECK(e.e.book().active_order_count() == 0);
  const auto* h1 = e.e.book().history(1);
  const auto* h2 = e.e.book().history(2);
  CHECK(h1->filled_lots == 10);
  CHECK(h2->filled_lots == 10);
  CHECK(h1->four_term_identity());
  CHECK(h2->four_term_identity());
}

AEGIS_TEST(PartialFillResidualRests) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  auto mr = e.e.place(2, 11, Side::Buy, OrderType::Limit, 100, 15,
                       TimeInForce::GTC);
  CHECK(mr.filled_lots == 10);
  CHECK(mr.rested);
  CHECK(mr.remaining_lots == 5);
  CHECK(e.e.book().active_order_count() == 1);
  CHECK(e.e.book().total_quantity(Side::Buy) == 5);
  CHECK(*e.e.book().best_bid_price() == 100);
  const auto* h1 = e.e.book().history(1);
  CHECK(h1->filled_lots == 10);
  CHECK(h1->remaining_lots == 0);
}

AEGIS_TEST(PriceTimePriorityFifoWithinLevel) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  e.e.place(2, 11, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  auto mr = e.e.place(3, 12, Side::Buy, OrderType::Limit, 100, 12,
                       TimeInForce::GTC);
  CHECK(mr.fills.size() == 2);
  CHECK(mr.fills[0].resting_id == 1);  // earlier arrival first
  CHECK(mr.fills[0].lots == 10);
  CHECK(mr.fills[1].resting_id == 2);
  CHECK(mr.fills[1].lots == 2);
  CHECK(mr.filled_lots == 12);
  CHECK(!mr.rested);  // 12 == 10 + 2: nothing rests
  CHECK(mr.remaining_lots == 0);
  CHECK(e.e.book().level_order_ids(Side::Sell, 100).size() == 1);  // order 2 rem 8
  CHECK(e.e.book().total_quantity(Side::Sell) == 8);
}

AEGIS_TEST(MultiLevelSweepAscendingAskPrices) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  e.e.place(2, 10, Side::Sell, OrderType::Limit, 101, 10, TimeInForce::GTC);
  e.e.place(3, 10, Side::Sell, OrderType::Limit, 102, 10, TimeInForce::GTC);
  auto mr = e.e.place(4, 11, Side::Buy, OrderType::Limit, 101, 25,
                       TimeInForce::GTC);
  CHECK(mr.fills.size() == 2);
  CHECK(mr.fills[0].price == 100);
  CHECK(mr.fills[1].price == 101);
  CHECK(mr.filled_lots == 20);
  CHECK(mr.rested);
  CHECK(mr.remaining_lots == 5);
  CHECK(e.e.book().level_count(Side::Sell) == 1);  // only 102 remains
  CHECK(e.e.book().total_quantity(Side::Sell) == 10);
  CHECK(*e.e.book().best_bid_price() == 101);
  CHECK(mr.fill_prices_monotonic());
}

AEGIS_TEST(MarketOrderFillsAcrossLevels) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 3, TimeInForce::GTC);
  e.e.place(2, 10, Side::Sell, OrderType::Limit, 101, 4, TimeInForce::GTC);
  auto mr = e.e.place(3, 11, Side::Buy, OrderType::Market, 0, 5,
                       TimeInForce::GTC);
  CHECK(mr.accepted);
  CHECK(mr.filled_lots == 5);
  CHECK(mr.fills.size() == 2);
  CHECK(mr.fills[0].price == 100);
  CHECK(mr.fills[0].lots == 3);
  CHECK(mr.fills[1].price == 101);
  CHECK(mr.fills[1].lots == 2);
  CHECK(!mr.rested);
  CHECK(mr.cancelled_lots == 0);
  CHECK(e.e.book().active_order_count() == 1);  // ask order 2 keeps 2 lots
  CHECK(e.e.book().total_quantity(Side::Sell) == 2);
  CHECK(*e.e.book().best_ask_price() == 101);
}

AEGIS_TEST(MarketZeroLiquidityCancelledNoLiquidity) {
  Eng e;
  auto mr = e.e.place(1, 11, Side::Buy, OrderType::Market, 0, 10,
                       TimeInForce::GTC);
  CHECK(mr.accepted);
  CHECK(mr.filled_lots == 0);
  CHECK(mr.cancelled_lots == 10);
  CHECK(mr.residual_reason == CancelReason::NoLiquidity);
  CHECK(!mr.rested);
  CHECK(e.e.book().active_order_count() == 0);  // market orders never rest
}

AEGIS_TEST(MarketPartialResidualCancelledNoLiquidity) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 3, TimeInForce::GTC);
  auto mr = e.e.place(2, 11, Side::Buy, OrderType::Market, 0, 10,
                       TimeInForce::GTC);
  CHECK(mr.filled_lots == 3);
  CHECK(mr.cancelled_lots == 7);
  CHECK(mr.residual_reason == CancelReason::NoLiquidity);
  CHECK(e.e.book().active_order_count() == 0);
}

AEGIS_TEST(IocResidualExpires) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 3, TimeInForce::GTC);
  auto mr = e.e.place(2, 11, Side::Buy, OrderType::Limit, 100, 10,
                       TimeInForce::IOC);
  CHECK(mr.filled_lots == 3);
  CHECK(mr.cancelled_lots == 7);
  CHECK(mr.residual_reason == CancelReason::Expired);
  CHECK(e.e.book().active_order_count() == 0);
  const auto* h2 = e.e.book().history(2);
  CHECK(h2->filled_lots == 3);
  CHECK(h2->cancelled_lots == 7);
  CHECK(h2->reason_cancelled_lots[static_cast<std::size_t>(
            CancelReason::Expired)] == 7);
  CHECK(h2->four_term_identity());
}

AEGIS_TEST(FokFullyExecutableAcrossLevels) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 5, TimeInForce::GTC);
  e.e.place(2, 10, Side::Sell, OrderType::Limit, 101, 5, TimeInForce::GTC);
  auto mr = e.e.place(3, 11, Side::Buy, OrderType::Limit, 101, 10,
                       TimeInForce::FOK);
  CHECK(mr.filled_lots == 10);
  CHECK(mr.cancelled_lots == 0);
  CHECK(!mr.rested);
  CHECK(mr.fills.size() == 2);
  CHECK(e.e.book().active_order_count() == 0);
}

AEGIS_TEST(FokNotExecutableKilledWithoutFills) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 3, TimeInForce::GTC);
  auto mr = e.e.place(2, 11, Side::Buy, OrderType::Limit, 100, 10,
                       TimeInForce::FOK);
  CHECK(mr.filled_lots == 0);
  CHECK(mr.cancelled_lots == 10);
  CHECK(mr.residual_reason == CancelReason::Expired);
  CHECK(e.e.book().total_quantity(Side::Sell) == 3);  // resting untouched
  CHECK(e.e.book().active_order_count() == 1);
}

AEGIS_TEST(MarketFokExecutesWhenAvailable) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 5, TimeInForce::GTC);
  e.e.place(2, 10, Side::Sell, OrderType::Limit, 101, 5, TimeInForce::GTC);
  auto mr = e.e.place(3, 11, Side::Buy, OrderType::Market, 0, 10,
                       TimeInForce::FOK);
  CHECK(mr.filled_lots == 10);
  CHECK(mr.cancelled_lots == 0);
}

AEGIS_TEST(SellSideCrossingMirrorsBuySide) {
  Eng e;
  e.e.place(1, 10, Side::Buy, OrderType::Limit, 101, 4, TimeInForce::GTC);
  e.e.place(2, 10, Side::Buy, OrderType::Limit, 100, 4, TimeInForce::GTC);
  auto mr = e.e.place(3, 11, Side::Sell, OrderType::Limit, 100, 6,
                       TimeInForce::GTC);
  CHECK(mr.fills.size() == 2);
  CHECK(mr.fills[0].price == 101);  // best bid first (higher)
  CHECK(mr.fills[0].lots == 4);
  CHECK(mr.fills[1].price == 100);
  CHECK(mr.fills[1].lots == 2);
  CHECK(!mr.rested);  // 6 == 4 + 2: fully filled
  CHECK(mr.remaining_lots == 0);
  CHECK(mr.fill_prices_monotonic());
  CHECK(e.e.book().total_quantity(Side::Buy) == 2);   // order 2 residual
  CHECK(e.e.book().total_quantity(Side::Sell) == 0);  // aggressor consumed
}

// ---- Self-trade prevention (check-before-match) ----------------------------

AEGIS_TEST(StpAllowExecutesSelfFill) {
  Eng e;  // Allow
  e.e.place(1, 7, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  auto mr = e.e.place(2, 7, Side::Buy, OrderType::Limit, 100, 10,
                       TimeInForce::GTC);
  CHECK(mr.filled_lots == 10);
  CHECK(mr.stp_cancelled_lots == 0);
  CHECK(mr.stp_resting_orders.empty());
  CHECK(e.e.book().active_order_count() == 0);
}

AEGIS_TEST(StpCancelRestingSkipsOwnOrderAndFillsBehind) {
  Eng e{SelfTradePolicy::CancelResting};
  e.e.place(1, 7, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  e.e.place(2, 8, Side::Sell, OrderType::Limit, 101, 5, TimeInForce::GTC);
  auto mr = e.e.place(3, 7, Side::Buy, OrderType::Limit, 101, 15,
                       TimeInForce::GTC);
  CHECK(mr.stp_resting_orders.size() == 1);
  CHECK(mr.stp_resting_orders[0].first == 1);
  CHECK(mr.stp_resting_orders[0].second == 10);
  CHECK(mr.fills.size() == 1);
  CHECK(mr.fills[0].resting_id == 2);
  CHECK(mr.fills[0].price == 101);
  CHECK(mr.filled_lots == 5);
  CHECK(mr.rested);
  CHECK(mr.remaining_lots == 10);
  const auto* h1 = e.e.book().history(1);
  CHECK(h1->stp_cancelled_lots == 10);
  CHECK(h1->filled_lots == 0);
  CHECK(h1->four_term_identity());
}

AEGIS_TEST(StpCancelAggressorStopsMatching) {
  Eng e{SelfTradePolicy::CancelAggressor};
  e.e.place(1, 7, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  e.e.place(2, 8, Side::Sell, OrderType::Limit, 101, 5, TimeInForce::GTC);
  auto mr = e.e.place(3, 7, Side::Buy, OrderType::Limit, 101, 15,
                       TimeInForce::GTC);
  CHECK(mr.stp_cancelled_lots == 15);
  CHECK(mr.filled_lots == 0);
  CHECK(mr.stp_resting_orders.empty());
  CHECK(!mr.rested);
  // Resting orders untouched.
  CHECK(e.e.book().total_quantity(Side::Sell) == 15);
  CHECK(e.e.book().active_order_count() == 2);
  const auto* h3 = e.e.book().history(3);
  CHECK(h3->stp_cancelled_lots == 15);
  CHECK(h3->four_term_identity());
}

AEGIS_TEST(StpCancelBothRemovesBoth) {
  Eng e{SelfTradePolicy::CancelBoth};
  e.e.place(1, 7, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  auto mr = e.e.place(2, 7, Side::Buy, OrderType::Limit, 100, 15,
                       TimeInForce::GTC);
  CHECK(mr.stp_resting_orders.size() == 1);
  CHECK(mr.stp_resting_orders[0].first == 1);
  CHECK(mr.stp_cancelled_lots == 15);
  CHECK(mr.filled_lots == 0);
  CHECK(e.e.book().active_order_count() == 0);
  CHECK(e.e.book().total_quantity(Side::Sell) == 0);
}

AEGIS_TEST(FokStpPreSweepCancelRestingThenKilled) {
  // FOK buy 15: own ask (10) STP-cancelled first, remaining availability 5
  // < 15, so the whole FOK expires with zero fills.
  Eng e{SelfTradePolicy::CancelResting};
  e.e.place(1, 7, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  e.e.place(2, 8, Side::Sell, OrderType::Limit, 100, 5, TimeInForce::GTC);
  auto mr = e.e.place(3, 7, Side::Buy, OrderType::Limit, 100, 15,
                       TimeInForce::FOK);
  CHECK(mr.stp_resting_orders.size() == 1);
  CHECK(mr.stp_resting_orders[0].first == 1);
  CHECK(mr.filled_lots == 0);
  CHECK(mr.cancelled_lots == 15);
  CHECK(mr.residual_reason == CancelReason::Expired);
  CHECK(e.e.book().total_quantity(Side::Sell) == 5);  // only order 2 remains
  CHECK(e.e.book().active_order_count() == 1);
}

AEGIS_TEST(FokStpPreSweepCancelAggressor) {
  Eng e{SelfTradePolicy::CancelAggressor};
  e.e.place(1, 7, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  auto mr = e.e.place(2, 7, Side::Buy, OrderType::Limit, 100, 5,
                       TimeInForce::FOK);
  CHECK(mr.stp_cancelled_lots == 5);
  CHECK(mr.filled_lots == 0);
  CHECK(mr.cancelled_lots == 0);
  CHECK(e.e.book().total_quantity(Side::Sell) == 10);  // resting intact
  CHECK(e.e.book().active_order_count() == 1);
}

AEGIS_TEST(FokWithStpAllowFillsSelfOrder) {
  Eng e{SelfTradePolicy::Allow};
  e.e.place(1, 7, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  auto mr = e.e.place(2, 7, Side::Buy, OrderType::Limit, 100, 10,
                       TimeInForce::FOK);
  CHECK(mr.filled_lots == 10);
  CHECK(mr.stp_cancelled_lots == 0);
  CHECK(e.e.book().active_order_count() == 0);
}

// ---- Fees -----------------------------------------------------------------

AEGIS_TEST(FeeArithmeticExactIntegerFloor) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 1000, 100, TimeInForce::GTC);
  auto mr = e.e.place(2, 11, Side::Buy, OrderType::Limit, 1000, 100,
                       TimeInForce::GTC);
  CHECK(mr.fills.size() == 1);
  CHECK(mr.fills[0].maker_fee == 100);   // 1000*100*10/10000
  CHECK(mr.fills[0].taker_fee == 250);  // 1000*100*25/10000
  CHECK(e.e.maker_fee_total() == 100);
  CHECK(e.e.taker_fee_total() == 250);
}

AEGIS_TEST(FeeFloorTruncatesSubUnit) {
  CHECK(MatchingEngine::fee_units(3, 3, 10000) == 9);   // 100% fee
  CHECK(MatchingEngine::fee_units(3, 3, 1000) == 0);    // 9*1000/10000 = 0.9 -> 0
  CHECK(MatchingEngine::fee_units(9, 1, 5555) == 4);    // 9*5555/10000 = 4.9995 -> 4
  CHECK(MatchingEngine::fee_units(1000, 100, 0) == 0);  // zero bps
}

// ---- Rejections, residual states, book soundness ---------------------------

AEGIS_TEST(DuplicateOrderIdRejected) {
  Eng e;
  CHECK(e.e.place(1, 10, Side::Buy, OrderType::Limit, 100, 10,
                  TimeInForce::GTC).accepted);
  auto mr = e.e.place(1, 11, Side::Sell, OrderType::Limit, 105, 10,
                      TimeInForce::GTC);
  CHECK(!mr.accepted);
  CHECK(e.e.book().active_order_count() == 1);
}

AEGIS_TEST(InvalidQuantityRejected) {
  Eng e;
  auto mr = e.e.place(1, 10, Side::Buy, OrderType::Limit, 100, 0,
                      TimeInForce::GTC);
  CHECK(!mr.accepted);
  CHECK(e.e.book().active_order_count() == 0);
}

AEGIS_TEST(LimitBelowInstrumentMinimumRejected) {
  Eng e;
  auto mr = e.e.place(1, 10, Side::Buy, OrderType::Limit, 0, 10,
                      TimeInForce::GTC);
  CHECK(!mr.accepted);
}

AEGIS_TEST(ModifyAsCancelReplaceLosesQueuePriority) {
  Eng e;
  e.e.place(1, 10, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  e.e.place(2, 11, Side::Sell, OrderType::Limit, 100, 10, TimeInForce::GTC);
  // Modify = cancel (Replaced) + submit a new id: goes to the FIFO tail.
  const auto c = e.e.cancel(1, CancelReason::Replaced);
  CHECK(c.is_ok());
  CHECK(c.value() == 10);
  CHECK(e.e.place(3, 10, Side::Sell, OrderType::Limit, 100, 7,
                  TimeInForce::GTC).accepted);
  const auto fifo = e.e.book().level_order_ids(Side::Sell, 100);
  CHECK(fifo.size() == 2);
  CHECK(fifo[0] == 2);  // old tail promoted to head, replacement queued last
  CHECK(fifo[1] == 3);
  const auto* h1 = e.e.book().history(1);
  CHECK(h1->reason_cancelled_lots[static_cast<std::size_t>(
            CancelReason::Replaced)] == 10);
  CHECK(h1->four_term_identity());
}

AEGIS_TEST(AggressorFourTermIdentityAcrossAllPaths) {
  // Fills + STP of resting + residual rest, all in one aggressor.
  Eng e{SelfTradePolicy::CancelResting};
  e.e.place(1, 7, Side::Sell, OrderType::Limit, 100, 4, TimeInForce::GTC);
  e.e.place(2, 8, Side::Sell, OrderType::Limit, 101, 6, TimeInForce::GTC);
  auto mr = e.e.place(3, 7, Side::Buy, OrderType::Limit, 101, 20,
                       TimeInForce::GTC);
  CHECK(mr.four_term_identity(20));
  CHECK(mr.stp_resting_orders.size() == 1);
  CHECK(mr.filled_lots == 6);
  CHECK(mr.rested);
  CHECK(mr.remaining_lots == 14);
  CHECK(e.e.book().check_full_invariants().ok);
}

AEGIS_TEST(BookInvariantsHoldAfterEveryScenario) {
  // Cross-cutting: exercise a mixed sequence and demand a sound book after
  // each step (the property suite does this at scale).
  Eng e{SelfTradePolicy::CancelBoth};
  const OrderId ids[] = {1, 2, 3, 4, 5, 6, 7};
  (void)ids;
  CHECK(e.e.place(1, 7, Side::Sell, OrderType::Limit, 100, 10,
                  TimeInForce::GTC).accepted);
  CHECK(e.e.book().check_full_invariants().ok);
  CHECK(e.e.place(2, 7, Side::Buy, OrderType::Limit, 100, 4,
                  TimeInForce::GTC).accepted);
  CHECK(e.e.book().check_full_invariants().ok);
  CHECK(e.e.place(3, 8, Side::Buy, OrderType::Limit, 99, 4,
                  TimeInForce::GTC).accepted);
  CHECK(e.e.book().check_full_invariants().ok);
  CHECK(e.e.place(4, 8, Side::Sell, OrderType::Market, 0, 3,
                  TimeInForce::GTC).accepted);
  CHECK(e.e.book().check_full_invariants().ok);
  CHECK(e.e.place(5, 9, Side::Sell, OrderType::Limit, 105, 2,
                  TimeInForce::FOK).accepted);
  CHECK(e.e.book().check_full_invariants().ok);
  // Invariant report on the whole history too.
  for (const auto& [id, h] : e.e.book().history_sorted()) {
    CHECK(h.invariant());
  }
}

int main() {
  return aegis::test::run_all();
}
