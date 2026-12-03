# T3 Design — Deterministic EventScheduler + LatencyModel (v1.0 FROZEN)

**Status: CONTRACT FROZEN before implementation** (T3 mission Parts
1–4, 7–8). Source contracts: `M4_EVENT_MODEL.md` §§2–8 (unchanged by the
T1 review), `M4_IMPLEMENTATION_PLAN.md` (T3 row), `T3_BASELINE_AUDIT.md`.
This document plus `T3_EVENT_ORDERING.md` and `T3_LATENCY_MODEL.md` is
the complete T3 contract; implementation must match it exactly, and the
independent Python validator is written from it, not from the C++ code.

Scope guard (mission §1.2): infrastructure only. No matching engine, no
order book, no FillModel, no strategy, no connectors. The scheduler does
not own any transport; it consumes typed events.

---

## 1. Time model

* **Simulation time** `sim_ns`: signed 64-bit integer **nanoseconds**
  (`SimNs = std::int64_t`). Epoch: run-defined — the scheduler is
  constructed with `start_ns` (default 0) and `now()` starts there.
  `sim_ns` is a *simulation-local* clock domain; the T6 replay layer owns
  the venue→sim mapping (recorded with provenance). T3 never reads a
  wall clock or OS clock for ordering — by construction: no clock API
  appears in the scheduler or latency model.
* **Representable range**: `[INT64_MIN, INT64_MAX]` ns, but scheduling
  targets are constrained to `[now(), INT64_MAX]`; `SIM_NS_MAX =
  INT64_MAX` (~292 years of ns headroom from any feasible start).
* **Checked arithmetic**: every time addition is performed with compiler
  overflow-checked addition (`__builtin_add_overflow`, GCC/Clang on this
  project's toolchain). Overflow → explicit `time_overflow` error. **Never
  wraps, never saturates silently** (EVENT_MODEL §8 requires checked +
  explicit failure).
* **Distinct clocks, never interchangeable** (mission §2.1, EVENT_MODEL
  §2–3):

| Clock | Domain | Role in T3 |
| --- | --- | --- |
| `sim_ns` | scheduler | ALL ordering, propagation, replay |
| venue event time `E` / trade time `T` | replay data | NOT inputs to T3; mapped by T6 |
| local receive time | sidecar | never in T3 artifacts |
| wall clock | diagnostics only | never in canonical trace; benchmark harness uses `steady_clock` separately |

* Sequence numbers: unsigned 64-bit, strictly monotone, assigned only by
  the scheduler at enqueue, checked (never wraps; exhaustion →
  `seq_overflow`, fail-closed).

## 2. Component architecture

* `include/aegis/sched.hpp`, `src/sched.cpp` — `aegis::sim::Scheduler`:
  ordering, scheduling, execution, cancellation, counters, canonical
  trace + replay digest.
* `include/aegis/latency.hpp`, `src/latency.cpp` — `aegis::sim::LatencyModel`:
  configuration validation, delay sampling, checked propagation helpers.
  No dependency on the scheduler (usable standalone).
* Test harnesses (`tests/sched_*.cpp`, `tests/sched_validator.py`):
  supply events, run, capture artifacts; never reimplement scheduler
  logic in C++ (Python is the independent re-implementation).

Both live in `aegis_core` (pure C++, no transport, no OpenSSL). The
scheduler is **single-threaded by design** (mirrors `TradeSequencer`);
see §7 for the concurrency position.

## 3. Scheduler data model

### 3.1 Event envelope

```
struct EventDef { std::uint64_t id; std::uint64_t payload; }   // caller data
struct ExecEvent { seq, sim_ns, class, id, payload, handle }   // read-only view delivered to the handler
```

* Value semantics; the envelope is 6 machine words — no inheritance, no
  virtual dispatch in the hot path. `id`/`payload` are opaque synthetic
  values for T3 (in T6, `id` will be the replay-source reference, `payload`
a small value or index — payloads are NOT copied by the scheduler beyond
these two words).
* `class`: the frozen `EventClass` enum (T3_EVENT_ORDERING §2).
* `seq` is assigned at enqueue; the caller never supplies it.
* Handler: `std::function<void(Scheduler&, const ExecEvent&)>` — the
  handler receives the scheduler reference so it may schedule children
  and cancel pending events. An indirect call per executed event is the
  accepted, measured cost (no alternatives without generics overkill).

### 3.2 Handles and cancellation lifecycle

`EventHandle = std::uint64_t`, packed `(slot_index << 32) | generation`.
Slot table entries: `{uint32 gen; uint8 state}` with states
`Free / Pending / Executed / Cancelled`.

```
Scheduled (Pending) ──execute──▶ Executed   [terminal]
Scheduled (Pending) ──cancel───▶ Cancelled  [terminal]
```

No transition out of a terminal state. Generation `g` is taken from a
per-scheduler monotone counter at each slot (re)allocation, so a stale
handle (from a freed and re-allocated slot) carries an old generation and
can never alias a new event. Cancel result codes:

| Situation | Code |
| --- | --- |
| pending event | `ok` (state→Cancelled, counted, traced `C`)
| unknown handle / stale generation / free slot | `cancel_not_found` |
| already executed | `cancel_final` (Executed)
| already cancelled | `cancel_final` (Cancelled)

Cancelled events **never execute** and are never double-counted.
Cancellation is lazy: the heap entry is skipped and the slot reclaimed
when popped. Memory implication: worst-case heap size = scheduled minus
popped entries (cancelled entries persist until their key pops);
`max_pending` bounds the physical heap, so lazy deletion is bounded by
construction. No compaction in T3 (documented deferral; reclaim-at-pop
is sufficient at the frozen limits).

**Scheduler-event cancellation ≠ exchange-order cancellation** (mission
Part 4): this is a simulation-control mechanism for pending simulation
events only. It does not model, reinterpret, or touch the M2 order
cancellation contract.

### 3.3 Priority queue

`std::priority_queue<HeapEntry, std::vector, KeyLater>` where `KeyLater(a,b)`
is true iff `a.key > b.key` lexicographically on `(sim_ns, class_rank,
seq)` — i.e. a min-heap by the total key order. Ordering is fully explicit:
no memory addresses, no hash iteration, no unspecified container order;
`event_key_less` is a public free function so tests and the comparator can
be cross-checked. Complexities:

| Operation | Complexity |
| --- | --- |
| schedule (push) | O(log n) amortized, n = heap size |
| run_next / run_until pop | O(log n) per live or skipped entry |
| cancel (slot update) | O(1) (lazy; deferred pop cost paid at extraction) |
| pending()/heap_size()/now()/counters | O(1) |
| memory | O(scheduled − popped) entries ≈ 40 B/entry + slot table |

Worst case under large volumes: 10^6 pending events ≈ 40 MB heap + 13 MB
slots at the default `max_pending` — bounded, measured (not assumed) in
the stress and perf suites. No timing wheel, no lock-free structure
(premature; mission Part 8/11).

## 4. Scheduler API contract

```
enum class SchedCode : uint8 { ok, empty, time_past, time_overflow,
  seq_overflow, queue_limit, budget_exhausted, cancel_not_found,
  cancel_final, internal, reentrant }
struct Scheduler::Options { SimNs start_ns=0; uint64 max_pending=1'000'000;
                            uint64 max_executed=1'000'000; }
```

| Operation | Preconditions | Postconditions / semantics | Errors | Mutates | Allocates | Deterministic | Valid inside handler |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `schedule_at(t, cls, def, h, out?)` | `t >= now()` | event enqueued with next `seq`, slot Pending, `Q` traced; handle written | `time_past` if `t < now`; `time_overflow` never here (t given absolute, but validated `t > INT64_MAX` is impossible by type); `seq_overflow`; `queue_limit` (heap ≥ max_pending) | yes | yes (heap/slot/handler) | yes | **yes** (causal child; see T3_EVENT_ORDERING §4) |
| `schedule_after(d, cls, def, h, out?)` | — | target = `now() + d` checked, then as `schedule_at` | `time_overflow` on checked add; `time_past` if `d < 0` | yes | yes | yes | yes |
| `run_next()` | — | executes the single next live event in key order; `now()` becomes its `sim_ns` (monotone); `X` traced before the handler runs; skipped cancelled heads do not advance time | `empty` if no live event; `budget_exhausted` when `executed == max_executed`; `internal` on invariant violation | yes | maybe (handler) | yes | **no** (`reentrant`) |
| `run_until(t)` | `t >= now()` | executes every live event with `sim_ns <= t` in key order (inclusive), interleaving same-`t` children spawned by handlers; then `now() == t` | `time_past` if `t < now`; `budget_exhausted`; `internal` | yes | maybe | yes | **no** (`reentrant`) |
| `cancel(handle)` | — | per §3.2 table | per §3.2 table | yes | no | yes | yes |
| `now()`, `pending()` (live), `heap_size()` (physical), `counters()`, `seq_next()` | — | O(1) observers | — | no | no | yes | yes |
| `set_trace(sink)`, `digest()` | sink set before events | every accepted enqueue / cancel / execution / rejection / final line is delivered to the sink exactly once, in emission order; digest = FNV-1a 64 over those bytes (§6) | — | trace state | yes (sink) | yes | yes |
| `emit_final()` | once, at run end | writes the `Z` counters line | second call → `internal` | yes | no | yes | no |

There is **no `reset()`** (mission Part 3: only if safe and required —
constructing a fresh `Scheduler` is strictly safer; stale handles after a
reset are thereby impossible by construction).

Fail-closed rules (Part 12): no error is swallowed, converted to a
success, or silently defaulted. Every rejected operation is counted in
`Scheduler::Counters` (by reason) and, when a trace sink is attached,
recorded as an `N` line (§6) with the operation and code. The scheduler
never discards an accepted event: acceptance (`ok`) implies exactly-one
future execution or an explicit cancellation.

## 5. Invariants (tested; codes cited by tests)

* **E1 Monotone sim time** — `now()` never decreases; an executed event's
  `sim_ns >= now()-before` always (heap pops in nondecreasing `sim_ns`).
* **E2 Deterministic ordering** — identical op sequence + config ⇒
  byte-identical trace and digest (two-run test + property tests).
* **E3 Unique seqs** — every accepted event has a distinct seq;
  `seq_next` counts acceptances.
* **E4 No past execution** — `t < now()` rejected at enqueue (never
  silently clamped, never queued for retroactive execution).
* **E5 No silent overflow** — every add checked; `time_overflow` /
  `seq_overflow` errors, counters incremented.
* **E6 Single execution** — slot state machine; executed events cannot
  re-execute or be cancelled into pending.
* **E7 Cancellation safety** — cancelled never executes (incl. during the
  same `run_until` that cancelled it); stale/unknown/repeat cancels return
  distinct codes and never touch a newer event (generation proof §3.2).
* **E8 Bounded behavior** — `max_pending` (physical heap, includes
  not-yet-popped cancelled entries — conservative by design) and
  `max_executed` (execution budget; also the bound on same-timestamp
  event generation, incl. infinite zero-delay chains → `budget_exhausted`,
  never a hang).
* **E9 Stable replay** — same ops ⇒ same `X` order, same counters, same
  digest; the digest is a pure function of the trace bytes.
* **I10 No reentrancy** — `run_next`/`run_until`/`emit_final` called from a
  handler return `reentrant` (single-threaded discipline enforced).

## 6. Canonical trace and replay digest

Deterministic simulation output lives in a **separate T3 trace
namespace** (own files, own line tags) — no frozen format is touched:
`S/D/B/A/V/F` (M3), `T/W` (T2) unchanged. Wall-clock or benchmark values
never enter it.

Tab-separated lines, LF-terminated, written in strict emission order:

```
Q  <seq> <sim_ns> <rank> <class_name> <id> <payload>   accepted enqueue
C  <seq>                                             cancellation of a pending event
X  <seq> <sim_ns> <rank> <class_name> <id> <payload>  execution (emitted BEFORE the handler runs)
N  <op> <code_name>                                   rejected operation (op ∈ {S,A,C,U,R} code_name per SchedCode)
Z  <executed> <cancelled> <skipped> <rej_past> <rej_over> <rej_limit> <rej_budget> <seq_next> <now>  final counters
```

* `op` codes: `S` = schedule_at, `A` = schedule_after, `C` = cancel,
  `U` = run_until, `R` = run_next. (`seq_overflow`/`queue_limit`/`reentrant`
  report under the same `N` record.)
* **Digest**: FNV-1a 64 over the exact byte sequence of every emitted
  line, each followed by `0x0A`: `h = 0xcbf29ce484222325`; per byte:
  `h ^= b; h *= 0x100000001b3 (mod 2^64)`. Exposed as `digest()`.
  Implementation-independent (specified bytes, not memory layouts); the
  Python validator recomputes it independently.
* **Replay contract (E9)**: identical (options, ops in order, handlers'
scheduling behavior) ⇒ identical Q/C/X/N/Z bytes ⇒ identical digest and
final counters. Two-run byte-identity is an acceptance test.
* Separation of artifact classes: (1) deterministic simulation output =
  the trace above; (2) operational diagnostics = anything from the sink
  outside the canonical tags (tests may log freely); (3) benchmark
  measurements = written by the perf harness only, never into the trace.

## 7. Concurrency position

Single-threaded, no locks, no atomics (matches `TradeSequencer` and the
frozen M4 design: the offline simulator is a batch replay). If a future
milestone needs concurrent producers, the determinism problem (arrival
order of enqueue calls is part of the replay contract) must be solved by
an explicit serialization seam (a single feeder thread owning the
scheduler) and documented then — not by making the heap thread-safe.
T3 takes no concurrency assumptions from T2 (audit §3.6).

## 8. Frozen-decision summary

1. Files/names as §2; namespace `aegis::sim`.
2. Ordering tuple and class ranks: T3_EVENT_ORDERING.md §2–3 (from
   EVENT_MODEL §6, unchanged).
3. Same-timestamp semantics: T3_EVENT_ORDERING.md §4.
4. Cancellation: supported, generation tokens, lazy, lifecycle §3.2.
5. No reset(); no reentrant run calls; budgets E8.
6. LatencyModel contract: T3_LATENCY_MODEL.md (fixed + discrete, splitmix64
   + Lemire, independent/comonotonic coupling, provenance strings, no
   calibration claims).
7. Trace/digest per §6; Python validator is an independent implementation
   of this document.

— End of T3_DESIGN.md (v1.0 FROZEN).
