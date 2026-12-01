# M4 — Acceptance Criteria (v1.0 DRAFT, awaiting review)

**Status: DESIGN. Nothing implemented.** Measurable, separated
gates for the M4 milestone. **Profitable alpha is explicitly NOT an
acceptance criterion**: a research hypothesis with zero predictive
value can still be a fully successful M4 result, provided the gates
below pass (SPEC §3: acceptance = methodological correctness,
never positive market alpha).

## 1. Mathematical correctness (of the models as specified)

* M-1 Every frozen-semantics item (FillModel A/B/C triggers, TIF
  residual rules, STP buckets, floor fees, four-term identity) is
  implemented EXACTLY as in SPEC_v1.2 / M2 and is verified against
  fixtures derived from the frozen texts — not from convenience.
* M-2 Every worked example in the M4 doc set (E1–E6, the
  three-outcome fill sequence, sign-convention family U-M1, AC
  closed forms) exists as a byte-exact unit fixture.
* M-3 Derived formulas used in code (Poisson tails, P fill
  probability M0, E[C]/Var[C]) agree with Monte-Carlo reference
  implementations within pre-registered CIs.
* M-4 The assumptions ledger (FOUNDATION §7 A1–A8) is rendered in
every run report — mechanically absent = gate fail.

## 2. Software correctness (deterministic engine)

* S-1 All unit + property suites green: lifecycle transition table
  exhaustive (legal exercised, illegal rejected); identity after
  EVERY mutation across event-storm × ≥ 5 seeds; no negative
  remaining; no fill before exchange arrival; no fill beyond the
  selected model's available liquidity; integer integrity end to
  end (no FP in any financial quantity — lint + runtime type
  discipline).
* S-2 Deterministic replay: same replay + config + seed ⇒
  byte-identical artifacts, INCLUDING the serialized schedule
  (property test, plus the shuffle-invariance and rank-permutation
  leakage tests P4/P4b).
* S-3 Negative controls (engine): one-lot tamper, missing trade
  event, reordered notification, future-timestamp injection,
  duplicate fill notification, fee omission — every one trips the
  intended detector and FAILS CLOSED.
* S-4 No existing test deleted or weakened; existing 22 + new
  suites green; ASan/UBSan clean on all M4 paths.
* S-5 Frozen-separation check: no M1 `OrderBook`/M2 `MatchingEngine`
  symbol linked into any empirical-validation build path (CI grep
  gate).

## 3. Execution-model calibration (once trade data exists)

* C-1 aggTrade adapter: sequencing + gap policy verified on ≥ 2
  symbol-days of live capture; trade-vs-depth-depletion cross-check
  anomaly inventory reported (G4 discipline); zero silent
  discrepancy classes.
* C-2 FillModel behavior against recorded outcomes: for orders
  placed-at-recorded prices, B/C trigger timing and A partial fills
  cross-checked; systematic misses become documented findings, not
  tuning exercises.
* C-3 Treatment P: bands reported with θ-sweep + seed spread; P
  results bracketed by A/B/C — mechanically asserted (P between
  bounds in ≥ 95% of scenarios or the layer is flagged not-ready).

## 4. Statistical validation (of any research claim)

* V-1 The pre-registered control suite (NC-R/S/L/F/Z/E) executes
  with expected verdicts before any research result is interpreted.
* V-2 Walk-forward + purge/embargo property tests green; results
  reported with sub-period tables and PSI flags.
* V-3 Any probabilistic model carries OOS reliability + Brier;
  discrimination never cited without calibration.
* V-4 Multi-seed bands (≥ 5) and tie-sensitivity stats in every
  result report.

## 5. Performance

* P-1 Sustained replay+simulation throughput ≥ 20 k events/s per
  core (T1-review F15 methodology, defined so the number is
  reproducible: reference workload = the committed G4 BTCUSDT
  capture replayed at ≥ capture pace with ≥ 10 open simulated
  orders and ≥ 1 own-order fill per 100 market events; Release
  build, single thread, sanitizers OFF, on the G4 evidence host
  (host id recorded in the run manifest); metric = sustained
  events/s over a ≥ 10-minute run; the >200 k/s parse headroom
  gives margin, but the gate is the MEASUREMENT — and it never
  substitutes for a correctness gate).
* P-2 Memory bounded (O(open orders + book)) — asserted by run
  manifest over a long replay.
* P-3 Latency-model draws and scheduler cost do not dominate: profile
  breakdown reported in the acceptance run.

## 6. Deliverable-completeness gates

* D-1 Every M4 report contains: the A/B/C sensitivity table (+ P
  band when enabled), zero-impact disclosure, anchor-anomaly
  inventory linkage, BOOK-ONLY banner when trade data absent,
  reconciliation appendix, control verdicts, limitations section.
* D-2 Independent Python reconciliation: exact match on lifecycle,
  quantities, fees, inventory, P&L, and every reported metric — no
  shared code with C++ (audited).
* D-3 Evidence artifacts hash-lined and reproducible from the
  committed tree + manifest.

## 7. Verdict vocabulary

PASS (all gates in the activated sections pass), PASS WITH
LIMITATIONS (gates pass; C-gates deferred pending capture campaign,
with the deferral recorded), FAIL (any S-gate fails — no partial
credit). Profitability of any tested hypothesis is recorded
separately and never influences the verdict.

— End of M4_ACCEPTANCE.md (v1.0 DRAFT).