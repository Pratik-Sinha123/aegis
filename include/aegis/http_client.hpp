#pragma once

// G4 T2 — minimal HTTPS/1.1 GET client over OpenSSL (G4_DESIGN v1.1
// CR-3, §4). Scope: GET only; `Host`, `Accept: application/json`,
// `Connection: close`; no cookies, no auth, no redirects, no keep-alive;
// `Content-Length` bodies only (missing/chunked length = failure); short
// read = failure; body cap; TLS 1.2+ with SNI + system CA verification —
// verification failure is a connection failure (no insecure fallback).

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aegis::http {

enum class Err : std::uint8_t {
  Resolve = 0,     // getaddrinfo failure
  Connect = 1,     // TCP connect failed / timed out
  Tls = 2,         // TLS handshake, SNI or certificate verification failure
  Write = 3,       // request send failed
  Read = 4,        // socket read failed
  Timeout = 5,     // connect or total deadline exceeded
  Malformed = 6,   // status line / headers malformed
  NoLength = 7,     // body without Content-Length (chunked or missing)
  BodyTooLarge = 8, // declared or received body over the cap
  ShortRead = 9,    // fewer body bytes than Content-Length
  Unsupported = 10, // HTTP version other than 1.1 / 1.0 status line
};

const char* err_name(Err e);

class HttpError : public std::runtime_error {
 public:
  HttpError(Err code, const std::string& detail)
      : std::runtime_error(std::string(err_name(code)) + ": " + detail),
        code(code), detail(detail) {}
  Err code;
  std::string detail;
};

struct HttpResponse {
  int status = 0;                                  // e.g. 200, 429
  std::vector<std::pair<std::string, std::string>> headers;  // lowercased names
  std::string body;

  // Case-insensitive lookup; returns "" when absent (use has()).
  bool has(std::string_view name) const;
  std::string header(std::string_view name) const;
};

// Offline-testable response parser (no sockets). Enforces exactly the
// frozen REST scope: HTTP/1.1 or 1.0 status line, Content-Length bodies
// only, no chunked, cap, complete read. `code` (optional) receives the
// precise Err classification.
bool parse_response(std::string_view raw, std::size_t max_body,
                     HttpResponse* out, Err* code = nullptr,
                     std::string* err = nullptr);

class Client {
 public:
  struct Options {
    int connect_timeout_s = 5;
    int total_timeout_s = 20;
    std::size_t max_body = 8 * 1024 * 1024;  // 8 MB (G4_DESIGN §4)
  };

  // Synchronous GET https://<host><path>. Throws HttpError on any
  // failure — including TLS certificate verification failure.
  HttpResponse get(const std::string& host, const std::string& path,
                   const Options& opt) const;
};

}  // namespace aegis::http
