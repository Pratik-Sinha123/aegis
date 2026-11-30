#pragma once

// Canonical feed artifact writers — the FROZEN byte formats of M3
// (docs/M3_DESIGN.md §5): arrival-order event log (S/D headers + B/A
// level lines), per-event V trace, F final state. The core replay
// harness and python/independent_l2_ledger.py both consume exactly
// these formats; any producer (core sim, live connector, replay) must
// emit byte-identical output through this shared implementation.

#include <cstdint>
#include <cstdio>
#include <string>

#include "aegis/sync.hpp"

namespace aegis {

class CanonicalLogWriter {
 public:
  explicit CanonicalLogWriter(const std::string& path) {
    f_ = std::fopen(path.c_str(), "w");
  }
  ~CanonicalLogWriter() {
    if (f_ != nullptr) std::fclose(f_);
  }
  CanonicalLogWriter(const CanonicalLogWriter&) = delete;
  CanonicalLogWriter& operator=(const CanonicalLogWriter&) = delete;

  bool ok() const { return f_ != nullptr; }
  std::uint64_t header_lines() const { return headers_; }
  void flush() { std::fflush(f_); }

  void snapshot(const FeedSnapshot& s) {
    std::fprintf(f_, "S\t%llu\t%zu\t%zu\n",
                 static_cast<unsigned long long>(s.last_update_id),
                 s.bids.size(), s.asks.size());
    levels('B', s.bids);
    levels('A', s.asks);
    ++headers_;
  }

  void diff(std::uint64_t U, std::uint64_t u, const std::vector<L2Level>& bids,
            const std::vector<L2Level>& asks) {
    std::fprintf(f_, "D\t%llu\t%llu\t%zu\t%zu\n",
                 static_cast<unsigned long long>(U),
                 static_cast<unsigned long long>(u), bids.size(), asks.size());
    levels('B', bids);
    levels('A', asks);
    ++headers_;
  }

 private:
  void levels(char tag, const std::vector<L2Level>& ls) {
    for (const L2Level& l : ls) {
      std::fprintf(f_, "%c\t%lld\t%lld\n", tag,
                   static_cast<long long>(l.price),
                   static_cast<long long>(l.qty));
    }
  }
  std::FILE* f_ = nullptr;
  std::uint64_t headers_ = 0;
};

// Shared V-line formatter: every producer byte-identical by construction.
std::string feed_v_line(std::uint64_t header_line, const DiffSequencer& seq);

class TraceWriter {
 public:
  explicit TraceWriter(const std::string& path) {
    f_ = std::fopen(path.c_str(), "w");
  }
  ~TraceWriter() {
    if (f_ != nullptr) std::fclose(f_);
  }
  TraceWriter(const TraceWriter&) = delete;
  TraceWriter& operator=(const TraceWriter&) = delete;

  bool ok() const { return f_ != nullptr; }
  void flush() { std::fflush(f_); }
  void v(std::uint64_t header_line, const DiffSequencer& seq) {
    const std::string s = feed_v_line(header_line, seq);
    std::fwrite(s.data(), 1, s.size(), f_);
  }

 private:
  std::FILE* f_ = nullptr;
};

std::string feed_final_state_text(const DiffSequencer& seq);

}  // namespace aegis
