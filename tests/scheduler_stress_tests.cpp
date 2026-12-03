// M4 T3 Phase 7 — adversarial, stress, determinism and performance tests
// for the scheduler (and the latency model's draw determinism at volume).
// Contracts: docs/T3_DESIGN.md, docs/T3_EVENT_ORDERING.md,
// docs/T3_LATENCY_MODEL.md (frozen before this code).
//
// Adversarial cases attack the invariants directly: zero-time reschedule
// loops, past/overflow scheduling under churn, stale generation handles,
// cancel storms. Stress runs 100k+ scripted-random operations twice and
// requires byte-identical traces (digest equality). Performance numbers
// (insert/extract rates, per-step latency percentiles, peak queue) are
// measured and REPORTED — only a generous sanity floor is asserted, so the
// suite never goes flaky on loaded machines.

#include "aegis/latency.hpp"
#include "aegis/sched.hpp"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <vector>

#include "test_harness.hpp"

namespace {

using aegis::sim::EventClass;
using aegis::sim::EventDef;
using aegis::sim::LatencyConfig;
using aegis::sim::LatencyLeg;
using aegis::sim::LatencyModel;
using aegis::sim::Scheduler;
using aegis::sim::SchedCode;
using aegis::sim::SimNs;
using aegis::sim::SIM_NS_MAX;

constexpr SimNs kMs = 1'000'000;

// Test-side splitmix64 (independent copy of the spec; used only to
// GENERATE adversarial/stress data, never to verify it).
std::uint64_t sm64(std::uint64_t* s) {
  *s += 0x9e3779b97f4a7c15ULL;
  std::uint64_t z = *s;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

auto nop_handler() {
  return [](Scheduler&, const aegis::sim::ExecEvent&) {};
}

// ------------------------------------------------------------- adversarial

// Self-rescheduling handler for the zero-time loop test (a lambda cannot
// capture itself; a copyable functor can).
struct SelfLoop {
  std::uint64_t* calls;
  void operator()(Scheduler& sched, const aegis::sim::ExecEvent&) const {
    ++(*calls);
    CHECK(sched.schedule_after(0, EventClass::internal, EventDef{1, 0},
                               SelfLoop{calls}) == SchedCode::ok);
  }
};

AEGIS_TEST(ZeroTimeLoopTerminatesOnBudget) {
  // A handler that reschedules itself at the SAME sim time forever must be
  // stopped by the execution budget — never by an infinite loop (E8).
  Scheduler::Options opt;
  opt.start_ns = 5 * kMs;
  opt.max_executed = 1000;
  Scheduler s{opt};
  std::uint64_t calls = 0;
  const SchedCode c =
      s.schedule_after(0, EventClass::internal, EventDef{1, 0}, SelfLoop{&calls});
  CHECK(c == SchedCode::ok);
  CHECK(s.run_until(5 * kMs) == SchedCode::budget_exhausted);
  CHECK(s.counters().executed == 1000);
  CHECK(s.counters().rejected_budget == 1);
  CHECK(s.now() == 5 * kMs);  // time never moved: pure zero-time loop
  CHECK(s.counters().scheduled == 1001);  // 1000 executed + 1 still pending
  // The leftover entry is intact — still live and cancellable (E8 keeps
  // it; it is NOT lost).
  CHECK(s.pending() == 1);
  CHECK(calls == 1000);
}

AEGIS_TEST(PastAndOverflowRejectionsUnderChurn) {
  // Randomized adversarial mix: past targets, boundary-overflow delays and
  // valid schedules interleaved. Every rejection is counted; nothing wraps;
  // no valid event is lost.
  Scheduler::Options opt;
  opt.start_ns = 1000;
  Scheduler s{opt};
  std::uint64_t state = 4242;
  std::uint64_t past = 0, ovf = 0, accepted = 0;
  auto h = nop_handler();
  for (int i = 0; i < 20000; ++i) {
    const std::uint64_t r = sm64(&state);
    if (r % 4 == 0) {
      if (s.schedule_at(s.now() - 1 - static_cast<SimNs>(r % 1000), EventClass::internal,
                        EventDef{}, h) == SchedCode::time_past) {
        ++past;
      }
    } else if (r % 4 == 1) {
      if (s.schedule_after(SIM_NS_MAX - (r % 1000), EventClass::internal, EventDef{}, h) ==
          SchedCode::time_overflow) {
        ++ovf;
      }
    } else {
      if (s.schedule_after(static_cast<SimNs>(r % (10 * kMs)), EventClass::market_data,
                           EventDef{}, h) == SchedCode::ok) {
        ++accepted;
      }
    }
  }
  CHECK(past > 1000);
  CHECK(ovf > 1000);
  CHECK(accepted > 5000);
  CHECK(s.counters().rejected_past == past);
  CHECK(s.counters().rejected_overflow == ovf);
  CHECK(s.counters().scheduled == accepted);
  CHECK(s.run_until(100 * kMs) == SchedCode::ok);
  CHECK(s.counters().executed == accepted);
  CHECK(s.pending() == 0);
  // run_until lands exactly on `until`; every executed time stayed within
  // [1000, 1000 + 10ms] and nothing wrapped.
  CHECK(s.now() == 100 * kMs);
}

AEGIS_TEST(StaleGenerationsNeverAlias) {
  // Hammer slot reuse: schedule -> cancel -> pop (reclaims the slot) ->
  // schedule again reuses it with a fresh generation. The stale handle
  // must keep failing while the live one wins — no aliasing, ever.
  Scheduler::Options opt;
  opt.start_ns = 0;
  Scheduler s{opt};
  auto h = nop_handler();
  std::uint64_t live = 0, stale = 0;
  SimNs t = 0;
  CHECK(s.schedule_at(t, EventClass::internal, EventDef{}, h, &live) == SchedCode::ok);
  stale = live;
  for (int i = 0; i < 10000; ++i) {
    CHECK(s.cancel(live) == SchedCode::ok);
    // Advance to pop the cancelled entry: the slot is reclaimed (kFree).
    CHECK(s.run_until(t) == SchedCode::ok);
    CHECK(s.counters().skipped_cancelled == static_cast<std::uint64_t>(i) + 1);
    // The stale handle is now dead (free slot now, fresh generation later).
    CHECK(s.cancel(stale) == SchedCode::cancel_not_found);
    t += 1;
    CHECK(s.schedule_at(t, EventClass::internal, EventDef{}, h, &live) == SchedCode::ok);
  }
  CHECK(s.cancel(stale) == SchedCode::cancel_not_found);
  CHECK(s.cancel(live) == SchedCode::ok);
  CHECK(s.counters().cancelled == 10001);
  CHECK(s.counters().executed == 0);
  CHECK(s.counters().skipped_cancelled == 10000);
  CHECK(s.pending() == 0);
  // Last run_until landed on t=9999; the final schedule at 10000 was only
  // cancelled, never executed, so now() stays one below it.
  CHECK(s.now() == 9999);
}

AEGIS_TEST(CancelStormThenDrain) {
  // 50k live events, half cancelled before any execution, then drained.
  // Accounting must close: scheduled == executed + cancelled + leftover(0).
  Scheduler::Options opt;
  opt.start_ns = 0;
  Scheduler s{opt};
  auto h = nop_handler();
  std::vector<std::uint64_t> handles;
  handles.reserve(50000);
  std::uint64_t state = 31337;
  for (int i = 0; i < 50000; ++i) {
    const SimNs t = static_cast<SimNs>(sm64(&state) % (1000 * kMs));
    const auto cls = static_cast<EventClass>(1 + sm64(&state) % 6);
    std::uint64_t hnd = 0;
    CHECK(s.schedule_at(t, cls, EventDef{(std::uint64_t)i, 0}, h, &hnd) == SchedCode::ok);
    handles.push_back(hnd);
  }
  std::uint64_t cancelled = 0;
  for (std::size_t i = 0; i < handles.size(); i += 2) {
    CHECK(s.cancel(handles[i]) == SchedCode::ok);
    ++cancelled;
  }
  CHECK(s.counters().cancelled == cancelled);
  CHECK(s.run_until(2000 * kMs) == SchedCode::ok);
  CHECK(s.pending() == 0);
  CHECK(s.counters().executed + s.counters().cancelled == s.counters().scheduled);
  CHECK(s.counters().skipped_cancelled == cancelled);
  // run_until lands exactly on `until`; event times never exceeded 1000 ms
  // and nothing wrapped.
  CHECK(s.now() == 2000 * kMs);
}

// ---------------------------------------------------------------- stress

// One scripted-random stress run: N schedules, every k-th live handle
// cancelled, full drain. Deterministic by construction (fixed seed). Returns
// (digest, counters) for cross-run comparison.
struct StressResult {
  std::uint64_t digest;
  aegis::sim::SchedCounters counters;
};

StressResult stress_run(std::uint64_t seed, int n, int cancel_every) {
  Scheduler::Options opt;
  opt.start_ns = 1'000'000;
  Scheduler s{opt};
  auto h = nop_handler();
  std::vector<std::uint64_t> handles;
  handles.reserve(static_cast<std::size_t>(n));
  std::uint64_t state = seed;
  for (int i = 0; i < n; ++i) {
    const SimNs t = 1'000'000 + static_cast<SimNs>(sm64(&state) % (50'000'000 * kMs));
    const auto cls = static_cast<EventClass>(1 + sm64(&state) % 6);
    std::uint64_t hnd = 0;
    CHECK(s.schedule_at(t, cls, EventDef{(std::uint64_t)i, sm64(&state)}, h, &hnd) ==
          SchedCode::ok);
    handles.push_back(hnd);
    if (cancel_every > 0 && i % cancel_every == 0 && i > 0) {
      CHECK(s.cancel(handles[static_cast<std::size_t>(i) / 2]) != SchedCode::internal);
    }
  }
  // Every cancel targets a live handle (index i/2 < i), but some may already
  // have been cancelled in earlier iterations — count what actually stuck.
  const std::uint64_t cancelled = s.counters().cancelled;
  CHECK(s.run_until(1'000'000 + 60'000'000 * kMs) == SchedCode::ok);
  CHECK(s.pending() == 0);
  CHECK(s.counters().executed + s.counters().cancelled ==
        static_cast<std::uint64_t>(n));
  CHECK(s.counters().cancelled >= cancelled);
  CHECK(s.emit_final() == SchedCode::ok);
  StressResult r{s.digest(), s.counters()};
  return r;
}

AEGIS_TEST(Stress100kTwoRunsAreIdentical) {
  // 100k+ events, scripted-random: two runs must produce identical
  // counters AND identical trace digests (byte-exact replay contract).
  const StressResult a = stress_run(20260101, 100000, 3);
  const StressResult b = stress_run(20260101, 100000, 3);
  CHECK(a.digest == b.digest);
  CHECK(a.counters == b.counters);
  CHECK(a.counters.executed >= 60000);  // most events survive the cancels
  CHECK(a.counters.max_pending_observed >= 90000);
  // A different seed must NOT match (guards against a constant digest).
  const StressResult c = stress_run(987654321, 100000, 3);
  CHECK(c.digest != a.digest);
}

AEGIS_TEST(LatencyDrawsStableAtVolume) {
  // 1M draws through every leg, two independent models from one config:
  // identical draw sequences, and every drawn value is a listed support
  // point (sampling never invents values).
  LatencyConfig cfg;
  cfg.feed.discrete = true;
  cfg.feed.dist.points = {{10, 1}, {20, 2}, {50, 7}};
  cfg.decision.discrete = true;
  cfg.decision.dist.points = {{5, 1}, {15, 3}};
  cfg.outbound.discrete = true;
  cfg.outbound.dist.points = {{250'000LL, 5}, {750'000LL, 5}};
  cfg.exchange.discrete = true;
  cfg.exchange.dist.points = {{1'000'000LL, 1}, {2'000'000LL, 9}};
  cfg.seed = 1234567;
  LatencyModel m1{cfg};
  LatencyModel m2{cfg};
  CHECK(m1.ok() && m2.ok());
  const long long feed_set[] = {10, 20, 50};
  const long long dec_set[] = {5, 15};
  const long long out_set[] = {250'000, 750'000};
  const long long exc_set[] = {1'000'000, 2'000'000};
  for (int i = 0; i < 250000; ++i) {
    SimNs a = -1, b = -2;
    CHECK(m1.sample(LatencyLeg::feed, &a) == aegis::sim::LatencyCode::ok);
    CHECK(m2.sample(LatencyLeg::feed, &b) == aegis::sim::LatencyCode::ok);
    CHECK(a == b);
    CHECK(std::find(std::begin(feed_set), std::end(feed_set), a) != std::end(feed_set));
    CHECK(m1.sample(LatencyLeg::decision, &a) == aegis::sim::LatencyCode::ok);
    CHECK(m2.sample(LatencyLeg::decision, &b) == aegis::sim::LatencyCode::ok);
    CHECK(a == b);
    CHECK(std::find(std::begin(dec_set), std::end(dec_set), a) != std::end(dec_set));
    CHECK(m1.sample(LatencyLeg::outbound, &a) == aegis::sim::LatencyCode::ok);
    CHECK(m2.sample(LatencyLeg::outbound, &b) == aegis::sim::LatencyCode::ok);
    CHECK(a == b);
    CHECK(std::find(std::begin(out_set), std::end(out_set), a) != std::end(out_set));
    CHECK(m1.sample(LatencyLeg::exchange, &a) == aegis::sim::LatencyCode::ok);
    CHECK(m2.sample(LatencyLeg::exchange, &b) == aegis::sim::LatencyCode::ok);
    CHECK(a == b);
    CHECK(std::find(std::begin(exc_set), std::end(exc_set), a) != std::end(exc_set));
  }
  CHECK(m1.draws() == 1000000);
  CHECK(m2.draws() == 1000000);
}

// ---------------------------------------------------------- performance

AEGIS_TEST(ThroughputAndLatencyProfile) {
  using clk = std::chrono::steady_clock;
  const int kN = 200000;

  // (a) insert rate.
  Scheduler::Options opt;
  opt.start_ns = 0;
  Scheduler s{opt};
  auto h = nop_handler();
  std::vector<std::uint64_t> handles;
  handles.reserve(kN);
  std::uint64_t state = 99;
  const auto t0 = clk::now();
  for (int i = 0; i < kN; ++i) {
    const SimNs t = static_cast<SimNs>(sm64(&state) % (1000 * kMs));
    const auto cls = static_cast<EventClass>(1 + sm64(&state) % 6);
    std::uint64_t hnd = 0;
    CHECK(s.schedule_at(t, cls, EventDef{(std::uint64_t)i, 0}, h, &hnd) == SchedCode::ok);
    handles.push_back(hnd);
  }
  const auto t1 = clk::now();

  // (b) drain rate + (c) per-step run_next latency distribution.
  std::vector<double> step_ns;
  step_ns.reserve(kN);
  const auto t2 = clk::now();
  for (int i = 0; i < kN; ++i) {
    const auto a = clk::now();
    CHECK(s.run_next() == SchedCode::ok);
    const auto b = clk::now();
    step_ns.push_back(std::chrono::duration<double, std::nano>(b - a).count());
  }
  const auto t3 = clk::now();
  CHECK(s.run_next() == SchedCode::empty);
  CHECK(s.counters().executed == kN);

  std::sort(step_ns.begin(), step_ns.end());
  const auto pct = [&](double p) {
    return step_ns[static_cast<std::size_t>(p * (step_ns.size() - 1))];
  };
  const double insert_s = std::chrono::duration<double>(t1 - t0).count();
  const double drain_s = std::chrono::duration<double>(t3 - t2).count();
  std::printf(
      "perf: insert %.0f events/s (%.1f ms for %d), extract %.0f events/s "
      "(%.1f ms), step p50=%.0fns p95=%.0fns p99=%.0fns p99.9=%.0fns, "
      "peak_heap=%llu\n",
      kN / insert_s, insert_s * 1e3, kN, kN / drain_s, drain_s * 1e3, pct(0.50),
      pct(0.95), pct(0.99), pct(0.999),
      static_cast<unsigned long long>(s.counters().max_pending_observed));
  std::fflush(stdout);

  // Sanity floors only (never flaky): at least 100k inserts/s and 50k
  // extracts/s on any reasonable machine, and the heap really peaked high.
  CHECK(kN / insert_s > 100000.0);
  CHECK(kN / drain_s > 50000.0);
  CHECK(s.counters().max_pending_observed >= 150000);
}

}  // namespace

int main() { return aegis::test::run_all(); }
