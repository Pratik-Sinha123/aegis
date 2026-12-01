# M4 — Mathematical Foundation (v1.0 DRAFT, awaiting independent review)

**Status: DESIGN. Nothing implemented. This document derives the
mathematical models that determine the M4 execution simulator's
architecture.** It is not a change to any frozen contract: M1–M3 and
G4 remain frozen; CR-5 remains proposed, not approved, and the
recorded v1.1 anchor FAIL verdicts stand unchanged.

Standing dependencies stated up front (per SPEC_v1.2 §2):

* The current feed (100 ms depth diffs + REST snapshots) supports
  book-state models only. **Trade-side models (fill probability
  calibration, execution-vs-cancellation attribution, Hawkes
  diagnostics at sub-100 ms scales, FillModel B/C validation) require
  the aggTrade stream, which is NOT yet ingested** (M4_DATA_REQUIREMENTS
  §1–2). Every model below states whether it is estimable today.
* The anchor comparison limitation (top-N snapshot domain; CR-5
  rev 2 pending) bounds how deep the replayed book is provably exact.
  Any M4 statistic computed on levels beyond the anchor window
  inherits that uncertainty and must be reported with the anomaly
  inventory, never silently.
* Zero market impact is assumed and must be disclosed in every M4
  report (SPEC safeguard §2.6): own orders are invisible to the
  replayed market.

## 0. Notation

* Prices in integer ticks (`PriceTicks`), quantities in integer lots
  (`QuantityLots`); both are exact integers everywhere in the
  engine. Floating point appears only in statistical estimates and
  diagnostics, never in a financial price, quantity, fee, or P&L.
* `mid(t) = (best_bid(t) + best_ask(t)) / 2` — rational midpoint in
  tick units; when the sum is odd, mid is a half-integer in ticks
  (kept as integer 2×mid internally: `mid2(t) = best_bid + best_ask`).
* `b(t), a(t)`: best bid/ask prices in ticks. Spread `s(t) = a - b`
  ticks (≥ 0).
* `Q_p(t)`: displayed quantity (lots) at price `p` on the side of
  interest, from the replayed L2 book.
* `V_p(Δ)`: aggressed volume traded at price `p` over interval Δ
  (from aggTrade; currently unavailable — see §2.6).
* Side convention: a **bid** (buy order) rests below the mid; an
  **ask** (sell order) above. `side ∈ {Buy, Sell}` for own orders.

## 1. Probability framework

### 1.1 The operational filtration — what the strategy can know

M4 is a discrete-event simulation over a recorded, totally ordered
stream of events (market data, own-order events). The information
available to a simulated strategy at local decision time `t` is the
**receive-time filtration**:

    F_recv(t) = σ( every market event with receive_time ≤ t,
                   every own-order event with receive_time ≤ t )

Two distinct time orders exist and must never be conflated:

* **Exchange event time** (venue chronology) is carried by the
  frozen sequencing rules (`U/u` update ids) and by aggTrade
  timestamps. It defines the true book evolution and is used to
  RE-DERIVE the book, never to decide.
* **Local receive time** is the monotonic clock at which events
  become usable. Only `F_recv(t)` may drive decisions.

**No-lookahead rule (formal).** A simulated decision at time `t` is
a (deterministic or seeded-random) function whose inputs are
`F_recv(t)`-measurable only. The simulator enforces this
mechanically: the decision callback is invoked with a read-only view
of state built exclusively from events already delivered to it, and
the event scheduler never exposes an event with receive_time > t
(M4_EVENT_MODEL §4 proves this by construction and by test).

### 1.2 Conditional probability and expectation

`E[X | F_t]` is the best estimate of `X` given the information `F_t`
(tower property: `E[E[X|F_t]|F_s] = E[X|F_s]` for `s ≤ t`). Used
for: expected filled quantity, expected cost of a schedule, expected
queue depletion. Every estimator of a conditional expectation in M4
must state its conditioning set explicitly — an estimate conditioned
on more than `F_recv(t)` is leakage (negative controls in
M4_STATISTICAL_FRAMEWORK §9 detect it).

### 1.3 Stopping times

A random time `T` is a stopping time w.r.t. `F_recv` iff
`{T ≤ t} ∈ F_recv(t)` for all `t`. **Claim: `T_fill`, the time of an
own-order fill under FillModels A/B/C (§5), is a stopping time.**
Each model defines `T_fill` as the first receive-time at which an
observable trigger occurs (a trade at/through the order price),
i.e. `T_fill = inf{ t : trigger_event delivered by t }`; the event
`{T_fill ≤ t}` is determined by events received by `t`, hence in
`F_recv(t)`. This is exactly why fill statistics computed by M4 are
well-posed and why they can be validated without future information.

### 1.4 Markov structure

Given intensities fixed over a short window, the queue position
process (§3) is a pure-death/pure-birth Markov chain in lot units.
When intensities are covariate-driven (spread, imbalance, vol), the
augmented state `(Q_ahead, Q_behind, covariates)` is Markov under the
covariate model. Markov structure matters for implementation
complexity: the C++ fill engine only needs the current state + the
next event, not the full history — matching the O(1)-per-event
budget of the existing connector design.

### 1.5 Continuous-time vs discrete-event

M4 is **discrete-event**: state jumps at arrivals; between events
nothing changes. Continuous-time idealizations (diffusions) appear
only inside derivations — e.g. the inventory-risk quadratic (§4.5 of
M4_EXECUTION_METRICS) and Almgren–Chriss (§6) — where they must be
re-derived as limits of the event process before being trusted; each
carries its assumption ledger (§7).

### 1.6 Counting processes, survival, hazard

For an event count `N(t)` with intensity `λ(t)`: the compensator is
`Λ(t) = ∫₀ᵗ λ(s) ds`; in expectation `E[N(t)] = Λ(t)`. For a waiting
time `T` to the m-th event: survival `S(τ) = P(T > τ) = P(N(τ) < m)`,
density `f(τ)`, hazard `h(τ) = f(τ)/S(τ)` — the instantaneous rate
of the event given it has not yet occurred. Hazards are the natural
language for fills (§4): "given my order has not filled in the first
10 s, what is its per-second fill rate now?" Under a homogeneous
Poisson with rate `λ`, `h(τ) = λ` constant (memoryless); queue
depletion makes the hazard **increase** (§4.2) — a testable,
falsifiable signature.

### 1.7 Why each concept matters (map)

| Concept | Execution question it answers |
| --- | --- |
| Filtration `F_recv` | what may the strategy know when it acts (leakage) |
| Stopping time | is "time of fill" well-posed and computable online |
| Conditional expectation | expected fill qty, expected cost, expected queue |
| Counting process / compensator | trade & cancel intensities; event-rate forecasts |
| Survival / hazard | P(fill within τ); how fill risk evolves while resting |
| Markov chain | efficient queue simulation; state-space policies |
| Point process (Poisson/Hawkes) | are arrivals clustered; is memory in the flow |

## 2. Order-flow modelling

### 2.1 Poisson baseline (estimable NOW, with caveats)

Model: events at a given level (net displayed-quantity changes) occur
as a homogeneous Poisson process `N(t) ~ Poisson(λt)`; inter-arrival
times exponential, independent, memoryless. Likelihood for `n`
events in window `T`:

    L(λ) = λⁿ e^{-λT};  MLE λ̂ = n/T

Fisher information `I(λ) = T/λ`; asymptotic 95% CI
`λ̂ (1 ± 1.96/√n)`. Worked example (illustrative numbers, not
market data): a level changes 1000 times in 600 s → λ̂ = 1.667/s,
CI [1.564, 1.780].

**Caveat that dominates everything else:** the depth stream shows
*net* quantity changes (§3.1): a change `-3 lots` at `p` could be an
execution, a cancellation, or a smaller arrival plus larger cancel.
Without aggTrade, `λ` estimated from depth mixes mechanisms with
different economic meanings (execution intensity depletes queues and
fills us; cancellations deplete queues too but reflect withdrawn
liquidity). The Poisson baseline on depth-change events is therefore
a *book-dynamics* model, not an *order-flow* model. It is estimable
today and useful as a null model; flow decomposition (arrivals /
executions / cancels) waits for aggTrade (§2.6).

### 2.2 Hawkes process

Self-exciting intensity with exponential kernel:

    λ(t) = μ + Σ_{tᵢ < t} α e^{-β(t - tᵢ)}

* **Branching ratio** `η = α/β`: expected number of direct
  descendants of one event. Stationarity (existence of a
  stationary version) requires `η < 1`.
* **Expected count** on [0, T] (stationary): `E[N] ≈ μT / (1 - η)`
  for large T.
* **Interpretation**: `μ` baseline exogenous rate; `α` per-event
  jump; `1/β` excitation decay time.
* **Estimation**: MLE, no closed form; log-likelihood
  `ℓ = Σ log λ(tᵢ) - ∫ λ` computed recursively
  (`R_i = e^{-βΔ_i} R_{i-1} + 1`; `λ(tᵢ) = μ + α R_i`) and maximized
  numerically (L-BFGS; bounded parameters; multi-start to dodge
  flat local optima).
* **Diagnostics**: time-rescaling theorem — transform arrivals by
  `Λ(tᵢ)`; under correctness the transformed inter-arrivals are iid
  Exp(1) (QQ plot against unit exponential; KS test). Held-out
  predictive likelihood vs the Poisson baseline (and AIC/BIC on
  training).

### 2.3 Hawkes vs Poisson — the decision rule (do NOT assume Hawkes)

Hawkes is adopted for a given stream/time-scale only if ALL hold:

1. Stationarity check `η̂ < 1` with CI excluding 1;
2. Out-of-sample log-likelihood beats the Poisson fit (held-out
   blocks, walk-forward);
3. Time-rescaled residuals pass the Exp(1) test for Hawkes but FAIL
   for Poisson (clustered inter-arrivals).

If any fails, the Poisson baseline stands. **Identifiability from
the current feed:** depth events are observed at ≤ 10 Hz (100 ms
diff cadence, batched update ids). Excitation decaying faster than
~100 ms is structurally invisible → `β` is only identifiable on
scales ≳ 100 ms; sub-100 ms clustering (where much real self-
excitation lives) is unidentifiable without aggTrade, whose events
carry millisecond venue timestamps. State this in every Hawkes
report; do not silently report `β` fits from batched data as if they
resolved the fine scale.

Illustrative synthetic check (labeled synthetic, for the test
suite): simulate Poisson λ=2/s for 600 s (n≈1200): a Hawkes fit
returns η̂ ≈ 0.02–0.05 (indistinguishable from zero) — the decision
rule correctly keeps the Poisson baseline. Simulate a true Hawkes
(μ=0.5, α=1.0, β=3.0, η=1/3) at millisecond resolution: η̂ recovers
≈ 1/3 and Poisson residuals fail; at 100 ms batching both
signatures largely wash out — demonstrating the data-resolution
limit empirically inside the unit tests.

### 2.4 Arrivals, cancellations, executions — the three channels

With aggTrade jointly time-aligned to the depth replay, per price
level `p` and event window: net depth change `δQ_p`, traded volume
`V_p` (lots, executions).

With `E_p = V_p` (executed volume at `p`, valid for executions
against displayed quantity; iceberg replenishment appears as
arrivals — A8):

    A_p − C_p = δQ_p + V_p   (net displayed change plus executions)
    hence  A_p ≥ max(0, δQ_p + V_p)
           C_p ≥ max(0, −(δQ_p + V_p))

**T1-review correction (was garbled in v1.0).** The bounds are
what is identified in general: an execution and a simultaneous
arrival can mask each other inside one 100 ms diff. Trade and
depth streams share NO sequence identifier (trade aggregate ids
and depth `U/u` are disjoint id spaces), so cross-stream ordering
is observable only via venue ms timestamps, with same-millisecond
trade/diff ordering structurally unresolvable — an explicit
alignment-uncertainty class (M4_DATA_REQUIREMENTS §5). Exact E/C
attribution is claimed only for batches whose trades and net
changes are unambiguous within that window; everything else is
reported inside the uncertainty class. The identifiability table
(M4_DATA_REQUIREMENTS §3) lists which parameters are
point-identified, bound-identified, or scenario-only.

## 3. Queue-position mathematics (the central object)

### 3.1 What aggregated L2 can and cannot show

Per level `p`, the replayed book shows `Q_p(t)` — displayed lots.
Its jump evolution at each event:

    Q_p(t⁺) = Q_p(t⁻) + A_p − E_p − C_p

with `A_p` new displayed arrivals, `E_p` executions against the
level, `C_p` cancellations (all ≥ 0, integer lots). Observable from
depth alone: the **net** `A_p − E_p − C_p`. With aggTrade: `E_p =
V_p` (executed volume at `p`; Binance spot executions consume
displayed quantity). Iceberg orders caveat: an iceberg's display is
its visible part only; reveals behave like fresh arrivals and
executions may exhaust the display while the iceberg replenishes —
`Q_p` then understates true resting interest. No data available to
us measures hidden size; treat as a stated limitation (§7), bounded
by scenario analysis (treatment C).

**Never observable:** the FIFO ordering of lots within the level.
Our own position — `Q_ahead(t)` lots between us and the front of the
queue — is a **latent variable**. M4 never claims queue
reconstruction (SPEC correction #3: simulating exact queue
positions invents maker alpha).

### 3.2 Own-order setup

Own passive order: side, price `p`, size `n` lots, submit-receive-
time `t₀`. At placement (zero-impact assumption): the venue book is
unchanged by us; the pre-existing displayed quantity `Q_p(t₀)` is
**entirely ahead** of us under FIFO: `Q_ahead(t₀) = Q_p(t₀)`, and
`Q_behind` grows with later displayed arrivals `A_p` at `p`.

### 3.3 Treatment A — Optimistic (frozen FillModel A)

**Assumption:** our order sits at the FRONT of the queue:
`Q_ahead ≡ 0` from `t₀` on. **Update equations:** none needed — fill
trigger is the first aggressor trade AT `p` of volume `V ≥ 1` lot
after our arrival; fill quantity `min(n_remaining, V)` per such
trade. **Bias:** optimistic by construction; overestimates fill
probability, underestimates time-to-fill; the bias grows with true
queue length and is largest exactly when touch liquidity is large
and cancellations dominate executions (busy-but-not-trading
levels). **Invalid when:** any real queue exists (always, on
Binance) — A is a deliberate bound, not a model. **Worked example:**
resting bid 5 lots at `p`, true queue ahead 50 lots. Trades at `p`:
20, then 30, then 12 lots. A: filled 5 on the first trade (front of
queue). Truth (FIFO): 0 after the first trade (20 < 50), 0 after the
second (exactly reaches us — the 51st lot is ours if the 50 ahead
were intact; cancels make it ambiguous), ≥ 7 by the third. A's error:
an entire fill claimed 2 events early.

### 3.4 Treatment B — Conservative (frozen FillModel B, default)

**Assumption:** fills only on evidence that the level was fully
swept: the first trade printing THROUGH `p` (strictly worse price
for our side; a bid at `p` fills when a trade prints at any price
`p' < p`). Price-priority logic: a market order printing at `p' < p`
must first have consumed ALL displayed quantity at every price in
`(p', p]` — including our level — so B's trigger is a **sufficient
(provably-conservative)** condition: no assumption about queue
order is made. **Update equations:** `T_fill = inf{ t ≥ t₀ :
trade at p' ≺ p }`; fill quantity = full remaining (the sweep
consumed the level). Partial fills are impossible under B — a
definitional artifact to document. **Bias:** pessimistic in time
(fills only when price actually trades through, ignoring that the
queue ahead may clear via cancels — the dominant real-world
depletion channel on quiet levels); optimistic in nothing. **Invalid
when:** cancellation-driven depletion dominates (B then never fills
orders that in reality filled at touch) — exactly the regime where
maker alpha estimates are most fragile. **Worked example:** same
book; trades at `p`: 20, 30 (queue swept at exactly 50), 12 @ `p`,
then a print at `p−1` tick. B: no fill until the `p−1` print; then
full 5-lot fill. Versus A: filled two events earlier.

### 3.5 Treatment C — Pessimistic N trade-throughs (frozen FillModel C)

**Assumption:** B's trigger must fire `N ≥ 1` distinct times before
filling (default sensitivity N ∈ {2, 3}; C(1) ≡ B). **Rationale:** a
single print through `p` proves the level was consumed at that
moment, but between our arrival and that print the level may have
been replenished (new arrivals) so that a through-print proves only
the state at ITS time; requiring N independent sweeps bounds
queue-reconstruction error upward. **Bias:** strictly more
pessimistic than B; the bound is not a probability — it is a
scenario. **Worked example (C(2)):** the B example fills at the
SECOND through-print: first `p−1` print sweeps the (re-built) level;
a second through-print must occur; the order fills then.

### 3.6 Treatment P — probabilistic queue allocation (M4 research extension)

**Status: NOT one of the frozen models. A calibrated, seeded,
Monte-Carlo layer reported BETWEEN the A and B bounds; never mixed
into the mandatory A/B/C sensitivity table.**

**T1-review revision (F1):** the v1.0 draft applied exchangeable
removal to ALL depletion — wrong: executions are FIFO FRONT
removals and must be a separate deterministic channel. The
**two-channel update** (per event, never batched over a window):

* **Execution channel (deterministic):** price-time priority
  consumes the front of the queue — `Q_ahead⁺ = max(0,
  Q_ahead − E_p)` with `E_p` the aggTrade-executed lots at `p`.
* **Cancellation channel (exchangeable):** each cancelled lot is
  removed uniformly at random from the REMAINING displayed lots
  `Q_p′ = Q_p − E_p` (new arrivals applied first; arrivals never
  change `Q_ahead`, only the population):

    Q_ahead′ = max(0, Q_ahead − E_p)
    E[Q_ahead⁺] = Q_ahead′ · (1 − C_p / Q_p′)
    Var = C_p·(Q_ahead′/Q_p′)·(1−Q_ahead′/Q_p′)·(Q_p′−C_p)/(Q_p′−1)

`Q_ahead(τ)` is a death process (deterministic + random steps);
first fill = hitting time of 0, own lots then fill lot-by-lot
(§4.3). Fill probability is computed by seeded Monte-Carlo over
the event stream (SPEC §2.4: ≥ 5 pre-registered seeds; report the
seed band, never a single draw).

**Cancellation-location scenario parameter (F12 — NOT an
estimated probability).** Under exchangeability the per-cancelled-
lot ahead-removal probability is DERIVED — `Q_ahead′/Q_p′` — not a
free parameter. Reported sensitivity is a TILT scenario grid
`b ∈ {−1, −0.5, 0, +0.5, +1}` over cancellation-location bias
(`b = 0` exchangeable; `b > 0` cancels concentrated toward the
front = pessimistic for us; `b < 0` toward the back = optimistic),
labeled SCENARIO in every table. It is never described as
calibrated or estimated: **no data obtainable identifies
cancellation location.**

**Boundary cases (enumerated, per the T1 review):** zero queue
ahead (any execution fills us; P degenerates to the touch case);
all displayed quantity ahead (cancels remove ahead w.p. 1); no
cancellation (P is deterministic E-subtraction); all-execution
deterministic; all-cancellation pure hypergeometric; arrivals
mid-interval (population update only); partial own execution
(own lots fill once Q_ahead = 0). **When invalid:** iceberg
replenishment (masked as arrivals), queue-position-dependent
cancellation strategies, sub-100 ms dynamics invisible in the
depth cadence, and the E/C split itself (§2.4 bounds) — assumptions
ledger A4.

**Worked examples (hand-verified in the T1 review):** `Q_p = 100`,
`Q_ahead = 40`; one event with `E_p = 6`, `C_p = 4`:
`Q_ahead′ = 34`, `Q_p′ = 94` → `E[Q_ahead⁺] = 34·(1 − 4/94) ≈
32.55`, Var ≈ 0.894, SD ≈ 0.95. Pure-cancel event (`E_p = 0`,
`C_p = 10`): `E[Q_ahead⁺] = 36`, Var = 10·0.4·0.6·(90/99) ≈ 2.18,
**SD ≈ 1.48** (v1.0's "SD ≈ 2.8" was an arithmetic error — T1
review F10). Five consecutive pure-cancel events of `C = 10`
(no arrivals): `E[Q_ahead] ≈ 40·0.9⁵ ≈ 23.6` — seed spread
reported. **Identifiability:** depletion intensity estimable from
depth; the E/C split bound-identified + same-ms uncertainty class
(§2.4); the cancellation-location tilt is scenario-only — never
called calibrated.

### 3.7 The three (plus one) treatments in one table

| Treatment | Trigger | Uses aggTrade | Frozen? | Nature |
| --- | --- | --- | --- | --- |
| A Optimistic | first trade AT `p` | improves (exact V) | yes | bound (upper) |
| B Conservative | first trade THROUGH `p` | improves (exact V, price) | yes | bound (lower), default |
| C Pessimistic | N trade-throughs | same as B | yes | bound (lower-lower) |
| P Probabilistic | MC hitting of `Q_ahead = 0` | required (E/C split) | no — extension | distribution between bounds |

**Factorization (T1 review F8).** Fill determination is the product
of two separable experimental factors: (i) **trigger evidence**
(what a trade print is allowed to prove) and (ii) **queue-allocation
assumption** (where our lot is assumed to sit). The frozen models
pin specific pairs: A = (at-p trigger, front allocation, per-trade
partial fills min(n, V)); B = (through-p trigger, full-sweep
allocation, atomic fill); C = (N-through trigger, full-sweep,
atomic); P = (at-p trigger, probabilistic allocation §3.6,
per-lot). The mandatory A/B/C sensitivity table is UNCHANGED by
this factorization — it exists so that P's allocation factor can
be varied WITHOUT redefining the frozen models. Partial-fill
allocation and TIF are further independent axes (TIF per SPEC
§5; partial allocation per model row above).

## 4. Fill probability

### 4.1 Definition

    P(T_fill ≤ τ | X_t),  X_t = (side, p, Q_ahead-model, spread s(t),
                             intensities λ̂(t), imbalance I(t), vol σ̂(t),
                             time-of-day)

`T_fill` = time to FIRST fill (stopping time, §1.3). All
conditioning variables must be `F_recv(t)`-measurable estimators
(trailing windows ending at `t`; §4.4).

### 4.2 Baseline derivation (Poisson + deterministic queue)

**M0a — unit-lot model.** Trade events at `p` arrive as a Poisson
process of rate `λ` and each executes exactly one lot. An order
with `m = Q_ahead + 1` lots-to-front fills when cumulative
executed volume at `p` reaches `m`:

    P(T_fill ≤ τ) = 1 − Σ_{k=0}^{m−1} e^{−λτ} (λτ)ᵏ / k!

(survival S(τ) = probability of fewer than `m` executed lots by
`τ` = P(N(τ) ≤ m−1)). Hazard: `h(τ) = λ · P(N(τ) = m−1) / S(τ)`;
for `m = 1`, `h = λ` constant (memoryless); for `m > 1` the hazard
INCREASES in τ from 0 toward the asymptote `h → λ` (Erlang IFR —
verified numerically in the T1 review: m=10, λ=2 → h(2 s)=0.027,
h(5 s)=0.546, h(10 s)=1.164, h(20 s)=1.563, h(50 s)=1.822 → 2).
This is a strong, falsifiable signature: if empirical fill hazards
of resting orders DECREASE, the homogeneous-Poisson premise is
wrong; test specified in §4.6.

**M0b — compound-Poisson model (T1 review F2; mandatory for
random trade sizes).** With trade arrivals Poisson(λ) and iid
sizes `V_i ≥ 1` lots (empirical distribution from aggTrade), the
executed volume is a compound Poisson sum `Y(τ) = Σ_{i≤N(τ)} V_i`,
and

    P(T_fill ≤ τ) = P(Y(τ) ≥ m)
    E[Y(τ)] = λτ·E[V];   Var[Y(τ)] = λτ·E[V²]

Special cases: deterministic size `V = v` reduces EXACTLY to the
count formula with `⌈m/v⌉` events required (`P = 1 − Σ_{k<⌈m/v⌉}
Pois(k; λτ)`) — NOT to the unit-lot formula; unit sizes are the
`v = 1` special case. General sizes: Panjer recursion for
Panjer-class size distributions, seeded Monte-Carlo otherwise.
**The unit-lot model is NOT a bound for the compound model:** at
EQUAL executed-lot rate (20 lots/s), deterministic sizes v = 1,
2, 4 give P(fill by 0.5 s) ≈ 0.542, 0.560, 0.456 (T1-review MC) —
non-monotone in v. Trade-size distribution is therefore a first-
class model input, not a refinement.

### 4.3 Partial fills and expectations

Own size `n` lots; lots execute one-by-one (FIFO). For `k ∈ [0, n]`:

    P(exactly k lots filled by τ) = P(N(τ) ∈ [m + k − 1, m + k))
    (with the convention that the n-th lot fills and the order is
    done when N(τ) ≥ m + n − 1)

    E[filled by τ] = Σ_k k·P(k) ;  E[T_full fill] ≈ (Q_ahead + n)/λ_lot

Worked example (T1-review corrected numbers): `Q_ahead = 9`,
`n = 5`, `λ = 2`/s (unit lots), `τ = 10` s → `m = 10`; `λτ = 20` ≫
`m` → P(fill) = 99.50% (P(N(10) ≤ 9) = 0.50% — v1.0's "0.005%"
was a percent-notation error, F11); for `τ = 2` s: `λτ = 4`,
P(N ≥ 10) = 0.813% — the queue is the whole story at short
horizons. E[T_first fill] = m/λ = 5 s.

### 4.4 Covariates without leakage

All measured at decision time `t` from trailing windows `[t−W, t]`
(no overlap into the future; W pre-registered):

* Spread `s(t)` — current book.
* Queue estimate `Q̂_ahead` — from §3 (scenario value or P-MC mean).
* Execution intensity `λ̂_p(t)` — trailing count of aggressed lots
  at `p` / W (aggTrade required).
* Imbalance `I(t) = (ΔQ_bids − ΔQ_asks) / (ΔQ_bids + ΔQ_asks)`
  over the trailing window (depth-estimable NOW; a standard
  book-pressure proxy; magnitude ≤ 1).
* Volatility `σ̂(t)` — RMS of mid moves over trailing window,
  integer-tick data, FP only in the estimate.
* Time-of-day — calendar bucket (its calibration must be
  train-only; regime overfitting risk documented in the statistical
  framework).

### 4.5 Model ladder

1. **M0 closed-form Poisson-queue** (§4.2) — analytic, no data
   needed beyond `λ̂`; the mandatory null model.
2. **M1 logistic / proportional-hazards regression on covariates**
   (Cox PH: hazard `h(τ|X) = h₀(τ) exp(βᵀX)`) — needs aggTrade for
   labels; trained walk-forward, evaluated by out-of-sample
   discrimination and calibration plots, never by training AUC.
3. Anything richer (GBM/NN) only after M1 beats M0 out-of-sample
   under the full framework — the project's research history (AUC
   0.51 direction models; regime-luck collapses) mandates this
   ladder; predictive-accuracy is not acceptance
   (M4_ACCEPTANCE §2).

### 4.6 Tests for this section

* Closed-form vs Monte-Carlo agreement for M0 (exact binomial/
  Poisson tail vs seeded MC, tolerance by CI).
* Increasing-hazard signature test on synthetic data (should pass)
  and as a null-rejection diagnostic on real data (result reported,
  either way).
* Leakage test: recompute every covariate with a window shifted +1
  event into the future → the calibration pipeline must FAIL its
  own audit (negative control NC-L, M4_STATISTICAL_FRAMEWORK §9).

## 5. Fill models A/B/C — frozen semantics, mathematical statement

Read from SPEC_v1.2 (correction #3) and M3_DESIGN correction #4 —
NOT reinvented. These are **execution assumptions about what a
trade print proves about our latent queue position**; they are NOT
time-in-force policies (GTC/IOC/FOK are order instructions —
SPEC §5 rules; the two axes combine freely: an IOC bid may or may not
fill under any of A/B/C).

For a resting bid at `p` (ask: mirror), with the trade stream
`{(price, volume, time)}` after our arrival-time `t₀`:

* **A (Optimistic):** `T_fill = inf{ t ≥ t₀ : trade at price = p }`;
  per-trade fill `min(n_remaining, V)`. Partial fills possible.
* **B (Conservative, default):** `T_fill = inf{ t ≥ t₀ : trade at
  price < p }`; fill = full remaining (sufficient-condition sweep).
* **C (Pessimistic, N ≥ 1):** `T_fill` = time of the N-th distinct
  through-print; fill = full remaining. C(1) = B.

**Same scenario, three outcomes** (worked example, one print
sequence): book bid 50 lots at `p = 100.10`; we rest 5 lots at
`100.10`. Prints: `20 @ 100.10`; `30 @ 100.10`; `12 @ 100.09`;
`8 @ 100.09`.

| Model | Outcome |
| --- | --- |
| A | 5 filled at print 1 (front of queue) |
| B | 5 filled at print 3 (first through-print, `100.09`) |
| C(2) | 5 filled at print 4 (second through-print) |

Truth is unknowable from aggregated L2 — which is the point: the
mandatory A/B/C table (SPEC) brackets the unknowable. P (§3.6)
estimates within the bracket, clearly labeled as model output.

## 6. Optimal execution (stochastic control module)

### 6.1 Almgren–Chriss — derivation and honest scope

Discrete-time execution of `X` lots over horizon `T = Nτ`; schedule
lots `x_k` held after slice k (`x₀ = X`, `x_N = 0`); per-slice rate
`v_k = (x_{k−1} − x_k)/τ`. Price (arithmetic random walk):

    S_k = S_{k−1} + σ √τ ξ_k − g(v_k),  ξ_k ~ N(0,1),  g(v) = γ v
(permanent impact), execution at `S̃_k = S_{k−1} − h(v_k)`,
`h(v) = η v + η'` (temporary, incl. fixed spread cost).

Expected cost (derived by telescoping the execution-price sum;
permanent-impact terms collapse to a schedule-independent constant):

    E[C] = ½ γ X² + (η̃/τ) Σ_{k=1}^{N} v_k²
    Var[C] = σ² τ Σ_{k=1}^{N} x_k²

(T1-review F7: v1.0's E[C] line carried an unfinished parenthetical;
cleaned. Units/dimensions, all stated: `γ` [ticks per lot] per
slice with `g(v) = γ·v` in ticks and `v_k` in lots/slice; `η̃`
[ticks·slice per lot²] with temporary impact `h(v) = η·v` in ticks,
`η̃ = η − γτ/2`; `σ` [ticks/√slice-time]; risk aversion `λ`
[1/(tick·lot)]; `κ` [1/time] with `cosh(κτ) = 1 + λσ²τ²/(2η̃)`;
E[C] and Var[C] in tick·lot units. The analytic laboratory runs
in FP for derivation checks ONLY; the SIMULATOR executes integer
schedules — the cross-check tolerance (T11) covers rounding.)
**Discretization-error measurement (T1 review):** the AC closed
form is compared against in-simulator execution of the same
schedule across slice counts N ∈ {10, 50, 100}; the error is
attributed to time-slicing vs event-versus-slice mapping; the
tolerance is pre-registered in `m4_controls.json` before any
comparison runs.

Mean-variance objective `E[C] + λ Var[C]` minimized over schedules
gives (Euler–Lagrange / dynamic programming on the linear-quadratic
recursion):

    x_k* = X · sinh(κ(T − t_k)) / sinh(κT),  cosh κ = 1 + λσ²τ / (2η̃/τ)

front-loaded for any risk aversion λ > 0; λ → 0 recovers TWAP
(uniform `v_k`); λ → ∞ approaches immediate liquidation. **All
assumptions false on Binance spot in exactly known ways**: linear
impact, constant liquidity & σ, arithmetic returns, no queue, no
crossing the spread. AC is therefore used as (a) an analytic
laboratory to sanity-check the simulator against a closed form, and
(b) a baseline schedule family — NOT as a claim about the venue.

### 6.2 The formal M4 optimization objective

    min_{policy π}  E_π[C] + λ Var_π(C)
    s.t.  Σ fills = X (target quantity), deadline T,
          participation: venue volume share of own aggressor
          flow ≤ ρ_max per event window,
          |inventory q(t)| ≤ q_max ∀t,
          risk limits (per-period loss, max drawdown in simulation).

λ is NOT picked arbitrarily: derive from a utility — for
exponential utility `−exp(−λ_u W)` with Gaussian costs,
mean-variance is exact with `λ = λ_u`; alternatively sweep λ over a
pre-registered grid and report the full efficient frontier
(recommended; no single-point calibration claim).

### 6.3 Extensions (formulated, not assumed superior)

State-dependent liquidity (impact ∝ 1/Q_p(t)), stochastic vol
(replace σ with σ_t calibrated per §4.4), imbalance-conditioned
short-horizon drift (only if it survives the statistical framework
— the project's positioning-signal history is the cautionary tale),
queue-aware passive placement (state = (Q_ahead-model, spread, t)),
and the limit-vs-market per-slice decision as a discrete action
space. Each extension is accepted ONLY if it beats TWAP/VWAP and
AC baselines **out-of-sample** under §M4_STATISTICAL_FRAMEWORK.

### 6.4 Baselines first — mandatory ordering

1. TWAP (uniform slices), 2. VWAP-participation (proportional to
trailing venue volume), 3. AC closed form. All three implemented
and reconciled BEFORE any optimizer/policy search; a policy is only
then evaluated as an increment over these baselines, with
pre-registered seeds and controls.

## 7. Assumptions ledger

| # | Assumption | Where | Validated how | If violated |
| --- | --- | --- | --- | --- |
| A1 | Zero market impact (own orders invisible) | everywhere | disclosure + scenario C bounds the interaction error | fills overstated; report always |
| A2 | FIFO within level; our lot is last at placement | §3.2 | venue-documented price-time priority | queue models shift; bounds unchanged |
| A3 | aggTrade volume at `p` = executions vs displayed | §2.4, §3.1 | join audit vs depth deltas | E/C split biased |
| A4 | Uniform cancellation position (treatment P only) | §3.6 | sensitivity sweep over allocation prob | P band widens; A/B/C unaffected |
| A5 | Homogeneous Poisson null for intensities | §2.1, §4.2 | Hawkes decision rule §2.3 | fill-prob M0 mis-specified; M1 replaces |
| A6 | Linear impact, constant σ/liquidity (AC only) | §6.1 | closed-form simulator cross-check | AC baseline weaker; not a venue claim |
| A7 | 100 ms depth cadence resolves relevant dynamics | §2, §3 | aggTrade ms-resolution comparison (Phase 7) | sub-cadence clustering missed |
| A8 | Iceberg size unobservable | §3.1 | none possible — stated | Q_p understates interest; C bounds |

## 8. Connection to the implementation

| Math object | C++ owner | Python owner |
| --- | --- | --- |
| `F_recv` discipline, event order | EventScheduler (M4_DESIGN §3) | leakage audits |
| Poisson/Hawkes likelihoods & decision rule | — (offline) | calibration tools, diagnostics |
| Treatments A/B/C triggers | FillModel (frozen semantics) | independent re-derivation in ledger |
| Treatment P (MC allocation) | QueueEstimator (seeded) | seed-band reports |
| Fill-probability M0 closed form | — | analytic tools + MC agreement test |
| Covariate estimators (trailing windows) | research hooks in driver | estimation, walk-forward |
| Accounting identities (next doc) | ExecutionLedger | independent execution ledger |
| AC / TWAP / VWAP schedules | Strategy plugins | reconciliation + reports |

— End of M4_MATHEMATICAL_FOUNDATION.md (v1.0 DRAFT).