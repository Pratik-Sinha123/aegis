#include "aegis/rest_shell.hpp"

#include <ctime>

#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>

namespace aegis::g4 {

namespace {

bool retryable_status(int status) {
  return status == 429 || status == 502 || status == 503 || status == 504;
}

bool retryable_net(const http::HttpError& e) {
  // Network-class failures may be transient. A malformed response is NOT
  // retried (fail-closed immediately: the peer is speaking garbage).
  switch (e.code) {
    case http::Err::Resolve:
    case http::Err::Connect:
    case http::Err::Tls:
    case http::Err::Write:
    case http::Err::Read:
    case http::Err::Timeout:
      return true;
    default:
      return false;
  }
}

[[noreturn]] void fail(const std::string& what) {
    throw std::runtime_error("RestSnapshotShell: " + what);
}

}  // namespace

RestSnapshotShell::RestSnapshotShell(const BinanceConfig& cfg,
                                     RestTransport* transport, Options opt)
    : cfg_(cfg), transport_(transport), opt_(std::move(opt)) {
  if (opt_.unit01 == nullptr) {
    opt_.unit01 = []() {
      static thread_local std::mt19937 rng(std::random_device{}());
      static thread_local std::uniform_real_distribution<double> dist(0.0, 1.0);
      return dist(rng);
    };
  }
}

FeedSnapshot RestSnapshotShell::fetch_snapshot() {
  return fetch_with_limit(opt_.limit);
}

FeedSnapshot RestSnapshotShell::fetch_anchor() {
  return fetch_with_limit(opt_.anchor_limit);
}

FeedSnapshot RestSnapshotShell::fetch_with_limit(int limit) {
  const std::string path =
      "/api/v3/depth?symbol=" + cfg_.symbol + "&limit=" + std::to_string(limit);

  for (int attempt = 0;; ++attempt) {
    ++counters_.attempts;

    http::HttpResponse resp;
    try {
      resp = transport_->get(opt_.host, path);
    } catch (const http::HttpError& e) {
      if (retryable_net(e) && attempt + 1 < opt_.max_attempts) {
        ++counters_.retryable;
        const int delay = rest_backoff_ms(attempt, opt_.unit01);
        if (opt_.sidecar) opt_.sidecar("retry net " + std::string(http::err_name(e.code)) +
                                       " wait_ms=" + std::to_string(delay));
        opt_.sleep(delay);
        counters_.honoring_waited_ms += static_cast<std::uint64_t>(delay);
        continue;
      }
      ++counters_.failed_fetches;
      fail(std::string("network: ") + http::err_name(e.code) + ": " + e.detail);
    }

    if (opt_.sidecar)
      opt_.sidecar("status=" + std::to_string(resp.status) +
                   " weight=" + resp.header("x-mbx-used-weight-1m"));

    if (resp.status == 200) {
      if (resp.has("content-type") &&
          resp.header("content-type").rfind("application/json", 0) != 0) {
        ++counters_.failed_fetches;
        fail("content-type is not application/json");
      }
      if (opt_.capture) opt_.capture(resp.body);  // verbatim, before parse
      FeedSnapshot snap;
      std::string perr;
      if (!parse_snapshot_body(resp.body, cfg_, &snap, &perr)) {
        ++counters_.failed_fetches;
        fail("bad snapshot body: " + perr);  // fail-closed, NOT retried
      }
      ++counters_.fetches;
      return snap;
    }

    if (retryable_status(resp.status)) {
      if (attempt + 1 < opt_.max_attempts) {
        ++counters_.retryable;
        int delay = rest_backoff_ms(attempt, opt_.unit01);
        if (resp.status == 429) {
          // Honor Retry-After when present; otherwise wait ≥ 30 s.
          const std::string ra = resp.header("retry-after");
          int ms = 30000;
          if (!ra.empty() && ra.find_first_not_of("0123456789") == std::string::npos)
            ms = std::stoi(ra) * 1000;
          delay = std::max(delay, ms);
        }
        if (opt_.sidecar)
          opt_.sidecar("retry status=" + std::to_string(resp.status) +
                       " wait_ms=" + std::to_string(delay));
        opt_.sleep(delay);
        counters_.honoring_waited_ms += static_cast<std::uint64_t>(delay);
        continue;
      }
      ++counters_.failed_fetches;
      fail("exhausted retries on status " + std::to_string(resp.status));
    }

    // Non-retryable status (any other 4xx / 5xx).
    ++counters_.failed_fetches;
    fail("non-retryable status " + std::to_string(resp.status));
  }
}

}  // namespace aegis::g4
