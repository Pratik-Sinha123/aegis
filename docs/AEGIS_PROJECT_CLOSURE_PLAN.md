# AEGIS Project Closure Plan

**Date:** 2026-12-03 · **Context:** T3 CLOSED (commit `6e1272a`). This plan assesses AEGIS as it actually exists and defines the smallest credible path to a finished, defensible research artifact. **This plan is a proposal — nothing in it is implemented yet.**

## 1. What AEGIS actually is today

A C++20/Python quantitative-execution research platform skeleton with an unusually strong verification culture: every milestone shipped with frozen contracts, golden fixtures, independent Python validators, sanitizers, and negative controls. What exists is (a) a complete, independently verified data-ingestion and deterministic-simulation infrastructure, and (b) a designed-but-unbuilt execution-simulation and research layer (M4 T4–T13).

## 2. Milestone-by-milestone assessment (evidence-based)

### 2.1 Completed and verified

| Milestone | What it is | Verification evidence |
| --- | --- | --- |
| M1 — synthetic L3 orderbook + matching core | deterministic C++ book/matching on synthetic L3 | `unit`, `property_million`, `property_seed2` (1M-op property tests), golden fixtures |
| M2 — matching semantics | TIF, partial fills, real STP modes | `matching_unit` + 4× `matching_property_*` (cancel-resting/aggressor/both, allow) |
| M3 — Binance L2 adapter core | `L2Book`, `DiffSequencer` (Syncing/Synced/Invalid, fail-closed), S/D/B/A/V/F log format | `sync_unit`, 2× `sync_property*`, `sync_replay_fixture` (seed 777, 20k ops), independent Python L2 ledger validator (`anchor_validator_ec_matrix`), byte-identical cross-language fixture |
| G4 — live transport + anchor | WS/REST shells, HTTP client, reconnect/resync, anchor protocol | `ws_codec_unit`, `http_client_unit`, `rest_shell_unit`, `ws_shell_loopback` (503 backoff, disconnect cycles), `g4_reconnect_integration`; THREE live BTCUSDT runs with committed evidence + reports |
| M4-T1 — independent math review | 10-doc design review | verdict APPROVED WITH DOCUMENTED LIMITATIONS; 9 major + 7 minor findings all corrected (commit `d3f3691`) |
| M4-T2 — aggTrade adapter | separate T-namespace trade pipeline, TradeSequencer, fail-closed recovery | ctest 25/25 at the time, ASan/UBSan clean, cross-language golden fixture, 100k stress counters hand-derived, independent Python ledger L1–L9, LIVE 45s smoke (200 trades, contiguous ids, zero gaps); closed at `eca508d` |
| M4-T3 — EventScheduler + LatencyModel | deterministic discrete-event core (total order, tokens, splitmix64+Lemire, Q/C/X/N/Z digest) | closed `6e1272a`: 14+7 C++ cases, 28/28 full ctest, sanitizers clean, two-run + frozen-golden byte-identity, independent Python validator 10/10 negative controls, perf reproduced ±4% |

### 2.2 Implemented but incompletely verified

* G4 anchor exact-equality: protocol A1 holds only on the top-1000 REST domain (dual derivation agrees EXACTLY there, 0 mismatches); exact-equality PASS is structurally unattainable live. CR-5 (domain-bounded comparison + anchor limit 5000) is written, PROPOSED, awaiting owner approval.
* T2 recovery: no live gap/backfill event ever occurred in the smoke run — fail-closed recovery is verified by tests + fixtures only; rate-limit weights and >1000 REST limit boundary unverified; instrument profiles verified for BTCUSDT/ETHUSDT only.
* G4 Phase 5 (24h symbol-day capture): NOT RUN — blocked on CR-5 owner approval and 24h wall-clock.

### 2.3 Designed, deferred (NOT implemented)

M4 T4 (ExecutionLedger + SimulatedOrder + FeeModel), T5 (FillModel A/B/C — mode C behind owner gate F9: "N trade-through EVENTS" reading must be confirmed), T6 (ExecutionSimulator composition + A/B/C sensitivity renderer), T7 (independent Python execution ledger), T8 (`m4_stats` toolchain), T9 (InventoryTracker + P&L), T10 (QueueEstimator), T11 (TWAP/VWAP/zero-alpha control/Almgren–Chriss baselines), T12 (≥6-month statistical campaign — hard-blocked on a capture campaign that was never scheduled), T13 (M4 acceptance). Original 16-week plan phases P2–P5 (data-driven research, ML, dashboards, release) were superseded by the M4 redesign and remain unbuilt.

### 2.4 Known limitations (permanent or currently unresolvable)

1. No exact FIFO queue position, no iceberg size — not identifiable from public data, ever (frozen).
2. Cross-stream (depth vs trade) same-ms ambiguity — no shared venue sequence id; bound-identification only.
3. Latency parameters synthetic/uncalibrated; venue-side latency declared, never measured (zero-impact design sends no orders).
4. Markout-as-adverse-selection holds only under the zero-impact assumption.
5. T3 same-ns rank policy is outcome-sensitive by design (frozen, recorded, changeable only by CR).

### 2.5 Outstanding owner decisions

1. CR-5 domain-bounded anchor (blocks G4 Phase 5 and any longer capture campaign).
2. T3 op-letter `N\tZ` contract gap (audit F1 / R4) — cosmetic CR.
3. FillModel C reading (T1-review F9) — blocks mode C coding in T5.
4. Whether to approve the bounded final milestone below (and its modest capture need), or close AEGIS now as an infrastructure artifact.

## 3. Two closure options

### Option A — RECOMMENDED: one final bounded milestone, "M4-CF: deterministic execution-simulation demonstration"

**Goal:** turn the verified infrastructure into the smallest demonstrable quantitative execution research artifact: replay recorded market data through the deterministic scheduler into a fill model and a reconciled execution ledger, and produce ONE honest research deliverable (a baseline execution-cost study with its control).

**Deliverables (exactly):**

1. T4 (full, as designed): ExecutionLedger + SimulatedOrder + FeeModel, four-term identity per mutation, fixtures E1–E6 byte-exact, identity-storm property tests.
2. T5 (scoped): FillModel modes A (Optimistic) and B (Conservative, default) with frozen trigger semantics and worked-example fixtures; mode C documented as owner-gated (F9) and EXCLUDED — the A/B pair alone supports the execution-model-sensitivity claim the SPEC actually needs (a strategy surviving only under A is rejected).
3. T6 (minimal): simulator composition over a frozen dataset manifest (the committed 45s T2 capture + M3 fixtures + one NEW bounded capture, 1–2 hours, evidence per G4 discipline); hash-lined run artifacts; fail-closed replay validation; A/B sensitivity table renderer.
4. T7 (as designed): independent Python execution ledger; one-lot tamper / missing-event / fee-omission negative controls must trip it.
5. T9 (minimal): FIFO lots, realized/unrealized P&L — required for any cost statement.
6. T11 (restricted): TWAP baseline + zero-alpha round-trip control ONLY (the control is the scientific point: measured costs under A vs B with no signal). Almgren–Chriss and VWAP-participation are explicit non-goals of CF.
7. T13-lite: a closure acceptance report with the mandatory limitations section.

**Acceptance criteria (exact):**

* Fresh Release build zero warnings; full ctest green (historical suites untouched); ASan+UBSan+leak clean on all new binaries.
* One byte-reproducible golden end-to-end run over the frozen manifest (two-run digest equality, committed fixture, independent Python validator accepts it, negative controls trip it).
* Dual-ledger reconciliation EXACT (C++ engine vs Python re-derivation, per the project rule born from the BTC Phase-12 unwind bug).
* A/B sensitivity table for the TWAP run and the zero-alpha control, with all costs reconciled; NO alpha, calibration, or profitability claim anywhere.
* Docs: one T4/T5/T6/T7 design-frozen set following the T3 pattern + final PROJECT_STATUS + updated RELEASE_READINESS.

**Deliberately NOT implemented (final answer, no exceptions):** ML/RL/transformers, alpha or strategy research beyond the TWAP+control, T8 statistics toolchain, T10 queue estimation, T12 multi-month campaign, AC optimal scheduling, VWAP-participation, CR-5-dependent work, live trading/paper trading, new connectors or symbols, GPU, concurrency, dashboards, production claims of any kind.

**Estimated size:** comparable to T2+T3 combined (ledger + fills + composition + one validator + one report). One bounded capture session. This is the minimum that makes the project a research demonstration rather than plumbing: without a ledger, fills, and reconciliation there is nothing demonstrable to show; everything beyond it is depth, not existence.

### Option B — close now (infrastructure artifact)

Stop here. AEGIS is a completed, heavily verified market-data and deterministic-simulation infrastructure with 28 passing tests, three live-run evidence sets, and two independent cross-language validators. Honest, defensible — but it demonstrates engineering rigor, not quantitative research: no order has ever been (simulatively) filled, no execution cost has ever been measured.

## 4. Release strategy (either option)

1. Finish documentation: update README (quickstart: configure/build/ctest, artifact map), RELEASE_READINESS.md (final state), this plan's outcome.
2. Local release commit (conventional message, full evidence summary in the body) and an annotated local tag: `aegis-final` (Option A: after M4-CF acceptance; Option B: immediately). No remote push (none configured).
3. Archive: keep the three live-run evidence sets + all golden fixtures committed (small); no large captures in git (existing .gitignore policy).

## 5. Résumé claims the evidence genuinely supports (and ones it does not)

Supported:
* "Built a deterministic discrete-event market simulation core (total-order scheduler, generation-token cancellation, splitmix64/Lemire latency model) with byte-reproducible traces verified by an independent Python reference implementation and 10 adversarial negative controls."
* "Built and live-verified Binance L2 depth and aggTrade ingestion pipelines (WebSocket + REST, fail-closed recovery, anchor cross-validation) with committed run evidence."
* "Delivered a C++20 matching/orderbook engine validated by million-operation property tests and golden fixtures."
* (Option A only) "Built a deterministic execution simulator with dual-ledger accounting reconciliation and A/B fill-model sensitivity analysis on a zero-alpha control."

NOT supported (must never be claimed): production trading readiness, profitable alpha, empirically calibrated execution/latency models, exact queue-position reconstruction, real-time/low-latency (HFT) infrastructure, multi-month statistical validation.

— End of AEGIS_PROJECT_CLOSURE_PLAN.md
