#pragma once

// M3 LIVE — Binance Spot connector (docs/M3_LIVE_DESIGN.md, FROZEN).
// The deterministic surface between the venue shells (WebSocket + REST,
// implemented on trading hardware) and the M3 core (DiffSequencer).
// The connector translates and logs; it NEVER sequences (design §1.1).

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "aegis/feedlog.hpp"
#include "aegis/l2book.hpp"
#include "aegis/sync.hpp"

namespace aegis {

// ------------------------------------------------------------ JSON subset
// Strict, minimal, allocation-simple parser for the known Binance message
// shapes. Numbers are NON-NEGATIVE INTEGERS ONLY (design §1.6): fraction,
// exponent or minus sign in a number is a parse error. Depth-capped.
struct JsonValue {
  enum class Type : std::uint8_t { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  bool bool_v = false;
  std::uint64_t num_v = 0;
  std::string str_v;
  std::vector<JsonValue> arr;
  std::vector<std::pair<std::string, JsonValue>> obj;
};

// Returns false and fills `err` on any syntax error, trailing garbage,
// depth > 64, or non-integer number. Duplicate keys: first occurrence wins.
bool json_parse(std::string_view text, JsonValue* out, std::string* err);

// ------------------------------------------------- Binance message parsing

struct BinanceConfig {
  std::string symbol;      // venue case, e.g. "BTCUSDT"
  int price_scale = 2;     // decimal places in a venue price string
  int qty_scale = 3;       // decimal places in a venue quantity string
};

enum class BinanceFrameError : std::uint8_t {
  Ok = 0,
  BadJson = 1,        // not parseable as (the subset of) JSON
  NotDepthUpdate = 2,  // missing/incorrect "e" field
  WrongSymbol = 3,    // "s" missing or different from cfg.symbol
  MissingField = 4,   // U/u/E/b/a missing or wrong JSON type
  BadLevel = 5,       // b/a element not a [string,string] pair, or a
                      // price/qty string rejected by parse_decimal_scaled
};

struct BinanceDepthEvent {
  std::uint64_t E = 0;  // venue event time — sidecar only, never canonical
  std::uint64_t U = 0;
  std::uint64_t u = 0;
  std::vector<L2Level> bids;
  std::vector<L2Level> asks;
};

// All-or-nothing (design §1.4): any defect rejects the whole frame.
// Syntax only — semantic validation (min price, level sanity) stays in
// L2Book through the sequencer, so real frames with bad levels are
// logged with their real data and take the frozen malformed path.
BinanceFrameError parse_depth_message(std::string_view raw,
                                      const BinanceConfig& cfg,
                                      BinanceDepthEvent* out);

// REST snapshot body: {"lastUpdateId":N,"bids":[[..]..],"asks":[..]}.
bool parse_snapshot_body(std::string_view raw, const BinanceConfig& cfg,
                         FeedSnapshot* out, std::string* err);

// ------------------------------------------------------------- connector

class BinanceConnector {
 public:
  struct Options {
    std::string log_path;      // canonical S/D/B/A arrival-order log (required)
    std::string trace_path;    // per-event V trace (required)
    std::string final_path;    // F final state written by finalize() (required)
    std::string raw_path;       // raw venue frames, verbatim (optional)
    std::string sidecar_path;  // latency sidecar (optional, live-only)
  };

  BinanceConnector(const BinanceConfig& cfg, L2Book& book,
                   SnapshotSource* rest, const Options& opt);

  // Drive order is frozen: connect before any message (design §1.2).
  // First call fetches + applies the snapshot (S record, V line 1).
  // Later calls (reconnects) take no sequencer action (design §1.3).
  void on_ws_connected();

  // Sidecar only; the sequencer is untouched (design §1.3).
  void on_ws_disconnected();

  // One WebSocket text frame. Rejected frames are encoded as the frozen
  // sentinel diff U=1,u=0 (design §1.4).
  void on_ws_message(std::string_view raw);

  // Final anchor: force_resync (the second-REST-snapshot anchor in live
  // mode, G4), the closing V line, and the F final-state file.
  void finalize();

  // Flush the canonical log/trace/raw/sidecar buffers to disk (live ops
  // call this periodically and before any external reader looks at the
  // artifacts; tests call it before reading).
  void flush_artifacts();

  const DiffSequencer& sequencer() const { return seq_; }
  std::uint64_t frames_rejected() const { return rejected_; }
  bool artifacts_ok() const;

 private:
  struct LoggingSource : SnapshotSource {
    LoggingSource(SnapshotSource& inner, CanonicalLogWriter& log)
        : inner(inner), log(log) {}
    SnapshotSource& inner;
    CanonicalLogWriter& log;
    FeedSnapshot fetch_snapshot() override {
      const FeedSnapshot s = inner.fetch_snapshot();
      log.snapshot(s);  // arrival order: interior fetches interleave with D
      return s;
    }
  };

  BinanceConfig cfg_;
  L2Book& book_;
  CanonicalLogWriter log_;
  TraceWriter trace_;
  std::FILE* raw_ = nullptr;
  std::FILE* sidecar_ = nullptr;
  std::string final_path_;
  LoggingSource source_;
  DiffSequencer seq_;
  std::uint64_t rejected_ = 0;
  bool started_ = false;
};

}  // namespace aegis
