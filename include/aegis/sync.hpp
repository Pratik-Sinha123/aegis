#pragma once

#include <cstdint>
#include <vector>

#include "aegis/l2book.hpp"

namespace aegis {

struct FeedSnapshot {
  std::uint64_t last_update_id = 0;
  std::vector<L2Level> bids;
  std::vector<L2Level> asks;
};

// Independent third-party view of the venue book, served on demand.
// Live mode: REST GET /api/v3/depth. Replay mode: the next S record from a
// recorded log. Tests: synthetic ground truth.
class SnapshotSource {
 public:
  virtual ~SnapshotSource() = default;
  virtual FeedSnapshot fetch_snapshot() = 0;
};

// FROZEN sync counters (month-end reporting, SPEC v1.2 §11).
struct SyncCounters {
  std::uint64_t snapshots_applied = 0;
  std::uint64_t diffs_applied = 0;
  std::uint64_t stale_dropped = 0;    // u <= L, or duplicates while Synced
  std::uint64_t resyncs = 0;          // snapshot refetches (gaps, malformed)
  std::uint64_t malformed = 0;       // u < U, or levels rejected by L2Book
  std::uint64_t resync_exhausted = 0; // event dropped after a failed re-evaluation
  bool operator==(const SyncCounters&) const = default;
};

enum class SyncState : std::uint8_t {
  Syncing = 0, // snapshot applied; awaiting the event covering L+1
  Synced = 1,  // live; every event applied in sequence
  Invalid = 2, // fail-closed: not started, or snapshot fetch/apply failed
};

// Binance spot diff-depth synchronization state machine (docs/M3_DESIGN.md
// §3). Single-threaded by design: the live adapter hands events to one
// event loop; no locks in the core.
//
// Rules (FROZEN, SPEC v1.2 §4):
//   * u < U                       -> malformed -> resync
//   * Syncing: u <= L             -> stale drop
//   * Syncing: U <= L+1 (u > L)   -> apply (first processed update covers
//                                    L+1 exactly)
//   * Syncing: U > L+1            -> coverage gap -> resync, re-evaluate
//   * Synced:  U <= L             -> duplicate/delayed drop
//   * Synced:  U == L+1           -> apply (continuity)
//   * Synced:  U > L+1            -> gap -> resync, re-evaluate
//   * Resync fetches a fresh snapshot and re-evaluates the event against
//     it; if the event still cannot be applied it is dropped and counted
//     (resync_exhausted).
//   * A failed fetch/apply sets Invalid; book_valid() goes false and no
//     strategy may read the book.
class DiffSequencer {
 public:
  DiffSequencer(L2Book& book, SnapshotSource* source);

  // Initial sync: fetch + apply snapshot, enter Syncing.
  void start();

  // One venue diff event (U,u = first/last update id, absolute levels).
  void on_diff(std::uint64_t U, std::uint64_t u,
               const std::vector<L2Level>& bids,
               const std::vector<L2Level>& asks);

  // Ops/test hook: force a fresh snapshot + resync.
  void force_resync();

  SyncState state() const { return state_; }
  bool book_valid() const { return state_ != SyncState::Invalid; }
  bool live() const { return state_ == SyncState::Synced; }
  std::uint64_t last_update_id() const { return L_; }
  const SyncCounters& counters() const { return counters_; }
  const L2Book& book() const { return book_; }

 private:
  // Fetch + apply a snapshot -> Syncing. Returns false on fetch/apply
  // failure (state -> Invalid).
  bool resync_();

  L2Book& book_;
  SnapshotSource* source_;
  SyncState state_ = SyncState::Invalid;
  std::uint64_t L_ = 0; // snapshot lastUpdateId, then last applied u
  SyncCounters counters_;
};

// Decimal venue string -> integer scaled by 10^scale, no floating point.
// Rejects: empty, bad chars, multiple dots, more than `scale` fractional
// digits, int64 overflow. Optional leading +/-.
std::int64_t parse_decimal_scaled(const char* s, int scale, bool* ok);

}  // namespace aegis
