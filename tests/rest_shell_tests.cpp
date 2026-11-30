// G4 T3 / U4+U5+I2 — RestSnapshotShell retry/fail-closed tests, all
// offline (scripted transport, injected sleeper — no wall-clock waits, no
// network).
#include "aegis/backoff.hpp"
#include "aegis/rest_shell.hpp"

#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

static int g_fail = 0;
static int g_checks = 0;

#define CHECK(cond)                                                        \
  do {                                                                     \
    ++g_checks;                                                            \
    if (!(cond)) {                                                          \
      ++g_fail;                                                             \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
    }                                                                      \
  } while (0)

using aegis::g4::RestSnapshotShell;
using aegis::g4::RestTransport;

static const char kGoodBody[] =
    "{\"lastUpdateId\":100,\"bids\":[[\"59647.18000000\",\"1.91687000\"]],"
    "\"asks\":[[\"59647.19000000\",\"2.00000000\"]]}";

struct Script {
  bool throw_net = false;
  aegis::http::Err throw_code = aegis::http::Err::Connect;
  int status = 200;
  std::string body = kGoodBody;
  std::string content_type = "application/json";
  std::string retry_after;
};

static Script ok_200() { return Script{}; }
static Script net_err() { Script x; x.throw_net = true; return x; }
static Script with_status(int s) { Script x; x.status = s; return x; }
static Script with_body(std::string b) { Script x; x.body = std::move(b); return x; }

class ScriptedTransport : public RestTransport {
 public:
  std::vector<Script> scripts;
  std::vector<std::string> paths;
  aegis::http::HttpResponse get(const std::string&,
                                const std::string& path) override {
    paths.push_back(path);
    if (scripts.empty()) throw aegis::http::HttpError(aegis::http::Err::Read, "script exhausted");
    const Script s = scripts.front();
    scripts.erase(scripts.begin());
    if (s.throw_net) throw aegis::http::HttpError(s.throw_code, "scripted");
    aegis::http::HttpResponse r;
    r.status = s.status;
    r.body = s.body;
    r.headers = {{"content-type", s.content_type}};
    if (!s.retry_after.empty()) r.headers.push_back({"retry-after", s.retry_after});
    return r;
  }
};

struct Harness {
  ScriptedTransport transport;
  std::vector<int> sleeps;
  std::vector<std::string> captured;
  std::vector<std::string> sidecar;
  RestSnapshotShell::Options opt;
  aegis::BinanceConfig cfg{"BTCUSDT", 8, 8};

  Harness() {
    opt.sleep = [this](int ms) { sleeps.push_back(ms); };
    opt.unit01 = [] { return 0.5; };  // deterministic
    opt.capture = [this](const std::string& b) { captured.push_back(b); };
    opt.sidecar = [this](const std::string& l) { sidecar.push_back(l); };
  }
  RestSnapshotShell shell() {
    return RestSnapshotShell(cfg, &transport, opt);
  }
};

static void happy_path() {
  Harness h;
  h.transport.scripts.push_back(ok_200());
  auto shell = h.shell();
  const auto snap = shell.fetch_snapshot();
  CHECK(snap.last_update_id == 100);
  CHECK(snap.bids.size() == 1);
  CHECK(snap.bids[0].price == 5964718000000LL);  // 59647.18 at scale 8
  CHECK(snap.bids[0].qty == 191687000);           // 1.91687 at scale 8
  CHECK(shell.counters().attempts == 1);
  CHECK(shell.counters().fetches == 1);
  CHECK(h.captured.size() == 1);
  CHECK(h.captured[0] == kGoodBody);  // verbatim capture before parsing
  CHECK(h.transport.paths[0] == "/api/v3/depth?symbol=BTCUSDT&limit=1000");

  // Anchor fetch uses limit=5000.
  h.transport.scripts.push_back(ok_200());
  const auto anchor = shell.fetch_anchor();
  CHECK(anchor.last_update_id == 100);
  CHECK(h.transport.paths[1] == "/api/v3/depth?symbol=BTCUSDT&limit=5000");
}

static void network_exhaustion() {
  Harness h;
  for (int i = 0; i < 3; ++i)
    h.transport.scripts.push_back(net_err());
  auto shell = h.shell();
  bool threw = false;
  try {
    shell.fetch_snapshot();
  } catch (const std::runtime_error&) {
    threw = true;
  }
  CHECK(threw);
  CHECK(shell.counters().attempts == 3);
  CHECK(shell.counters().retryable == 2);
  CHECK(shell.counters().failed_fetches == 1);
  CHECK(shell.counters().fetches == 0);
  CHECK(h.sleeps.size() == 2);
  CHECK(h.sleeps[0] == 125);   // unit01=0.5 → half of 250
  CHECK(h.sleeps[1] == 500);   // half of 1000
  CHECK(h.captured.empty());  // nothing captured on failed fetches
}

static void four_twenty_nine() {
  // With Retry-After: 1 → wait ≥ 1 s, retry, then success.
  {
    Harness h;
    h.transport.scripts.push_back(with_status(429));
    h.transport.scripts.back().retry_after = "1";
    h.transport.scripts.push_back(ok_200());
    auto shell = h.shell();
    const auto snap = shell.fetch_snapshot();
    CHECK(snap.last_update_id == 100);
    CHECK(shell.counters().attempts == 2);
    CHECK(shell.counters().fetches == 1);
    CHECK(h.sleeps.size() == 1);
    CHECK(h.sleeps[0] >= 1000);  // honored Retry-After(1s), jitter added
  }
  // Without Retry-After → wait ≥ 30 s (injected sleeper: no real wait).
  {
    Harness h;
    h.transport.scripts.push_back(with_status(429));
    h.transport.scripts.push_back(ok_200());
    auto shell = h.shell();
    const auto snap = shell.fetch_snapshot();
    CHECK(snap.last_update_id == 100);
    CHECK(h.sleeps[0] >= 30000);
  }
}

static void five_hundred_three_then_ok() {
  Harness h;
  h.transport.scripts.push_back(with_status(503));
  h.transport.scripts.push_back(ok_200());
  auto shell = h.shell();
  const auto snap = shell.fetch_snapshot();
  CHECK(snap.last_update_id == 100);
  CHECK(shell.counters().retryable == 1);
  CHECK(h.sleeps.size() == 1);
}

static void non_retryable() {
  // 400: immediate fail-closed, one attempt, no sleeps.
  {
    Harness h;
    h.transport.scripts.push_back(with_status(400));
    auto shell = h.shell();
    bool threw = false;
    try {
      shell.fetch_snapshot();
    } catch (const std::runtime_error&) {
      threw = true;
    }
    CHECK(threw);
    CHECK(shell.counters().attempts == 1);
    CHECK(h.sleeps.empty());
  }
  // 200 with a malformed body: NOT retried — the frozen parser is the
  // judge, and its verdict is final (no partial snapshot ever applied).
  {
    Harness h;
    h.transport.scripts.push_back(with_body("{not json"));
    h.transport.scripts.push_back(ok_200());  // would be fetched if retried
    auto shell = h.shell();
    bool threw = false;
    try {
      shell.fetch_snapshot();
    } catch (const std::runtime_error&) {
      threw = true;
    }
    CHECK(threw);
    CHECK(shell.counters().attempts == 1);
    CHECK(shell.counters().fetches == 0);
    CHECK(h.captured.size() == 1);  // the bad body IS captured verbatim
    CHECK(h.transport.scripts.size() == 1);  // second script never consumed
  }
  // 200 with wrong content-type: fail-closed.
  {
    Harness h;
    Script x;  // 200 with wrong content type
    x.content_type = "text/html";
    h.transport.scripts.push_back(x);
    auto shell = h.shell();
    bool threw = false;
    try {
      shell.fetch_snapshot();
    } catch (const std::runtime_error&) {
      threw = true;
    }
    CHECK(threw);
  }
}

static void backoff_calculator() {
  // U5: bounds respected with a real seeded generator.
  std::mt19937 rng(42);
  std::uniform_real_distribution<double> dist(0.0, 1.0);
  auto unit = [&rng, &dist]() { return dist(rng); };
  const int base = 500, cap = 30000;
  for (int attempt = 0; attempt <= 10; ++attempt) {
    const double span = attempt < 6 ? base * (1 << attempt) : static_cast<double>(cap);
    for (int rep = 0; rep < 100; ++rep) {
      const int d = aegis::g4::backoff_ms_full_jitter(attempt, base, cap, unit);
      CHECK(d >= 0);
      CHECK(d <= static_cast<int>(span));
    }
  }
  // Deterministic: same seed → same sequence.
  std::mt19937 a(7), b(7);
  std::uniform_real_distribution<double> dd(0.0, 1.0);
  for (int i = 0; i < 10; ++i)
    CHECK(aegis::g4::backoff_ms_full_jitter(3, base, cap, [&a, &dd]() { return dd(a); }) ==
          aegis::g4::backoff_ms_full_jitter(3, base, cap, [&b, &dd]() { return dd(b); }));
}

int main() {
  happy_path();
  network_exhaustion();
  four_twenty_nine();
  five_hundred_three_then_ok();
  non_retryable();
  backoff_calculator();
  if (g_fail != 0) {
    std::printf("%d FAILED of %d checks\n", g_fail, g_checks);
    return 1;
  }
  std::printf("rest_shell_tests: ALL %d CHECKS PASS\n", g_checks);
  return 0;
}
