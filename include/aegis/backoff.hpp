#pragma once

// G4 — bounded exponential backoff with full jitter (G4_DESIGN.md v1.1
// §3, acceptance U5). WS reconnect: base 0.5 s, ×2, cap 30 s, full
// jitter. The REST shell uses the documented 0.25/1/4 s ladder + jitter
// (G4_DESIGN §4) via rest_backoff_ms.

#include <algorithm>
#include <cmath>

namespace aegis::g4 {

// attempt is 0-based (delay before attempt #1 uses attempt 0).
// Full jitter: uniform in [0, min(cap, base * 2^attempt)].
// `unit01` must return values in [0, 1).
template <typename Unit01>
int backoff_ms_full_jitter(int attempt, int base_ms, int cap_ms, Unit01&& unit01) {
  const double span =
      std::min<double>(static_cast<double>(cap_ms),
                       static_cast<double>(base_ms) * std::pow(2.0, attempt));
  const int delay = static_cast<int>(span * unit01());
  return std::clamp(delay, 0, cap_ms);
}

// REST ladder (G4_DESIGN §4): waits 0.25 s, 1 s, 4 s between the three
// attempts, plus full jitter in [0, step).
template <typename Unit01>
int rest_backoff_ms(int attempt, Unit01&& unit01) {
  static constexpr int kLadder[3] = {250, 1000, 4000};
  const int step = kLadder[attempt < 3 ? attempt : 2];
  const double u = unit01();
  const int delay = static_cast<int>(step * u);
  return std::clamp(delay, 0, step);
}

}  // namespace aegis::g4
