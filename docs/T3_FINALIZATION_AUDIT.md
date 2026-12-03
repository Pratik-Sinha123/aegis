# T3 Finalization Audit — Scope Freeze + Critical Code Audit

**Date:** 2026-12-02 · **Mission:** T3 finalization (closure, not expansion)
**Branch:** `main` · **Starting commit:** `eca508d` (M4 T2 aggTrade adapter)
**Working tree at audit start:** `CMakeLists.txt` modified; all T3 files untracked (listed below); no remote configured (push impossible by construction).

## 1. Repository state (verified, not assumed)

* `git status`: only the T3 working set — modified `CMakeLists.txt`, untracked `docs/T3_{BASELINE_AUDIT,DESIGN,EVENT_ORDERING,LATENCY_MODEL}.md`, `include/aegis/{sched,latency}.hpp`, `src/{sched,latency}.cpp`, `tests/scheduler_{integration,stress}_tests.cpp`, `tests/scheduler_validator.py`, `tests/fixtures/sched/`.
* No frozen M1/M2/M3/G4/T2 source or canonical fixture is modified (verified via `git status`; the only tracked-file change is `CMakeLists.txt`, additive, diff inspected).

## 2. T3 artifact inventory (all verified present, full contents read)

| Artifact | Status |
| --- | --- |
| `docs/T3_DESIGN.md` (15,352 B) | read in full — time model, API contract, invariants E1–E9/I10, trace/digest §6, frozen-decision summary |
| `docs/T3_EVENT_ORDERING.md` (8,574 B) | read in full — total order, class ranks, same-ns policy §4, non-retroactivity theorem, adversarial timelines |
| `docs/T3_LATENCY_MODEL.md` (8,468 B) | read in full — 4 legs, equations, splitmix64 + Lemire spec, draw-order contract, validation, no-calibration rule |
| `include/aegis/sched.hpp` + `src/sched.cpp` | read in full |
| `include/aegis/latency.hpp` + `src/latency.cpp` | read in full |
| `tests/scheduler_integration_tests.cpp` | read in full — 14 AEGIS_TEST cases + `emit-fixture` entry point |
| `tests/scheduler_stress_tests.cpp` | read in full — 7 AEGIS_TEST cases (adversarial, stress, determinism, perf) |
| `tests/scheduler_validator.py` | read in full — independent replay + latency reference + digest + 10 negative controls |
| `tests/fixtures/sched/golden.{trace,latency,digest}` | printed in full; counts verified: Q=31, X=30, C=1, N=2, Z=1, total=65 lines; 30 draws; digest `0DFF6881F8D91D2C`; Z line `Z 30 1 1 1 0 0 0 31 1400000000` |
* CMake: `aegis_sim` library + `aegis_sched_integration_tests` + `aegis_sched_stress_tests` + ctest entries `sched_integration`, `sched_stress`, `scheduler_validator` (diff inspected, additive only).

## 3. Historical regression suite present (nothing removed)

26 ctest entries cover M1 (unit, property_million, property_seed2), M2 (matching_unit, matching_property_* ×4), M3 (sync_unit, sync_property ×2, sync_replay_fixture, binance_* ×3), T2 (aggtrade_unit, aggtrade_recovery), G4 (ws_codec_unit, http_client_unit, rest_shell_unit, ws_shell_loopback, g4_reconnect_integration), Python validators (anchor_validator_ec_matrix, replay_timing, trade_ledger_validator) and T3 (sched_integration, sched_stress, scheduler_validator).

## 4. Part 2 critical code audit findings

### 4.1 Event ordering and same-timestamp causality — CORRECT
* Comparator: min-heap under strict lexicographic `(sim_ns, class_rank, seq)` via public `event_key_less` — no memory addresses, no container-order dependence. Total order (seq unique).
* Same timestamp + same rank → seq decides (insertion order). Same timestamp, different ranks → rank decides. Tested by `SameTimeClassesExecuteInFrozenRankOrder` (reverse-rank enqueue → rank-ordered execution) and `IdenticalTimesBreakBySeqThenChildrenFollow` (15 events, all at one ns, 3 chains × 5 stages, exact expected sequence).
* Child at same timestamp: parent is popped BEFORE its handler runs; the child's `seq` exceeds every previously assigned seq, so the child can never precede any executed event nor its own cause (non-retroactivity theorem, T3_EVENT_ORDERING §4 — an explicit frozen causal policy, not a silent choice). A same-ns child with rank < pending siblings' ranks runs before those siblings — this is the frozen, documented policy (§4 `u = t` row).
* Child at later timestamp: interleaved correctly, including mid-`run_until` (`LateChildRunsWithinSameRunUntil`).
* Scheduling into the past: rejected `time_past` at enqueue, never clamped (`PastSchedulingRejectedFailClosed`, `PastAndOverflowRejectionsUnderChurn`).

**Answer to the decisive question:** a newly scheduled same-timestamp event can NEVER violate causal execution order — the generating event has already been popped and marked Executed (terminal), and seq monotonicity guarantees the child sorts after every key assigned before it.

### 4.2 Sequence and handle safety — CORRECT
* Seq: assigned only at enqueue; `seq_next_ == UINT64_MAX` → `seq_overflow`, never wraps.
* Generation tokens: `(slot << 32) | gen`; reused slots get gen+1; gen wrap at `0xffffffff` and slot count ≥ 2^32 both fail closed. Stale handles can never alias a newer event (verified by `StaleGenerationsNeverAlias`, 10k reuse cycles, and `CancellationGenerationSemantics`).
* Cancel after execute → `cancel_final`; cancel of freed slot → `cancel_not_found`; repeat cancel → `cancel_final`; unknown handle → `cancel_not_found` (out-of-range tested with `0xf0000000f0000000`).
* Cancelled entries stay in the heap (lazy deletion) but are skipped at pop, counted `skipped_cancelled`, slot reclaimed — never executed (`CancelStormThenDrain`: 50k events, 25k cancels, `executed + cancelled == scheduled`). Memory bounded by `max_pending` on the PHYSICAL heap (conservative bound, documented in T3_DESIGN §3.3).
* No `reset()` exists — stale-handle-after-reset impossible by construction.

### 4.3 Integer arithmetic — CORRECT
* Every timestamp/latency add is `__builtin_add_overflow`-checked → `time_overflow`/`time_past`, never wrapped, never clamped. Boundary case `SIM_NS_MAX` (schedule lands exactly on INT64_MAX; next ns overflows) tested in `CheckedAddsNeverWrap`.
* Weight prefix sums checked (`weight_overflow`); `seq` increment guarded.
* Unsigned wraparound appears ONLY inside the PRNG (mod-2^64 by specification — splitmix64/FNV are defined on the ring Z/2^64) and in FNV mixing — intentional, spec-mandated; no simulation-time arithmetic ever wraps.

### 4.4 Randomness and sampling — CORRECT, independently reproduced
* splitmix64 constants and step order match T3_LATENCY_MODEL §4 exactly (both C++ and the Python validator, which masks to 64 bits explicitly via `MASK64` big-int arithmetic).
* Lemire: `pick = mulhi64(u, W) = floor(u·W/2^64)` (exact high-64 of the 128-bit product — mulhi64 decomposition hand-verified), then binary search for the smallest `i` with `cum[i] > pick`. No rejection loop needed (unbiased by construction); `pick < W` always since `u < 2^64`, so `lo` can never run off the end (the `empty_dist` return there is an unreachable guard).
* Draw-order contract: fixed legs consume nothing; comonotonic joint consumes ONE draw shared by all discrete legs (`ComonotonicJointSharesOneDraw`: 64 joints → 64 draws; independent: 192); decision leg always separate. Cross-run/cross-model stability at 1M draws (`LatencyDrawsStableAtVolume`, two models byte-identical draws, every value ∈ support).
* Cross-language: Python reproduces all 30 golden draws exactly (Phase 6 validator run, exit 0).

### 4.5 Digest — CORRECT
* FNV-1a 64: offset `0xcbf29ce484222325`, prime `0x100000001b3`, over the canonical line bytes + `0x0A` per line, in emission order; uint64 overflow is the specified modular arithmetic; rendered `%016llX` uppercase (fixture `0DFF6881F8D91D2C`).
* No C++ object memory is hashed — only the specified canonical bytes (`TraceDigestMatchesRecomputedFnv` recomputes the digest independently in the test and asserts equality; the Python validator recomputes it a second time from the file).

## 5. Findings requiring owner attention (no silent contract change made)

* **F1 (minor, contract gap, no golden-fixture impact):** `emit_final()` called from inside a handler emits `N\tZ\treentrant` — the op letter `Z` is outside the frozen op set `{S,A,C,U,R}` of T3_DESIGN §6. The behavior (reentrant rejection, counted, traced) is correct and fail-closed; only the letter choice is unspecified by the frozen contract. The Python validator accepts `SARUCZ`. No golden fixture contains an `N\tZ` line (golden N lines are `N/S/time_past` and `N/R/reentrant`). **Recommendation: Change Request to either amend §6 with `Z = emit_final` or reassign the letter; left as-is in this finalization (changing it would alter a frozen contract without owner approval).**
* **F2 (note):** a second `emit_final()` returns `internal` without counting/tracing (tracing an N after Z would violate the trace-termination rule). Matches contract text (“second call → internal”); documented here for completeness.
* **F3 (note):** `sample()` with a null out-pointer returns `invalid_fixed` — an argument-check borrowing an unrelated code name; not contract-specified, harmless, unreachable from the test suite and validator.
* No correctness defect was found that requires a source change in this audit.

## 6. Scope freeze

T3 scope is hereby FROZEN as the artifact set in §2. No new event class, latency distribution, connector, strategy, concurrency, or optimization work is in scope. Defect fixes, if any are revealed by Phase 8, follow the smallest-defect + regression-test rule; anything requiring a frozen-contract change becomes a Change Request instead.

— End of T3_FINALIZATION_AUDIT.md
