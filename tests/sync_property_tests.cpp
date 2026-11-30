// M3 sync property + replay harness.
//
// Modes:
//   aegis_sync_property_tests sim <seed> <ops> <log> <trace> <final>
//     Drives a seeded ground-truth venue through a DiffSequencer with
//     injected noise (duplicate deliveries, dropped events = gaps,
//     malformed ranges). Emits the arrival-order event log, a per-event
//     V trace, and the final state. Verifies per-op invariants and an
//     exact level compare against ground truth after a final resync.
//     Defaults: seed 42, ops 200000, /tmp/aegis_sync_*.
//   aegis_sync_property_tests replay <log> <expected_trace> <expected_final>
//     Replays a recorded log through a fresh sequencer (S records are
//     consumed only by fetches) and byte-compares the reproduced trace and
//     final state. Either expected path may be "-" to skip that compare.

#include "aegis/sync.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace aegis;

namespace {

[[noreturn]] void die(const std::string& msg) {
  std::fprintf(stderr, "FATAL: %s\n", msg.c_str());
  std::exit(2);
}

struct Rng {
  std::uint64_t s;
  std::uint64_t next() {
    s += 0x9E3779B97F4A7C15ULL;
    std::uint64_t z = s;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  }
};

// ---------------------------------------------------------------- writers

class LogWriter {
 public:
  LogWriter(const std::string& path) { f_ = std::fopen(path.c_str(), "w"); }
  ~LogWriter() {
    if (f_) std::fclose(f_);
  }
  bool ok() const { return f_ != nullptr; }
  std::uint64_t header_lines() const { return headers_; }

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

// Shared V-line formatter so sim and replay produce byte-identical traces.
std::string v_line(std::uint64_t header_line, const DiffSequencer& seq) {
  const L2Book::Checksum c = seq.book().checksum();
  const SyncCounters& k = seq.counters();
  char buf[256];
  std::snprintf(buf, sizeof(buf),
                "V\t%llu\t%d\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%zu\t%zu\n",
                static_cast<unsigned long long>(header_line),
                static_cast<int>(seq.state()),
                static_cast<unsigned long long>(seq.last_update_id()),
                static_cast<unsigned long long>(k.snapshots_applied),
                static_cast<unsigned long long>(k.diffs_applied),
                static_cast<unsigned long long>(k.stale_dropped),
                static_cast<unsigned long long>(k.resyncs),
                static_cast<unsigned long long>(k.malformed),
                static_cast<unsigned long long>(k.resync_exhausted),
                static_cast<unsigned long long>(c.bid_pxq),
                static_cast<unsigned long long>(c.ask_pxq),
                c.n_bids, c.n_asks);
  return buf;
}

class TraceWriter {
 public:
  explicit TraceWriter(const std::string& path) { f_ = std::fopen(path.c_str(), "w"); }
  ~TraceWriter() {
    if (f_) std::fclose(f_);
  }
  bool ok() const { return f_ != nullptr; }
  void v(std::uint64_t header_line, const DiffSequencer& seq) {
    const std::string s = v_line(header_line, seq);
    std::fwrite(s.data(), 1, s.size(), f_);
  }
 private:
  std::FILE* f_ = nullptr;
};

std::string final_state_text(const DiffSequencer& seq) {
  const SyncCounters& k = seq.counters();
  std::ostringstream out;
  out << "F\t" << static_cast<int>(seq.state()) << '\t'
      << seq.last_update_id() << '\t' << k.snapshots_applied << '\t'
      << k.diffs_applied << '\t' << k.stale_dropped << '\t' << k.resyncs << '\t'
      << k.malformed << '\t' << k.resync_exhausted << '\n';
  for (const L2Level& l : seq.book().levels(Side::Buy)) {
    out << "B\t" << l.price << '\t' << l.qty << '\n';
  }
  for (const L2Level& l : seq.book().levels(Side::Sell)) {
    out << "A\t" << l.price << '\t' << l.qty << '\n';
  }
  return out.str();
}

void write_file(const std::string& path, const std::string& text) {
  std::FILE* f = std::fopen(path.c_str(), "w");
  if (f == nullptr) die("cannot write " + path);
  std::fwrite(text.data(), 1, text.size(), f);
  std::fclose(f);
}

std::string read_file(const std::string& path) {
  std::ifstream in(path);
  if (!in) die("cannot read " + path);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// ------------------------------------------------------------ sim mode

struct Truth {
  std::map<PriceTicks, QuantityLots> bids;
  std::map<PriceTicks, QuantityLots> asks;
  std::uint64_t last_u = 0;
};

std::vector<L2Level> truth_levels(const Truth& t, bool bid) {
  std::vector<L2Level> out;
  const auto& side = bid ? t.bids : t.asks;
  for (const auto& [px, qty] : side) out.push_back(L2Level{px, qty});
  return out;
}

class GroundTruthSource : public SnapshotSource {
 public:
  explicit GroundTruthSource(Truth* t) : truth_(t) {}
  FeedSnapshot fetch_snapshot() override {
    FeedSnapshot s;
    s.last_update_id = truth_->last_u;
    s.bids = truth_levels(*truth_, true);
    s.asks = truth_levels(*truth_, false);
    return s;
  }
 private:
  Truth* truth_;
};

int run_sim(std::uint64_t seed, std::uint64_t ops, const std::string& log_path,
            const std::string& trace_path, const std::string& final_path) {
  Rng rng{seed};
  Truth truth;
  for (int i = 0; i < 15; ++i) {
    truth.bids[1004 - i] = static_cast<QuantityLots>(1 + rng.next() % 50);
    truth.asks[1005 + i] = static_cast<QuantityLots>(1 + rng.next() % 50);
  }
  truth.last_u = 1000;

  L2Book book;
  LogWriter log(log_path);
  TraceWriter trace(trace_path);
  if (!log.ok() || !trace.ok()) die("cannot open output files");

  GroundTruthSource inner(&truth);
  struct LoggingSource : SnapshotSource {
    LoggingSource(SnapshotSource& s, LogWriter& w) : inner(s), log(w) {}
    SnapshotSource& inner;
    LogWriter& log;
    FeedSnapshot fetch_snapshot() override {
      const FeedSnapshot s = inner.fetch_snapshot();
      log.snapshot(s);  // arrival order: interior fetches interleave with D
      return s;
    }
  } source{inner, log};

  DiffSequencer seq(book, &source);
  seq.start();
  trace.v(log.header_lines(), seq);
  if (!seq.book_valid()) die("initial snapshot rejected");

  struct Emitted {
    std::uint64_t U = 0, u = 0;
    std::vector<L2Level> bids, asks;
  } last;

  for (std::uint64_t step = 1; step <= ops; ++step) {
    // One true venue update: a contiguous id range and 1..6 level changes.
    const std::uint64_t m = 1 + rng.next() % 3;
    const std::uint64_t U = truth.last_u + 1;
    const std::uint64_t u = truth.last_u + m;
    std::vector<L2Level> dbids, dasks;
    const int k = 1 + static_cast<int>(rng.next() % 6);
    for (int j = 0; j < k; ++j) {
      const bool bid = (rng.next() % 2) == 0;
      const PriceTicks px = static_cast<PriceTicks>(950 + rng.next() % 101);
      QuantityLots q = static_cast<QuantityLots>(rng.next() % 51);
      if (rng.next() % 5 == 0) q = 0;  // explicit removals
      if (bid) {
        dbids.push_back(L2Level{px, q});
        if (q == 0) truth.bids.erase(px);
        else truth.bids[px] = q;
      } else {
        dasks.push_back(L2Level{px, q});
        if (q == 0) truth.asks.erase(px);
        else truth.asks[px] = q;
      }
    }
    truth.last_u = u;

    // Noisy delivery.
    const std::uint64_t roll = rng.next() % 100;
    if (roll < 3 && last.u != 0) {
      // Duplicate delivery of the previous event.
      log.diff(last.U, last.u, last.bids, last.asks);
      const std::uint64_t line = log.header_lines();  // before any resync S
      seq.on_diff(last.U, last.u, last.bids, last.asks);
      trace.v(line, seq);
    } else if (roll >= 3 && roll < 6) {
      // Dropped in transit: no log line, no on_diff (creates a gap).
      continue;
    } else if (roll >= 6 && roll < 8) {
      // Corrupted in transit: u < U.
      log.diff(U, U - 1, dbids, dasks);
      const std::uint64_t line = log.header_lines();
      seq.on_diff(U, U - 1, dbids, dasks);
      trace.v(line, seq);
      last = Emitted{U, U - 1, dbids, dasks};
    } else {
      log.diff(U, u, dbids, dasks);
      const std::uint64_t line = log.header_lines();
      seq.on_diff(U, u, dbids, dasks);
      trace.v(line, seq);
      last = Emitted{U, u, dbids, dasks};
    }

    if (!seq.book_valid()) die("book went invalid mid-stream");
    if (!book.invariant_ok()) die("book invariant violated at op " + std::to_string(step));
  }

  // Final forced resync anchors the book to the final ground truth.
  seq.force_resync();
  trace.v(log.header_lines(), seq);

  // Exact reconstruction check (levels, canonical order).
  std::vector<L2Level> gb = truth_levels(truth, true);   // ascending map order
  std::vector<L2Level> ga = truth_levels(truth, false);  // ascending
  std::vector<L2Level> bb = book.levels(Side::Buy);      // canonical descending
  std::vector<L2Level> ba = book.levels(Side::Sell);      // canonical ascending
  std::reverse(gb.begin(), gb.end());  // -> descending, matches bb order
  const bool exact = (bb == gb) && (ba == ga);
  if (!exact) die("final book does not match ground truth");

  write_file(final_path, final_state_text(seq));

  const SyncCounters& k = seq.counters();
  std::printf(
      "sync property: seed=%llu ops=%llu state=%d L=%llu snaps=%llu diffs=%llu "
      "stale=%llu resyncs=%llu malformed=%llu exhausted=%llu final_exact=OK\n",
      static_cast<unsigned long long>(seed),
      static_cast<unsigned long long>(ops), static_cast<int>(seq.state()),
      static_cast<unsigned long long>(seq.last_update_id()),
      static_cast<unsigned long long>(k.snapshots_applied),
      static_cast<unsigned long long>(k.diffs_applied),
      static_cast<unsigned long long>(k.stale_dropped),
      static_cast<unsigned long long>(k.resyncs),
      static_cast<unsigned long long>(k.malformed),
      static_cast<unsigned long long>(k.resync_exhausted));
  return 0;
}

// ---------------------------------------------------------- replay mode

struct Event {
  char type = 0;             // 'S' or 'D'
  std::uint64_t L = 0;       // S: lastUpdateId
  std::uint64_t U = 0, u = 0;  // D: first/last update id
  std::vector<L2Level> bids, asks;
  std::uint64_t header_line = 0;  // 1-based index among S/D header lines
};

class LogReader {
 public:
  explicit LogReader(const std::string& path) {
    std::ifstream in(path);
    if (!in) die("cannot read log " + path);
    std::string line;
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      lines_.push_back(line);
    }
  }

  bool done() const { return idx_ >= lines_.size(); }
  char peek_type() const {
    if (done()) return 0;
    return lines_[idx_].empty() ? 0 : lines_[idx_][0];
  }
  std::uint64_t header_line_count() const { return header_count_; }

  Event next() {
    if (done()) die("log truncated");
    const std::uint64_t line_no = header_count_ + 1;
    ++header_count_;
    const std::string head = lines_[idx_];
    Event ev;
    ev.type = head[0];
    ev.header_line = line_no;
    std::uint64_t nb = 0, na = 0;
    {
      char tag = 0;
      unsigned long long a = 0, b = 0, c = 0, d = 0;
      if (ev.type == 'S') {
        if (std::sscanf(head.c_str(), "%c\t%llu\t%llu\t%llu", &tag, &a, &b, &c) != 4)
          die("bad S header: " + head);
        ev.L = a;
        nb = b;
        na = c;
      } else if (ev.type == 'D') {
        if (std::sscanf(head.c_str(), "%c\t%llu\t%llu\t%llu\t%llu", &tag, &a, &b, &c, &d) != 5)
          die("bad D header: " + head);
        ev.U = a;
        ev.u = b;
        nb = c;
        na = d;
      } else {
        die("unexpected log line: " + head);
      }
    }
    ++idx_;
    auto read_levels = [&](std::uint64_t count, std::vector<L2Level>& out) {
      for (std::uint64_t i = 0; i < count; ++i) {
        if (idx_ >= lines_.size()) die("log truncated in level lines");
        char tag = 0;
        long long px = 0, qty = 0;
        if (std::sscanf(lines_[idx_].c_str(), "%c\t%lld\t%lld", &tag, &px, &qty) != 3)
          die("bad level line: " + lines_[idx_]);
        out.push_back(L2Level{px, qty});
        ++idx_;
      }
    };
    read_levels(nb, ev.bids);
    read_levels(na, ev.asks);
    return ev;
  }

 private:
  std::vector<std::string> lines_;
  std::size_t idx_ = 0;
  std::uint64_t header_count_ = 0;
};

class ReplaySource : public SnapshotSource {
 public:
  explicit ReplaySource(LogReader& r) : r_(r) {}
  FeedSnapshot fetch_snapshot() override {
    if (r_.peek_type() != 'S') {
      die("replay desync: fetch expected S but next is '" +
          std::string(1, r_.peek_type() ? r_.peek_type() : '?') + "'");
    }
    const Event ev = r_.next();
    FeedSnapshot s;
    s.last_update_id = ev.L;
    s.bids = ev.bids;
    s.asks = ev.asks;
    return s;
  }
 private:
  LogReader& r_;
};

int run_replay(const std::string& log_path, const std::string& expected_trace,
               const std::string& expected_final, const std::string& final_out) {
  LogReader reader(log_path);
  ReplaySource source(reader);
  L2Book book;
  DiffSequencer seq(book, &source);

  std::string trace_buf;
  if (reader.peek_type() != 'S') die("log must begin with a snapshot");
  seq.start();  // consumes the first S
  trace_buf += v_line(1, seq);

  while (reader.peek_type() == 'D') {
    const Event ev = reader.next();
    seq.on_diff(ev.U, ev.u, ev.bids, ev.asks);
    trace_buf += v_line(ev.header_line, seq);
    if (!seq.book_valid()) die("replay: book went invalid");
  }

  // The remaining record is the final snapshot taken by the producer's
  // forced resync.
  seq.force_resync();
  if (reader.peek_type() == 'S') die("replay: extra snapshot records");
  if (!reader.done()) die("replay: trailing lines after final snapshot");
  trace_buf += v_line(reader.header_line_count(), seq);

  const std::string final_buf = final_state_text(seq);

  if (expected_trace != "-") {
    const std::string want = read_file(expected_trace);
    if (want != trace_buf) {
      // Report the first differing line.
      std::vector<std::string> a, b;
      std::istringstream wa(want), wb(trace_buf);
      std::string s;
      while (std::getline(wa, s)) a.push_back(s);
      while (std::getline(wb, s)) b.push_back(s);
      std::fprintf(stderr, "TRACE MISMATCH (%zu vs %zu lines)\n", a.size(), b.size());
      for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        if (a[i] != b[i]) {
          std::fprintf(stderr, "  line %zu\n  expected: %s\n  got:      %s\n", i + 1,
                       a[i].c_str(), b[i].c_str());
          break;
        }
      }
      return 1;
    }
  }
  if (expected_final != "-") {
    const std::string want = read_file(expected_final);
    if (want != final_buf) {
      std::fprintf(stderr, "FINAL STATE MISMATCH\n  expected: %.120s\n  got:      %.120s\n",
                   want.c_str(), final_buf.c_str());
      return 1;
    }
  }
  if (!final_out.empty() && final_out != "-") write_file(final_out, final_buf);

  const SyncCounters& k = seq.counters();
  std::printf(
      "sync replay: events=%llu state=%d L=%llu snaps=%llu diffs=%llu stale=%llu "
      "resyncs=%llu malformed=%llu exhausted=%llu REPRODUCED\n",
      static_cast<unsigned long long>(reader.header_line_count()),
      static_cast<int>(seq.state()),
      static_cast<unsigned long long>(seq.last_update_id()),
      static_cast<unsigned long long>(k.snapshots_applied),
      static_cast<unsigned long long>(k.diffs_applied),
      static_cast<unsigned long long>(k.stale_dropped),
      static_cast<unsigned long long>(k.resyncs),
      static_cast<unsigned long long>(k.malformed),
      static_cast<unsigned long long>(k.resync_exhausted));
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "replay") == 0) {
    if (argc < 4) {
      std::fprintf(stderr,
                    "usage: %s replay <log> <expected_trace|-> <expected_final|-> "
                    "[final_out|-]\n",
                    argv[0]);
      return 2;
    }
    const std::string final_out = argc >= 5 ? argv[4] : "-";
    return run_replay(argv[2], argv[3], argv[4], final_out);
  }
  if (argc >= 2 && std::strcmp(argv[1], "sim") == 0) {
    if (argc < 7) {
      std::fprintf(stderr, "usage: %s sim <seed> <ops> <log> <trace> <final>\n", argv[0]);
      return 2;
    }
    return run_sim(std::strtoull(argv[2], nullptr, 10),
                    std::strtoull(argv[3], nullptr, 10), argv[4], argv[5], argv[6]);
  }
  // Default: standard ctest entry.
  return run_sim(42, 200000, "/tmp/aegis_sync.log", "/tmp/aegis_sync.trace",
                 "/tmp/aegis_sync.final");
}
