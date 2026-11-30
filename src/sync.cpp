#include "aegis/sync.hpp"

#include <limits>

namespace aegis {

DiffSequencer::DiffSequencer(L2Book& book, SnapshotSource* source)
    : book_(book), source_(source) {}

bool DiffSequencer::resync_() {
  ++counters_.resyncs;
  const FeedSnapshot snap = source_->fetch_snapshot();
  const auto r = book_.apply_snapshot(snap.bids, snap.asks);
  if (!r.is_ok()) {
    state_ = SyncState::Invalid;  // fail-closed: never use a corrupt book
    return false;
  }
  L_ = snap.last_update_id;
  state_ = SyncState::Syncing;
  ++counters_.snapshots_applied;
  return true;
}

void DiffSequencer::start() {
  // Same as a resync but does not count as a reconnect.
  const FeedSnapshot snap = source_->fetch_snapshot();
  const auto r = book_.apply_snapshot(snap.bids, snap.asks);
  if (!r.is_ok()) {
    state_ = SyncState::Invalid;
    return;
  }
  L_ = snap.last_update_id;
  state_ = SyncState::Syncing;
  ++counters_.snapshots_applied;
}

void DiffSequencer::force_resync() { resync_(); }

void DiffSequencer::on_diff(std::uint64_t U, std::uint64_t u,
                            const std::vector<L2Level>& bids,
                            const std::vector<L2Level>& asks) {
  if (u < U) {
    ++counters_.malformed;
    resync_();
    return;
  }

  // At most 2 resync attempts for this event; a pathological source that
  // keeps returning snapshots older than the event leaves us in Syncing
  // and the event is dropped and counted.
  for (int attempt = 0;; ++attempt) {
    if (state_ == SyncState::Invalid) {
      // Not started, or the last fetch failed: nothing to evaluate against.
      ++counters_.stale_dropped;
      return;
    }
    if (state_ == SyncState::Syncing) {
      if (u <= L_) {
        ++counters_.stale_dropped;
        return;
      }
      if (U <= L_ + 1) {
        // u > L implies u >= L+1, so this event covers L+1 (frozen rule).
        const auto r = book_.apply_diff(bids, asks);
        if (!r.is_ok()) {
          ++counters_.malformed;
          if (attempt >= 1 || !resync_()) {
            if (attempt >= 1) ++counters_.resync_exhausted;
            return;
          }
          continue;  // re-evaluate against the fresh snapshot
        }
        L_ = u;
        state_ = SyncState::Synced;
        ++counters_.diffs_applied;
        return;
      }
      // U > L+1: the event covering L+1 never arrived (coverage gap).
      if (attempt >= 1 || !resync_()) {
        if (attempt >= 1) ++counters_.resync_exhausted;
        return;
      }
      continue;
    }
    // Synced
    if (U <= L_) {
      ++counters_.stale_dropped;  // duplicate or delayed delivery
      return;
    }
    if (U == L_ + 1) {
      const auto r = book_.apply_diff(bids, asks);
      if (!r.is_ok()) {
        ++counters_.malformed;
        if (attempt >= 1 || !resync_()) {
          if (attempt >= 1) ++counters_.resync_exhausted;
          return;
        }
        continue;
      }
      L_ = u;
      ++counters_.diffs_applied;
      return;
    }
    // U > L+1: continuity gap.
    if (attempt >= 1 || !resync_()) {
      if (attempt >= 1) ++counters_.resync_exhausted;
      return;
    }
  }
}

std::int64_t parse_decimal_scaled(const char* s, int scale, bool* ok) {
  *ok = false;
  if (s == nullptr || scale < 0 || scale > 18) return 0;

  std::size_t i = 0;
  bool negative = false;
  if (s[i] == '+' || s[i] == '-') {
    negative = (s[i] == '-');
    ++i;
  }
  if (s[i] == '\0') return 0;  // bare sign

  std::uint64_t magnitude = 0;
  int fraction_digits = 0;
  bool seen_dot = false;
  constexpr std::uint64_t kMax =
      static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());

  for (; s[i] != '\0'; ++i) {
    const char c = s[i];
    if (c == '.') {
      if (seen_dot) return 0;
      seen_dot = true;
      continue;
    }
    if (c < '0' || c > '9') return 0;
    if (seen_dot && ++fraction_digits > scale) return 0;
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (magnitude > (kMax - digit) / 10) return 0;  // overflow
    magnitude = magnitude * 10 + digit;
  }

  // Scale up to 10^scale, with overflow checks per step.
  for (int k = fraction_digits; k < scale; ++k) {
    if (magnitude > kMax / 10) return 0;
    magnitude *= 10;
  }

  *ok = true;
  return negative ? -static_cast<std::int64_t>(magnitude)
                  : static_cast<std::int64_t>(magnitude);
}

}  // namespace aegis
