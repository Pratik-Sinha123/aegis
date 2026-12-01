#pragma once

// M4 T2 — Binance aggregate-trade ingestion (docs/T2_PROTOCOL_NOTE.md,
// M4_DATA_REQUIREMENTS.md §5). A SEPARATE `T` namespace: nothing here
// touches the frozen S/D/B/A/V/F canonical feed log or the M1–M3
// contracts. The adapter parses, sequences by aggregate-trade id, logs
// canonical T records and a W trace, and fail-closes on any id
// discontinuity or unprovable recovery. Integer tick/lot domain only,
// no floating point anywhere (parse_decimal_scaled, verified scales).
//
// Timestamp discipline (T1-review §10): three distinct clocks — venue
// event time E, venue trade time T (both preserved per record; E = 0 is
// the documented sentinel for REST-sourced rows, where the venue does
// not provide E) and our local receive time (sidecar only, NEVER
// canonical, so identical exchange-event replay is byte-identical).

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "aegis/binance.hpp"
#include "aegis/types.hpp"

namespace aegis {

// --------------------------------------------------------------- events

// Aggressor side, derived ONLY from the venue `m` ("buyer is maker")
// flag — never from a tick rule or price movement:
//   m == false → the buyer was the taker → BUY aggressed.
//   m == true  → the buyer was the maker → SELL aggressed.
// Both values observed live (T2_PROTOCOL_NOTE.md).
enum class AggressorSide : std::uint8_t { Buy = 0, Sell = 1 };

struct TradeEvent {
  std::uint64_t a = 0;   // aggregate trade id — the per-symbol sequence key
  PriceTicks p = 0;      // price, integer ticks (cfg.price_scale decimals)
  QuantityLots q = 0;    // total aggregated quantity, integer lots
  std::uint64_t f = 0;   // first underlying trade id covered
  std::uint64_t l = 0;   // last underlying trade id covered (f <= l)
  std::uint64_t T = 0;   // venue TRADE time, ms
  std::uint64_t E = 0;   // venue EVENT time, ms; 0 = unavailable (REST row)
  bool m = false;        // venue flag verbatim: "buyer is maker"
  bool from_ws = true;   // capture source (WS stream vs REST backfill page)

  AggressorSide aggressor() const { return m ? AggressorSide::Sell
                                              : AggressorSide::Buy; }
  bool operator==(const TradeEvent&) const = default;
};

// Instrument numeric constraints, in the SAME scaled-integer units as
// TradeEvent (price_scale/qty_scale decimals). Live-verified values for
// the initial symbols (exchangeInfo probe 2026-12-01, scale 8):
//   BTCUSDT: tick 1e6, step 1e3,  ETHUSDT: tick 1e6, step 1e4;
//   min price 1e6 ticks, max price 1e14 ticks, min qty = step, max qty 9e11.
struct TradeInstrument {
  PriceTicks tick_size = 1;            // price must be a multiple
  QuantityLots lot_step = 1;           // qty must be a multiple
  PriceTicks min_price = 1;            // inclusive
  PriceTicks max_price = (1LL << 62);  // inclusive
  QuantityLots min_qty = 1;            // inclusive
  QuantityLots max_qty = (1LL << 62);  // inclusive
};

// ------------------------------------------------------------------ parse

enum class TradeFrameError : std::uint8_t {
  Ok = 0,
  BadJson = 1,       // not parseable in the strict subset, or number overflow
  NotAggTrade = 2,   // missing/incorrect "e" field (WS only)
  WrongSymbol = 3,   // "s" missing or != cfg.symbol (WS only)
  MissingField = 4,  // a/p/q/f/l/T/E/m missing or wrong JSON type
  BadPrice = 5,      // price rejected by parse_decimal_scaled, < min,
                     // > max, or not a tick multiple
  BadQty = 6,        // qty rejected, < min, > max, not a lot multiple
  BadRange = 7,      // f > l
};

const char* trade_frame_error_name(TradeFrameError e);

// One WS aggTrade frame, all-or-nothing (the same discipline as
// parse_depth_message, design §1.4): any defect rejects the whole frame.
// E is REQUIRED (verified live). Numeric constraints applied at parse
// time — venue values that violate the instrument contract are rejected,
// never silently rounded.
TradeFrameError parse_aggtrade_ws_message(std::string_view raw,
                                         const BinanceConfig& cfg,
                                         const TradeInstrument& inst,
                                         TradeEvent* out);

// One REST aggTrades response body: a JSON array of rows
// {a,p,q,f,l,T,m[,M]} — the venue provides no E and no symbol on rows
// (symbol attribution is by the request path; verified live).
// All-or-nothing per row; a single bad row rejects the whole body.
TradeFrameError parse_aggtrade_rest_body(std::string_view raw,
                                         const BinanceConfig& cfg,
                                         const TradeInstrument& inst,
                                         std::vector<TradeEvent>* out);

// -------------------------------------------------------------- sequencer

// T-stream sequencing counters (mirrored by the independent Python
// ledger after every event). accepted == ws_accepted + rest_accepted;
// every id in [first_a, next) was accepted exactly once (the invariant
// that makes a < next unambiguously a duplicate).
struct TradeCounters {
  std::uint64_t ws_events = 0;         // WS events fed to on_trade
  std::uint64_t rest_rows = 0;         // backfill rows fed
  std::uint64_t ws_accepted = 0;       // accepted, WS-sourced
  std::uint64_t rest_accepted = 0;     // accepted, backfilled
  std::uint64_t duplicates = 0;        // id < next (already accepted once)
  std::uint64_t gaps_opened = 0;       // gap triggers (id > next)
  std::uint64_t gap_pages = 0;         // backfill pages fetched
  std::uint64_t overshoot_dropped = 0; // backfill rows with id >= trigger
  std::uint64_t discontinuities = 0;  // venue id holes → Invalid
  std::uint64_t fetch_failures = 0;    // backfill fetch failures → Invalid
  std::uint64_t recovery_bounds = 0;   // page budget exhausted → Invalid
  std::uint64_t invalid_dropped = 0;  // events dropped while Invalid
  bool operator==(const TradeCounters&) const = default;
};

enum class TradeSeqState : std::uint8_t {
  Init = 0,    // no event yet — the first event anchors the stream
  Live = 1,    // every id in [first_a, next) accepted exactly once
  Invalid = 2, // fail-closed: discontinuity, unprovable recovery, overflow
};

const char* trade_seq_state_name(TradeSeqState s);

// Receives every accepted event, in strict id order, exactly once.
class TradeSink {
 public:
  virtual ~TradeSink() = default;
  virtual void on_accepted(const TradeEvent& ev) = 0;
};

// Bounded, replayable backfill seam (the DiffSequencer/SnapshotSource
// pattern): fetch aggregate trades with id >= from_id, ascending, at
// most `limit` rows. Returns false on failure (the caller fail-closes);
// retries are the source's responsibility, invisible to sequencing.
class TradeGapSource {
 public:
  virtual ~TradeGapSource() = default;
  virtual bool fetch_from(std::uint64_t from_id, std::uint32_t limit,
                          std::vector<TradeEvent>* out) = 0;
};

// Per-symbol aggregate-trade sequencer. Single-threaded by design.
//
// Rules (documented in docs/T2_AGGTRADE_ADAPTER.md §4):
//   * Init:  first event accepted as the anchor (any id ≥ 1).
//   * id == next: accepted; next++.
//   * id <  next: duplicate of an accepted event (invariant above) —
//                counted, dropped, no second canonical record.
//   * id >  next: gap → synchronous bounded backfill from next:
//       - fetch(fromId=next) fails            → fetch_failures, Invalid.
//       - page budget (max_gap_pages) exceeded → recovery_bounds, Invalid.
//       - empty page while the trigger id exists → discontinuity, Invalid.
//       - first page row id > next, or a hole inside [next, trigger)
//         → the venue itself skipped ids — discontinuity, Invalid
//         (fail-closed: never silently skip or invent an event).
//       - rows with id >= trigger are overshoot: dropped, counted
//         (WS delivers them, or they are already accepted).
//       - [next, trigger) filled contiguously → accept the trigger, Live.
//   * Anything fed while Invalid is dropped and counted.
// Determinism: state and counters depend ONLY on the ordered event feed
// and the ordered page results — never on wall-clock receive times.
class TradeSequencer {
 public:
  struct Options {
    std::uint32_t page_limit = 500;    // rows requested per backfill page
    std::uint32_t max_gap_pages = 200; // total page budget per run
  };

  TradeSequencer(TradeSink* sink, TradeGapSource* gaps, Options opt);

  // One parsed event (WS or — during backfill — REST rows). May emit
  // many accepted events (backfill + trigger) through the sink.
  void on_trade(const TradeEvent& ev);

  TradeSeqState state() const { return state_; }
  std::uint64_t first_a() const { return first_a_; }
  std::uint64_t last_a() const { return last_a_; }
  std::uint64_t next_a() const { return next_; }
  const TradeCounters& counters() const { return counters_; }

 private:
  void accept_(const TradeEvent& ev);
  void recover_(const TradeEvent& trigger);

  TradeSink* sink_;
  TradeGapSource* gaps_;
  Options opt_;
  TradeSeqState state_ = TradeSeqState::Init;
  std::uint64_t first_a_ = 0;
  std::uint64_t last_a_ = 0;
  std::uint64_t next_ = 0;
  TradeCounters counters_;
};

// ------------------------------------------------------ canonical T log

// T record (one line, tab separated, exactly 9 fields):
//   T  a  p  q  f  l  T  E  m
// m is the venue flag verbatim (0/1); E = 0 marks a REST-sourced row
// (venue provides no E on REST rows — documented sentinel, T2 note).
class TradeLogWriter {
 public:
  explicit TradeLogWriter(const std::string& path);
  ~TradeLogWriter();
  TradeLogWriter(const TradeLogWriter&) = delete;
  TradeLogWriter& operator=(const TradeLogWriter&) = delete;

  bool ok() const { return f_ != nullptr; }
  std::uint64_t header_lines() const { return headers_; }
  void flush() { std::fflush(f_); }
  void trade(const TradeEvent& ev);

 private:
  std::FILE* f_ = nullptr;
  std::uint64_t headers_ = 0;
};

// Strict T-log reader (replay tooling; the Python ledger has its own).
bool read_trades_log(const std::string& path, std::vector<TradeEvent>* out,
                     std::string* err);

// ---------------------------------------------------------------- adapter

// The connector analog for the T namespace: parse → sequence → canonical
// artifacts. Like BinanceConnector it never sequences itself — the
// TradeSequencer owns ordering — and it is the ONLY writer of every
// artifact file (single-writer discipline; a second handle to the same
// artifact corrupts both streams).
class TradeAdapter : public TradeSink {
 public:
  struct Options {
    std::string log_path;     // canonical trades.log (required)
    std::string trace_path;   // per-event W trace (required)
    std::string final_path;   // Z final state written by finalize() (required)
    std::string raw_path;    // verbatim frames + backfill bodies, one per
                             // line, arrival order (optional)
    std::string sidecar_path; // receive-time diagnostics (optional)
    // Sequencer backfill knobs (TradeSequencer::Options defaults).
    std::uint32_t backfill_page_limit = 500;
    std::uint32_t max_backfill_pages = 200;
  };

  TradeAdapter(const BinanceConfig& cfg, const TradeInstrument& inst,
               TradeGapSource* gaps, const Options& opt);
  ~TradeAdapter();

  // Shell wiring (sidecar only; no sequencing action, design §1.3 analog).
  void on_ws_connected();
  void on_ws_disconnected();

  // One WS text frame: raw capture, parse (rejects counted, sidecarred,
  // NO T record — the next good frame's gap detection self-heals the id
  // space via backfill), sequencing, W trace after every call.
  void on_ws_message(std::string_view raw);

  // Records a successful backfill page verbatim into the raw capture and
  // sidecar, in arrival order, on the caller's (WS) thread — the single
  // writer path for REST bodies. The live gap source calls this.
  void note_backfill_page(std::uint64_t from_id, std::uint32_t limit,
                          std::string_view body);

  // Z final state + flush of every artifact.
  void finalize();
  void flush_artifacts();

  // TradeSink: canonical T record for every accepted event.
  void on_accepted(const TradeEvent& ev) override;

  const TradeSequencer& sequencer() const { return seq_; }
  std::uint64_t frames_rejected() const { return rejected_; }
  bool artifacts_ok() const;

 private:
  std::string w_line_() const;
  void sidecar_line_(const std::string& line);

  BinanceConfig cfg_;
  TradeInstrument inst_;
  TradeLogWriter log_;
  std::FILE* trace_ = nullptr;
  std::FILE* raw_ = nullptr;
  std::FILE* sidecar_ = nullptr;
  std::string final_path_;
  TradeSequencer seq_;
  std::uint64_t rejected_ = 0;
  std::uint64_t raw_lines_ = 0;
};

}  // namespace aegis
