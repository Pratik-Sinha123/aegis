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

* **Quoted spread** (pre-trade): `s_quoted(t_decision)` = a − b
  ticks.
* **Effective spread** (per own fill at price `P_f`; cost-positive;
  half-tick precision via integral `mid2`, value in TICKS):

    ES = dir · (2·P_f − mid2(t_pre)) / 2

  where `t_pre` is the last book state visible BEFORE the decision
  (leakage-free definition). ES > 0 = filled worse than the
  pre-decision mid (a taker at the touch pays the half-spread
  +s/2); ES < 0 = filled better than mid (a maker at the far touch
  earns −s/2). **T1-review correction (F3):** the v1.0 formula
  omitted the /2 normalization while its own examples used these
  conventional values, and carried garbled interpretation prose —
  both fixed here; odd values mean half-ticks when mid is
  fractional. Worked example: a=100, b=98 → mid=99; taker buy at
  100 → ES = +1 tick; maker buy at 98 → ES = −1 tick.
* **Realized spread** (per fill, horizon τ):

    RS(τ) = dir · (2·P_f − mid2(t_pre + τ)) / 2

  The spread measure net of the subsequent mid move. Exact
  identities (T1-review corrected; all in ticks):

    Markout(τ) = −RS(τ)                    (algebraic identity, §3)
    ES − RS(τ) = dir · (mid(t_pre+τ) − mid(t_pre))   (signed drift)

  Worked example: buy at 100, pre-mid 99; mid still 99 at τ →
  RS = +1, Markout = −1 (paid a tick, not recovered); mid at τ
  = 100.4 → RS = −0.4, Markout = +0.4 (favorable).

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
  at +1 s mid2/2 = 100.4 → Markout(1 s) = +0.4 favorable;
  ES at t_pre (mid 99.8) = +0.2 → the trade was 0.2 worse than
  pre-mid but 0.4 better one second later → net favorable 0.2;
  realized-spread view (T1-review normalization): RS(1 s) =
  dir·(2·100 − 200.8)/2 = −0.4 tick (earned) and Markout = −RS =
  +0.4 ✓.

## 4. Implementation shortfall

Benchmark chosen explicitly and disclosed per run. Default:
**arrival price** (mid at `t_decision` of the parent order).

    IS = dir · Σ_k (P_k − P_bench) · q_k      [cost-positive: >0
         + dir · (P_close − P_bench) · q_unfilled   = we lost]

(T1-review correction F4: v1.0's second term read `P_bench −
P_close`, flipping the residual's sign — the formula-literal
reading gives −4 where the worked example correctly uses +4. The
unfilled residual of a BUY in a rising market is a real loss: it
is assumed completed at `P_close` — the revised-paper-portfolio
convention; the cash-residual alternative is reported as a
secondary line, since the convention choice changes the number.)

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

The v1.0 of this section preserved a deliberately uncorrected
sign-slip as an audit trail; the T1 review hand-verified the
corrected computation, which is now the text (U-M1 asserts these
exact numbers, and its negative variant reproduces the original
slip as a must-fail case):

One order: resting buy 5 lots at bid 100.10 with ask 100.20
(s = 10 ticks, mid2 = 200.30, mid = 100.15). Maker fill of all 5
at 100.10 at t = 12 s.

* ES = dir·(2·100.10 − 200.30)/2 = (200.20 − 200.30)/2 = **−5
  ticks** (passive fill, better than mid).
* At +1 s the mid rises to 100.20 (mid2 = 200.40): Markout(1 s) =
  dir·(100.20 − 100.10) = **+0.10 tick** favorable; RS(1 s) =
  −Markout = −0.10 tick.
* A taker buy at the ask 100.20 instead: ES = (2·100.20 −
  200.30)/2 = **+5 ticks** (paid the half-spread).
* IS with bench = decision mid 100.15: maker path IS =
  5·(100.10 − 100.15) = −0.25 tick-lots (better than bench);
  taker path IS = 5·(100.20 − 100.15) = +0.25.
* Inventory penalty form check (γ = λ declared): R = λ·q²·σ̂²·Δt
  with provenance fields emitted.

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
  identity properties on random runs (T1-review corrected):
  `Markout(τ) = −RS(τ)` exactly, and `ES − RS(τ) =
  dir·(mid(t_pre+τ) − mid(t_pre))` exactly (integer-exact in
  2×tick units; the v1.0 "ES − RS = Markout" identity was false
  and is retained in U-M1's negative variant as a must-fail case).
* N-M: fee omission control — recomputing net P&L without fees
  must trip the report's own reconciliation (SPEC negative-control
  discipline).

— End of M4_EXECUTION_METRICS.md (v1.0 DRAFT).