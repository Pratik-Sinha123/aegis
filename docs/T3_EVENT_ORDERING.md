# T3 Event Ordering Contract (v1.0 FROZEN)

**Status: CONTRACT FROZEN before implementation.** Formalizes
`M4_EVENT_MODEL.md` §6 (unchanged by the T1 review) into the exact total
ordering, event-class policy, same-timestamp semantics, and causality
rules the scheduler implements and the Python validator re-derives.

## 1. Simulation time (summary)

`sim_ns`: int64 nanoseconds, run-local epoch (scheduler `start_ns`),
monotone, never reset, never read from any OS clock. All adds checked,
overflow → explicit error. Full model: T3_DESIGN §1.

## 2. The total ordering relation

Every scheduled event carries the **ordering key**

```
key(e) = (e.sim_ns, class_rank(e.class), e.seq)
```

with `e.seq` a strictly monotone enqueue counter assigned by the
scheduler (never caller-supplied). The execution order is the strict
lexicographic order on keys:

```
A executes before B  ⟺  key(A) < key(B)  ⟺
    (A.sim_ns < B.sim_ns)
    ∨ (A.sim_ns = B.sim_ns ∧ rank(A) < rank(B))
    ∨ (A.sim_ns = B.sim_ns ∧ rank(A) = rank(B) ∧ A.seq < B.seq)
```

* The relation is **total**: keys are unique because `seq` is unique.
* It is **deterministic**: no dependence on memory addresses, container
  iteration, hash order, or floating point. `std::priority_queue` is used
  only as a min-heap under the explicit comparator `key(A) < key(B)`;
  nothing is left to container internals (mission §2.2).
* **INV-1 (EVENT_MODEL §4, by construction)**: when a handler runs at
  `sim_ns = t`, every accepted event with `sim_ns <= t` has already been
  delivered (executed or cancelled), and the scheduler exposes no access
  to any event with `sim_ns > t`. The scheduler API has no
  peek-the-queue operation — verified by the P4 property test: shuffling
  enqueue ORDER of a fixed pending set does not change the X stream.

## 3. Event-class policy (frozen from EVENT_MODEL §6)

| Class | Rank | Meaning | May schedule children | May mutate scheduler state | May be cancelled (scheduler-level) | Causal relation |
| --- | --- | --- | --- | --- | --- | --- |
| `market_data` | 1 | replayed venue event (depth/trade) made visible | yes (via the strategy layer in T6) | via its handler | yes (mechanism is class-agnostic) | cause of decisions; delivered before equal-time decisions and orders |
| `decision` | 2 | strategy compute completed | yes | via its handler | yes | caused by market_data (or timer); precedes equal-time orders |
| `order_arrival` | 3 | own order reaches simulated venue | yes | via its handler | yes | caused by decision + L_outbound; after equal-time market data |
| `ack` | 4 | venue acknowledgement visible locally | yes | via its handler | yes | caused by order_arrival + L_exchange |
| `fill_notification` | 5 | fill visible locally | yes | via its handler | yes | caused by FillModel (T5) + L_feed |
| `internal` | 6 | timers, limits, harness bookkeeping | yes | via its handler | yes | last among equal-time events |

The rank order is frozen from EVENT_MODEL §6 and deliberately: a
same-ns trade/decision pair delivers the trade first (information is
never withheld while the venue acts); a same-ns own-order/market-event
pair delivers the market event first (conservative). Changing rank
policy is a Change Request — it is outcome-sensitive by design (the
tie-sensitivity statistic discipline is preserved by recording ties in
the counters and trace, never by hiding them).

The scheduler itself imposes **no class-specific restrictions**: any
class may schedule children and any pending event may be cancelled —
class policy belongs to the caller (T6 simulator layer). This keeps T3
infrastructure minimal and the class table a *documented* ordering
contract, not enforced behavior beyond the ranks.

## 4. Same-timestamp semantics

Let E execute at time `t` (its handler running) and call
`schedule_at(u, …)`. Let N be any already-enqueued (not yet executed)
event and P any already-executed event.

| Case | Policy |
| --- | --- |
| `u < t` | **Rejected** `time_past` (E4) — never queued, never clamped. An event scheduled into the logical past is the mission's "event executes before its cause" defect class; rejected at enqueue (EVENT_MODEL §9 N-test). |
| `u = t` | **Allowed.** The child C is ordered against every pending event N with `N.sim_ns = t` purely by `(rank, seq)`: `C.seq` > seq of every event enqueued so far, so C runs AFTER every same-ns pending event with `rank(C) >= rank(N)` and BEFORE same-ns pending events with `rank(N) > rank(C)`. |
| `u > t` | Allowed; normal future scheduling (interleaved correctly whenever it is enqueued, including mid-`run_until`). |

**Non-retroactivity theorem.** C can never execute before any executed
event P or before its cause E: `key(C).seq > key(E).seq >= key(P)` for
every P executed before E, and if `C.sim_ns = t` then `key(E) < key(C)`
holds because `key(E).seq < key(C).seq`. Execution order therefore always
extends the causal (scheduling) order. This is the mission's E6/E4
causality guarantee, proven by construction (seq monotonicity) and
adversarially tested.

**Same-ns limits.** There is no special per-timestamp counter; the global
`max_executed` budget (E8) bounds same-time generation, including
infinite zero-delay child chains: a W-loop that reschedules at the same
`t` forever exhausts the budget and returns `budget_exhausted` —
fail-closed, never a hang, never silent truncation. A
`max_same_timestamp` knob was considered and rejected: two independent
bounds on one resource (executions) add configuration surface without
adding determinism or protection.

**INV-1 under same-ns children.** Delivering a same-ns child after its
cause still satisfies INV-1 (every `sim_ns <= t` event is delivered when
the child's handler runs): the child runs after E, and no other event
with `sim_ns = t` and smaller key can still be pending because it would
have popped before E.

## 5. Causality model — the four timestamps of an event

| Notion | Definition | Visible in |
| --- | --- | --- |
| creation time | `now()` at the moment its handler calls `schedule_*` | caller's logic (and, for children, the trace ordering of X-then-Q) |
| insertion order | enqueue sequence `seq` (strictly increasing in real calling order) | trace `Q` records, in file order |
| event timestamp | `sim_ns` at which it will execute | every `Q`/`X` record |
| execution time | the moment its handler runs (always `= sim_ns`) | `X` records, in file order |

An event created during processing of E is distinguished from events
that existed before E solely by `seq` (larger) — the same monotone
counter covers both initial seeding and dynamic generation, so
"created-now" vs "existed-before" needs no extra flag in the ordering
contract. Diagnostics may distinguish them by creation time; the
ordering does not.

**Cross-stream ordering limitation (carried from T1, frozen).** The T2
aggTrade stream and the M3 depth stream have independent sequence spaces
and no shared venue id; close timestamps do NOT establish a total
exchange-side order, and same-ms ambiguity remains explicit
(T1 review carried limitations; T3_BASELINE_AUDIT §3.8). The T3
scheduler therefore never *derives* a cross-stream order itself — it
consumes whatever `sim_ns` the (future) T6 replay layer assigns, with
the mapping provenance recorded there. Within one run, the total order
on `(sim_ns, rank, seq)` is exact and reproducible; its *venue-side*
interpretation across streams is only as good as the T6 mapping.

## 6. Adversarial timelines (test fixtures)

All of these are executable tests (unit + property), enumerated from
the mission Part 2.3 and T1 review §7 where T3-relevant:

1. Same-time child scheduling (allowed; ordered by rank, then seq).
2. Same-time, different class ranks (rank decides; e.g. market_data
   child scheduled by a decision handler still runs before a pending
   same-ns ack — but never before anything already executed).
3. Same-time, same class rank (seq decides — insertion order).
4. Chains: event schedules a future event which schedules another
   (multi-generation; total order preserved).
5. Scheduling into the past (`u < now()`) — rejected, counted, traced `N`.
6. Excessive zero-time generation — budget stop, fail-closed.
7. The EVENT_MODEL §7 worked example (fill-vs-cancel latency sensitivity,
   skeleton without fills): `L_outbound = 50 ms` flips delivery order of
   the cancel-arrival vs the depth event; `L_outbound = 0` flips it back —
   both runs deterministic, tie behavior explicit.

— End of T3_EVENT_ORDERING.md (v1.0 FROZEN).
