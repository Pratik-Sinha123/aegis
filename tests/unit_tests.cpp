// Deterministic unit tests for AEGIS Order Book Refactor v1 (Milestone 1).
// Every test re-runs the full O(N) invariant scan after each mutation; the
// four-term lifecycle identity is checked inside every scan.

#include "aegis/orderbook.hpp"
#include "test_harness.hpp"

#include <cstdio>

using namespace aegis;

AEGIS_TEST(submit_best_prices_and_totals) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.submit(1, 10, Side::Buy, OrderType::Limit, 101, 5).is_ok());
  CHECK(book.submit(2, 11, Side::Sell, OrderType::Limit, 103, 7).is_ok());
  CHECK(book.check_full_invariants().ok);
  CHECK(book.best_bid_price().has_value() && *book.best_bid_price() == 101);
  CHECK(book.best_ask_price().has_value() && *book.best_ask_price() == 103);
  CHECK(book.total_quantity(Side::Buy) == 5);
  CHECK(book.total_quantity(Side::Sell) == 7);
  CHECK(book.active_order_count() == 2);
  CHECK(book.level_count(Side::Buy) == 1);
  CHECK(book.level_count(Side::Sell) == 1);
  const OrderNode* n = book.find(1);
  CHECK(n != nullptr);
  CHECK(n->owner == 10 && n->side == Side::Buy && n->price == 101);
  CHECK(n->life.submitted_lots == 5 && n->life.remaining_lots == 5);
  CHECK(n->life.invariant());
}

AEGIS_TEST(fifo_priority_within_level) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.submit(1, 10, Side::Buy, OrderType::Limit, 100, 3).is_ok());
  CHECK(book.submit(2, 10, Side::Buy, OrderType::Limit, 100, 4).is_ok());
  CHECK(book.submit(3, 11, Side::Buy, OrderType::Limit, 100, 5).is_ok());
  CHECK(book.check_full_invariants().ok);
  std::vector<OrderId> ids = book.level_order_ids(Side::Buy, 100);
  CHECK(ids.size() == 3 && ids[0] == 1 && ids[1] == 2 && ids[2] == 3);
  CHECK(book.find(3)->arrival > book.find(2)->arrival);
  CHECK(book.find(2)->arrival > book.find(1)->arrival);

  CHECK(book.cancel(1, CancelReason::User).is_ok());
  CHECK(book.check_full_invariants().ok);
  ids = book.level_order_ids(Side::Buy, 100);
  CHECK(ids.size() == 2 && ids[0] == 2 && ids[1] == 3);

  CHECK(book.submit(4, 12, Side::Buy, OrderType::Limit, 100, 2).is_ok());
  CHECK(book.check_full_invariants().ok);
  ids = book.level_order_ids(Side::Buy, 100);
  CHECK(ids.size() == 3 && ids[0] == 2 && ids[1] == 3 && ids[2] == 4);
  CHECK(book.total_quantity(Side::Buy) == 11);
}

AEGIS_TEST(multi_level_best_price_moves_on_removal) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.submit(1, 1, Side::Buy, OrderType::Limit, 101, 5).is_ok());
  CHECK(book.submit(2, 1, Side::Buy, OrderType::Limit, 100, 5).is_ok());
  CHECK(book.submit(3, 1, Side::Buy, OrderType::Limit, 99, 5).is_ok());
  CHECK(book.submit(4, 1, Side::Sell, OrderType::Limit, 102, 5).is_ok());
  CHECK(book.submit(5, 1, Side::Sell, OrderType::Limit, 103, 5).is_ok());
  CHECK(book.check_full_invariants().ok);
  CHECK(*book.best_bid_price() == 101);
  CHECK(*book.best_ask_price() == 102);

  CHECK(book.cancel(1, CancelReason::User).is_ok());  // last order at 101
  CHECK(book.check_full_invariants().ok);
  CHECK(*book.best_bid_price() == 100);  // empty level removed, not stale
  CHECK(book.level_count(Side::Buy) == 2);
  CHECK(book.level_order_ids(Side::Buy, 101).empty());
}

AEGIS_TEST(duplicate_order_id_rejected_without_mutation) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.submit(7, 1, Side::Buy, OrderType::Limit, 100, 5).is_ok());
  const auto res = book.submit(7, 2, Side::Sell, OrderType::Limit, 105, 3);
  CHECK(!res.is_ok());
  CHECK(res.error() == SubmitError::DuplicateOrderId);
  CHECK(book.check_full_invariants().ok);
  CHECK(book.active_order_count() == 1);
  CHECK(book.total_quantity(Side::Sell) == 0);
  CHECK(book.level_count(Side::Sell) == 0);
}

AEGIS_TEST(invalid_submissions_rejected) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.submit(1, 1, Side::Buy, OrderType::Limit, 100, 0).error() ==
        SubmitError::InvalidQuantity);
  CHECK(book.submit(2, 1, Side::Buy, OrderType::Limit, 100, -3).error() ==
        SubmitError::InvalidQuantity);
  CHECK(book.submit(3, 1, Side::Buy, OrderType::Limit, 0, 5).error() ==
        SubmitError::InvalidPrice);
  CHECK(book.submit(4, 1, Side::Sell, OrderType::Limit, -1, 5).error() ==
        SubmitError::InvalidPrice);
  CHECK(book.check_full_invariants().ok);
  CHECK(book.active_order_count() == 0);
  CHECK(book.best_bid_price().has_value() == false);
  CHECK(book.best_ask_price().has_value() == false);
}

AEGIS_TEST(invalid_cancellations) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.cancel(999, CancelReason::User).error() == CancelError::NotFound);
  CHECK(book.submit(1, 1, Side::Buy, OrderType::Limit, 100, 5).is_ok());
  CHECK(book.cancel(1, CancelReason::User).is_ok());
  CHECK(book.cancel(1, CancelReason::User).error() == CancelError::NotFound);
  CHECK(book.check_full_invariants().ok);
}

AEGIS_TEST(cancel_fully_filled_order_not_found) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.submit(1, 1, Side::Buy, OrderType::Limit, 100, 10).is_ok());
  CHECK(book.record_fill(1, 10).is_ok());  // terminal: removed from book
  CHECK(book.find(1) == nullptr);
  CHECK(book.cancel(1, CancelReason::User).error() == CancelError::NotFound);
  CHECK(book.check_full_invariants().ok);
  const OrderLifecycle* h = book.history(1);
  CHECK(h != nullptr && h->filled_lots == 10 && h->remaining_lots == 0);
  CHECK(h->invariant());
}

AEGIS_TEST(partial_then_full_fill_lifecycle) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.submit(1, 1, Side::Buy, OrderType::Limit, 100, 10).is_ok());
  CHECK(book.record_fill(1, 7).is_ok());
  CHECK(book.check_full_invariants().ok);
  const OrderNode* n = book.find(1);
  CHECK(n != nullptr);
  CHECK(n->life.filled_lots == 7 && n->life.remaining_lots == 3);
  CHECK(n->life.invariant());
  CHECK(book.total_quantity(Side::Buy) == 3);

  CHECK(book.record_fill(1, 3).is_ok());
  CHECK(book.check_full_invariants().ok);
  CHECK(book.find(1) == nullptr);  // terminal -> removed
  const OrderLifecycle* h = book.history(1);
  CHECK(h != nullptr);
  CHECK(h->submitted_lots == 10 && h->filled_lots == 10 &&
        h->remaining_lots == 0);
  CHECK(h->invariant());
  CHECK(book.total_quantity(Side::Buy) == 0);
  CHECK(book.level_count(Side::Buy) == 0);
}

AEGIS_TEST(overfill_rejected_without_mutation) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.submit(1, 1, Side::Buy, OrderType::Limit, 100, 10).is_ok());
  const auto res = book.record_fill(1, 11);
  CHECK(!res.is_ok());
  CHECK(res.error() == MutationError::Overfill);
  CHECK(book.record_fill(1, 0).error() == MutationError::InvalidQuantity);
  CHECK(book.check_full_invariants().ok);
  CHECK(book.find(1)->life.remaining_lots == 10);
  CHECK(book.total_quantity(Side::Buy) == 10);
}

AEGIS_TEST(stp_bucket_separate_from_cancelled) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.submit(1, 1, Side::Buy, OrderType::Limit, 100, 10).is_ok());
  CHECK(book.record_stp(1, 4).is_ok());
  CHECK(book.check_full_invariants().ok);
  const OrderNode* n = book.find(1);
  CHECK(n != nullptr);
  CHECK(n->life.stp_cancelled_lots == 4);
  CHECK(n->life.cancelled_lots == 0);  // STP must NOT land in cancelled
  CHECK(n->life.filled_lots == 0);
  CHECK(n->life.remaining_lots == 6);
  CHECK(n->life.invariant());

  // Partial STP then ordinary cancel of the residual: buckets stay disjoint.
  CHECK(book.cancel(1, CancelReason::User).is_ok());
  CHECK(book.check_full_invariants().ok);
  const OrderLifecycle* h = book.history(1);
  CHECK(h != nullptr);
  CHECK(h->stp_cancelled_lots == 4 && h->cancelled_lots == 6 &&
        h->remaining_lots == 0 && h->filled_lots == 0);
  CHECK(h->invariant());
  CHECK(h->reason_subtotals_consistent());  // reasons exclude STP

  // Full STP removes the order.
  CHECK(book.submit(2, 1, Side::Sell, OrderType::Limit, 105, 8).is_ok());
  CHECK(book.record_stp(2, 8).is_ok());
  CHECK(book.check_full_invariants().ok);
  CHECK(book.find(2) == nullptr);
  CHECK(book.history(2)->stp_cancelled_lots == 8);
  CHECK(book.history(2)->invariant());
}

AEGIS_TEST(cancel_reason_subtotals_exclusive) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  for (int i = 0; i < 6; ++i) {
    CHECK(book.submit(static_cast<OrderId>(i + 1), 1, Side::Buy,
                      OrderType::Limit, 100 + i, 10)
              .is_ok());
    CHECK(book.cancel(static_cast<OrderId>(i + 1),
                      static_cast<CancelReason>(i))
              .is_ok());
    CHECK(book.check_full_invariants().ok);
  }
  for (int i = 0; i < 6; ++i) {
    const OrderId id = static_cast<OrderId>(i + 1);
    const OrderLifecycle* h = book.history(id);
    CHECK(h != nullptr);
    CHECK(h->cancelled_lots == 10);
    CHECK(h->reason_cancelled_lots[i] == 10);  // its own reason
    for (int j = 0; j < 6; ++j) {
      if (j != i) CHECK(h->reason_cancelled_lots[j] == 0);
    }
    CHECK(h->reason_subtotals_consistent());
    CHECK(h->invariant());
  }
  CHECK(book.active_order_count() == 0);
  CHECK(book.level_count(Side::Buy) == 0);
}

AEGIS_TEST(modify_loses_queue_priority) {
  OrderBook book{InstrumentMeta{1, 1}, true};
  CHECK(book.submit(1, 10, Side::Buy, OrderType::Limit, 100, 5).is_ok());
  CHECK(book.submit(2, 11, Side::Buy, OrderType::Limit, 100, 5).is_ok());
  // Modify = cancel (Replaced) + resubmit; replacement joins the back.
  CHECK(book.cancel(1, CancelReason::Replaced).is_ok());
  CHECK(book.submit(3, 10, Side::Buy, OrderType::Limit, 100, 7).is_ok());
  CHECK(book.check_full_invariants().ok);
  std::vector<OrderId> ids = book.level_order_ids(Side::Buy, 100);
  CHECK(ids.size() == 2 && ids[0] == 2 && ids[1] == 3);
  CHECK(book.find(3)->arrival > book.find(2)->arrival);
  const OrderLifecycle* h = book.history(1);
  CHECK(h != nullptr && h->reason_cancelled_lots[static_cast<std::size_t>(
                            CancelReason::Replaced)] == 5);
}

AEGIS_TEST(reuse_of_terminal_id_rejected) {
  OrderBook book{InstrumentMeta{1, 1}, true};  // history retained: venue-style
  CHECK(book.submit(5, 1, Side::Buy, OrderType::Limit, 100, 5).is_ok());
  CHECK(book.cancel(5, CancelReason::User).is_ok());
  CHECK(book.submit(5, 2, Side::Sell, OrderType::Limit, 105, 3).error() ==
        SubmitError::DuplicateOrderId);
  CHECK(book.check_full_invariants().ok);
}

AEGIS_TEST(snapshot_canonical_ordering) {
  OrderBook book{InstrumentMeta{1, 1}, false};
  CHECK(book.submit(1, 1, Side::Buy, OrderType::Limit, 100, 1).is_ok());
  CHECK(book.submit(2, 1, Side::Buy, OrderType::Limit, 101, 2).is_ok());
  CHECK(book.submit(3, 1, Side::Buy, OrderType::Limit, 99, 3).is_ok());
  CHECK(book.submit(4, 1, Side::Sell, OrderType::Limit, 103, 4).is_ok());
  CHECK(book.submit(5, 1, Side::Sell, OrderType::Limit, 102, 5).is_ok());
  CHECK(book.check_full_invariants().ok);
  const auto snap = book.snapshot(2);
  CHECK(snap.size() == 4);
  CHECK(snap[0].side == Side::Buy && snap[0].price == 101);  // bids descend
  CHECK(snap[1].side == Side::Buy && snap[1].price == 100);
  CHECK(snap[2].side == Side::Sell && snap[2].price == 102);  // asks ascend
  CHECK(snap[3].side == Side::Sell && snap[3].price == 103);
  CHECK(snap[0].aggregate_lots == 2 && snap[0].order_count == 1);
}

int main() {
  const int rc = aegis::test::run_all();
  if (rc == 0) std::printf("AEGIS unit tests: ALL PASS\n");
  return rc;
}
