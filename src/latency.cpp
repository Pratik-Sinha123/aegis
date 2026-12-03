// M4 T3 — deterministic latency model implementation. Contract:
// docs/T3_LATENCY_MODEL.md (frozen before this code). PRNG: splitmix64
// (fully specified below); sampling: Lemire floor(u*W/2^64) with binary
// search over prefix sums — both exactly reproducible in the Python
// validator. No std:: distributions anywhere. No calibration: every
// parameter is configuration-declared with a provenance label.

#include "aegis/latency.hpp"

namespace aegis::sim {

const char* latency_leg_name(LatencyLeg leg) {
  switch (leg) {
    case LatencyLeg::feed: return "feed";
    case LatencyLeg::decision: return "decision";
    case LatencyLeg::outbound: return "outbound";
    case LatencyLeg::exchange: return "exchange";
  }
  return "feed";
}

const char* latency_code_name(LatencyCode c) {
  switch (c) {
    case LatencyCode::ok: return "ok";
    case LatencyCode::invalid_fixed: return "invalid_fixed";
    case LatencyCode::empty_dist: return "empty_dist";
    case LatencyCode::bad_weight: return "bad_weight";
    case LatencyCode::unsorted_dist: return "unsorted_dist";
    case LatencyCode::weight_overflow: return "weight_overflow";
    case LatencyCode::time_overflow: return "time_overflow";
    case LatencyCode::not_initialized: return "not_initialized";
  }
  return "not_initialized";
}

// ------------------------------------------------------- PRNG and sampling

inline std::uint64_t splitmix64(std::uint64_t* s) {
  *s += 0x9e3779b97f4a7c15ULL;  // mod 2^64
  std::uint64_t z = *s;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

inline std::uint64_t mulhi64(std::uint64_t a, std::uint64_t b) {
  const std::uint64_t a_lo = a & 0xffffffffULL;
  const std::uint64_t a_hi = a >> 32;
  const std::uint64_t b_lo = b & 0xffffffffULL;
  const std::uint64_t b_hi = b >> 32;
  const std::uint64_t p00 = a_lo * b_lo;
  const std::uint64_t p01 = a_lo * b_hi;
  const std::uint64_t p10 = a_hi * b_lo;
  const std::uint64_t p11 = a_hi * b_hi;
  const std::uint64_t mid = p01 + (p00 >> 32);
  const std::uint64_t mid2 = p10 + (mid & 0xffffffffULL);
  return p11 + (mid >> 32) + (mid2 >> 32);
}

std::uint64_t LatencyModel::next_u_() {
  ++draws_;
  return splitmix64(&state_);
}

// --------------------------------------------------------------- validation

LatencyCode LatencyModel::prepare_(const LatencySpec& spec, Prepared* out) const {
  if (!spec.discrete) {
    if (spec.fixed_ns < 0) return LatencyCode::invalid_fixed;
    out->discrete = false;
    out->fixed_ns = spec.fixed_ns;
    out->delays.clear();
    out->cum.clear();
    out->total = 0;
    return LatencyCode::ok;
  }
  const auto& pts = spec.dist.points;
  if (pts.empty()) return LatencyCode::empty_dist;
  std::uint64_t total = 0;
  SimNs prev = -1;
  out->delays.clear();
  out->cum.clear();
  for (const auto& [delay, weight] : pts) {
    if (delay < 0) return LatencyCode::invalid_fixed;
    if (weight < 1) return LatencyCode::bad_weight;
    if (delay <= prev) return LatencyCode::unsorted_dist;
    prev = delay;
    if (__builtin_add_overflow(total, weight, &total)) {
      return LatencyCode::weight_overflow;
    }
    out->delays.push_back(delay);
    out->cum.push_back(total);
  }
  out->discrete = true;
  out->fixed_ns = 0;
  out->total = total;
  return LatencyCode::ok;
}

// ------------------------------------------------------------ construction

LatencyModel::LatencyModel(LatencyConfig cfg) : cfg_(std::move(cfg)) {
  state_ = cfg_.seed;
  code_ = LatencyCode::ok;
  for (unsigned i = 0; i < 4 && code_ == LatencyCode::ok; ++i) {
    const LatencySpec& spec = i == 0 ? cfg_.feed
                              : i == 1 ? cfg_.decision
                              : i == 2 ? cfg_.outbound
                                       : cfg_.exchange;
    code_ = prepare_(spec, &legs_[i]);
  }
  if (code_ != LatencyCode::ok) {
    for (auto& leg : legs_) leg = Prepared{};
  }
}

LatencyModel LatencyModel::make_fixed(SimNs feed, SimNs decision, SimNs outbound, SimNs exchange, std::uint64_t seed, std::string provenance) {
  LatencyConfig cfg;
  cfg.feed = LatencySpec{false, feed, {}};
  cfg.decision = LatencySpec{false, decision, {}};
  cfg.outbound = LatencySpec{false, outbound, {}};
  cfg.exchange = LatencySpec{false, exchange, {}};
  cfg.coupling = Coupling::independent;
  cfg.seed = seed;
  cfg.provenance = std::move(provenance);
  return LatencyModel(std::move(cfg));
}

LatencyCode LatencyModel::draw_leg_(const Prepared& p, bool have_shared, std::uint64_t shared_u, SimNs* out) {
  if (!p.discrete) {
    *out = p.fixed_ns;
    return LatencyCode::ok;
  }
  std::uint64_t u = have_shared ? shared_u : next_u_();
  const std::uint64_t pick = mulhi64(u, p.total);
  std::size_t lo = 0, hi = p.cum.size();
  while (lo < hi) {
    const std::size_t mid = lo + (hi - lo) / 2;
    if (p.cum[mid] > pick) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  if (lo < p.delays.size()) {
    *out = p.delays[lo];
    return LatencyCode::ok;
  }
  return LatencyCode::empty_dist;
}

LatencyCode LatencyModel::sample(LatencyLeg leg, SimNs* delay_out) {
  if (code_ != LatencyCode::ok) return LatencyCode::not_initialized;
  if (delay_out == nullptr) return LatencyCode::invalid_fixed;
  return draw_leg_(legs_[static_cast<unsigned>(leg)], false, 0, delay_out);
}

LatencyCode LatencyModel::sample_joint(SimNs* feed_out, SimNs* outbound_out, SimNs* exchange_out) {
  if (code_ != LatencyCode::ok) return LatencyCode::not_initialized;
  if (!feed_out || !outbound_out || !exchange_out) return LatencyCode::not_initialized;
  Prepared* const order[3] = {&legs_[(unsigned)LatencyLeg::feed], &legs_[(unsigned)LatencyLeg::outbound], &legs_[(unsigned)LatencyLeg::exchange]};
  const bool any_discrete = order[0]->discrete || order[1]->discrete || order[2]->discrete;
  if (cfg_.coupling == Coupling::comonotonic) {
    if (!any_discrete) {
      *feed_out = order[0]->fixed_ns;
      *outbound_out = order[1]->fixed_ns;
      *exchange_out = order[2]->fixed_ns;
      return LatencyCode::ok;
    }
    const std::uint64_t u = next_u_();
    SimNs v;
    LatencyCode c = draw_leg_(*order[0], true, u, &v); if (c != LatencyCode::ok) return c; *feed_out = v;
    c = draw_leg_(*order[1], true, u, &v); if (c != LatencyCode::ok) return c; *outbound_out = v;
    c = draw_leg_(*order[2], true, u, &v); if (c != LatencyCode::ok) return c; *exchange_out = v;
    return LatencyCode::ok;
  }
  SimNs v;
  LatencyCode c = draw_leg_(*order[0], false, 0, &v); if (c != LatencyCode::ok) return c; *feed_out = v;
  c = draw_leg_(*order[1], false, 0, &v); if (c != LatencyCode::ok) return c; *outbound_out = v;
  c = draw_leg_(*order[2], false, 0, &v); if (c != LatencyCode::ok) return c; *exchange_out = v;
  return LatencyCode::ok;
}

LatencyCode LatencyModel::add_checked(SimNs a, SimNs b, SimNs* out) {
  if (__builtin_add_overflow(a, b, out)) return LatencyCode::time_overflow;
  return LatencyCode::ok;
}

LatencyCode LatencyModel::visible_at(SimNs t_event, SimNs* out) {
  SimNs d;
  LatencyCode c = sample(LatencyLeg::feed, &d);
  if (c != LatencyCode::ok) return c;
  return add_checked(t_event, d, out);
}

LatencyCode LatencyModel::decide_at(SimNs t_visible, SimNs* out) {
  SimNs d;
  LatencyCode c = sample(LatencyLeg::decision, &d);
  if (c != LatencyCode::ok) return c;
  return add_checked(t_visible, d, out);
}

LatencyCode LatencyModel::arrival_at(SimNs t_send, SimNs* out) {
  SimNs d;
  LatencyCode c = sample(LatencyLeg::outbound, &d);
  if (c != LatencyCode::ok) return c;
  return add_checked(t_send, d, out);
}

LatencyCode LatencyModel::ack_at(SimNs t_arrival, SimNs* out) {
  SimNs d;
  LatencyCode c = sample(LatencyLeg::exchange, &d);
  if (c != LatencyCode::ok) return c;
  return add_checked(t_arrival, d, out);
}

LatencyCode LatencyModel::notification_at(SimNs t_fill, SimNs* out) {
  SimNs d;
  LatencyCode c = sample(LatencyLeg::feed, &d);
  if (c != LatencyCode::ok) return c;
  return add_checked(t_fill, d, out);
}

} // namespace aegis::sim
