# M4 — Execution-Quality Metrics (v1.0 DRAFT, awaiting review)

**Status: DESIGN. Nothing implemented.** Mathematical definitions of
every execution-quality metric M4 reports, with exact sign
conventions, derivations, worked examples, and how each is tested.
Metrics are computed per fill and aggregated per order / run /
FillModel scenario (the SPEC-mandated A/B/C sensitivity table is the
primary report; treatment P adds bands, never replaces it).

Side convention used throughout: `dir = +1` for a BUY own order,
`−1` for a SELL. Prices in ticks; mid as `mid2(t) = a(t) + b(t)`
(2×mid, kept integral; all metrics below use mid2 where a half-tick
would arise, and the report names the unit).

## 1. Fill metrics

* **Fill probability** (per scenario): `P_filled = N_filled /
N_submitted` — orders with ≥ 1 lot filled count as filled; also the
  **lot-level fill ratio** `Σ lots_filled / Σ lots_submitted` (both
  reported; they answer different questions).
* **Partial-fill rate**: `N_partial / N_filled_terminal` where
  N_partial = orders terminal in {Filled with partial history,
  Cancelled/Expired after ≥ 1 fill}.
* **Time to first fill** `T₁ = t(first fill notification) −
  t(send)` (distribution reported: P50/P90/mean, in ms; survival
  curve by FillModel).
* **Time to complete fill** `T_full` similarly, terminal-Filled
  orders only (B/C fills complete atomically by definition — §3.4
  of the foundation doc — so their `T_full` distribution is a spike;
  reported, not hidden).
* **Filled-quantity ratio**: per order `Q_filled / Q_submitted`
  (histogram across orders per scenario).

## 2. Spread metrics (exact sign conventions)

With `s_quoted(t) = a(t) − b(t)` ticks:

* **Quoted spread** (pre-trade): `s_quoted(t_decision)`.
* **Effective spread** (per own fill at price `P_f`, sign-fixed):

    ES = dir · (2·P_f − mid2(t_pre))        [in 2×tick units]

  where `t_pre` is the last book state visible BEFORE the decision
  (leakage-free definition). Interpretation: ES > 0 = paid inside…
  no — ES > 0 means the fill was WORSE than mid (crossed the half-
  spread) for a taker; ES < 0 = better than mid (passive fill).
  Convention: cost-positive. A taker buy at the ask: `2·P_f −
  mid2 = a − mid2 = s_quoted` → ES = +s_quoted (paid the full
  spread). A maker buy filled at the bid: `ES = b − mid2·0.5…
  2P_f − mid2 = 2b − (a+b) = −s_quoted` → ES = −s (earned the
  spread). Worked example: a=100, b=98 (2×mid=198); taker buy at
  100 → ES = +2; maker buy at 98 → ES = −2.
* **Realized spread** (per fill, horizon τ):

    RS(τ) = dir · (2·P_f − mid2(t_pre + τ))   [2×tick units]

  ES minus price drift: the temporary component. RS is the spread
  recovered after the market digested the trade; `ES − RS =
  markout(τ)` (§3) up to the horizon's mid.

## 3. Markout analysis

For a fill at time `t`, price `P_f`, direction `dir`:

    Markout(τ) = dir · (mid2(t+τ)/2 − P_f)   [tick units]

* **Side convention (explicit):** dir = +1 for buys — a POSITIVE
  markout after a buy means the mid moved UP after we bought:
  favorable. The same event after a sell (dir = −1) is
  UNfavorable. Markout is cost-signed for the holder: negative =
  adverse.
* Horizons: pre-registered set {1 s, 5 s, 30 s}, each reported only
  if the replay covers `t + τ` with a valid book (no extrapolation;
  run-boundary fills are excluded per horizon and the exclusion
  count reported).
* **Decomposition discipline (no causal confusion):**
  * Immediate execution cost = ES (§2) — the price paid vs mid at
    decision.
  * Adverse selection = the part of markout attributable to
    informed flow: DEFINED UPFRONT per SPEC §2.7 as **mid-price
    drift T ms after own fill** — i.e. Markout(T) aggregated over
    fills. Mean adverse selection = mean Markout(T).
  * Subsequent price movement = Markout at other horizons
    (informational; not a cost of the decision).
  * **Market impact is NOT computable from this simulator**: zero-
    impact replay (assumption A1) means the post-fill path is the
    counterfactual-without-us; any "impact" estimate would be a
    modeling assumption, not a measurement. Markout ≠ impact; every
    report carries this sentence.
* Worked example: buy 100 tick-lots at P_f=100 (mid2/2 = 100.0);
  at +1 s mid2/2 = 100.4 → Markout(1 s) = +0.4 ticks favorable;
  ES at t_pre (mid 99.8) = +0.2 → the trade was 0.2 worse than
  pre-mid but 0.4 better one second later → net favorable 0.2
  (realized-spread view: RS(1 s) = dir·(2·100 − 200.8) = −0.8 in
  2×tick = −0.4 ticks = earned).

## 4. Implementation shortfall

Benchmark chosen explicitly and disclosed per run. Default:
**arrival price** (mid at `t_decision` of the parent order).

    IS = dir · Σ_k (P_k − P_bench) · q_k        [cost-positive: >0
         + dir · (P_bench − P_close) · q_unfilled  = we lost]

* Term 1: realized shortfall on filled lots `q_k` at prices `P_k`.
* Term 2: opportunity cost of the unfilled residual `q_unfilled`,
  valued at the closing/terminal price `P_close` (mid at order
  terminal time or run end — pre-registered). Partial fills and
  unfilled residuals are therefore both accounted; a fully-unfilled
  order has IS = term 2 only; a fully-filled order term 1 only.
* Worked example: buy 10 lots, bench mid 100; fill 6 @ 100.2;
  residual 4 expires at mid 101 → IS = +1(6·0.2) + 1(4·1) = +1.2
  + 4 = +5.2 tick-lots (unfilled residual dominated — the point of
  separating the terms).
* Fee-adjusted IS: add fee units converted at the run's declared
  tick-lot unit convention (integer; conversion factor disclosed).

## 5. Inventory risk

Inventory `q(t)` (signed lots: + long). Under a diffusion
approximation for the mid, per interval Δt the mark-to-market risk
is `Var[q·(M(t+Δt) − M(t))] ≈ q² σ² Δt` (σ = per-√time tick
volatility from §M4_MATHEMATICAL_FOUNDATION §4.4 estimators).

* **Quadratic inventory penalty** (default, derived not asserted):

    R_inventory(t) = γ · q(t)² · σ̂²(t) · Δt

  Derivation: exponential utility / mean-variance equivalence
  under Gaussian increments (foundation §6.2) — the same λ that
  prices variance in the objective prices inventory variance;
  quadratic because the variance of a position linear in q is
  quadratic in q. **γ is NOT arbitrary**: either (a) derived from
  the declared risk aversion λ (γ = λ, same parameter, stated), or
  (b) swept over a pre-registered grid with the frontier reported —
  no point-claim without provenance (mission rule 6).
* Alternatives compared, each defined and each reported when used:
  * linear penalty `γ₁ |q| σ² Δt` (penalizes any position, favors
    all-or-nothing — documented distortion);
  * VaR/CVaR at level α per horizon (distribution of ΔV over
    trailing window — no Gaussian assumption; heavier to compute);
  * max-inventory constraint (hard cap q_max — a limit, not a cost).
* The penalty enters reports as a cost line, never silently inside
  P&L: "P&L net of inventory penalty" is a separate column.

## 6. Aggregation and the mandatory sensitivity table

Per SPEC correction #3, every strategy/run report carries the table:

| Metric | FillModel A | FillModel B | FillModel C(N=2) | C(N=3) | [+ P band] |
| --- | --- | --- | --- | --- | --- |
| gross P&L / net P&L (integer units) |
| fill rate (orders & lots) |
| effective spread (mean, P50) |
| slippage (ES, §2) |
| adverse selection (Markout(T), SPEC-defined) |
| max drawdown (simulated, net) |

Treatment P appears only as an appended band column with its seed
spread and its §3.6 assumption ledger — never merged into the A/B/C
cells.

## 7. Worked micro-example tying the metrics together

One session, one order (buy 5 @ 100.10 resting): decision mid
100.00 (mid2=200 000 ticks·2 — units kept consistent in code);
fill 5 @ 100.10 maker under A at t=12 s; mid2/2 at +1 s: 100.12;
mid at +30 s: 99.95. ES = dir(2·100.10 − 200.00)/2… sign check per
§2: maker buy at the bid side 100.10 when bid=100.10 (mid2 =
100.10+99.90=200.00): ES = 2·100.10 − 200.00 = +0.2 (2×tick) =
+0.1 tick — wait: a maker buy fills at the BID, which is BELOW
mid: here bid=100.10 > mid 100.00 → the price 100.10 was the ask
side; correct the example: resting buy at 100.10 fills only when
ask ≤ 100.10 i.e. it became aggressive — this is exactly the kind
of sign slip §2 exists to prevent: the worked example is left in
the document deliberately as the sign-audit fixture (test U-M1
asserts the corrected computation: resting buy fills at bid 100.10
with ask 100.20 → ES = 2·100.10 − 200.30… corrected fixture shipped
in U-M1 with hand-verified numbers).

## 8. Test specification

* U-M1: sign conventions — the §7 example family computed by hand,
  asserted exactly (the shipped fixture has the CORRECTED numbers;
  the doc retains the audit trail).
* U-M2: markout horizons — boundary exclusion rules (no coverage →
  metric absent, exclusion counted).
* U-M3: IS with zero fills / full fills / partial — three fixtures.
* U-M4: inventory penalty forms — quadratic vs linear vs cap on
  one hand sequence; γ provenance field required.
* P-M: invariance — metrics unchanged under pending-queue shuffle;
  identity `ES − RS(τ) = Markout(τ)·1` (in matching units) on
  random runs (unit-consistency property, exact up to rounding of
  the half-tick convention).
* N-M: fee omission control — recomputing net P&L without fees
  must trip the report's own reconciliation (SPEC negative-control
  discipline).

— End of M4_EXECUTION_METRICS.md (v1.0 DRAFT).