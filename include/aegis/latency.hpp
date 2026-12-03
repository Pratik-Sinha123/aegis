#pragma once

// M4 T3 — deterministic latency model (docs/T3_LATENCY_MODEL.md, frozen
// BEFORE this code; components from M4_EVENT_MODEL §2/§5). Four integer
// legs (feed / decision / outbound / exchange), fixed or explicitly
// listed discrete distributions, checked nanosecond propagation. The
// PRNG is a fully specified splitmix64 + Lemire sampling pair — NO
// std:: distributions (implementation-defined, not reproducible across
// implementations). Nothing here is empirically calibrated: every
// parameter is configuration-declared with a provenance label, and no
// default claims realism. Independent of the scheduler (no transport,
// no clock reads, single-threaded).

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "aegis/sched.hpp"  // SimNs, SIM_NS_MAX

namespace aegis::sim {

// The four EVENT_MODEL §2 legs. Order matters: the JOINT draw sequence is
// frozen as (feed, outbound, exchange) — decision is always independent
// (local compute; EVENT_MODEL §5.3 joints only that triple).
enum class LatencyLeg : std::uint8_t {
  feed = 0,
  decision = 1,
  outbound = 2,
  exchange = 3,
};
const char* latency_leg_name(LatencyLeg leg);

enum class LatencyCode : std::uint8_t {
  ok = 0,
  invalid_fixed = 1,    // fixed delay negative
  empty_dist = 2,       // discrete distribution with no points
  bad_weight = 3,       // weight < 1
  unsorted_dist = 4,     // delays not strictly ascending (dup or unsorted)
  weight_overflow = 5,  // total weight exceeds uint64
  time_overflow = 6,    // checked propagation add overflows
  not_initialized = 7,  // model constructed from an invalid config
};
const char* latency_code_name(LatencyCode c);

// Explicit discrete distribution over integer ns delays: (delay, weight)
// pairs, delays strictly ascending, weights >= 1. Delays with equal ns
// must be merged by the author (unsorted_dist otherwise). A
// CONFIGURATION-DECLARED object — carrying it does not calibrate it.
struct DiscreteLatency {
  std::vector<std::pair<SimNs, std::uint64_t>> points;
  bool operator==(const DiscreteLatency&) const = default;
};

// One leg: fixed constant, or the discrete distribution above.
struct LatencySpec {
  bool discrete = false;
  SimNs fixed_ns = 0;
  DiscreteLatency dist;
  bool operator==(const LatencySpec&) const = default;
};

// Coupling for the joint (feed, outbound, exchange) draw:
//   independent  — one PRNG draw per discrete leg, frozen leg order
//   comonotonic — ONE draw shared by every discrete leg (the
//                 all-legs-spike-together stress case, EVENT_MODEL §5.3)
enum class Coupling : std::uint8_t { independent = 0, comonotonic = 1 };

struct LatencyConfig {
  LatencySpec feed;
  LatencySpec decision;
  LatencySpec outbound;
  LatencySpec exchange;
  Coupling coupling = Coupling::independent;
  std::uint64_t seed = 0;
  // Label recording where the parameters came from. NEVER evidence of
  // calibration — a label only. Defaults to "synthetic-unconfigured".
  std::string provenance = "synthetic-unconfigured";
};

class LatencyModel {
 public:
  // All-or-nothing validation (fail-closed): an invalid config produces
  // a model with ok()==false and every sample/propagation call returning
  // not_initialized — no partial state.
  explicit LatencyModel(LatencyConfig cfg);

  // Convenience fixed-latency baseline (EVENT_MODEL §5.1): the pure-logic
  // deterministic model. NOT a market estimate.
  static LatencyModel make_fixed(SimNs feed, SimNs decision, SimNs outbound,
                                  SimNs exchange, std::uint64_t seed = 0,
                                  std::string provenance =
                                      "synthetic-fixed-baseline");

  bool ok() const { return code_ == LatencyCode::ok; }
  LatencyCode code() const { return code_; }
  const LatencyConfig& config() const { return cfg_; }

  // Single-leg draw. Fixed legs return the constant (no PRNG use);
  // discrete legs consume exactly one splitmix64 draw. Same (config, seed,
  // call sequence) implies identical sequences (byte-exact, cross-platform).
  LatencyCode sample(LatencyLeg leg, SimNs* delay_out);

  // Joint draw of (feed, outbound, exchange) in the frozen leg order,
  // coupled per config (independent: one draw per discrete leg;
  // comonotonic: one shared draw for all discrete legs). `decision` is
  // never part of the joint (always sample(LatencyLeg::decision)).
  LatencyCode sample_joint(SimNs* feed_out, SimNs* outbound_out,
                            SimNs* exchange_out);

  // Checked propagation (EVENT_MODEL §2; every add overflow-checked —
  // overflow ⇒ time_overflow, never wrap, never clamp; the draw is
  // consumed even when the add overflows — the replay contract):
  LatencyCode visible_at(SimNs t_event, SimNs* out);    // + L_feed
  LatencyCode decide_at(SimNs t_visible, SimNs* out);  // + L_decision
  LatencyCode arrival_at(SimNs t_send, SimNs* out);     // + L_outbound
  LatencyCode ack_at(SimNs t_arrival, SimNs* out);      // + L_exchange
  LatencyCode notification_at(SimNs t_fill, SimNs* out);  // + L_feed

  // Total discrete draws consumed (diagnostic; fixed models report 0).
  std::uint64_t draws() const { return draws_; }

  // Overflow-checked nanosecond addition (public spec helper).
  static LatencyCode add_checked(SimNs a, SimNs b, SimNs* out);

 private:
  struct Prepared {
    bool discrete = false;
    SimNs fixed_ns = 0;
    std::vector<SimNs> delays;  // ascending, parallel to cum
    std::vector<std::uint64_t> cum;  // prefix sums of weights
    std::uint64_t total = 0;
  };

  LatencyCode prepare_(const LatencySpec& spec, Prepared* out) const;
  // Draw one leg: shared_u >= 0 uses it (comonotonic) without consuming
  // state; otherwise consumes one splitmix64 draw (discrete legs only).
  LatencyCode draw_leg_(const Prepared& p, bool have_shared,
                        std::uint64_t shared_u, SimNs* out);
  std::uint64_t next_u_();

  LatencyConfig cfg_;
  Prepared legs_[4];
  std::uint64_t state_ = 0;
  std::uint64_t draws_ = 0;
  LatencyCode code_ = LatencyCode::not_initialized;
};

}  // namespace aegis::sim
