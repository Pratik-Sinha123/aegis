// M4 T3 — deterministic event scheduler implementation. Contracts:
// docs/T3_DESIGN.md (API, invariants, trace/digest),
// docs/T3_EVENT_ORDERING.md (total order, same-time semantics, causality).
// Fail-closed throughout: every rejected operation is counted and, if
// a trace sink is attached, recorded as an N line. No silent loss.

#include "aegis/sched.hpp"

#include <cinttypes>
#include <cstdio>

namespace aegis::sim {

// --------------------------------------------------------------- names

const char* event_class_name(EventClass c) {
  switch (c) {
    case EventClass::market_data: return "market_data";
    case EventClass::decision: return "decision";
    case EventClass::order_arrival: return "order_arrival";
    case EventClass::ack: return "ack";
    case EventClass::fill_notification: return "fill_notification";
    case EventClass::internal: return "internal";
  }
  return "internal";
}

bool event_class_from_name(std::string_view name, EventClass* out) {
  for (unsigned r = 1; r <= 6; ++r) {
    const EventClass c = static_cast<EventClass>(r);
    if (name == event_class_name(c)) {
      *out = c;
      return true;
    }
  }
  return false;
}

const char* sched_code_name(SchedCode c) {
  switch (c) {
    case SchedCode::ok: return "ok";
    case SchedCode::empty: return "empty";
    case SchedCode::time_past: return "time_past";
    case SchedCode::time_overflow: return "time_overflow";
    case SchedCode::seq_overflow: return "seq_overflow";
    case SchedCode::queue_limit: return "queue_limit";
    case SchedCode::budget_exhausted: return "budget_exhausted";
    case SchedCode::cancel_not_found: return "cancel_not_found";
    case SchedCode::cancel_final: return "cancel_final";
    case SchedCode::internal: return "internal";
    case SchedCode::reentrant: return "reentrant";
  }
  return "internal";
}

// ---------------------------------------------------------- construction

Scheduler::Scheduler(Options opt) : opt_(opt) {
  now_ = opt_.start_ns;
  counters_.now = now_;
}

// Default-argument workaround, see sched.hpp (GCC <14 / PR 88165 family).
Scheduler::Scheduler() : Scheduler(Options{}) {}

std::uint64_t Scheduler::heap_size() const {
  return static_cast<std::uint64_t>(heap_.size());
}

void Scheduler::set_trace(TraceSink sink) { sink_ = std::move(sink); }

// ------------------------------------------------------------- tracing

void Scheduler::trace_line_(const char* s) {
  for (const char* p = s; *p != '\0'; ++p) {
    digest_ = fnv1a64_byte(digest_, static_cast<unsigned char>(*p));
  }
  digest_ = fnv1a64_byte(digest_, static_cast<unsigned char>('\n'));
  if (sink_) sink_(s);
}

void Scheduler::emit_event_line_(char tag, std::uint64_t seq, SimNs at,
                                  std::uint8_t rank, const char* cname,
                                  std::uint64_t id, std::uint64_t payload) {
  char buf[192];
  std::snprintf(buf, sizeof buf, "%c\t%" PRIu64 "\t%" PRId64 "\t%u\t%s\t%"
                PRIu64 "\t%" PRIu64, tag, seq, at, rank, cname, id,
                payload);
  trace_line_(buf);
}

void Scheduler::emit_c_(std::uint64_t seq) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "C\t%" PRIu64, seq);
  trace_line_(buf);
}

void Scheduler::emit_n_(char op, SchedCode code) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "N\t%c\t%s", op, sched_code_name(code));
  trace_line_(buf);
}

void Scheduler::emit_z_() {
  char buf[192];
  std::snprintf(buf, sizeof buf,
                "Z\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64
                "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64
                "\t%" PRId64,
                counters_.executed, counters_.cancelled,
                counters_.skipped_cancelled, counters_.rejected_past,
                counters_.rejected_overflow, counters_.rejected_limit,
                counters_.rejected_budget, counters_.seq_next, now_);
  trace_line_(buf);
}

// ----------------------------------------------------------- scheduling

// Frozen check order (T3_DESIGN §4): handler validity, past time,
// sequence exhaustion, queue limit, slot allocation. Every rejection
// is counted and traced with the caller's op letter.
SchedCode Scheduler::schedule_impl_(SimNs at, char op, EventClass cls,
                                     EventDef def, Handler h,
                                     std::uint64_t* handle_out) {
  if (!h) {
    ++counters_.rejected_internal;
    emit_n_(op, SchedCode::internal);
    return SchedCode::internal;
  }
  if (at < now_) {  // E4 — past targets rejected, never clamped
    ++counters_.rejected_past;
    emit_n_(op, SchedCode::time_past);
    return SchedCode::time_past;
  }
  if (seq_next_ == UINT64_MAX) {  // E5 — never wraps
    ++counters_.rejected_seq;
    emit_n_(op, SchedCode::seq_overflow);
    return SchedCode::seq_overflow;
  }
  if (heap_.size() >= opt_.max_pending) {  // E8 — physical bound
    ++counters_.rejected_limit;
    emit_n_(op, SchedCode::queue_limit);
    return SchedCode::queue_limit;
  }

  // Slot allocation with generation tokens (T3_DESIGN §3.2). A reused
  // slot gets gen+1, so a stale handle can never alias a new event.
  std::uint32_t slot_idx;
  std::uint32_t gen;
  if (!free_slots_.empty()) {
    slot_idx = free_slots_.back();
    free_slots_.pop_back();
    const std::uint32_t old = slots_[slot_idx].gen;
    if (old == 0xffffffffu) {  // generation wrap: fail closed
      free_slots_.push_back(slot_idx);
      ++counters_.rejected_internal;
      emit_n_(op, SchedCode::internal);
      return SchedCode::internal;
    }
    gen = old + 1;
  } else {
    if (slots_.size() >= 0xffffffffu) {
      ++counters_.rejected_internal;
      emit_n_(op, SchedCode::internal);
      return SchedCode::internal;
    }
    slot_idx = static_cast<std::uint32_t>(slots_.size());
    slots_.emplace_back();
    gen = 1;
  }

  const std::uint64_t seq = seq_next_;
  ++seq_next_;
  counters_.seq_next = seq_next_;
  Slot& slot = slots_[slot_idx];
  slot.gen = gen;
  slot.state = kPending;
  slot.seq = seq;

  Entry e{at, event_class_rank(cls), seq, slot_idx, gen, def.id, def.payload,
          std::move(h)};
  heap_.push(std::move(e));
  ++counters_.scheduled;
  ++pending_live_;
  if (heap_.size() > counters_.max_pending_observed) {
    counters_.max_pending_observed = heap_.size();
  }
  emit_event_line_('Q', seq, at, event_class_rank(cls), event_class_name(cls),
                    def.id, def.payload);
  if (handle_out != nullptr) *handle_out = sched_handle_pack(slot_idx, gen);
  return SchedCode::ok;
}

SchedCode Scheduler::schedule_at(SimNs at, EventClass cls, EventDef def,
                                  Handler h, std::uint64_t* handle_out) {
  return schedule_impl_(at, 'S', cls, def, std::move(h), handle_out);
}

SchedCode Scheduler::schedule_after(SimNs delay, EventClass cls, EventDef def,
                                     Handler h, std::uint64_t* handle_out) {
  if (delay < 0) {
    ++counters_.rejected_past;
    emit_n_('A', SchedCode::time_past);
    return SchedCode::time_past;
  }
  SimNs target;
  if (__builtin_add_overflow(now_, delay, &target)) {  // E5 — never wraps
    ++counters_.rejected_overflow;
    emit_n_('A', SchedCode::time_overflow);
    return SchedCode::time_overflow;
  }
  return schedule_impl_(target, 'A', cls, def, std::move(h), handle_out);
}

// ------------------------------------------------------------ execution

// One pop step: skips cancelled heads (E7), checks the budget before
// popping a live entry (E8, the entry is NOT lost), advances now only on
// execution (E1), emits X before the handler runs (causal trace order).
SchedCode Scheduler::step_(ExecEvent* out, bool* executed_one) {
  while (!heap_.empty()) {
    const Entry& top = heap_.top();
    if (top.slot >= slots_.size() ||
        slots_[top.slot].gen != top.gen) {
      return SchedCode::internal;  // cannot happen by construction
    }
    Slot& slot = slots_[top.slot];
    if (slot.state == kCancelled) {
      // Lazy deletion: reclaim the slot, never execute (E7).
      heap_.pop();
      slot.state = kFree;
      slot.seq = 0;
      free_slots_.push_back(top.slot);
      ++counters_.skipped_cancelled;
      continue;
    }
    if (slot.state != kPending) {
      return SchedCode::internal;  // executed/free entry still in heap
    }
    if (counters_.executed >= opt_.max_executed) {
      return SchedCode::budget_exhausted;  // entry left in the heap
    }
    // Live event: pop it (move the handler out — the comparator only
    // reads key fields, which stay intact in the moved-from entry).
    Entry e = std::move(const_cast<Entry&>(heap_.top()));
    heap_.pop();
    if (e.sim_ns < now_) {
      return SchedCode::internal;  // E1 violated by construction
    }
    slot.state = kExecuted;
    ++counters_.executed;
    --pending_live_;
    now_ = e.sim_ns;
    counters_.now = now_;
    emit_event_line_('X', e.seq, e.sim_ns, e.rank,
                     event_class_name(static_cast<EventClass>(e.rank)), e.id,
                     e.payload);
    const ExecEvent view{e.seq, e.sim_ns, static_cast<EventClass>(e.rank),
                         e.id, e.payload,
                         sched_handle_pack(e.slot, e.gen)};
    if (out != nullptr) *out = view;
    if (executed_one != nullptr) *executed_one = true;
    in_handler_ = true;
    e.handler(*this, view);
    in_handler_ = false;
    return SchedCode::ok;
  }
  return SchedCode::empty;
}

SchedCode Scheduler::run_next(ExecEvent* out) {
  if (in_handler_) {  // I10 — single-threaded discipline
    ++counters_.rejected_reentrant;
    emit_n_('R', SchedCode::reentrant);
    return SchedCode::reentrant;
  }
  bool executed_one = false;
  const SchedCode c = step_(out, &executed_one);
  if (c == SchedCode::budget_exhausted) {
    ++counters_.rejected_budget;
    emit_n_('R', c);
  } else if (c == SchedCode::internal) {
    ++counters_.rejected_internal;
    emit_n_('R', c);
  }
  return c;
}

SchedCode Scheduler::run_until(SimNs until) {
  if (in_handler_) {
    ++counters_.rejected_reentrant;
    emit_n_('U', SchedCode::reentrant);
    return SchedCode::reentrant;
  }
  if (until < now_) {
    ++counters_.rejected_past;
    emit_n_('U', SchedCode::time_past);
    return SchedCode::time_past;
  }
  while (!heap_.empty() && heap_.top().sim_ns <= until) {
    bool executed_one = false;
    const SchedCode c = step_(nullptr, &executed_one);
    if (c == SchedCode::empty) break;
    if (c != SchedCode::ok) {
      if (c == SchedCode::budget_exhausted) {
        ++counters_.rejected_budget;
        emit_n_('U', c);
      } else {
        ++counters_.rejected_internal;
        emit_n_('U', c);
      }
      return c;
    }
  }
  now_ = until;  // inclusive: now() lands exactly on `until` (E1)
  counters_.now = now_;
  return SchedCode::ok;
}

// ---------------------------------------------------------- cancellation

SchedCode Scheduler::cancel(std::uint64_t handle) {
  std::uint32_t slot_idx;
  std::uint32_t gen;
  sched_handle_unpack(handle, &slot_idx, &gen);
  if (slot_idx >= slots_.size()) {
    ++counters_.cancel_not_found;
    emit_n_('C', SchedCode::cancel_not_found);
    return SchedCode::cancel_not_found;
  }
  Slot& slot = slots_[slot_idx];
  if (slot.state == kFree || slot.gen != gen) {
    // Unknown / stale-generation handle: never touches a newer event.
    ++counters_.cancel_not_found;
    emit_n_('C', SchedCode::cancel_not_found);
    return SchedCode::cancel_not_found;
  }
  if (slot.state != kPending) {  // Executed or Cancelled: terminal (E6/E7)
    ++counters_.cancel_final;
    emit_n_('C', SchedCode::cancel_final);
    return SchedCode::cancel_final;
  }
  slot.state = kCancelled;
  ++counters_.cancelled;
  --pending_live_;
  emit_c_(slot.seq);
  return SchedCode::ok;
}

SchedCode Scheduler::emit_final() {
  if (in_handler_) {
    ++counters_.rejected_reentrant;
    emit_n_('Z', SchedCode::reentrant);
    return SchedCode::reentrant;
  }
  if (final_emitted_) {
    return SchedCode::internal;
  }
  final_emitted_ = true;
  emit_z_();
  return SchedCode::ok;
}

}  // namespace aegis::sim
