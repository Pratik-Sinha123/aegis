// M3 LIVE connector property + replay harness (docs/M3_LIVE_DESIGN.md G3).
//
// Mode:
//   aegis_binance_property_tests sim <seed> <ops> <log> <trace> <final> <raw>
//     Drives a seeded ground-truth venue through the BinanceConnector as
//     JSON depth frames over a synthetic transport, with injected noise:
//     duplicate deliveries, dropped events (gaps), parsable corrupted
//     ranges (u < U — frozen sequencer malformed path), unparseable frames
//     (rejected — connector sentinel path), and disconnect/reconnect
//     cycles. Asserts per-op invariants and an exact final level compare
//     after finalize()'s anchor resync. Then REPLAYS the canonical log
//     through a fresh DiffSequencer and byte-compares the trace and final
//     state (independent re-derivation). The core harness
//     (aegis_sync_property_tests replay) additionally replays committed
//     fixtures cross-binary in CI.
//   Default (no args): seed 42, 50000 ops, /tmp/aegis_bin_prop_*.

#include "aegis/binance.hpp"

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

struct Truth {
  std::map<PriceTicks, QuantityLots> bids;
  std::map<PriceTicks, QuantityLots> asks;
  std::uint64_t last_u = 0;
};

class TruthSource : public SnapshotSource {
 public:
  explicit TruthSource(Truth* t) : t_(t) {}
  FeedSnapshot fetch_snapshot() override {
    FeedSnapshot s;
    s.last_update_id = t_->last_u;
    for (const auto& [p, q] : t_->bids) s.bids.push_back(L2Level{p, q});
    for (const auto& [p, q] : t_->asks) s.asks.push_back(L2Level{p, q});
    return s;
  }
 private:
  Truth* t_;
};

// ticks/lots -> venue decimal string at the configured scale.
std::string fmt_decimal(std::int64_t v, int scale) {
  const std::uint64_t mag =
      v < 0 ? static_cast<std::uint64_t>(-v) : static_cast<std::uint64_t>(v);
  std::uint64_t p = 1;
  for (int i = 0; i < scale; ++i) p *= 10;
  std::uint64_t fr = mag % p;
  std::string frac;
  for (int i = 0; i < scale; ++i) {
    frac.push_back(static_cast<char>('0' + fr % 10));
    fr /= 10;
  }
  std::string rev(frac.rbegin(), frac.rend());
  std::string out = std::to_string(mag / p);
  if (scale > 0) out += "." + rev;
  return out;
}

const BinanceConfig kCfg{"TESTUSDT", 2, 3};

std::string levels_json(const std::vector<L2Level>& ls) {
  std::string out = "[";
  for (std::size_t i = 0; i < ls.size(); ++i) {
    if (i != 0) out += ",";
    out += "[\"" + fmt_decimal(ls[i].price, kCfg.price_scale) + "\",\"" +
           fmt_decimal(ls[i].qty, kCfg.qty_scale) + "\"]";
  }
  return out + "]";
}

std::string frame_json(std::uint64_t U, std::uint64_t u,
                       const std::vector<L2Level>& b, const std::vector<L2Level>& a,
                       std::uint64_t E) {
  return "{\"e\":\"depthUpdate\",\"E\":" + std::to_string(E) +
         ",\"s\":\"TESTUSDT\",\"U\":" + std::to_string(U) +
         ",\"u\":" + std::to_string(u) + ",\"b\":" + levels_json(b) +
         ",\"a\":" + levels_json(a) + "}";
}

std::string read_file(const std::string& path) {
  std::ifstream in(path);
  if (!in) die("cannot read " + path);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// -------------------------------------------------------------- replay
// Same contract as the core harness replay: S records are consumed only
// by fetches, then a byte-compare of trace and final state. Uses the
// library formatters (feedlog.hpp); the core harness keeps its own copy,
// so the cross-binary fixture test remains an independent check.

struct REvent {
  char type = 0;
  std::uint64_t L = 0, U = 0, u = 0;
  std::vector<L2Level> bids, asks;
  std::uint64_t header_line = 0;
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

  REvent next() {
    if (done()) die("log truncated");
    const std::uint64_t line_no = header_count_ + 1;
    ++header_count_;
    const std::string head = lines_[idx_];
    REvent ev;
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
    if (r_.peek_type() != 'S')
      die("replay desync: fetch expected S");
    const REvent ev = r_.next();
    FeedSnapshot s;
    s.last_update_id = ev.L;
    s.bids = ev.bids;
    s.asks = ev.asks;
    return s;
  }
 private:
  LogReader& r_;
};

std::string replay_bytes(const std::string& log_path, std::string* final_out) {
  LogReader reader(log_path);
  ReplaySource source(reader);
  L2Book book;
  DiffSequencer seq(book, &source);

  std::string trace_buf;
  if (reader.peek_type() != 'S') die("log must begin with a snapshot");
  seq.start();  // consumes the first S
  trace_buf += feed_v_line(1, seq);

  while (reader.peek_type() == 'D') {
    const REvent ev = reader.next();
    seq.on_diff(ev.U, ev.u, ev.bids, ev.asks);
    trace_buf += feed_v_line(ev.header_line, seq);
    if (!seq.book_valid()) die("replay: book went invalid");
  }
  seq.force_resync();  // consumes the trailing anchor S
  if (!reader.done()) die("replay: trailing lines after final snapshot");
  trace_buf += feed_v_line(reader.header_line_count(), seq);
  *final_out = feed_final_state_text(seq);
  return trace_buf;
}

// ------------------------------------------------------------------ sim

int run_sim(std::uint64_t seed, std::uint64_t ops, const std::string& log_path,
            const std::string& trace_path, const std::string& final_path,
            const std::string& raw_path) {
  Rng rng{seed};
  Truth truth;
  for (int i = 0; i < 15; ++i) {
    truth.bids[1004 - i] = static_cast<QuantityLots>(1 + rng.next() % 50);
    truth.asks[1005 + i] = static_cast<QuantityLots>(1 + rng.next() % 50);
  }
  truth.last_u = 1000;

  L2Book book;
  TruthSource rest(&truth);
  BinanceConnector::Options opt;
  opt.log_path = log_path;
  opt.trace_path = trace_path;
  opt.final_path = final_path;
  opt.raw_path = raw_path;
  BinanceConnector conn(kCfg, book, &rest, opt);
  if (!conn.artifacts_ok()) die("cannot open connector artifacts");

  conn.on_ws_connected();
  if (!conn.sequencer().book_valid()) die("initial snapshot rejected");

  std::string last_frame;

  for (std::uint64_t step = 1; step <= ops; ++step) {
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
    const std::string f = frame_json(U, u, dbids, dasks, u * 10);

    // Noisy delivery (per-1000 rates): dup 3%, drop 3%, parsable corrupt
    // (u<U) 2%, unparseable garbage 2%, disconnect/reconnect 1%.
    const std::uint64_t roll = rng.next() % 1000;
    if (roll < 30 && !last_frame.empty()) {
      conn.on_ws_message(last_frame);  // duplicate delivery
    } else if (roll >= 30 && roll < 60) {
      // dropped in transit: no delivery (future gap)
    } else if (roll >= 60 && roll < 80) {
      // corrupted in transit, still parseable: u < U (swap)
      conn.on_ws_message(frame_json(u, U, dbids, dasks, u * 10));
      last_frame = f;
    } else if (roll >= 80 && roll < 100) {
      // corrupted in transit, unparseable: connector sentinel path
      conn.on_ws_message("{\"e\":\"depthUpdate\",\"E\":1,\"s\":\"TE");
      last_frame = f;
    } else if (roll >= 990) {
      conn.on_ws_disconnected();
      conn.on_ws_connected();
    } else {
      conn.on_ws_message(f);
      last_frame = f;
    }

    if (!conn.sequencer().book_valid()) die("book went invalid mid-session");
    if (!book.invariant_ok())
      die("book invariant violated at op " + std::to_string(step));
  }

  conn.finalize();

  // Exact reconstruction check after the anchor snapshot.
  std::vector<L2Level> gb, ga;
  for (const auto& [p, q] : truth.bids) gb.push_back(L2Level{p, q});
  for (const auto& [p, q] : truth.asks) ga.push_back(L2Level{p, q});
  const std::vector<L2Level> bb = book.levels(Side::Buy);
  const std::vector<L2Level> ba = book.levels(Side::Sell);
  std::reverse(gb.begin(), gb.end());  // -> descending, matches bb order
  if (!(bb == gb) || !(ba == ga)) die("final book does not match ground truth");

  // Replay byte-compare (independent re-derivation).
  conn.flush_artifacts();
  std::string final_buf;
  const std::string trace_buf = replay_bytes(log_path, &final_buf);
  if (trace_buf != read_file(trace_path)) {
    std::fprintf(stderr, "TRACE MISMATCH (connector vs replay)\n");
    return 1;
  }
  if (final_buf != read_file(final_path)) {
    std::fprintf(stderr, "FINAL STATE MISMATCH (connector vs replay)\n");
    return 1;
  }

  const SyncCounters& k = conn.sequencer().counters();
  std::printf(
      "binance property: seed=%llu ops=%llu state=%d L=%llu snaps=%llu "
      "diffs=%llu stale=%llu resyncs=%llu malformed=%llu exhausted=%llu "
      "rejected=%llu REPLAYED final_exact=OK\n",
      static_cast<unsigned long long>(seed),
      static_cast<unsigned long long>(ops),
      static_cast<int>(conn.sequencer().state()),
      static_cast<unsigned long long>(conn.sequencer().last_update_id()),
      static_cast<unsigned long long>(k.snapshots_applied),
      static_cast<unsigned long long>(k.diffs_applied),
      static_cast<unsigned long long>(k.stale_dropped),
      static_cast<unsigned long long>(k.resyncs),
      static_cast<unsigned long long>(k.malformed),
      static_cast<unsigned long long>(k.resync_exhausted),
      static_cast<unsigned long long>(conn.frames_rejected()));
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "sim") == 0) {
    if (argc < 8) {
      std::fprintf(stderr,
                   "usage: %s sim <seed> <ops> <log> <trace> <final> <raw>\n",
                   argv[0]);
      return 2;
    }
    return run_sim(std::strtoull(argv[2], nullptr, 10),
                    std::strtoull(argv[3], nullptr, 10), argv[4], argv[5],
                    argv[6], argv[7]);
  }
  return run_sim(42, 50000, "/tmp/aegis_bin_prop.log", "/tmp/aegis_bin_prop.trace",
                  "/tmp/aegis_bin_prop.final", "/tmp/aegis_bin_prop.raw");
}
