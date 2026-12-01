# M4 — Statistical Research Framework (v1.0 DRAFT, awaiting review)

**Status: DESIGN. Nothing implemented.** The estimation, testing,
validation, and control discipline for every quantitative claim M4
makes. It inherits SPEC_v1.2 safeguards §2.2 (pre-registered control
thresholds fixed by git history before results exist), §2.4 (≥ 5
pre-registered seeds), §2.3 (monthly sub-period reporting), and the
project's recorded research history (the −8.21 bps 0/10-walk-forward
z-score failure, the +8.35 BTC accounting-bug fake edge, the AUC-0.51
classifier family, the 6-month taker regime lesson) as standing
motivation for every clause below.

## 1. The four distinctions (restated as acceptance vocabulary)

1. **Statistical significance**: an effect distinguishable from
   chance under pre-registered tests (§6).
2. **Economic significance**: effect size large enough to matter
   after fees, adverse selection, inventory penalties, and capacity —
   reported in integer P&L units, never only in t-stats.
3. **Execution-model accuracy**: how well the simulator's fill/
   queue/latency models reproduce recorded outcomes (calibration, §8) —
   a property of the SIMULATOR, entirely independent of 1–2.
4. **Strategy profitability**: whether a decision rule makes money
   — NOT an M4 acceptance criterion (M4_ACCEPTANCE §2); a
   zero-predictive-value hypothesis can still be a successful M4
   result.

Every M4 report labels each number with which of the four it is.

## 2. Parameter estimation and MLE

* Point estimates with standard errors and CIs, always (Wald by
default; exact/LR intervals for small samples — fill events per run
are often < 30, where Wald is unreliable; LR-based Poisson CI
`0.5·χ²_{2n,α/2} ≤ λT ≤ 0.5·χ²_{2(n+1),1−α/2}` shipped as the
  default interval).
* Estimators state: data window, conditioning set (`F_recv`-only,
  §M4_MATHEMATICAL_FOUNDATION §4.4), and freeze-time (parameters
  frozen at the walk-forward boundary; refits only in training
  folds).
* MLE usage: Poisson/Hawkes (foundation §2), logistic/Cox fill
  models (foundation §4.5) — each with the convergence and
  flat-likelihood diagnostics from its section.

## 3. Resampling

* **Bootstrap**: percentile BCa where moment methods misbehave
  (skewed fill-time distributions); ≥ 2 000 resamples; seed recorded.
* **Block bootstrap** (moving block, block length ≈ autocorrelation
  persistence, chosen by the autocorrelation decay rule and reported;
  candidate range {10, 50, 100, 500} events pre-registered): the
  DEFAULT for any statistic over fill/event sequences — fills are
  serially dependent through the book state (queue depletion), so
  iid resampling understates variance (the regime-luck lesson).
* **Stationary/moving-block variants**: reported side-by-side on one
  canonical dataset per tool release (a diagnostics table, not an
  analysis choice per run).

## 4. Time-series dependence in standard errors

* Any regression/t-test over event-indexed or minute-indexed series
  uses **HAC (Newey–West)** SEs with lag = `4(T/100)^(2/9)` rule +
  reported sensitivity at lags {rule/2, rule, 2·rule}.
  **Small-n guard (T1-review F14):** HAC SEs require n ≥ 50; below
  that, naive SEs are reported WITH a SMALL-N flag and the result
  is labeled exploratory — no confirmatory claim is permitted off
  a sub-50 HAC estimate.
* Batch means for simulator-throughput-type metrics.
* A run report that quotes a naive SE where HAC applies is
  INVALID by definition of this framework (reconciliation checks
  flag it — the reviewer checklist includes the SE-lane field).

## 5. Hypothesis testing

* **Pre-registration**: hypotheses, tests, thresholds, seeds, and
  horizons are committed (git) BEFORE data is touched — the SPEC §2.2
  mechanism; the config file `m4_controls.json` is the single source.
* One-sided vs two-sided chosen at registration, never after seeing
  the estimate.
* Power: positive controls (§9) must demonstrate the tests can
  detect effects of the size claimed interesting (AR(1)-injected
  edge with pre-registered effect size, per SPEC §2.2).
* **Multiple testing**: every report lists the full family of tests
  it ran; Benjamini–Hochberg FDR within a family, and the family
  enumerated (metrics × models × horizons — the A/B/C sensitivity
  table alone is ≥ 5 tests unless collapsed); Bonferroni when a
  confirmatory single claim is at stake. Exploratory vs confirmatory
  labeled per row.

## 6. Walk-forward validation
* Single expanding-window walk-forward scheme (frozen): train on
  [0, t_k), test on [t_k, t_{k+1}); windows cover ≥ 6 months of
  activity per SPEC §2.3; ≥ 10 folds preferred (the z-score control
  standard).
* Sub-period reporting: EVERY walk-forward result also split by
  calendar month + volatility tercile (regime exposure visible;
  never only pooled).
* Parameters frozen at each boundary; the simulator version and
  config hash recorded per fold (reproducibility).

## 7. Purged cross-validation and embargo

* K-fold over time with **purging**: remove training samples whose
  label windows (fill-horizon τ, markout horizon) OVERLAP the test
  fold — a sample at t with a 30 s markout label must not appear in
  training while its label window sits in the test fold.
* **Embargo**: additionally drop the first `h_max` (longest label
  horizon + latency chain bound) after each test fold from training
  — kills residual leakage at boundaries (asymmetric-information
  embargo per López-de-Prado-style practice; h_max = max horizon in
  the pre-registered set = 30 s + L_total P99).
* Implemented as a pure function over fold indices; property test
  asserts: no train label window intersects any test fold or its
  embargo (verifiable, not aspirational — NC-L catches violations).
* **Concrete example (T1-review F14; hand-checked):** a
  fill-probability sample decided at 10:00:00 with a 30 s markout
  label window [10:00:00, 10:00:30] vs a test fold [10:00:15,
  10:00:45] — the label overlaps the test fold ⇒ PURGED. A sample
  at 10:00:50 (label [10:00:50, 10:01:20]) does not overlap the
  fold, but the embargo (h_max = 30 s label horizon + L_total P99
  ≈ 31 s) covers [10:00:45, 10:01:16] ⇒ EMBARGOED. A sample at
  10:01:30 is admissible.

## 8. Calibration and out-of-sample evaluation

* **Reliability diagrams + Brier score** for every probabilistic
  model (fill probability M0/M1, treatment P bands): deciles of
  predicted P vs observed frequency, OOS only. **Min-bin rule
  (T1-review F14):** each reliability bin requires ≥ 30 samples;
  adjacent bins merge otherwise — a bin's point without n is not
  reported.
* Discrimination (AUC) reported but NEVER the headline (project
  history: AUC 0.51 ≠ signal); calibration is the acceptance
  statistic for model accuracy (M4_ACCEPTANCE §4).
* **Distribution shift**: PSI (population stability index) on
  covariate distributions between train and test windows, reported
  per fold; PSI > 0.25 flags the fold as regime-shifted (0.25 is an
  industry heuristic, not derived — a flag, never a threshold of
  truth) and the report shows results with and without flagged
  folds — no silent exclusion.
* **OOS discipline**: any model touched after seeing its test fold
  is permanently burned; new registrations required (git commit
  order proves it).

## 9. Negative controls (pre-registered, executable)

| ID | Control | Expected result | Detects |
| --- | --- | --- | --- |
| NC-R | randomized entry signals (no information) | no economic significance; CIs cover zero | alpha-manufacturing, selection bias |
| NC-S | shuffled event ordering (within a window) | book models degrade; identities still hold | hidden path-dependence, invalid metrics |
| NC-L | leakage injection (window shifted +1 event into future) | the framework MUST detect and fail it | covariate-window bugs, purge/embargo gaps |
| NC-F | artificially optimistic fills (force FillModel A on adversarial scenarios) | P&L improves spuriously → flagged as control, not result | fill-model bias smuggled into results |
| NC-Z | zero-alpha baseline strategy (round-trip no-op entry/exit) | net P&L = −fees exactly | fee/P&L accounting, cost double-count |
| NC-E | fee omission in the reporting path | reconciliation flags totals mismatch | fee-completeness (SPEC §2 discipline) |
| NC-1..10 | G4 anchor protocol controls (retained) | unchanged anchor behavior | regression into M3 sync |

Every control's threshold lives in `m4_controls.json`, versioned
before results; a run is only interpretable with its control output.

## 10. Sensitivity analysis

* Report grids: FillModel {A, B, C(2), C(3)} × latency {fixed,
empirical, P99-stress} × seeds ≥ 5 × queue-treatment P allocation
sweep [0,1]. All in the mandatory table + appendix.
* One-dimensional sweeps around any adopted parameter (±50%);
  results that flip sign within the sweep are labeled fragile —
  that label is a finding, not an embarrassment.
* Tie-sensitivity statistic from M4_EVENT_MODEL §6 reported per run.

## 11. Tooling layout (Python layer; details in M4_DESIGN §5)

* `m4_stats/estimation.py` — estimators, CIs, MLE wrappers
* `m4_stats/resampling.py` — bootstrap, block bootstrap
* `m4_stats/testing.py` — HAC SEs, family enumeration, FDR
* `m4_stats/walkforward.py` — folds, purging, embargo, PSI
* `m4_stats/calibration.py` — reliability, Brier, MC bands
* `m4_stats/controls.py` — NC executors + verdict emitters
* each ships unit fixtures hand-computed here (worked examples for
  Wald-vs-LR CI divergence at n=10; block-length sensitivity
  table; purge-intersection property cases).

## 12. Test specification

* U: LR-CI closed form vs known-λ Poisson simulation; block
  bootstrap variance ≥ iid bootstrap variance on an AR(1) series
  (must be, by construction); FDR control on synthetic nulls (500
  true-null tests → realized FDP ≤ q + tolerance).
* P: purge/embargo no-intersection on random fold layouts × 1 000;
  deterministic reproduction of every tool under fixed seed.
* N: NC-L must trip; NC-Z net = −fees exactly (integer); any
  Wald-CI silent downgrade of a small-n interval to wide-interval
  is flagged by the report linter (naive-SE lane, §4).

— End of M4_STATISTICAL_FRAMEWORK.md (v1.0 DRAFT).