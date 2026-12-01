# M4 — Implementation Plan and Technical Review (v1.0 DRAFT, awaiting review)

**Status: DESIGN. Nothing implemented.** Sequence of build tasks,
their dependencies and gates, followed by the required closing
technical review: unresolved mathematical questions, identifiability
problems, data requirements, and the recommended order.

## 1. Task sequence (each task gated by the previous)

**T1 — Design review (owner gate).** The nine M4 docs reviewed and
adopted, or revised. No code before this. Deliverable: signed-off
doc set (git commit).

**T2 — aggTrade adapter (unblocks T7–T11).** `AggTradeConnector`, `T`
log namespace, sequencing + gap policy, replay tool, unit fixtures,
anchor-style cross-check vs depth depletion (live smoke, ≥ 2
symbol-days recommended, evidence per G4 discipline). Frozen
contracts untouched; connector separate (M4_DATA_REQUIREMENTS §5).

**T3 — EventScheduler + LatencyModel (C++).** Total-order queue,
INV-1 machinery, fixed/empirical/joint latency draws, schedule
serialization; unit + property tests U/P from EVENT_MODEL §9.

**T4 — ExecutionLedger + SimulatedOrder + FeeModel (C++).**
Lifecycle table, four-term identity per mutation, floor fees,
overflow-checked arithmetic; fixtures E1–E6 byte-exact; identity
storm property tests (ACCOUNTING §9).

**T5 — FillModel A/B/C (C++, frozen semantics).** Trigger logic on
trade prints + taker price-priority walk against the replayed book;
fixtures from the foundation doc's worked examples (three-outcome
sequence); M2 matching-invariant fixtures reused as semantic
anchoring (synthetic L3 in unit tests only — SPEC scope).

**T6 — ExecutionSimulator composition + run artifacts.**
Config/manifest/metrics emission, fail-closed replay validation,
hash-lined artifacts, the A/B/C sensitivity table renderer (Python,
fail-closed on missing reconciliation).

**T7 — Independent Python execution ledger.** Full re-derivation +
reconciliation appendix (mission Phase 9); one-lot tamper / missing
event / fee-omission negative controls must trip it.

**T8 — `m4_stats` toolchain.** Estimation, block bootstrap, HAC,
walk-forward + purge/embargo, calibration, controls executor
(STATISTICAL_FRAMEWORK §11–12). All fixtures before any research
use.

**T9 — InventoryTracker + P&L + metric layer.** FIFO lots,
realized/unrealized, penalties (with γ provenance), metrics U-M/P-M
(ACCOUNTING §6, METRICS §8).

**T10 — QueueEstimator (treatment P) + seed bands.** MC allocation,
sweep reporting; positioned after T5 so A/B/C bounds are already
verified (P reports BETWEEN bounds, mechanically checked).

**T11 — Baseline strategies: TWAP, VWAP-participation, zero-alpha
round-trip (control), Almgren–Chriss schedule.** Order matters:
controls and baselines BEFORE any policy research (FOUNDATION §6.4).
AC closed form cross-checked inside the simulator vs analytic
E[C]/Var[C] on synthetic constant-σ data (±tolerance from the
  derivation assumptions, tolerance pre-registered).

**T12 — Statistical validation campaign + reports.** Walk-forward
over ≥ 6 months captured data, sub-period tables, control suite,
seed bands; pre-registered hypothesis set executed; results filed
as evidence with reproducibility manifests.

**T13 — M4 acceptance run.** M4_ACCEPTANCE gates executed and
recorded; verdict written; limitations section mandatory.

Dependencies: T2 ∥ T3–T6; T7 after T6; T8 ∥ T7; T9–T10 after T5;
T11 after T7+T8; T12 after T11; T13 last. T2 can slip without
blocking T3–T6 (book-only runs are banner-labeled per
DATA_REQUIREMENTS §2).

## 2. Estimation and data prerequisites per task

* T2 requires live connectivity (evidence capture host).
* T5/T7 fixtures are offline (synthetic + committed v1.1 replay).
* T8/T12 require recorded captures of ≥ 6 months cumulative
  activity (SPEC §2.3) — currently only days exist in evidence;
  **capture campaign is a hard prerequisite for T12**, planned but
  NOT scheduled here (owner resource decision).
* No task requires CR-5 approval; no task may proceed if it would
  reinterpret anchor FAIL verdicts (standing rule).

## 3. Technical review (required by the mission)

### 3.1 Unresolved mathematical questions (open, listed honestly)

1. **Queue depletion attribution inside a 100 ms diff**: E/C split
   is bound-identified even WITH aggTrade unless trade-id joins
   resolve every batch (foundation §2.4). If unresolved empirically,
   treatment P's variance is dominated by an assumption — acceptable
   (it reports bands) but must be said in every P result.
2. **Treatment P allocation parameter θ**: not identifiable from
   displayed data; the sweep-over-θ design replaces calibration
   claims with disclosed ranges. Whether a defensible point
   estimate exists at all is an OPEN research question, not a
   pending implementation item.
3. **Latency leg independence**: no evidence for or against
   correlation in our data; the joint-scenario model exists to make
   the assumption explicit and sweepable, but empirical joint
   calibration is out of scope until we measure OUR orders (which M4
   does not send — zero-impact; venue-side latency remains
   declared, not measured).
4. **Markout = adverse selection only under zero-impact**: strictly,
   Markout measures the post-fill drift of a market in which we
   never existed. The standard adverse-selection interpretation
   holds exactly BECAUSE of assumption A1; under A1's violation the
   metric is biased in an unknown direction. Disclosed; not solvable
   within M4's scope.
5. **AC continuous limit vs discrete events**: the simulator checks
   E[C]/Var[C] against closed forms with pre-registered tolerance;
   if tolerance is exceeded systematically, the discrepancy becomes
   a documented finding (not a patch-up).

### 3.2 Model-identifiability problems (summary; details in DATA_REQUIREMENTS §3)

* Not identifiable, ever (from any public Binance data we can get):
  exact FIFO queue position; iceberg hidden size.
* Not identifiable today (blocked on aggTrade): execution
  intensities; fill labels; E/C splits; Hawkes trade clustering.
* Bound-identified: cancels vs executions (until the trade-id join
  is proven at the event level).
* Declared-not-estimated: fees, L_outbound/L_exchange, γ.

### 3.3 Data requirements (consolidated)

1. aggTrade stream (T2) — the single largest unblock.
2. Multi-month capture campaign for walk-forward (T12).
3. Exchange metadata (tick/lot grid, filters) — already in config;
  re-verified per symbol at capture time.
4. Nothing else may be silently added: any new market-event class
   ⇒ new adapter + CR audit (DATA_REQUIREMENTS §5 discipline).

### 3.4 Recommended implementation sequence (the short answer)

**T1 review → T2 (parallel with T3) → T3 → T4 → T5 → T6 → T7 →
T8 → T9 → T10 → T11 → T12 → T13.** Rationale: accounting and
scheduling correctness (T3/T4) precede fill semantics (T5) so that
T5's fixtures already assert through a verified ledger; the
independent ledger (T7) lands before any research tooling (T8) so
that every subsequent statistic is born reconciled; baselines and
controls (T11) before any optimal-execution research; P (T10) last
among models because it is the only non-frozen layer and depends on
A/B/C bounds for its sanity envelope.

### 3.5 What would make this design wrong (falsifiability hooks)

* If B's through-print trigger systematically over/under-fills vs
  recorded outcomes — measurable once aggTrade + depth join exists
  (T2 validation campaign); the falsifier is the cross-check's own
  anomaly inventory, not our comfort.
* If the INV-1 invariance property test fails under any rank order —
  the scheduler's no-leakage proof is void and the design must be
  re-derived, not patched.
* If identity storms × seeds break the four-term identity once —
  accounting redesign, milestone stop.

## 4. Explicit non-goals (re-stated for the implementer)

No new alpha strategy, no real-money trading, no CR-5
implementation, no frozen-contract edits, no remote push, no
unverifiable performance claims. Every work item above is
deterministically testable or produces recorded evidence.

— End of M4_IMPLEMENTATION_PLAN.md (v1.0 DRAFT).