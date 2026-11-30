#include "aegis/sync.hpp"

#include "test_harness.hpp"

#include <cstdint>
#include <utility>
#include <vector>

using namespace aegis;

namespace {

std::vector<L2Level> lv(
    std::initializer_list<std::pair<PriceTicks, QuantityLots>> xs) {
  std::vector<L2Level> out;
  for (const auto& p : xs) out.push_back(L2Level{p.first, p.second});
  return out;
}

FeedSnapshot mk_snap(std::uint64_t L, std::vector<L2Level> bids,
                      std::vector<L2Level> asks) {
  FeedSnapshot s;
  s.last_update_id = L;
  s.bids = std::move(bids);
  s.asks = std::move(asks);
  return s;
}

// Serves queued snapshots in order; when exhausted it repeats the last
// one (deterministic, lets us build "snapshot never catches up" cases).
struct ScriptedSource : SnapshotSource {
  std::vector<FeedSnapshot> snaps;
  std::size_t idx = 0;
  FeedSnapshot fetch_snapshot() override {
    if (snaps.empty()) return {};
    const FeedSnapshot s = snaps[idx];
    if (idx + 1 < snaps.size()) ++idx;
    return s;
  }
};

}  // namespace

// ---------------------------------------------------------------- L2Book

AEGIS_TEST(L2BookSnapshotReplacesAndQueries) {
  L2Book b;
  CHECK(b.apply_snapshot(lv({{9, 3}, {10, 5}}), lv({{11, 2}, {12, 4}})).is_ok());
  CHECK(*b.best_bid_price() == 10);
  CHECK(*b.best_ask_price() == 11);
  CHECK(*b.quantity_at(Side::Buy, 9) == 3);
  CHECK(b.quantity_at(Side::Buy, 99) == std::nullopt);
  CHECK(b.level_count(Side::Buy) == 2);
  CHECK(b.total_quantity(Side::Buy) == 8);
  CHECK(b.total_quantity(Side::Sell) == 6);
  CHECK(b.invariant_ok());

  // A second snapshot fully replaces the first.
  CHECK(b.apply_snapshot(lv({{7, 1}}), lv({{13, 1}})).is_ok());
  CHECK(b.level_count(Side::Buy) == 1);
  CHECK(b.quantity_at(Side::Buy, 10) == std::nullopt);
  CHECK(*b.best_bid_price() == 7);
  CHECK(b.invariant_ok());
}

AEGIS_TEST(L2BookDiffAbsoluteQtyAndRemoval) {
  L2Book b;
  CHECK(b.apply_snapshot(lv({{10, 5}}), lv({{11, 5}})).is_ok());
  auto r = b.apply_diff(lv({{10, 2}, {8, 7}}), lv({{11, 0}}));
  CHECK(r.is_ok());
  CHECK(r.value() == 3);  // overwrite + insert + erase
  CHECK(*b.quantity_at(Side::Buy, 10) == 2);  // absolute, not delta
  CHECK(*b.quantity_at(Side::Buy, 8) == 7);
  CHECK(b.level_count(Side::Sell) == 0);
  CHECK(b.best_ask_price() == std::nullopt);
  CHECK(b.invariant_ok());

  // Removal of an absent level is an idempotent no-op (0 mutations).
  auto r2 = b.apply_diff(lv({{11, 0}}), {});
  CHECK(r2.is_ok());
  CHECK(r2.value() == 0);
  CHECK(b.invariant_ok());
}

AEGIS_TEST(L2BookDuplicatePriceLastWins) {
  L2Book b;
  CHECK(b.apply_diff(lv({{5, 1}, {5, 7}}), {}).is_ok());
  CHECK(*b.quantity_at(Side::Buy, 5) == 7);
  CHECK(b.total_quantity(Side::Buy) == 7);
}

AEGIS_TEST(L2BookAtomicValidationNoPartialApply) {
  L2Book b;
  CHECK(b.apply_snapshot(lv({{10, 5}}), lv({{11, 5}})).is_ok());
  // Second level invalid (price 0): nothing may change.
  auto r = b.apply_diff(lv({{9, 1}, {0, 2}}), {});
  CHECK(!r.is_ok());
  CHECK(b.quantity_at(Side::Buy, 9) == std::nullopt);
  CHECK(*b.quantity_at(Side::Buy, 10) == 5);
  CHECK(b.invariant_ok());

  auto r2 = b.apply_diff({}, lv({{11, -1}}));
  CHECK(!r2.is_ok());
  CHECK(*b.quantity_at(Side::Sell, 11) == 5);
  CHECK(b.invariant_ok());
}

AEGIS_TEST(L2BookSnapshotRejectsZeroQtyAndBadPrice) {
  L2Book b;
  CHECK(!b.apply_snapshot(lv({{10, 0}}), {}).is_ok());
  CHECK(!b.apply_snapshot(lv({{10, 5}}), lv({{0, 1}})).is_ok());
  CHECK(!b.apply_snapshot(lv({{10, -2}}), {}).is_ok());
  CHECK(b.level_count(Side::Buy) == 0);  // atomic: nothing applied
}

AEGIS_TEST(L2BookChecksumKnownValues) {
  L2Book b;
  CHECK(b.apply_snapshot(lv({{10, 2}, {9, 1}}), lv({{11, 3}})).is_ok());
  const auto c = b.checksum();
  CHECK(c.bid_pxq == 10 * 2 + 9 * 1);
  CHECK(c.ask_pxq == 33);
  CHECK(c.n_bids == 2);
  CHECK(c.n_asks == 1);
}

// ---------------------------------------------------------- DiffSequencer

AEGIS_TEST(SyncExactCoverFirstEventApplies) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{10, 5}}), lv({{11, 5}}))};
  DiffSequencer seq(book, &src);
  CHECK(seq.state() == SyncState::Invalid);
  CHECK(!seq.book_valid());

  seq.start();
  CHECK(seq.state() == SyncState::Syncing);
  CHECK(seq.last_update_id() == 100);
  CHECK(seq.book_valid());
  CHECK(!seq.live());

  // Stale events (u <= L) are dropped before coverage.
  seq.on_diff(90, 99, lv({{10, 4}}), {});
  CHECK(seq.counters().stale_dropped == 1);
  CHECK(*book.quantity_at(Side::Buy, 10) == 5);

  // First covering event (U <= 101 <= u): applies, becomes live.
  seq.on_diff(98, 101, lv({{10, 3}}), {});
  CHECK(seq.state() == SyncState::Synced);
  CHECK(seq.live());
  CHECK(seq.last_update_id() == 101);
  CHECK(seq.counters().diffs_applied == 1);
  CHECK(*book.quantity_at(Side::Buy, 10) == 3);

  // Continuity: U == prev_u + 1.
  seq.on_diff(102, 103, lv({{9, 2}}), {});
  CHECK(seq.live());
  CHECK(*book.quantity_at(Side::Buy, 9) == 2);
  CHECK(book.invariant_ok());
}

AEGIS_TEST(SyncSpanningEventCoversRange) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{10, 5}}), {})};
  DiffSequencer seq(book, &src);
  seq.start();
  // Event spans L+1 (U < 101 < u): accepted.
  seq.on_diff(95, 105, lv({{10, 1}}), {});
  CHECK(seq.state() == SyncState::Synced);
  CHECK(seq.last_update_id() == 105);
  CHECK(seq.counters().stale_dropped == 0);
  CHECK(seq.counters().resyncs == 0);
}

AEGIS_TEST(SyncCoverageGapWhileSyncingForcesResync) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{10, 5}}), {}),
               mk_snap(151, lv({{9, 4}}), {})};
  DiffSequencer seq(book, &src);
  seq.start();
  // U=150 > L+1=101: the covering event was never delivered.
  seq.on_diff(150, 151, lv({{10, 2}}), {});
  CHECK(seq.counters().resyncs == 1);
  CHECK(seq.state() == SyncState::Syncing);  // snapshot 151 applied
  CHECK(seq.last_update_id() == 151);
  // The triggering event is re-evaluated: u=151 <= L=151 -> stale drop.
  CHECK(seq.counters().stale_dropped == 1);
  CHECK(seq.counters().resync_exhausted == 0);
  CHECK(*book.quantity_at(Side::Buy, 9) == 4);  // fresh snapshot state
  // Next event beyond 151 resumes coverage.
  seq.on_diff(152, 153, lv({{9, 6}}), {});
  CHECK(seq.state() == SyncState::Synced);
  CHECK(*book.quantity_at(Side::Buy, 9) == 6);
}

AEGIS_TEST(SyncContinuityGapWhileSyncedForcesResync) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{10, 5}}), {}),
               mk_snap(105, lv({{10, 5}, {9, 1}}), {})};
  DiffSequencer seq(book, &src);
  seq.start();
  seq.on_diff(101, 102, {}, {});
  CHECK(seq.live());
  // Gap: next event starts at 104, not 103.
  seq.on_diff(104, 105, lv({{10, 2}}), {});
  CHECK(seq.counters().resyncs == 1);
  CHECK(seq.state() == SyncState::Syncing);
  CHECK(seq.last_update_id() == 105);
  CHECK(seq.counters().stale_dropped == 1);  // u=105 <= 105 re-eval drop
  CHECK(book.invariant_ok());
  seq.on_diff(106, 107, lv({{9, 3}}), {});
  CHECK(seq.live());
  CHECK(seq.last_update_id() == 107);
}

AEGIS_TEST(SyncDuplicateWhileSyncedDropped) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{10, 5}}), {})};
  DiffSequencer seq(book, &src);
  seq.start();
  seq.on_diff(101, 102, lv({{10, 4}}), {});
  CHECK(seq.counters().diffs_applied == 1);
  // Duplicate delivery of the same event: dropped, book unchanged.
  seq.on_diff(101, 102, lv({{10, 4}}), {});
  seq.on_diff(100, 101, lv({{10, 9}}), {});  // fully stale
  CHECK(seq.counters().stale_dropped == 2);
  CHECK(seq.counters().diffs_applied == 1);
  CHECK(*book.quantity_at(Side::Buy, 10) == 4);
  CHECK(seq.live());
}

AEGIS_TEST(SyncMalformedRangeResyncs) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{10, 5}}), {}),
               mk_snap(100, lv({{10, 5}}), {})};
  DiffSequencer seq(book, &src);
  seq.start();
  // u < U: malformed -> resync. Book stays valid (snapshot re-applied).
  seq.on_diff(105, 104, lv({{10, 2}}), {});
  CHECK(seq.counters().malformed == 1);
  CHECK(seq.counters().resyncs == 1);
  CHECK(seq.state() == SyncState::Syncing);
  CHECK(seq.book_valid());
  CHECK(book.invariant_ok());
}

AEGIS_TEST(SyncMalformedLevelsResync) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{10, 5}}), {}),
               mk_snap(104, lv({{8, 2}}), {})};
  DiffSequencer seq(book, &src);
  seq.start();
  seq.on_diff(101, 102, lv({{10, 4}}), {});
  CHECK(seq.live());
  // Continuity is fine but the level is invalid -> malformed, resync.
  seq.on_diff(103, 104, lv({{0, 2}}), {});
  CHECK(seq.counters().malformed == 1);
  CHECK(seq.counters().resyncs == 1);
  CHECK(seq.state() == SyncState::Syncing);
  CHECK(seq.last_update_id() == 104);
  CHECK(*book.quantity_at(Side::Buy, 8) == 2);  // snapshot 104 state
  CHECK(book.invariant_ok());
}

AEGIS_TEST(SyncResyncExhaustedDropsEvent) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{10, 5}}), {})};  // never catches up
  DiffSequencer seq(book, &src);
  seq.start();
  seq.on_diff(200, 201, lv({{10, 2}}), {});
  CHECK(seq.counters().resyncs == 1);
  CHECK(seq.counters().resync_exhausted == 1);
  CHECK(seq.state() == SyncState::Syncing);
  CHECK(seq.last_update_id() == 100);
  CHECK(seq.book_valid());
}

AEGIS_TEST(SyncEmptyDiffIsHeartbeat) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{10, 5}}), {})};
  DiffSequencer seq(book, &src);
  seq.start();
  seq.on_diff(101, 102, {}, {});
  CHECK(seq.live());
  CHECK(*book.quantity_at(Side::Buy, 10) == 5);
  CHECK(book.invariant_ok());
}

AEGIS_TEST(SyncEventsBeforeStartDroppedInvalid) {
  L2Book book;
  ScriptedSource src;
  DiffSequencer seq(book, &src);
  seq.on_diff(5, 6, lv({{10, 1}}), {});
  CHECK(seq.state() == SyncState::Invalid);
  CHECK(!seq.book_valid());
  CHECK(seq.counters().stale_dropped == 1);
  CHECK(book.level_count(Side::Buy) == 0);
}

AEGIS_TEST(SyncStartFailureFailsClosed) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{0, 5}}), {})};  // invalid snapshot
  DiffSequencer seq(book, &src);
  seq.start();
  CHECK(seq.state() == SyncState::Invalid);
  CHECK(!seq.book_valid());
  CHECK(seq.counters().snapshots_applied == 0);
  seq.on_diff(101, 102, lv({{10, 1}}), {});
  CHECK(seq.state() == SyncState::Invalid);
  CHECK(seq.counters().stale_dropped == 1);
}

AEGIS_TEST(SyncForceResyncHook) {
  L2Book book;
  ScriptedSource src;
  src.snaps = {mk_snap(100, lv({{10, 5}}), {}),
               mk_snap(150, lv({{12, 6}}), {})};
  DiffSequencer seq(book, &src);
  seq.start();
  seq.on_diff(101, 102, lv({{10, 4}}), {});
  CHECK(seq.live());
  seq.force_resync();
  CHECK(seq.state() == SyncState::Syncing);
  CHECK(seq.last_update_id() == 150);
  CHECK(seq.counters().resyncs == 1);
  CHECK(*book.quantity_at(Side::Buy, 12) == 6);
  CHECK(book.invariant_ok());
}

// -------------------------------------------------------- decimal parsing

AEGIS_TEST(DecimalParserExactValues) {
  bool ok = false;
  CHECK(parse_decimal_scaled("43250.15", 2, &ok) == 4325015 && ok);
  CHECK(parse_decimal_scaled("0.001", 8, &ok) == 100000 && ok);
  CHECK(parse_decimal_scaled("0.00001", 5, &ok) == 1 && ok);
  CHECK(parse_decimal_scaled("42", 0, &ok) == 42 && ok);
  CHECK(parse_decimal_scaled("+7", 3, &ok) == 7000 && ok);
  CHECK(parse_decimal_scaled("-0.05", 2, &ok) == -5 && ok);
  CHECK(parse_decimal_scaled("007", 0, &ok) == 7 && ok);
  CHECK(parse_decimal_scaled("1.", 2, &ok) == 100 && ok);
  CHECK(parse_decimal_scaled("9223372036854775807", 0, &ok) == 9223372036854775807LL && ok);
  CHECK(parse_decimal_scaled("43250.1500", 4, &ok) == 432501500 && ok);
}

AEGIS_TEST(DecimalParserRejectsMalformed) {
  bool ok = true;
  CHECK(parse_decimal_scaled("", 2, &ok) == 0 && !ok);
  CHECK(parse_decimal_scaled("1.2.3", 2, &ok) == 0 && !ok);
  CHECK(parse_decimal_scaled("abc", 2, &ok) == 0 && !ok);
  CHECK(parse_decimal_scaled("12a3", 2, &ok) == 0 && !ok);
  CHECK(parse_decimal_scaled("1.234", 2, &ok) == 0 && !ok);  // > scale digits
  CHECK(parse_decimal_scaled("9223372036854775808", 0, &ok) == 0 && !ok);  // overflow
  CHECK(parse_decimal_scaled("-", 2, &ok) == 0 && !ok);
  CHECK(parse_decimal_scaled("1e5", 2, &ok) == 0 && !ok);
}

int main() { return aegis::test::run_all(); }
