# T3 Baseline Audit — Repository State and T2 Integration Boundary

**Status: COMPLETE (2026-12-01).** Executed before any T3 code, per the
T3 mission Part 0. Every claim below was re-verified directly against
the repository at audit time; none relies on the T2 milestone report
alone.

## 1. Repository state (verified)

| Item | Verified value | Evidence |
| --- | --- | --- |
| Current branch | `main` | `git log --oneline -3` |
| HEAD commit | `eca508d` "M4 T2 Binance aggTrade adapter …" | same |
| Parent of `eca508d` | `d3f3691` (T1 independent review) | `git log --format="%H %P" -1 eca508d` |
| Working tree | clean (no staged, modified, or untracked entries) | `git status --short` |
| Clean Release build | 0 errors, 0 warnings (fresh `build-t3base`, `-Wall -Wextra -Wpedantic`) | build log |
| Full CTest | 25/25 passed, 0 failed | `ctest` on `build-t3base` |
| Remote | none configured — nothing pushed | git remote -v (empty) |

The reported T2 baseline is accurate. T3 proceeds from `eca508d`.

## 2. Documents inspected

* `docs/M4_EVENT_MODEL.md` (v1.0) — the T3 governing contract: §3 clocks,
  §4 scheduler + INV-1, §5 latency models, §6 ordering key, §7 worked
  example, §8 overflow/replay, §9 test specification.
* `docs/M4_IMPLEMENTATION_PLAN.md` — T3 scope: total-order queue, INV-1
  machinery, fixed/empirical/joint latency draws, schedule serialization,
  U/P/N tests from EVENT_MODEL §9.
* `docs/M4_T1_INDEPENDENT_REVIEW.md` — §10 verdict: "EVENT_MODEL §§4–6
  (INV-1, total order, tie ranks) unchanged by this review"; T3 may
  proceed; the six adversarial timelines of review §7 resolve cleanly
  under EVENT_MODEL v1.0.
* `docs/M4_DESIGN.md`, `docs/M4_ACCEPTANCE.md`, `docs/M4_EXECUTION_ACCOUNTING.md`,
  `docs/M4_RISK_REGISTER.md`, `docs/PROJECT_STATUS.md` (§15),
  `docs/T2_VALIDATION.md`, `docs/T2_PROTOCOL_NOTE.md`.
* Source: `include/aegis/trade.hpp`, `src/trade.cpp`, `src/t2_driver.cpp`,
  `tests/aggtrade_unit_tests.cpp`, `tests/aggtrade_recovery_tests.cpp`,
  `tests/trade_ledger_validator.py`, `CMakeLists.txt`, `tests/test_harness.hpp`,
  `include/aegis/result.hpp`.

## 3. T2 integration-boundary audit

Question-by-question, with file evidence. **No T2 defect blocks T3.**

### 3.1 Are T2 canonical trade records deterministic?
**Yes.** `TradeEvent` (`include/aegis/trade.hpp:36-50`) is pure integer
data — `a/p/q/f/l` ids and quantities, venue `T`/`E` in ms, `m` flag,
`from_ws` source bit. The canonical `T` record and `W` trace are derived
solely from these fields and the ordered event feed; the sequencer header
states state and counters "depend ONLY on the ordered event feed and the
ordered page results — never on wall-clock receive times" (trade.hpp
:167-168). Identical venue replay is byte-identical (verified in T2 by the
independent Python ledger, L1–L9).

### 3.2 Are local receive timestamps outside canonical records?
**Yes.** Header contract, lines 11-15: local receive time is "sidecar
only, NEVER canonical, so identical exchange-event replay is
byte-identical." The driver writes receive-time diagnostics to a separate
sidecar, not to `T`/`W` records.

### 3.3 Does T2 expose sufficient event information for a scheduler
without modifying its canonical format? **Yes.** A scheduler needs a
simulation timestamp, an event class, and a payload reference. `TradeEvent`
carries venue `T`/`E` (ms), the id `a` (sequencing key), price/qty/aggressor
— everything the T6 replay layer needs to map venue chronology onto
`sim_ns` and enqueue `market_data` events. T3's scheduler accepts events
through its own typed API; no `T`-format change is required or made.

### 3.4 Are driver and adapter responsibilities clearly separated?
**Yes.** `TradeAdapter` (parse → sequence → canonical log, transport-free,
constructed with injected `TradeGapSource`) is distinct from
`t2_driver.cpp` (owns `g4::WsShell`/`g4::RestShell`, argument parsing,
artifact paths, sidecar wiring). The adapter is testable without network;
the unit and recovery test binaries do exactly that.

### 3.5 Can the scheduler consume parsed events without owning the
WebSocket or REST transport? **Yes.** `TradeAdapter::on_frame`-style entry
points take already-received parsed frames via the sink/gap-source seams;
the T3 scheduler is a passive data structure (enqueue/execute API) with no
transport dependency in either direction.

### 3.6 Are there concurrency assumptions that could affect event
submission? **No.** `TradeSequencer` is documented "Single-threaded by
 design" (trade.hpp:149); WS callbacks arrive on the caller's thread with
no locks. T3 likewise specifies a single-threaded scheduler. Offline
replay (the T3 use case) feeds events from one thread; a future
multi-producer extension is an explicit documented limitation
(T3_DESIGN §7), not a silent assumption.

### 3.7 Could T2's recovery behavior introduce duplicate or out-of-order
simulation inputs? **No.** Sequencer rules (trade.hpp:152-166): `id < next`
is a counted duplicate — dropped, never re-emitted; backfill emits
`[next, trigger)` strictly ascending before accepting the trigger;
overshoot rows (`id >= trigger`) are dropped and counted; any venue id
hole, fetch failure, or page-budget exhaustion fail-closes the sequencer
to `Invalid` (events dropped and counted, never reordered or invented).
The sink therefore receives a strictly id-ordered, exactly-once stream.

### 3.8 Limitations carried into T3 (not defects)

* T2 live gap-recovery never fired in the smoke run (verified by tests
  only) — irrelevant to T3, which is offline.
* Cross-stream (depth vs aggTrade) alignment keeps the T1 documented
  same-ms ambiguity: independent sequence spaces, no shared venue id.
  T3 must NOT fabricate a total order between the two streams;
  EVENT_MODEL §2/§3 already forbids this (venue chronology maps to book
  state per stream; `sim_ns` ordering is a replay-layer decision, deferred
  to T6 with the mapping provenance recorded). T3 takes simulation
timestamps as given inputs.
* `E == 0` is the documented sentinel for REST-sourced rows (venue does
  not provide E) — the T6 mapping must treat it accordingly. Noted;
  not a T3 problem.

## 4. T3 boundary decision

**Proceed.** No frozen-contract modification, no Change Request required.
T3 consumes nothing from T2 at compile time; the integration point is the
future T6 replay layer, which will map parsed `TradeEvent` (and M3 depth
records) into scheduler events. T3 stays in new files
(`include/aegis/sched.hpp`, `src/sched.cpp`, `include/aegis/latency.hpp`,
`src/latency.cpp`, new tests/fixtures/validator) plus additive CMake and
documentation changes. The frozen S/D/B/A/V/F and T formats, M1–M3, G4,
and T2 sources are untouched.

— End of T3_BASELINE_AUDIT.md.
