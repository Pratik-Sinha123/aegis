#pragma once

// M4 T3 — Deterministic event scheduler (docs/T3_DESIGN.md,
// docs/T3_EVENT_ORDERING.md; contracts frozen there BEFORE this code).
// Discrete-event simulation infrastructure only: no matching, no book,
// no transport, no strategy. Single-threaded by design (mirrors the
// T2 sequencer discipline); no clocks are read — simulation time is a
// pure int64-ns value, every add overflow-checked, every failure an
// explicit SchedCode. Canonical trace (Q/C/X/N/Z) + FNV-1a 64 replay
// digest per T3_DESIGN §6; nothing here touches the frozen S/D/B/A/V/F
// or T/W namespaces.

#include <cstdint>
#include <functional>
#include <queue>
#include <string_view>
#include <vector>

namespace aegis::sim {

// ------------------------------------------------------------ time domain

// Simulation nanoseconds. Run-local epoch (Options::start_ns). Ordering
// is a pure function of integer keys — never of any OS clock.
using SimNs = std::int64_t;
inline constexpr SimNs SIM_NS_MAX = 9223372036854775807LL;

// ---------------------------------------------------------- event classes

// Frozen ranks from M4_EVENT_MODEL §6 (unchanged by the T1 review):
// market_data(1) < decision(2) < order_arrival(3) < ack(4)
// < fill_notification(5) < internal(6). The rank IS the enum value.
enum class EventClass : std::uint8_t {
  market_data = 1,
  decision = 2,
  order_arrival = 3,
  ack = 4,
  fill_notification = 5,
  internal = 6,
};

constexpr std::uint8_t event_class_rank(EventClass c) {
  return static_cast<std::uint8_t>(c);
}
const char* event_class_name(EventClass c);
// Strict inverse of event_class_name ("market_data", "decision",
// "order_arrival", "ack", "fill_notification", "internal").
bool event_class_from_name(std::string_view name, EventClass* out);

// ---------------------------------------------------------------- results

// Every operation returns an explicit code; nothing is silently
// swallowed, defaulted, or clamped (T3_DESIGN §4, mission Part 12).
enum class SchedCode : std::uint8_t {
  ok = 0,
  empty = 1,           // run_next: no live event pending
  time_past = 2,        // schedule target < now; run_until target < now
  time_overflow = 3,    // checked add exceeds INT64_MAX
  seq_overflow = 4,     // sequence counter exhausted
  queue_limit = 5,      // physical heap at Options::max_pending (E8)
  budget_exhausted = 6, // executed events at Options::max_executed (E8)
  cancel_not_found = 7, // unknown handle / stale generation / free slot
  cancel_final = 8,    // already executed or already cancelled
  internal = 9,        // scheduler invariant violation (must not happen)
  reentrant = 10,       // run_*/emit_final called from inside a handler
};
const char* sched_code_name(SchedCode c);

// ------------------------------------------------------ events and handles

// Caller data: opaque synthetic values (T3 tests) / future replay
// references (T6). The scheduler copies exactly these two words.
struct EventDef {
  std::uint64_t id = 0;
  std::uint64_t payload = 0;
};

// Read-only view delivered to the handler at execution. seq/sim_ns are
// the scheduler-assigned ordering key; handle identifies the slot.
struct ExecEvent {
  std::uint64_t seq = 0;
  SimNs sim_ns = 0;
  EventClass cls = EventClass::internal;
  std::uint64_t id = 0;
  std::uint64_t payload = 0;
  std::uint64_t handle = 0;
};

// Generation-token handle: (slot_index << 32) | generation. Re-allocated
// slots get a fresh generation, so stale handles can never alias a newer
// event (T3_DESIGN §3.2).
constexpr std::uint64_t sched_handle_pack(std::uint32_t slot,
                                         std::uint32_t gen) {
  return (static_cast<std::uint64_t>(slot) << 32) |
         static_cast<std::uint64_t>(gen);
}
constexpr void sched_handle_unpack(std::uint64_t handle,
                                   std::uint32_t* slot,
                                   std::uint32_t* gen) {
  *slot = static_cast<std::uint32_t>(handle >> 32);
  *gen = static_cast<std::uint32_t>(handle & 0xffffffffu);
}

// The frozen total-order key (T3_EVENT_ORDERING §2). Public so tests
// and the Python validator spec can cross-check the comparator.
struct EventKey {
  SimNs sim_ns = 0;
  std::uint8_t rank = 0;
  std::uint64_t seq = 0;
};

// Strict lexicographic less on (sim_ns, class_rank, seq). Total: keys
// are unique because seq is unique.
constexpr bool event_key_less(const EventKey& a, const EventKey& b) {
  if (a.sim_ns != b.sim_ns) return a.sim_ns < b.sim_ns;
  if (a.rank != b.rank) return a.rank < b.rank;
  return a.seq < b.seq;
}

// -------------------------------------------------------------- counters

// Live counters, mirrored (subset) in the Z trace line. rejected_* count
// by reason; the Z line carries the frozen 9-field subset.
struct SchedCounters {
  std::uint64_t scheduled = 0;
  std::uint64_t executed = 0;
  std::uint64_t cancelled = 0;
  std::uint64_t skipped_cancelled = 0; // cancelled entries skipped at pop
  std::uint64_t rejected_past = 0;
  std::uint64_t rejected_overflow = 0;
  std::uint64_t rejected_seq = 0;
  std::uint64_t rejected_limit = 0;   // queue_limit
  std::uint64_t rejected_budget = 0;   // budget_exhausted
  std::uint64_t rejected_reentrant = 0;
  std::uint64_t rejected_internal = 0;
  std::uint64_t cancel_not_found = 0;
  std::uint64_t cancel_final = 0;
  std::uint64_t seq_next = 0;          // next seq to assign
  SimNs now = 0;
  std::uint64_t max_pending_observed = 0; // peak physical heap size
  bool operator==(const SchedCounters&) const = default;
};

// -------------------------------------------------------------- scheduler

class Scheduler {
 public:
  struct Options {
    SimNs start_ns = 0;
    std::uint64_t max_pending = 1000000;  // physical heap bound (E8)
    std::uint64_t max_executed = 1000000; // execution budget (E8)
  };

  // Handler receives the scheduler reference so it may schedule causal
  // children and cancel pending events. One indirect call per executed
  // event — the accepted, measured cost.
  using Handler = std::function<void(Scheduler&, const ExecEvent&)>;
  // Receives one canonical line (no trailing newline) per emitted record.
  using TraceSink = std::function<void(const char* line)>;

  explicit Scheduler(Options opt);
  // Out-of-line in sched.cpp: GCC <14 rejects a default argument that
  // value-initializes a nested aggregate with NSDMIs inside the enclosing
  // class ("default member initializer required before the end of its
  // enclosing class", PR 88165 family).
  Scheduler();

  // Enqueue at absolute sim time `at`. Requires at >= now() (same-time
  // scheduling allowed; past rejected — E4). May be called from a
  // handler (causal child, T3_EVENT_ORDERING §4).
  SchedCode schedule_at(SimNs at, EventClass cls, EventDef def, Handler h,
                        std::uint64_t* handle_out = nullptr);

  // Enqueue at now() + delay (checked). delay < 0 rejected time_past;
  // sum overflow rejected time_overflow (E5).
  SchedCode schedule_after(SimNs delay, EventClass cls, EventDef def,
                           Handler h, std::uint64_t* handle_out = nullptr);

  // Execute the single next live event in key order; now() becomes its
  // sim_ns (monotone — E1). Skipped cancelled heads do not advance time.
  // Fills *out (if non-null) with the executed view. NOT callable from a
  // handler (reentrant).
  SchedCode run_next(ExecEvent* out = nullptr);

  // Execute every live event with sim_ns <= until (inclusive) in key
  // order, interleaving same-time children spawned by handlers; then
  // now() == until. Requires until >= now(). NOT callable from a handler.
  SchedCode run_until(SimNs until);

  // Cancel a pending event by handle (generation-checked). Distinct from
  // exchange-order cancellation (T3_DESIGN §3.2). Callable from handlers.
  SchedCode cancel(std::uint64_t handle);

  // ---------------------------------------------------------- observers
  SimNs now() const { return now_; }
  std::uint64_t pending() const { return pending_live_; }  // live only
  std::uint64_t heap_size() const;  // physical (incl. not-yet-popped cancelled)
  std::uint64_t seq_next() const { return seq_next_; }
  const SchedCounters& counters() const { return counters_; }

  // ------------------------------------------------------------- tracing
  // Attach BEFORE scheduling: every Q/C/X/N record is delivered to the
  // sink exactly once in emission order; emit_final() writes the Z line.
  void set_trace(TraceSink sink);
  // FNV-1a 64 over the exact bytes of every emitted line, each followed
  // by 0x0A (T3_DESIGN §6). A pure function of the trace bytes.
  std::uint64_t digest() const { return digest_; }
  SchedCode emit_final();  // once; second call returns internal

 private:
  enum SlotState : std::uint8_t {
    kFree = 0,
    kPending = 1,
    kExecuted = 2,
    kCancelled = 3,
  };
  struct Slot {
    std::uint32_t gen = 0;
    std::uint8_t state = kFree;
    std::uint64_t seq = 0;  // of the pending/last event (for the C line)
  };
  struct Entry {
    SimNs sim_ns;
    std::uint8_t rank;
    std::uint64_t seq;
    std::uint32_t slot;
    std::uint32_t gen;
    std::uint64_t id;
    std::uint64_t payload;
    Handler handler;
  };
  // priority_queue pops the greatest first, so "later in the total key
  // order" = greater: explicit, no container-order dependence.
  struct KeyLater {
    bool operator()(const Entry& a, const Entry& b) const {
      return event_key_less(
                 EventKey{b.sim_ns, b.rank, b.seq},
                 EventKey{a.sim_ns, a.rank, a.seq});
    }
  };

  SchedCode schedule_impl_(SimNs at, char op, EventClass cls, EventDef def,
                            Handler h, std::uint64_t* handle_out);
  // One pop step. Returns ok (executed, *out filled / nullptr allowed),
  // empty, budget_exhausted (entry re-pushed), or internal. Skipped
  // cancelled entries are looped internally.
  SchedCode step_(ExecEvent* out, bool* executed_one);

  // Trace emission (all update the digest; no-op sink without one).
  void trace_line_(const char* s);  // full canonical line, updates digest
  void emit_event_line_(char tag, std::uint64_t seq, SimNs at,
                        std::uint8_t rank, const char* cname,
                        std::uint64_t id, std::uint64_t payload);
  void emit_c_(std::uint64_t seq);
  void emit_n_(char op, SchedCode code);
  void emit_z_();

  Options opt_;
  SimNs now_;
  std::uint64_t seq_next_ = 0;
  std::uint64_t pending_live_ = 0;
  bool in_handler_ = false;
  bool final_emitted_ = false;
  std::vector<Slot> slots_;
  std::vector<std::uint32_t> free_slots_;
  // Min-heap by the total key order (explicit comparator; nothing left
  // to container-internal ordering beyond the heap property).
  std::priority_queue<Entry, std::vector<Entry>, KeyLater> heap_;
  TraceSink sink_;
  std::uint64_t digest_ = 0xcbf29ce484222325ULL;
  SchedCounters counters_;
};

// FNV-1a 64 (spec in T3_DESIGN §6). Public for the validator tools.
constexpr std::uint64_t FNV64_OFFSET = 0xcbf29ce484222325ULL;
constexpr std::uint64_t FNV64_PRIME = 0x100000001b3ULL;
inline std::uint64_t fnv1a64_byte(std::uint64_t h, unsigned char b) {
  return (h ^ static_cast<std::uint64_t>(b)) * FNV64_PRIME;
}

}  // namespace aegis::sim
