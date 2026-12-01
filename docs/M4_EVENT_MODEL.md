# M4 — Event Model and Latency Chain (v1.0 DRAFT, awaiting review)

**Status: DESIGN. Nothing implemented.** Defines the deterministic
event timeline that M4 runs on: time semantics, the latency chain,
scheduling, tie-breaking, and the no-future-information guarantee.
Depends on M4_MATHEMATICAL_FOUNDATION §1 (filtrations) and reuses the
G4 replay substrate (canonical log + raw capture) as its input.

## 1. Why event-driven, never bar-driven

Execution outcomes depend on ordering at event granularity: whether a
trade prints through our price before or after our cancel arrives can
flip a fill. OHLCV bars destroy ordering, hide queue depletion within
a bar, and cannot represent partial fills. M4 therefore processes a
totally ordered event stream; bars (if ever produced) are strictly
derived aggregates for reporting only — never simulator inputs.

## 2. The seven timestamps of one execution round-trip

For every own order, the simulator tracks (all monotonic, all in the
same clock domain per §3):

| # | Timestamp | Set by | Meaning |
| --- | --- | --- | --- |
| t1 | `exch_event` | replay data | venue time of the market event that triggered the decision (chronology only — never a decision input) |
| t2 | `recv` | LatencyModel | local time the market event becomes visible to the strategy (feeds `F_recv`) |
| t3 | `decision` | scheduler | strategy computes its action from `F_recv(decision)` |
| t4 | `send` | scheduler | order handed to the simulated gateway |
| t5 | `arrival` = send + `L_outbound` | LatencyModel | order reaches the venue's matching engine |
| t6 | `ack` = arrival + `L_exchange` | LatencyModel | acknowledgement visible locally |
| t7 | `fill` | FillModel | fill notification visible locally (t7 ≥ t5 chronologically; reported at t7 + `L_feed` by default) |

The latency chain:

    L_total = L_feed + L_decision + L_outbound + L_exchange

* `L_feed`: market event → local visibility (G4 sidecar measured the
  real thing on the public mirror: observed transit ~0.5–1.2 s;
  offline replay uses configured distributions).
* `L_decision`: strategy compute time (modeled, bounded; measured in
  real runs via the timing sidecar discipline).
* `L_outbound`: order send → venue arrival.
* `L_exchange`: venue processing until ack/fill publication.

**Independence is NOT assumed without evidence.** Correlated latency
(e.g. feed delay spikes co-occurring with `L_outbound` spikes during
bursts) is a supported scenario: the LatencyModel draws from a joint
distribution (see §5.3), and the independence variant is simply the
independent-copula special case — a modeling choice that must be
justified from measured data or swept as a stress scenario.

## 3. Clocks and their domains

* **Local simulation clock** (`sim_ns`, integer nanoseconds,
  monotonic, never resets): drives ALL scheduling and elapsed-time
  measurement. 64-bit; overflow analysis in M4_EXECUTION_ACCOUNTING
  §5.
* **Exchange event time** (from replay data: depth `u`-ids order the
  book chronology; aggTrade carries venue ms timestamps): used for
  book derivation and venue-time markouts, subject to documented
  clock-skew limitations (G4 risk R7: NTP assumption, skew reported
  as `arrival − E` with caveat — same discipline, no new claims).
* The mapping between the two is one-way: venue chronology → book
  state; local clock → decisions and own-order events. A decision is
  NEVER a function of venue timestamps it cannot have received yet.

## 4. Event scheduler and the no-future-information proof

The EventScheduler holds a priority queue of pending events keyed by
`(sim_ns, tie_rank, seq)` — fully ordered (§6). Invariant:

    INV-1  At the moment callback C runs at sim_ns = t, every event
           with sim_ns ≤ t has been delivered to C's owner, and no
           event with sim_ns > t is observable by any means.

**Proof sketch (by construction + test).** Construction: market
replay events are enqueued with their receive times BEFORE the run
starts (the whole market stream is known to the SCHEDULER, not to
the strategy); own-order events are enqueued only when their causing
event is delivered. The strategy interface exposes exactly one
method: `on_event(view, t)` where `view` is a const snapshot built
from delivered events only. The scheduler pops in strict order, so
the earliest observable future event at time t is the queue head at
sim_ns > t, and the interface provides no access to the queue.
Test: the leakage negative control (NC-F, M4_STATISTICAL_FRAMEWORK
§9) injects a strategy that queries for the next trade before it is
delivered — the interface must not compile (no such accessor) and a
reflection-level test asserts no future-peeking API exists; plus an
information-theoretic runtime probe: decisions are invariant to
reordering of not-yet-delivered events in the queue (shuffle the
pending queue — identical decision stream; property test P4).

## 5. Latency models

### 5.1 Fixed-latency baseline (deterministic)
All four components constant (defaults: `L_feed = 0` for offline
replay — events arrive in capture order — and small fixed
`L_outbound`, `L_exchange`; `L_decision = 0`). The baseline exists to
make pure-logic tests deterministic and to isolate latency effects.

### 5.2 Empirical distributions
Each component is a discrete distribution over integer nanosecond
delays, calibrated from (a) G4 timing sidecars for `L_feed`
  (arrival-to-parse intervals), and (b) venue-measured or
  configuration-declared values for the outbound legs until measured
  data exists — the origin of every parameter is recorded in the run
  manifest (no arbitrary constants without provenance; mission
  rule 6). Draws are seeded (seed recorded; SPEC multi-seed ≥ 5).

### 5.3 Joint/scenario model and stress
`L = (L_feed, L_outbound, L_exchange)` drawn jointly: supports
correlation (comonotonic stress — all legs spike together, the
conservative case for execution) and explicit stress scenarios
(P99 feed delay × P99 outbound, queue-delay bursts at venue).
Notification disorder: with nonzero probability, a fill notification
may be observed after a later cancel ack (out-of-order delivery) —
the scheduler models this as delivery-order permutation on the
notification leg only, always with correct sim_ns accounting, and
the ExecutionLedger must reconcile under it (reconciliation test R6).

## 6. Determinism and tie-breaking

Same input stream + same config + same seed ⇒ byte-identical
simulation artifacts (the M1–M3 replay discipline, extended). When
events share `sim_ns`, delivery order is fixed by the total order:

    key = (sim_ns, class_rank, seq)
    class_rank: market_data(1) < decision(2) < order_arrival(3)
                < ack(4) < fill_notification(5) < internal(6)

`seq` is a monotonically increasing enqueue counter — the final,
unambiguous tiebreak. Consequences (deliberate, documented):

* A trade and a decision at the same nanosecond: the strategy sees
  the trade first — the only defensible default (information cannot
  be unknowingly withheld from the agent while the venue acts).
* Own order arriving at the venue in the same nanosecond as a market
event: market event first (the venue's book state the aggressor met
  includes us only if we arrived strictly earlier — conservative).
* Reordering events differently CANNOT manufacture information:
  changing class ranks changes outcomes (documented sensitivity), but
  INV-1 holds under every rank order — the property test shuffles
  class ranks and asserts no future data enters any decision
  (test P4b). What CAN change is fill-vs-no-fill at exact ties —
  reported as a tie-sensitivity statistic per run, never silently.

## 7. Worked example (one full round trip, integer ns)

Config: `L_feed = 0` (offline replay), `L_decision = 10_000`,
`L_outbound = 50_000_000`, `L_exchange = 20_000_000` (all fixed,
from a test config). Market stream (sim_ns): trade `T1 @ p−1` at
100_000_000; depth diff D1 at 150_000_000.

1. `T1` delivered at 100_000_000 (recv). Strategy sees best bid move;
   decides to cancel its resting bid at `p` — decision completes at
   100_010_000 (`decision`).
2. Cancel sent 100_010_000; arrives at venue 150_010_000
   (`send + L_outbound`).
3. Venue processes: at 150_010_000 the cancel and D1 both pending —
   D1 (market data, rank 1) is delivered first at 150_000_000 <
   150_010_000; the cancel arrives strictly later. Suppose D1
   contains a print through `p` triggered at venue time inside
   (150_000_000, 150_010_000): FillModel B fires the fill for our
   order — the cancel was 10 ms too late. Fill notification visible
   at 150_030_000 + feed delay; ack of the (now-moot) cancel at
   170_010_000 → the ledger records `Filled` and the cancel as
   `Rejected` (§M4_EXECUTION_ACCOUNTING transition table).
4. The same run with `L_outbound = 0`: cancel arrives at 100_010_000,
   before the print — order cancelled, no fill. One latency
   parameter, opposite outcome: the pair of runs is exactly the
   demonstration of §6's tie/latency sensitivity discipline.

## 8. Overflow, precision, and replay

* All times int64 nanoseconds: ~292-year headroom; sum of components
  checked with saturating addition + explicit failure (never wrap).
* Configured latency distributions are integer-valued; no FP in the
  timeline.
* Replay determinism: the scheduler's event stream (not just inputs)
  is serialized to the run manifest (event id, key, class) so the
  Python ledger can re-derive the exact delivery order and assert
  it — the G4 continuation-point discipline applied to M4.

## 9. Test specification (feeds M4_ACCEPTANCE §3)

* U: scheduler ordering — random event sets, assert exact delivery
  order matches the total key order; tie cases enumerated by hand.
* U: latency draws — fixed baseline exact; empirical distribution
  seeded-reproducible; joint scenarios produce the declared
  correlation (covariance check).
* P (property): INV-1 invariance — shuffle pending-queue order at
  every step; decision stream must be identical (P4). Class-rank
  permutation — no future leakage under any rank order (P4b).
* P: byte-identical replay of a full simulated session (same
  seed) including the serialized schedule.
* N (negative): future-timestamp injection (an event scheduled
  before its cause) must be rejected by the scheduler at enqueue;
  notification permutation must not double-count quantities (R6
  reconciliation under disorder); duplicate fill notification
  rejected by the ledger.

— End of M4_EVENT_MODEL.md (v1.0 DRAFT).