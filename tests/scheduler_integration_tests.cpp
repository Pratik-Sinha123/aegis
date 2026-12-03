// M4 T3 Phase 5 — scheduler + latency integration tests. Contracts:
// docs/T3_DESIGN.md, docs/T3_EVENT_ORDERING.md, docs/T3_LATENCY_MODEL.md
// (all frozen before this code). Synthetic event types only — no matching,
// no book, no transport. The causal chain under test (M4_EVENT_MODEL §2):
//
//   market_data -> (L_feed, L_decision) -> decision
//              -> L_outbound -> order_arrival -> L_exchange -> ack
//              -> L_feed -> fill_notification
//
// A second entry point, `emit-fixture`, writes the golden fixture set
// consumed by the independent Python validator (Phase 6): a canonical
// trace (Q/C/X/N/Z), the FNV-1a 64 digest, and the ordered latency-draw
// log for a frozen scripted scenario.

#include "aegis/latency.hpp"
#include "aegis/sched.hpp"

#include <cinttypes>
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "test_harness.hpp"

namespace {

using aegis::sim::Coupling;
using aegis::sim::DiscreteLatency;
using aegis::sim::EventClass;
using aegis::sim::EventDef;
using aegis::sim::ExecEvent;
using aegis::sim::LatencyCode;
using aegis::sim::LatencyConfig;
using aegis::sim::LatencyLeg;
using aegis::sim::LatencyModel;
using aegis::sim::LatencySpec;
using aegis::sim::Scheduler;
using aegis::sim::SchedCode;
using aegis::sim::SimNs;
using aegis::sim::SIM_NS_MAX;

constexpr SimNs kMs = 1'000'000;

// ------------------------------------------------------------ scenario rig

struct ExecRec {
  const char* cls;
  SimNs t;
  std::uint64_t tag;
  bool operator==(const ExecRec&) const = default;
};

// Frozen golden latency configuration (mirrored exactly by the Phase 6
// Python validator: seed and all four discrete distributions).
LatencyConfig golden_latency_config() {
  LatencyConfig cfg;
  cfg.feed.discrete = true;
  cfg.feed.dist.points = {{1 * kMs, 1}, {2 * kMs, 2}, {5 * kMs, 7}};
  cfg.decision.discrete = true;
  cfg.decision.dist.points = {{500'000LL, 1}, {1'500'000LL, 3}};
  cfg.outbound.discrete = true;
  cfg.outbound.dist.points = {{250'000LL, 5}, {750'000LL, 5}};
  cfg.exchange.discrete = true;
  cfg.exchange.dist.points = {{10 * kMs, 1}, {20 * kMs, 1}, {30 * kMs, 8}};
  cfg.coupling = Coupling::independent;
  cfg.seed = 20260101;
  cfg.provenance = "golden-fixture-v1";
  return cfg;
}

// Drives the four-leg causal chain. Draw protocol (frozen, mirrored by the
// Python validator): market_data X draws feed then decision; decision X
// draws outbound; order_arrival X draws exchange; ack X draws feed.
// Every absolute add is overflow-checked; every delay is logged in order.
struct ChainDriver {
  Scheduler& s;
  LatencyModel& lat;
  std::vector<ExecRec>* log;
  std::vector<std::pair<LatencyLeg, SimNs>>* draws;
  std::function<void(EventClass, std::uint64_t, const ExecEvent&, ChainDriver&)> extra;

  void schedule_leg(SimNs at, EventClass cls, std::uint64_t id, std::uint64_t tag) {
    EventDef def{id, tag};
    const SchedCode c = s.schedule_at(at, cls, def, [this, cls, tag](Scheduler&, const ExecEvent& e) {
      on_exec(cls, tag, e);
    });
    CHECK(c == SchedCode::ok);
  }

  SimNs draw(LatencyLeg leg) {
    SimNs d = -1;
    CHECK(lat.sample(leg, &d) == LatencyCode::ok);
    if (draws != nullptr) draws->emplace_back(leg, d);
    return d;
  }

  static SimNs checked_add(SimNs a, SimNs b) {
    SimNs out = 0;
    CHECK(LatencyModel::add_checked(a, b, &out) == LatencyCode::ok);
    return out;
  }

  void on_exec(EventClass cls, std::uint64_t tag, const ExecEvent& e) {
    if (log != nullptr) log->push_back(ExecRec{aegis::sim::event_class_name(cls), e.sim_ns, tag});
    switch (cls) {
      case EventClass::market_data: {
        const SimNs tv = checked_add(e.sim_ns, draw(LatencyLeg::feed));
        const SimNs td = checked_add(tv, draw(LatencyLeg::decision));
        schedule_leg(td, EventClass::decision, tag * 10 + 1, tag);
        break;
      }
      case EventClass::decision: {
        const SimNs ta = checked_add(e.sim_ns, draw(LatencyLeg::outbound));
        schedule_leg(ta, EventClass::order_arrival, tag * 10 + 2, tag);
        break;
      }
      case EventClass::order_arrival: {
        const SimNs tk = checked_add(e.sim_ns, draw(LatencyLeg::exchange));
        schedule_leg(tk, EventClass::ack, tag * 10 + 3, tag);
        break;
      }
      case EventClass::ack: {
        const SimNs tn = checked_add(e.sim_ns, draw(LatencyLeg::feed));
        schedule_leg(tn, EventClass::fill_notification, tag * 10 + 4, tag);
        break;
      }
      case EventClass::fill_notification:
      case EventClass::internal:
        break;
    }
    if (extra) extra(cls, tag, e, *this);
  }
};

// Runs n plain chains (no scenario extras) at 50 ms spacing; returns the
// execution log. Trace lines go to `trace` if non-null.
std::vector<ExecRec> run_plain_chains(SimNs start, std::uint64_t n, LatencyModel& lat,
                                       std::vector<std::string>* trace) {
  Scheduler::Options opt;
  opt.start_ns = start;
  Scheduler s{opt};
  if (trace != nullptr) {
    s.set_trace([&](const char* line) { trace->emplace_back(line); });
  }
  std::vector<ExecRec> log;
  std::vector<std::pair<LatencyLeg, SimNs>> draws;
  ChainDriver drv{s, lat, &log, &draws, nullptr};
  for (std::uint64_t i = 1; i <= n; ++i) {
    drv.schedule_leg(start + static_cast<SimNs>(i - 1) * 50 * kMs, EventClass::market_data,
                     i * 10, i);
  }
  CHECK(s.run_until(start + static_cast<SimNs>(n) * 50 * kMs + 60 * kMs) == SchedCode::ok);
  CHECK(s.emit_final() == SchedCode::ok);
  return log;
}

// ------------------------------------------------------------------- tests

AEGIS_TEST(FixedLatencyChainPropagatesExactly) {
  // EVENT_MODEL §2 with the pure-logic fixed baseline: feed=100, decision=200,
  // outbound=300, exchange=400 ns. Chain times are exact sums.
  auto lat = LatencyModel::make_fixed(100, 200, 300, 400);
  CHECK(lat.ok());
  const SimNs t0 = 7 * kMs;
  const auto log = run_plain_chains(t0, 1, lat, nullptr);
  CHECK(log.size() == 5);
  const char* const want_cls[] = {"market_data", "decision", "order_arrival", "ack",
                                 "fill_notification"};
  const SimNs want_t[] = {t0,           t0 + 300,      t0 + 600,
                          t0 + 1000,    t0 + 1100};
  for (std::size_t i = 0; i < log.size(); ++i) {
    CHECK(std::string(log[i].cls) == want_cls[i]);
    CHECK(log[i].t == want_t[i]);
  }
  CHECK(lat.draws() == 0);  // fixed baseline consumes no PRNG draws
}

AEGIS_TEST(SameTimeClassesExecuteInFrozenRankOrder) {
  Scheduler::Options opt;
  opt.start_ns = 0;
  Scheduler s{opt};
  std::vector<ExecRec> log;
  // Scheduled in REVERSE rank order; execution must come out rank 1..6.
  const EventClass classes[] = {EventClass::internal, EventClass::fill_notification,
                                EventClass::ack, EventClass::order_arrival,
                                EventClass::decision, EventClass::market_data};
  for (EventClass c : classes) {
    EventDef def{1, 1};
    CHECK(s.schedule_at(5 * kMs, c, def,
                        [&log, c](Scheduler&, const ExecEvent& e) {
                          log.push_back(ExecRec{aegis::sim::event_class_name(c), e.sim_ns, 1});
                        }) == SchedCode::ok);
  }
  CHECK(s.run_until(5 * kMs) == SchedCode::ok);
  CHECK(s.now() == 5 * kMs);
  CHECK(log.size() == 6);
  std::uint8_t prev = 0;
  for (const ExecRec& r : log) {
    std::uint8_t rank = 0;
    for (unsigned k = 1; k <= 6; ++k) {
      if (std::string(r.cls) == aegis::sim::event_class_name(static_cast<EventClass>(k))) {
        rank = static_cast<std::uint8_t>(k);
      }
    }
    CHECK(rank > prev);
    prev = rank;
  }
  CHECK(s.counters().executed == 6);
}

AEGIS_TEST(IdenticalTimesBreakBySeqThenChildrenFollow) {
  // Zero fixed latencies: every event of every chain lands on the same ns.
  // All market_data (rank 1) run before any decision (rank 2); same-class
  // order is schedule (seq) order.
  auto lat = LatencyModel::make_fixed(0, 0, 0, 0);
  CHECK(lat.ok());
  Scheduler::Options opt;
  opt.start_ns = 42;
  Scheduler s{opt};
  std::vector<ExecRec> log;
  std::vector<std::pair<LatencyLeg, SimNs>> draws;
  ChainDriver drv{s, lat, &log, &draws, nullptr};
  for (std::uint64_t i = 1; i <= 3; ++i) {
    drv.schedule_leg(42, EventClass::market_data, i * 10, i);
  }
  CHECK(s.run_until(42) == SchedCode::ok);
  CHECK(log.size() == 15);
  const char* want[] = {"market_data", "market_data", "market_data",
                        "decision", "decision", "decision",
                        "order_arrival", "order_arrival", "order_arrival",
                        "ack", "ack", "ack",
                        "fill_notification", "fill_notification", "fill_notification"};
  for (std::size_t i = 0; i < log.size(); ++i) {
    CHECK(std::string(log[i].cls) == want[i]);
    CHECK(log[i].t == 42);
  }
  CHECK(log[0].tag == 1 && log[1].tag == 2 && log[2].tag == 3);
  CHECK(log[3].tag == 1 && log[4].tag == 2 && log[5].tag == 3);
}

AEGIS_TEST(LateChildRunsWithinSameRunUntil) {
  // A child scheduled mid-run at a strictly later time is still executed
  // by the SAME run_until call (interleaving, T3_EVENT_ORDERING §4).
  Scheduler::Options opt;
  opt.start_ns = 0;
  Scheduler s{opt};
  std::vector<ExecRec> log;
  CHECK(s.schedule_at(1 * kMs, EventClass::market_data, EventDef{1, 1},
                      [&log](Scheduler& sched, const ExecEvent& e) {
                        log.push_back(ExecRec{"market_data", e.sim_ns, 1});
                        CHECK(sched.schedule_at(e.sim_ns + 5 * kMs, EventClass::internal,
                                               EventDef{2, 1},
                                               [&log](Scheduler&, const ExecEvent& e2) {
                                                 log.push_back(ExecRec{"internal", e2.sim_ns, 1});
                                               }) == SchedCode::ok);
                      }) == SchedCode::ok);
  CHECK(s.run_until(10 * kMs) == SchedCode::ok);
  CHECK(log.size() == 2);
  CHECK(log[0].t == 1 * kMs);
  CHECK(log[1].t == 6 * kMs);
  CHECK(s.counters().executed == 2);
}

AEGIS_TEST(DiscreteChainsAreByteExactDeterministic) {
  // Two independent runs of the golden scenario (fresh Scheduler AND fresh
  // LatencyModel from the same config) must be byte-for-byte identical.
  std::vector<std::string> trace1, trace2;
  LatencyModel lat1{golden_latency_config()};
  LatencyModel lat2{golden_latency_config()};
  CHECK(lat1.ok() && lat2.ok());
  const auto log1 = run_plain_chains(1'000'000'000, 6, lat1, &trace1);
  const auto log2 = run_plain_chains(1'000'000'000, 6, lat2, &trace2);
  CHECK(trace1 == trace2);
  CHECK(log1 == log2);
  CHECK(lat1.draws() == lat2.draws());
  CHECK(lat1.draws() == 30);  // 6 chains x 5 discrete draws
  CHECK(trace1.back().rfind("Z\t", 0) == 0);
}

AEGIS_TEST(ComonotonicJointSharesOneDraw) {
  // Same distribution on all three joint legs: comonotonic coupling must
  // return identical delays (the all-legs-spike-together case) from one
  // shared draw; independent coupling draws per leg.
  LatencyConfig cfg;
  DiscreteLatency same;
  same.points = {{1 * kMs, 3}, {4 * kMs, 5}, {9 * kMs, 2}};
  cfg.feed.discrete = true;
  cfg.feed.dist = same;
  cfg.outbound.discrete = true;
  cfg.outbound.dist = same;
  cfg.exchange.discrete = true;
  cfg.exchange.dist = same;
  cfg.coupling = Coupling::comonotonic;
  cfg.seed = 7;
  LatencyModel com{cfg};
  CHECK(com.ok());
  SimNs f, o, x;
  for (int i = 0; i < 64; ++i) {
    CHECK(com.sample_joint(&f, &o, &x) == LatencyCode::ok);
    CHECK(f == o);
    CHECK(o == x);
  }
  CHECK(com.draws() == 64);  // exactly one shared draw per joint

  cfg.coupling = Coupling::independent;
  cfg.seed = 7;
  LatencyModel ind{cfg};
  CHECK(ind.ok());
  std::uint64_t equal = 0;
  for (int i = 0; i < 64; ++i) {
    CHECK(ind.sample_joint(&f, &o, &x) == LatencyCode::ok);
    if (f == o && o == x) ++equal;
  }
  CHECK(ind.draws() == 192);  // three draws per joint
  CHECK(equal < 64);  // independent draws are not comonotonic
}

AEGIS_TEST(InvalidConfigsFailClosed) {
  auto check_bad = [](LatencyConfig cfg, LatencyCode want) {
    LatencyModel m{std::move(cfg)};
    CHECK(!m.ok());
    CHECK(m.code() == want);
    SimNs d, out;
    for (unsigned leg = 0; leg < 4; ++leg) {
      CHECK(m.sample(static_cast<LatencyLeg>(leg), &d) == LatencyCode::not_initialized);
    }
    CHECK(m.sample_joint(&d, &d, &d) == LatencyCode::not_initialized);
    CHECK(m.visible_at(100, &out) == LatencyCode::not_initialized);
    CHECK(m.decide_at(100, &out) == LatencyCode::not_initialized);
    CHECK(m.arrival_at(100, &out) == LatencyCode::not_initialized);
    CHECK(m.ack_at(100, &out) == LatencyCode::not_initialized);
    CHECK(m.notification_at(100, &out) == LatencyCode::not_initialized);
    CHECK(m.draws() == 0);
  };
  LatencyConfig c;
  c.feed.fixed_ns = -1;
  check_bad(c, LatencyCode::invalid_fixed);

  LatencyConfig e;
  e.exchange.discrete = true;  // empty points
  check_bad(e, LatencyCode::empty_dist);

  LatencyConfig u;
  u.outbound.discrete = true;
  u.outbound.dist.points = {{5, 1}, {5, 1}};  // duplicate delay
  check_bad(u, LatencyCode::unsorted_dist);

  LatencyConfig w;
  w.decision.discrete = true;
  w.decision.dist.points = {{5, 0}};  // weight < 1
  check_bad(w, LatencyCode::bad_weight);

  // Zero-latency fixed model is valid (not an error state).
  LatencyModel zero = LatencyModel::make_fixed(0, 0, 0, 0);
  CHECK(zero.ok());
  CHECK(zero.code() == LatencyCode::ok);
}

AEGIS_TEST(CheckedAddsNeverWrap) {
  SimNs out = 0;
  CHECK(LatencyModel::add_checked(SIM_NS_MAX, 1, &out) == LatencyCode::time_overflow);
  CHECK(LatencyModel::add_checked(SIM_NS_MAX - 5, 5, &out) == LatencyCode::ok);
  CHECK(out == SIM_NS_MAX);
  CHECK(LatencyModel::add_checked(0, 0, &out) == LatencyCode::ok && out == 0);

  // Propagation helpers on the overflow boundary.
  auto lat = LatencyModel::make_fixed(1, 1, 1, 1);
  CHECK(lat.ok());
  CHECK(lat.visible_at(SIM_NS_MAX, &out) == LatencyCode::time_overflow);
  CHECK(lat.decide_at(SIM_NS_MAX, &out) == LatencyCode::time_overflow);
  CHECK(lat.arrival_at(SIM_NS_MAX, &out) == LatencyCode::time_overflow);
  CHECK(lat.ack_at(SIM_NS_MAX, &out) == LatencyCode::time_overflow);
  CHECK(lat.notification_at(SIM_NS_MAX, &out) == LatencyCode::time_overflow);

  // schedule_after across the boundary: rejected, never wrapped. The run
  // epoch sits exactly one ns below INT64_MAX.
  Scheduler::Options opt;
  opt.start_ns = SIM_NS_MAX - 1;
  Scheduler s{opt};
  auto h = [](Scheduler&, const ExecEvent&) {};
  CHECK(s.schedule_after(SIM_NS_MAX, EventClass::internal, EventDef{}, h) ==
        SchedCode::time_overflow);
  CHECK(s.schedule_after(-1, EventClass::internal, EventDef{}, h) == SchedCode::time_past);
  CHECK(s.schedule_after(1, EventClass::internal, EventDef{}, h) ==
        SchedCode::ok);  // lands exactly on INT64_MAX
  // Advance now() onto that boundary event (execute it), THEN the next
  // nanosecond overflows.
  CHECK(s.run_until(SIM_NS_MAX) == SchedCode::ok);
  CHECK(s.now() == SIM_NS_MAX);
  CHECK(s.schedule_after(1, EventClass::internal, EventDef{}, h) == SchedCode::time_overflow);
  CHECK(s.schedule_after(0, EventClass::internal, EventDef{}, h) == SchedCode::ok);
  CHECK(s.counters().rejected_overflow == 2);
  CHECK(s.counters().executed == 1);  // time moved without wrapping
}

AEGIS_TEST(PastSchedulingRejectedFailClosed) {
  Scheduler::Options opt;
  opt.start_ns = 1000;
  Scheduler s{opt};
  auto h = [](Scheduler&, const ExecEvent&) {};
  CHECK(s.schedule_at(999, EventClass::market_data, EventDef{}, h) == SchedCode::time_past);
  CHECK(s.schedule_after(-5, EventClass::market_data, EventDef{}, h) == SchedCode::time_past);
  CHECK(s.run_until(999) == SchedCode::time_past);
  CHECK(s.run_next() == SchedCode::empty);
  CHECK(s.counters().rejected_past == 3);
  CHECK(s.counters().scheduled == 0);
  CHECK(s.now() == 1000);
}

AEGIS_TEST(CancellationGenerationSemantics) {
  Scheduler::Options opt;
  opt.start_ns = 0;
  Scheduler s{opt};
  std::uint64_t ha = 0, hb = 0;
  auto plain = [](Scheduler&, const ExecEvent&) {};
  // B is cancelled from A's handler; B never executes.
  CHECK(s.schedule_at(10 * kMs, EventClass::market_data, EventDef{1, 1},
                      [&](Scheduler&, const ExecEvent&) {
                        CHECK(s.cancel(hb) == SchedCode::ok);
                      },
                      &ha) == SchedCode::ok);
  CHECK(s.schedule_at(20 * kMs, EventClass::market_data, EventDef{2, 1}, plain, &hb) ==
        SchedCode::ok);
  CHECK(s.run_until(30 * kMs) == SchedCode::ok);
  CHECK(s.counters().executed == 1);
  CHECK(s.counters().cancelled == 1);
  CHECK(s.counters().skipped_cancelled == 1);
  CHECK(s.pending() == 0);

  // Executed handle is terminal; B's slot was reclaimed at pop (kFree),
  // which the header contract classifies as cancel_not_found (free slot).
  CHECK(s.cancel(ha) == SchedCode::cancel_final);
  CHECK(s.cancel(hb) == SchedCode::cancel_not_found);  // freed, not final

  // Slot reuse: the cancelled B slot is recycled with a fresh generation;
  // B's stale handle must NOT alias the new event.
  std::uint64_t hc = 0;
  CHECK(s.schedule_at(40 * kMs, EventClass::internal, EventDef{3, 1}, plain, &hc) ==
        SchedCode::ok);
  CHECK(s.cancel(hb) == SchedCode::cancel_not_found);  // stale generation
  CHECK(s.cancel(hc) == SchedCode::ok);
  CHECK(s.run_until(50 * kMs) == SchedCode::ok);
  CHECK(s.counters().executed == 1);
  CHECK(s.counters().skipped_cancelled == 2);

  // Unknown / out-of-range handle.
  CHECK(s.cancel(0xf0000000f0000000ULL) == SchedCode::cancel_not_found);
  CHECK(s.counters().cancel_not_found == 3);  // reclaimed + stale generation + unknown slot
  CHECK(s.counters().cancel_final == 1);      // only the executed A
}

AEGIS_TEST(ReentrancyRejected) {
  Scheduler::Options opt;
  opt.start_ns = 0;
  Scheduler s{opt};
  CHECK(s.schedule_at(1 * kMs, EventClass::market_data, EventDef{1, 1},
                      [&](Scheduler& sched, const ExecEvent&) {
                        CHECK(sched.run_next() == SchedCode::reentrant);
                        CHECK(sched.run_until(2 * kMs) == SchedCode::reentrant);
                        CHECK(sched.emit_final() == SchedCode::reentrant);
                      }) == SchedCode::ok);
  CHECK(s.run_until(1 * kMs) == SchedCode::ok);
  CHECK(s.counters().rejected_reentrant == 3);
  CHECK(s.counters().executed == 1);
  CHECK(s.emit_final() == SchedCode::ok);        // allowed outside handlers
  CHECK(s.emit_final() == SchedCode::internal);  // exactly once
}

AEGIS_TEST(BudgetAndQueueLimitsFailClosed) {
  Scheduler::Options opt;
  opt.start_ns = 0;
  opt.max_executed = 3;
  Scheduler s{opt};
  auto h = [](Scheduler&, const ExecEvent&) {};
  for (int i = 0; i < 5; ++i) {
    CHECK(s.schedule_at(i * kMs, EventClass::market_data, EventDef{(std::uint64_t)i, 0}, h) ==
          SchedCode::ok);
  }
  CHECK(s.run_until(10 * kMs) == SchedCode::budget_exhausted);
  CHECK(s.counters().executed == 3);
  CHECK(s.counters().rejected_budget == 1);
  CHECK(s.pending() == 2);  // remaining entries are NOT lost
  CHECK(s.run_next() == SchedCode::budget_exhausted);

  Scheduler::Options opt2;
  opt2.start_ns = 0;
  opt2.max_pending = 2;
  Scheduler s2{opt2};
  for (int i = 0; i < 2; ++i) {
    CHECK(s2.schedule_at((i + 1) * kMs, EventClass::internal, EventDef{}, h) == SchedCode::ok);
  }
  CHECK(s2.schedule_at(3 * kMs, EventClass::internal, EventDef{}, h) == SchedCode::queue_limit);
  CHECK(s2.counters().rejected_limit == 1);
  CHECK(s2.pending() == 2);
}

AEGIS_TEST(TraceDigestMatchesRecomputedFnv) {
  Scheduler::Options opt;
  opt.start_ns = 0;
  Scheduler s{opt};
  std::vector<std::string> lines;
  s.set_trace([&](const char* line) { lines.emplace_back(line); });
  auto h = [](Scheduler&, const ExecEvent&) {};
  std::uint64_t hx = 0;
  CHECK(s.schedule_at(1 * kMs, EventClass::market_data, EventDef{1, 0}, h) == SchedCode::ok);
  CHECK(s.schedule_at(2 * kMs, EventClass::decision, EventDef{2, 0}, h, &hx) == SchedCode::ok);
  CHECK(s.schedule_at(-1, EventClass::decision, EventDef{3, 0}, h) == SchedCode::time_past);
  CHECK(s.cancel(hx) == SchedCode::ok);
  CHECK(s.run_until(5 * kMs) == SchedCode::ok);
  CHECK(s.emit_final() == SchedCode::ok);

  std::size_t qs = 0, xs = 0, cs = 0, ns = 0;
  for (const auto& l : lines) {
    if (l.rfind("Q\t", 0) == 0) ++qs;
    else if (l.rfind("X\t", 0) == 0) ++xs;
    else if (l.rfind("C\t", 0) == 0) ++cs;
    else if (l.rfind("N\t", 0) == 0) ++ns;
  }
  CHECK(qs == 2);
  CHECK(xs == 1);
  CHECK(cs == 1);
  CHECK(ns == 1);
  CHECK(lines.back().rfind("Z\t", 0) == 0);

  // Digest is FNV-1a 64 over every emitted line + 0x0A, in order.
  std::uint64_t h64 = aegis::sim::FNV64_OFFSET;
  for (const auto& l : lines) {
    for (char ch : l) h64 = aegis::sim::fnv1a64_byte(h64, static_cast<unsigned char>(ch));
    h64 = aegis::sim::fnv1a64_byte(h64, '\n');
  }
  CHECK(h64 == s.digest());

  // Z line carries the frozen 9-field subset, matching counters().
  const auto& c = s.counters();
  const std::string want_z =
      std::string("Z\t") + std::to_string(c.executed) + "\t" +
      std::to_string(c.cancelled) + "\t" +
      std::to_string(c.skipped_cancelled) + "\t" +
      std::to_string(c.rejected_past) + "\t" +
      std::to_string(c.rejected_overflow) + "\t" +
      std::to_string(c.rejected_limit) + "\t" +
      std::to_string(c.rejected_budget) + "\t" +
      std::to_string(c.seq_next) + "\t" +
      std::to_string(s.now());
  CHECK(lines.back() == want_z);
}

AEGIS_TEST(NamesAndHandlesRoundTrip) {
  for (unsigned r = 1; r <= 6; ++r) {
    const EventClass c = static_cast<EventClass>(r);
    EventClass back = EventClass::internal;
    CHECK(aegis::sim::event_class_from_name(aegis::sim::event_class_name(c), &back));
    CHECK(back == c);
  }
  EventClass dummy;
  CHECK(!aegis::sim::event_class_from_name("Market_data", &dummy));
  CHECK(!aegis::sim::event_class_from_name("", &dummy));
  CHECK(!aegis::sim::event_class_from_name("decisions", &dummy));

  for (std::uint64_t packed : {aegis::sim::sched_handle_pack(0, 1),
                              aegis::sim::sched_handle_pack(123456, 4294967295u),
                              aegis::sim::sched_handle_pack(4294967295u, 0)}) {
    std::uint32_t slot = 0, gen = 0;
    aegis::sim::sched_handle_unpack(packed, &slot, &gen);
    CHECK(aegis::sim::sched_handle_pack(slot, gen) == packed);
  }
  for (const SchedCode code : {SchedCode::ok, SchedCode::empty, SchedCode::time_past,
                               SchedCode::time_overflow, SchedCode::seq_overflow,
                               SchedCode::queue_limit, SchedCode::budget_exhausted,
                               SchedCode::cancel_not_found, SchedCode::cancel_final,
                               SchedCode::internal, SchedCode::reentrant}) {
    CHECK(std::string(aegis::sim::sched_code_name(code)) != "");
  }
  for (const LatencyCode code : {LatencyCode::ok, LatencyCode::invalid_fixed,
                                 LatencyCode::empty_dist, LatencyCode::bad_weight,
                                 LatencyCode::unsorted_dist, LatencyCode::weight_overflow,
                                 LatencyCode::time_overflow, LatencyCode::not_initialized}) {
    CHECK(std::string(aegis::sim::latency_code_name(code)) != "");
  }
}

// ----------------------------------------------------- golden fixture emit

// Frozen scripted scenario (mirrored EXACTLY by tests/scheduler_validator.py):
//  - 6 chains at t_i = start + (i-1)*50 ms, golden discrete latency config.
//  - chain 2 market_data handler: rejected past schedule (N/S/time_past).
//  - chain 3 ack handler: internal event E (id 99) at ack + 35 ms.
//  - chain 4 market_data handler: cancels E (C line).
//  - chain 5 market_data handler: reentrant run_next (N/R/reentrant).
int emit_fixture(const char* trace_path, const char* lat_path, const char* dig_path) {
  std::FILE* tf = std::fopen(trace_path, "w");
  std::FILE* lf = std::fopen(lat_path, "w");
  std::FILE* df = std::fopen(dig_path, "w");
  if (tf == nullptr || lf == nullptr || df == nullptr) {
    std::printf("emit-fixture: cannot open output files\n");
    if (tf) std::fclose(tf);
    if (lf) std::fclose(lf);
    if (df) std::fclose(df);
    return 2;
  }

  const SimNs start = 1'000'000'000;
  Scheduler::Options opt;
  opt.start_ns = start;
  Scheduler s{opt};
  s.set_trace([&](const char* line) {
    std::fputs(line, tf);
    std::fputc('\n', tf);
  });

  LatencyModel lat{golden_latency_config()};
  CHECK(lat.ok());
  std::vector<ExecRec> log;
  std::vector<std::pair<LatencyLeg, SimNs>> draws;
  ChainDriver drv{s, lat, &log, &draws, nullptr};
  std::uint64_t e_handle = 0;

  drv.extra = [&](EventClass cls, std::uint64_t tag, const ExecEvent& e, ChainDriver& d) {
    if (cls == EventClass::market_data) {
      if (tag == 2) {
        const SchedCode c = d.s.schedule_at(d.s.now() - 1, EventClass::internal, EventDef{21, 2},
                                            [](Scheduler&, const ExecEvent&) {});
        CHECK(c == SchedCode::time_past);
      } else if (tag == 4) {
        CHECK(d.s.cancel(e_handle) == SchedCode::ok);
      } else if (tag == 5) {
        CHECK(d.s.run_next() == SchedCode::reentrant);
      }
    } else if (cls == EventClass::ack && tag == 3) {
      const SchedCode c = d.s.schedule_at(e.sim_ns + 35 * kMs, EventClass::internal,
                                          EventDef{99, 3},
                                          [](Scheduler&, const ExecEvent&) {}, &e_handle);
      CHECK(c == SchedCode::ok);
    }
  };

  for (std::uint64_t i = 1; i <= 6; ++i) {
    drv.schedule_leg(start + static_cast<SimNs>(i - 1) * 50 * kMs, EventClass::market_data,
                     i * 10, i);
  }
  CHECK(s.run_until(start + 400 * kMs) == SchedCode::ok);
  CHECK(s.emit_final() == SchedCode::ok);

  for (const auto& [leg, delay] : draws) {
    std::fprintf(lf, "%s\t%lld\n", aegis::sim::latency_leg_name(leg),
                 static_cast<long long>(delay));
  }
  std::fprintf(df, "%016" PRIX64 "\n", s.digest());
  std::printf("emit-fixture: %zu draws, executed=%" PRIu64 " cancelled=%" PRIu64
              " skipped=%" PRIu64 " digest=%016" PRIX64 "\n",
              draws.size(), s.counters().executed, s.counters().cancelled,
              s.counters().skipped_cancelled, s.digest());
  std::fclose(tf);
  std::fclose(lf);
  std::fclose(df);
  return (aegis::test::check_failures() == 0) ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::string_view(argv[1]) == "emit-fixture") {
    if (argc != 5) {
      std::printf("usage: %s emit-fixture <trace> <latency> <digest>\n", argv[0]);
      return 2;
    }
    return emit_fixture(argv[2], argv[3], argv[4]);
  }
  return aegis::test::run_all();
}
