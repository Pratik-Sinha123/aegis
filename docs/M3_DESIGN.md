# AEGIS M3 — Binance L2 Adapter: Corrected Design (v1.2, frozen)

This document records the **corrections** applied to the v1.2 M3 draft before
implementation, then the corrected design. Any change to the items marked
FROZEN requires a formal change request.

## 1. Corrections to the M3 draft

The draft plan (Nov 28 2026) contained contract regressions against SPEC v1.2
and the verified M1/M2 code. All were corrected before build:

| # | Draft said | Corrected to | Why it matters |
| --- | --- | --- | --- |
| 1 | Identity `Q_sub = Q_filled + Q_cancelled + Q_remaining` | **Four-term**: `Q_sub = Q_filled + Q_cancelled + Q_stp_cancelled + Q_remaining` | The draft silently dropped the STP bucket. M2 asserts the 4-term identity on every path; the 3-term form is falsified by the existing 28 unit tests (STP paths move lots between buckets). |
| 2 | STP policies CancelOldest / CancelNewest / CancelBoth / NoReport | **Allow / CancelAggressor / CancelResting / CancelBoth** | Implemented + verified policy set. Oldest/Newest are queue-priority policies from venue docs; they are not what M2 built. |
| 3 | M1 "consumes Binance diffDepth events… reconstructs the LOB at microsecond scale" | M1 is the **synthetic-L3 resting-order store** (submit/cancel/fill/STP, lifecycle accounting). It never touched Binance. The Binance feed is M3 — not built until now. No latency claims exist for M1 (never measured). | Contract documents must describe completed work exactly; "microsecond scale" was an unmeasured claim. |
| 4 | "Three-mode fill model = normal / IOC / FOK" | **FillModel modes A/B/C**: Optimistic (fill at touch), Conservative (trade-through 1 level), Pessimistic (N trade-throughs). IOC/FOK are **time-in-force**, implemented in M2. GTC partial fills exist (unit-tested); "partials only under IOC" is false. | The 3-mode fill model exists because L2 has **no queue positions** — passive fills must be simulated, and the draft's definition would have deleted that safeguard entirely. |
| 5 | "Treat every non-zero quantity as a single virtual order" in the M1 OrderBook | **Separate L2Book** (price → qty map + lastUpdateId + sync state machine). The synthetic-L3 store is for OUR simulated orders only. | Conflates venue state with our orders; the four-term identity applies to our orders, not venue levels. M4 matches our orders against the venue book — two books by design. |
| 6 | "final book matches Binance's actual book levels exactly" (verification undefined) | Verify against a **second REST snapshot**: fetch snapshot S2, roll the diff stream forward to S2.lastUpdateId, then compare exactly. | "Actual book at the same moment" is a time-of-check race; the anchored comparison is exact and reproducible. |
| 7 | "deterministic and timestamped" log entries | Event logs contain **no wall-clock data**; latency goes to a separate sidecar. | Golden files must be byte-identical across hardware; timestamps break replay determinism (frozen M1 lesson). |
| 8 | "no separate trade stream is required" | True for book-sync only; the **aggTrade stream is required for FillModel B/C and the adverse-selection metric** (M4). | Design the subscription now so M4 doesn't re-architect the adapter. |

Everything else in the draft was sound and is adopted: sync rule `U ≤ L+1 ≤ u`,
drop `u ≤ L`, continuity `U == prev_u + 1`, fail-closed resync, replay mode,
dual reconciliation, negative controls, no latency promises.

## 2. Scope split (what is in this repo vs. the live connector)

M3 is split into the **deterministic core** (in this repo, fully tested here)
and the **live I/O layer** (thin, runs on a machine with Binance egress):

* Core (here, now): `L2Book`, `DiffSequencer`, decimal→integer parsing,
  canonical logging, replay, dual reconciliation, fixtures, tests.
* Live layer (later, on trading hardware): WebSocket client thread
  (`<symbol>@depth@100ms`), REST snapshot fetch (`GET /api/v3/depth?limit=1000`)
  behind the `SnapshotSource` interface, JSON→core event translation.
  Boost.Beast / libcurl / RapidJSON are live-layer concerns only — the core
  must stay dependency-free and deterministic.

Rationale: the sync algorithm — where every correctness risk lives — is pure
and fully verifiable with seeded simulation + replay + an independent Python
reimplementation. The socket layer is I/O plumbing with its own (separate)
resilience testing on real hardware.

## 3. Sync state machine (FROZEN, mirrors Binance spot docs)

States: `Syncing` (snapshot applied, awaiting covering event), `Synced`,
`Invalid` (fail-closed; fetch failed or not started).

Per event `(U, u, bids, asks)` with `L` = last snapshot id / last applied `u`:

1. `u < U` → malformed → count, **resync**.
2. Syncing: `u ≤ L` → stale, drop (count). Else if `U ≤ L+1` (then `u ≥ L+1`
   automatically since `u > L`) → **apply**, `L = u`, state Synced.
   Else (`U > L+1`) → coverage gap → **resync**, then re-evaluate this event
   against the new snapshot.
3. Synced: `U ≤ L` → duplicate/delayed, drop. `U == L+1` → apply, `L = u`.
   `U > L+1` → gap → **resync**, re-evaluate event.
4. Resync = fetch snapshot → atomic-apply → `L = new lastUpdateId`, state
   Syncing. The triggering event is then re-evaluated against the fresh
   snapshot; if it still cannot be applied it is dropped and counted
   (`resync_exhausted`), state stays Syncing.
5. `book_valid()` = state ≠ Invalid; `live()` = state == Synced. Strategies
   may read a Syncing book (exact venue state as of L) but never an Invalid one.

Level application (both C++ and Python implement identically):

* Snapshot: atomic replace of the whole book; `qty > 0` required.
* Diff: absolute quantity per level; `qty == 0` erases (idempotent);
  duplicate price in one event → last occurrence wins.
* Validation is atomic: the entire event validates before any mutation; a
  bad level makes the event malformed → resync, book untouched.

## 4. Canonical log + trace formats (no timestamps — FROZEN)

Arrival order, tab-separated, integer-only:

```
S	<L>	<nbids>	<nasks>      # snapshot (initial or resync fetch)
B	<price>	<qty>            # level line (bids)
A	<price>	<qty>            # level line (asks)
D	<U>	<u>	<nbids>	<nasks>  # diff event (even if later dropped)
```

`S` lines are consumed **only** by fetches (initial `start()` and resyncs);
they interleave with `D` lines exactly where they occurred. Per-processed-event
trace line (compared 1:1 against the independent Python model):

```
V	<line>	<state>	<L>	<snaps>	<diffs>	<stale>	<resyncs>	<malformed>	<exhausted>	<bpxq>	<apxq>	<nb>	<na>
```

Final state: `F\t…` header + canonical level dump (bids desc, asks asc).
Checksums are `Σ price×qty` per side with uint64 wraparound (exact in both
languages); the final compare is level-exact.

## 5. Determinism, replay, reconciliation

* Replay mode: a `SnapshotSource` that returns `S` lines from the log at
  fetch points; replaying a log reproduces the original trace byte-for-byte.
* A committed fixture (seed 777, 20k ops) replays in CI against its trace.
* Python ledger (`python/independent_l2_ledger.py`): dict-based L2Book +
  sequencer re-implementation, replays the log, and asserts **every** V line
  (state, L, all counters, checksums) and the final level-exact state.
* Negative control: a single tampered quantity in the log must fail.

## 6. Threading (live layer only)

Dedicated WS thread → hand-off to the single-threaded event loop that owns
the sequencer (single-writer core, no locks in the core). Buffering between
the snapshot REST call and the WS stream is a live-layer concern; the core
sees only sequential `on_diff` calls (the synchronous fetch inside a gap
event is ordered by construction).

## 7. Acceptance mapping ("done" gates → evidence)

1. Sync rule compliance → unit tests: exact-cover, spanning, stale-drop,
   gap, duplicate, malformed, resync-then-reprocess, exhausted-resync.
2. Exact reconstruction → property tests: ground-truth book vs. sequencer
   book (exact level compare after final forced resync), structural
   invariants every op; Python ledger exact per-event compare.
3. Deterministic logs → same-seed runs byte-identical; replay of committed
   fixture byte-identical; no timing data in any event/golden file.
4. Dual reconciliation → ledger over multi-seed logs; negative control.
5. Resilience → property driver injects stale dups, event gaps, malformed
   events; engine always resyncs, never uses a corrupt book.
6. Clean testing → ASan/UBSan clean; g++ `-Wall -Wextra -Wpedantic` clean.
7. Documentation & controls → this file; counters (drops, resyncs, malformed,
   exhausted) are logged for month-end review.

Latency/throughput numbers are reported, not promised (SPEC v1.2).

## 8. M4 dependencies captured now

* aggTrade subscription (fill models B/C, adverse-selection metric).
* Venue L2Book vs. our-order synthetic L3 book stay separate; the execution
  simulator matches OUR orders against the VENUE book.
* Decimal parsing: venue strings ("43250.15") → integer ticks/lots with
  overflow + malformed-digit guards, no floating point anywhere.
