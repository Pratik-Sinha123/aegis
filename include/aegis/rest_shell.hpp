#pragma once

// G4 T3 — RestSnapshotShell (G4_DESIGN.md v1.1 §4): the live
// implementation of the frozen `SnapshotSource` seam. Wraps the existing
// frozen `parse_snapshot_body` (no parsing logic of its own), retries
// with the documented backoff ladder, honors `Retry-After` on 429,
// captures every verbatim response body, and fail-closes by throwing
// after exhausted retries or any non-retryable error. Never returns a
// stale, cached or partially parsed snapshot; never invents a
// lastUpdateId.

#include <cstdint>
#include <ctime>
#include <functional>
#include <string>

#include "aegis/backoff.hpp"
#include "aegis/binance.hpp"
#include "aegis/http_client.hpp"
#include "aegis/sync.hpp"

namespace aegis::g4 {

// Transport seam (live: http::Client over the CR-3 TLS stack; tests:
// scripted responses — I2 stays offline).
class RestTransport {
 public:
  virtual ~RestTransport() = default;
  virtual http::HttpResponse get(const std::string& host,
                                 const std::string& path) = 0;
};

class LiveRestTransport : public RestTransport {
 public:
  http::HttpResponse get(const std::string& host,
                         const std::string& path) override {
    return client_.get(host, path, opt_);
  }
  void set_host_port(const std::string& host) { host_ = host; }
  const std::string& host() const { return host_; }

 private:
  http::Client client_;
  http::Client::Options opt_;
  std::string host_;
};

class RestSnapshotShell : public SnapshotSource {
 public:
  struct Options {
    std::string host = "data-api.binance.vision";
    int limit = 1000;        // routine fetches (G4_DESIGN §4)
    int anchor_limit = 5000; // the finalize anchor may use 5000
    int max_attempts = 3;
    // Injected clock behavior: sleep(ms) and unit01() for jitter. Default
    // = real sleep + seeded RNG; tests replace both (U4/U5 determinism).
    std::function<void(int ms)> sleep = [](int ms) {
      struct timespec ts {static_cast<time_t>(ms / 1000), static_cast<long>(ms % 1000) * 1000000L};
      nanosleep(&ts, nullptr);
    };
    std::function<double()> unit01 = nullptr;  // default: seeded below
    // Verbatim capture of every response body, in fetch order (the
    // rest/NNN-snapshot.json artifacts) + a sidecar line per attempt.
    std::function<void(const std::string& body)> capture;
    std::function<void(const std::string& line)> sidecar;
  };

  RestSnapshotShell(const BinanceConfig& cfg, RestTransport* transport,
                    Options opt);

  // SnapshotSource (routine fetch, limit=1000).
  FeedSnapshot fetch_snapshot() override;

  // The finalize anchor fetch (limit=5000 allowed).
  FeedSnapshot fetch_anchor();

  struct Counters {
    std::uint64_t fetches = 0;      // successful fetches returned
    std::uint64_t attempts = 0;     // HTTP attempts made
    std::uint64_t retryable = 0;    // attempts that hit a retryable failure
    std::uint64_t failed_fetches = 0;  // fetches that ended in a throw
    std::uint64_t honoring_waited_ms = 0;  // total sleep between attempts
  };
  const Counters& counters() const { return counters_; }

 private:
  FeedSnapshot fetch_with_limit(int limit);

  BinanceConfig cfg_;
  RestTransport* transport_;
  Options opt_;
  Counters counters_;
};

}  // namespace aegis::g4
