# T3 Latency Model Contract (v1.0 FROZEN)

**Status: CONTRACT FROZEN before implementation.** Formalizes
`M4_EVENT_MODEL.md` §2 (seven timestamps, latency chain) and §5 (fixed /
empirical-discrete / joint models) into the exact, testable T3 contract.

**Calibration status: NOTHING in T3 is empirically calibrated.** All
synthetic distributions are configuration-declared with provenance
strings; the fixed baseline is a reproducibility baseline, not a market
estimate. The G4-observed public-mirror feed transit (~0.5–1.2 s) is an
observed fact about the *public mirror*, recorded in EVENT_MODEL §2 —
it is NOT encoded as a default parameter and NOT claimed as venue-side
latency. No parameter may be described as calibrated without measurement
evidence; parameters fitted from the 45-second T2 smoke run are
forbidden (mission §5.4).

## 1. Latency components (minimum model for the current architecture)

Per EVENT_MODEL §2, the latency chain has four components, all in integer
nanoseconds. T3 implements exactly these — no additional legs:

| Component | Leg id | Start event → End event | Units | Simulated | Configurable | Stochastic (discrete mode) | Calibrated | In `L_total` |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `L_feed` | feed | market event available → visible to strategy (`t_recv`) | ns | yes | yes | optional | **no** | yes |
| `L_decision` | decision | `t_recv` → strategy decision done (`t_decision`) | ns | yes | yes | optional | **no** | yes |
| `L_outbound` | outbound | order send (`t_send`) → venue arrival (`t_arrival`) | ns | yes | yes | optional | **no** | yes |
| `L_exchange` | exchange | venue arrival → acknowledgement visible (`t_ack`) | ns | yes | yes | optional | **no** | yes |

`L_total = L_feed + L_decision + L_outbound + L_exchange` (all adds
checked; the total is a reporting identity, not a separately drawn
quantity). No component is double-counted: order *send* (`t_send`, set
by the scheduler when the decision handler hands over the order) is
distinct from order *arrival* (`t_arrival = t_send + L_outbound`), and
`t_ack` adds `L_exchange` on top of `t_arrival` — each leg has exactly
one start and one end event.

Not in T3 (deferred, extension points documented): the notification-leg
permutation model (EVENT_MODEL §5.3 out-of-order fill notifications) —
meaningless until fill events exist (T5); the T3 `notification_at`
helper only adds `L_feed`. Fill time `t7` itself is FillModel territory
(T5), not a latency draw.

## 2. Latency equations (all ns, all checked adds, all fail-closed)

```
t_recv       = t_event   + L_feed          (visible_at)
t_decision   = t_recv    + L_decision      (decide_at)
t_arrival    = t_send    + L_outbound      (arrival_at)
t_ack        = t_arrival + L_exchange      (ack_at)
t_fillvis    = t_fill    + L_feed           (notification_at, T5 forward-compat)
```

Assumptions: single clock domain (`sim_ns`); delays non-negative; each
helper draws its leg (per §4 draw-order) and adds once. Overflow of any
sum → `time_overflow` (LatencyCode), never wrap, never clamp.

## 3. Modes

Each leg independently is one of:

* **fixed** — constant `fixed_ns >= 0`. The default configuration is the
  EVENT_MODEL §5.1 fixed baseline: all legs 0 except configurable
  outbound/exchange; T3 defaults all four to 0 (pure-logic tests) — the
  §7 worked-example values (10/50/20 ms) are TEST parameters, never
  defaults. Deterministic: no PRNG consumption.
* **discrete** — an explicitly listed distribution `{(d_i ns, w_i)}_i`,
  `d_i >= 0`, `w_i >= 1` uint64, delays strictly ascending (no
  duplicates — equal delays must be merged by the author), total weight
  `W = Σ w_i` computed with checked addition. This is the empirical
category of EVENT_MODEL §5.2 *in form only*: T3 accepts
  configuration-declared distributions; **no calibration pipeline and
  no measured parameters exist in T3**, and every distribution carries a
  provenance string recording exactly that.

## 4. Determinism: PRNG, sampling, and draw order

* **PRNG: splitmix64** (fully specified, platform-independent, no
  stdlib distribution objects — std::discrete_distribution is
  implementation-defined and cannot be used). State `s: u64`, advanced
  per draw:
  1. `s ← s + 0x9E3779B97F4A7C15 (mod 2^64)`
  2. `z ← s`; `z ← ((z xor (z >> 30)) · 0xBF58476D1CE4E5B9) mod 2^64`;
     `z ← ((z xor (z >> 27)) · 0x94D049BB133111EB) mod 2^64`;
     `return z xor (z >> 31)`
  Seed = the initial `s` (any u64, recorded in artifacts). Bitwise
  reproducibility is guaranteed by this specification on every platform
  that has exact uint64 arithmetic (both C++ and the Python validator).
* **Sampling: Lemire** (unbiased, exact): given draw `u` (u64) and
  weight total `W`: `pick = ⌊u · W / 2^64⌋` (128-bit intermediate), then
  select the smallest `i` with `cum(i+1) > pick` (binary search over
  prefix sums). No modulo bias, no rejection loops, fully specified.
* **Draw-order contract** (the replay-critical rule): the PRNG state
  advances ONLY when a *discrete* leg draws; fixed legs consume nothing.
  - `sample(leg)` (single leg): one draw for a discrete leg.
  - `sample_joint(feed, outbound, exchange)` (frozen leg order):
    `independent` coupling — one draw per discrete leg, in order feed,
    outbound, exchange (decision excluded: it is local compute and
    always sampled separately, per EVENT_MODEL §5.3 which joints only
    the (feed, outbound, exchange) triple).
    `comonotonic` coupling — ONE draw `u`; every discrete leg uses the
    same `u` through its own `(u · W_leg) >> 64` (the comonotonic stress
    case of EVENT_MODEL §5.3: all legs spike together). Fixed legs
    return their constants.
  - `draws()` counts u64 draws consumed (diagnostic; fixed-mode models
    always report 0).
* Same (config, seed, call sequence) ⇒ byte-identical delay sequence.
Different seeds ⇒ different sequences (for discrete legs), statistically
indistinguishable per-distribution properties (tested, no calibration
claim attached).

## 5. Correlation

Independence is NOT assumed realistic (EVENT_MODEL §2). T3 ships exactly
the two couplings the frozen design names: `independent` (the
independent-copula special case) and `comonotonic` (the conservative
stress case). General correlation is deferred with this extension point:
a arbitrary copula is a config addition (a draw-sequence policy per leg
tuple) that does not change the sampling core; it requires a
mathematical requirement from the execution research before being added
(mission §5.5). Limitation recorded in T3_RISK_REGISTER.

## 6. Configuration, validation, and error behavior

```
struct DiscreteLatencySpec { vector<(SimNs delay, u64 weight)> points; }
struct LatencySpec { bool discrete; SimNs fixed_ns; DiscreteLatencySpec dist; }
struct LatencyConfig { LatencySpec feed, decision, outbound, exchange;
                       Coupling coupling; u64 seed; string provenance; }
enum class LatencyCode { ok, invalid_fixed, empty_dist, bad_weight,
   unsorted_dist, weight_overflow, time_overflow, not_initialized }
```

Validation (constructor; fail-closed, all-or-nothing — an invalid
config rejects the whole model, `ok()` false, every sample call returns
`not_initialized`):

* fixed: `fixed_ns >= 0` else `invalid_fixed`.
* discrete: points non-empty (`empty_dist`); every weight >= 1
  (`bad_weight`); delays >= 0 (`invalid_fixed`); strictly ascending with
  no duplicates (`unsorted_dist`); checked weight sum (`weight_overflow`).
* provenance defaults to `"synthetic-unconfigured"`; any provenance
  string is recorded verbatim — it is a label, never evidence.

Propagation helpers reject with `time_overflow` when a checked add
exceeds INT64_MAX; sample values are bounded by the configured delays so
they cannot overflow alone; only the sum can.

## 7. Worked example (TEST fixture, EVENT_MODEL §7 skeleton)

`L_decision = 10_000`, `L_outbound = 50_000_000`, `L_exchange =
20_000_000` (fixed). `T1 @ p−1` delivered at `sim_ns = 100_000_000`;
depth diff `D1 @ 150_000_000`. Decision completes `100_010_000`; cancel
sent; arrives `150_010_000` — AFTER `D1` (rank 1 < rank 3 at different
ns, ordering by sim_ns). With `L_outbound = 0`: arrival `100_010_000`,
BEFORE `D1`. One parameter, opposite delivery order, both runs
deterministic — the exact discipline the integration test asserts.

— End of T3_LATENCY_MODEL.md (v1.0 FROZEN).
