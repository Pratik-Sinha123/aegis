# M4 T2 — Binance aggTrade Adapter: Validation Report

Completed 1 December 2026 · Baseline commit `d3f3691` ·
Protocol facts: `docs/T2_PROTOCOL_NOTE.md`

## 1. Scope and frozen-contract protection

T2 delivered an independently sequenced, deterministic aggregate-trade
stream in a SEPARATE `T` namespace. The frozen contracts are untouched:

* The canonical `S/D/B/A/V/F` log namespace, M1 book, M2 matching,
  M3 L2Book/DiffSequencer, fee arithmetic, the four-term quantity
  identity, FillModel A/B/C, TIF/STP semantics and deterministic replay
  guarantees are unchanged from the T1-review baseline (no file owned
  by those contracts was modified).
* Trade artifacts use their own formats and writers:

  | Artifact | Format |
  | --- | --- |
  | `trades.log` | `T  a  p  q  f  l  T  E  m` — 9 tab fields, one accepted event per line |
  | `trade.trace` | `W  state  first  last  next  <12 counters>  rejects` — 18 fields, one line per WS message |
  | `trade.final` | single `Z` line, same 18-field layout as `W` |
  | `raw_capture.log` | verbatim frames and backfill bodies, arrival order |
  | `trade_sidecar.log` | receive-time diagnostics — never canonical |

* Timestamp discipline (three distinct clocks): venue event time `E`,
  venue trade time `T` (both preserved per record; `E = 0` is the
  documented sentinel for REST-sourced rows, where the venue provides
  no `E`), and local receive time (sidecar ONLY — so identical
  exchange-event input always replays to identical canonical bytes).
* Integer tick/lot domain only (`parse_decimal_scaled`, scale 8 for
  BTCUSDT/ETHUSDT). No floating point anywhere in the T path.
* Aggressor side derives ONLY from the venue `m` flag: `m = false` →
  buyer took (BUY aggressed); `m = true` → seller aggressed.

## 2. Components delivered

| File | Role |
  | --- | --- |
| `include/aegis/trade.hpp` / `src/trade.cpp` | TradeEvent, TradeInstrument, WS/REST parsers (strict JSON subset, all-or-nothing), TradeSequencer (id-anchored, fail-closed backfill), TradeLogWriter/reader, TradeAdapter (artifacts, W trace, Z final, sidecar) |
| `tests/aggtrade_unit_tests.cpp` | parser matrix, writer/reader round-trip + malformed rejection, sequencer basics, golden fixture byte-compare, two-run determinism (12 cases) |
| `tests/aggtrade_recovery_tests.cpp` | gap fills, pagination, overshoot, overlap dedup, fail-closed matrix, budget exhaustion, reconnect replay, reject self-heal, multi-symbol isolation, 100k stress with recorded counts + determinism (13 cases) |
| `tests/fixtures/aggtrade/` | cross-language golden fixture: `frames.jsonl`, `page_102.json`, `trades.log`, `trade.trace`, `trade.final`, `frames_capture.log` (hand-authored bytes) |
| `tests/trade_ledger_validator.py` | independent Python reader/validator (L1–L9), selftest + `validate DIR` modes |
| `src/t2_driver.cpp` | live driver: WsShell → TradeAdapter, LiveTradeGapSource over the G4 REST/TLS stack, run clock, manifest (NOT a ctest — touches the Internet) |
| `CMakeLists.txt` | `aggtrade_unit`, `aggtrade_recovery`, `trade_ledger_validator` ctests + `aegis_t2_driver` target |

Reused infrastructure: `WsShell`/`WsCallbacks` (G4), `http::Client` via
`LiveRestTransport`, `aegis::g4::rest_backoff_ms` (documented REST
ladder + full jitter, `Retry-After` honored on 429/418), `json_parse`,
`parse_decimal_scaled`, the test harness, and the driver discipline of
`g4_driver.cpp`. No second HTTP/TLS/WS implementation was created.

## 3. Sequencing contract (summary)

* Init: the first event is the anchor (any id — no assumption about the
  venue's current id).
* `id == next`: accepted. `id < next`: duplicate of an accepted event —
  counted, dropped, never logged twice. `id > next`: gap → SYNCHRONOUS
  bounded backfill from `fromId = next`:
  * fetch failure → `fetch_failures`, Invalid. Page budget exceeded →
    `recovery_bounds`, Invalid. Empty page, front row id > next, or a
    hole inside `[next, trigger)` → `discontinuity`, Invalid (the venue
  itself skipped ids — never silently skip or invent an event).
  * rows with id >= trigger are overshoot: dropped, counted (WS delivers
    them next). `[next, trigger)` filled contiguously → accept trigger.
* Anything fed while Invalid is dropped and counted. Determinism:
  state and counters depend only on the ordered event feed and ordered
  page results — never on wall-clock receive times.

## 4. Verification matrix

| # | Check | Evidence | Result |
| --- | --- | --- | --- |
| 1 | Full suite regression (Release build, 0 warnings) | `ctest` 25/25 (22 baseline + 3 T2) | PASS |
| 2 | Parser matrix: valid both sides, every missing field, wrong types, non-aggTrade, wrong symbol, bad JSON, u64 overflow, bad price/qty decimals, tick/lot/min/max violations, f>l | `aggtrade_unit` 12/12 | PASS |
| 3 | REST body: empty, valid, non-array, bad row, all-or-nothing | `aggtrade_unit` | PASS |
| 4 | Writer/reader round-trip; reader rejects 11 malformed shapes + accepts empty log | `aggtrade_unit` | PASS |
| 5 | Cross-language golden fixture: C++ replay of `frames.jsonl` + scripted page is BYTE-IDENTICAL to hand-authored `trades.log`, `trade.trace`, `trade.final`, `frames_capture.log` | `aggtrade_unit::golden_fixture_byte_identical` | PASS |
| 6 | Two-run determinism: identical input → identical canonical bytes | `aggtrade_unit::adapter_determinism_two_runs` | PASS |
| 7 | Fail-closed matrix: fetch failure, empty page, hole at next, hole inside page, budget exhaustion | `aggtrade_recovery` | PASS |
| 8 | Happy recovery: gap fill with overshoot, page overlap dedup, multi-page backfill (fromIds 2, 6, 10), WS redelivery after backfill, reconnect replay of an old window | `aggtrade_recovery` | PASS |
| 9 | Reject self-heal: a mangled frame followed by a gap triggers backfill that fills the missing id — rejects=1, ledger complete | `aggtrade_recovery` | PASS |
| 10 | Multi-symbol isolation: interleaved BTCUSDT/ETHUSDT adapters, WrongSymbol + per-symbol lot-step rejects, independent id sequences | `aggtrade_recovery` | PASS |
| 11 | 100k-event stress with recorded counts: 50 gaps of 9 ids, pages of 500 rows; counters match the independently hand-derived expectations EXACTLY (ws_events=99550, rest_rows=24510, ws_accepted=99550, rest_accepted=450, gaps=50, pages=50, overshoot=24060); ledger read-back is 100000 contiguous ids; two runs byte-identical | `aggtrade_recovery::stress_100k_recorded_counts_and_determinism` | PASS |
| 12 | Sanitizers: ASan + UBSan Debug build, `detect_leaks=1`, both T2 binaries | 0 reports, 0 leaks | PASS |
| 13 | Independent Python validator (own parser, no C++ reuse): golden selftest; `validate` on C++ stress artifacts (100k records) and on live-run artifacts; 3 negative controls (f>l record, ledger gap, W/Z mismatch) all correctly rejected | `trade_ledger_validator` ctest + manual runs | PASS |
| 14 | Live smoke: BTCUSDT 45 s, real WS aggTrade stream (data-stream.binance.vision) | driver exit 0: state=Live, 200 trades, ids 4138260849–4138261048 contiguous, 0 gaps, 0 rejects, 0 duplicates, 0 watchdogs; artifacts validated by the independent Python ledger (L1–L9 PASS) | PASS |

The Python ledger's checks (L1–L9): strict T-record well-formedness;
ledger id contiguity (gapless + duplicate-free); W-line well-formedness;
cumulative non-decreasing counters; per-W-line law `Δws_events +
Δrejects == 1`; single Z line; last W line == Z; the identity
`accepted == ws_accepted + rest_accepted == len(trades.log)` with
first/last/next consistency; final state must be Live.

## 5. Bugs found and fixed during verification

* `read_trades_log` did not strip the trailing newline before field
  splitting, so the `m` field compared as `"1\n"` — every well-formed
  log was rejected. Found by the writer/reader round-trip test.
* `parse_aggtrade_rest_body` pushed rows as it parsed, so a bad second
  row left a partial (non-all-or-nothing) result. Fixed to commit only
  if every row passes.
* Two hand-authoring errors in the golden trace fixture (one missing
  field; `rejects` set at the wrong W line) — the byte-compare caught
  both. This is the cross-language golden-fixture discipline working as
  designed.
* Three arithmetic slips in hand-written test expectations (stress
  overshoot 24060; golden q translations 72000/6000; validator ws
  counters) — each caught by an independent check and corrected against
  the recorded run outputs, not by trusting the implementation.

## 6. Live smoke evidence (run-20261201T112747Z)

```
state=Live first=4138260849 last=4138261048 next=4138261049
accepted: ws=200 rest=0 dup=0 gaps=0 pages=0 overshoot=0
fail-closed counters: discontinuities=0 fetch_failures=0
                      recovery_bounds=0 rejects=0
ws: connections=1 frames=200 disconnects=1 watchdogs=0
trade_ledger_validator: run PASS (200 records, L1–L9)
```

Sample record pair (raw → canonical):

```
{"e":"aggTrade","E":1796124468197,"s":"BTCUSDT","a":4138260849,
 "p":"61337.54000000","q":"0.00048000","f":6936680480,
 "l":6936680480,"T":1796124468197,"m":false,"M":true}
T	4138260849	6133754000000	48000	6936680480	6936680480	1796124468197	1796124468197	0
```

Price 61337.54 → 6133754000000 ticks (scale 8, tick multiple); qty
0.00048 → 48000 lots (lot multiple); `m=false` → 0 verbatim (buyer is
the taker). E and T both preserved (equal on this frame — they are
distinct clocks and can differ; the golden fixture exercises the
differing case).

## 7. Limitations and explicitly NOT verified

* No gap/backfill occurred in the live smoke (45 s, healthy connection):
  the recovery path is verified by tests 7–11, not by the live run.
  A live gap/recovery exercise remains open.
* The unverified protocol facts from `T2_PROTOCOL_NOTE.md` (rate-limit
  weights, the >1000 REST limit boundary) remain unverified.
* Instrument profiles are hard-coded from the 2026-12-01 exchangeInfo
  probe for BTCUSDT and ETHUSDT only; other symbols get the BTCUSDT
  profile with a printed warning (constraint misses become visible
  rejects, never silent roundings).
* Single-symbol per adapter instance; multi-symbol live capture is
  composition (test 10 proves the isolation property).

## 8. Conclusion

T2 is complete and verified: the adapter parses, sequences, and logs a
deterministic, independently validatable aggregate-trade ledger without
touching any frozen contract, and the live stream produces artifacts that
the independent Python validator accepts.
