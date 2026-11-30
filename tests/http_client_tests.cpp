// G4 T2 / U3 — HTTP response parsing unit tests. No network, no sockets
// (a live mirror ping belongs to smoke, never to ctest).
#include "aegis/http_client.hpp"

#include <cstdio>
#include <string>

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

using aegis::http::Err;
using aegis::http::HttpResponse;

static const std::size_t kCap = 1024;

static bool ok(const std::string& raw, HttpResponse* out = nullptr,
               Err* code = nullptr) {
  HttpResponse r;
  const bool good =
      aegis::http::parse_response(raw, kCap, &r, code, nullptr);
  if (out != nullptr) *out = r;
  return good;
}

static bool rejected(const std::string& raw, Err want, const char* why) {
  HttpResponse r;
  Err code = Err::Malformed;
  const bool good =
      aegis::http::parse_response(raw, kCap, &r, &code, nullptr);
  ++g_checks;
  if (good || code != want) {
    ++g_fail;
    std::printf("FAIL reject(%s): good=%d code=%s want=%s\n", why, good ? 1 : 0,
                aegis::http::err_name(code), aegis::http::err_name(want));
  }
  return !good;
}

static void good_responses() {
  HttpResponse r;
  CHECK(ok("HTTP/1.1 200 OK\r\n"
           "Content-Length: 3\r\n"
           "\r\n"
           "abc",
           &r));
  CHECK(r.status == 200);
  CHECK(r.body == "abc");
  CHECK(r.header("content-length") == "3");

  // Case-insensitive header lookup + interesting response headers.
  CHECK(ok("HTTP/1.1 429 \r\n"
           "content-length: 0\r\n"
           "RETRY-AFTER: 30\r\n"
           "X-MBX-USED-WEIGHT-1M: 1234\r\n"
           "\r\n",
           &r));
  CHECK(r.status == 429);
  CHECK(r.body.empty());
  CHECK(r.header("Retry-After") == "30");
  CHECK(r.header("x-mbx-used-weight-1m") == "1234");
  CHECK(r.has("retry-aFTER"));
  CHECK(!r.has("no-such-header"));

  // HTTP/1.0 status line is accepted (venue is 1.1; we tolerate 1.0).
  CHECK(ok("HTTP/1.0 200 x\r\nContent-Length: 2\r\n\r\nhi", &r));
  CHECK(r.body == "hi");

  // Header value trimming: surrounding spaces removed.
  CHECK(ok("HTTP/1.1 200 OK\r\nContent-Length:   4  \r\n\r\nabcd", &r));
  CHECK(r.body == "abcd");

  // Empty reason phrase is allowed after the code (HTTP/1.1 429 above).
  // Body with embedded CR/LF bytes is preserved verbatim.
  CHECK(ok("HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\na\r\nb", &r));
  CHECK(r.body == "a\r\nb");
}

static void bad_responses() {
  rejected("", Err::Malformed, "empty input");
  rejected("garbage", Err::Malformed, "no CRLF");
  rejected("HTTP/2.0 200 OK\r\n\r\n", Err::Unsupported, "http/2 status");
  rejected("HTTP/1.9 200 OK\r\n\r\n", Err::Unsupported, "http/1.9 status");
  rejected("HTTP/1.1 2x0 OK\r\n\r\n", Err::Malformed, "non-numeric status");
  rejected("HTTP/1.1 99 OK\r\n\r\n", Err::Malformed, "status under 100");
  rejected("HTTP/1.1 600 OK\r\n\r\n", Err::Malformed, "status over 599");
  rejected("HTTP/1.1 200OK\r\n\r\n", Err::Malformed, "missing space");
  rejected("HTTP/1.1 200 OK\r\nContent-Length 3\r\n\r\n", Err::Malformed,
           "header without colon");
  rejected("HTTP/1.1 200 OK\r\nContent-Length: 3\r\n", Err::Malformed,
           "unterminated headers");
  rejected("HTTP/1.1 200 OK\r\n\r\nabc", Err::NoLength,
           "body without Content-Length");
  rejected("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
           Err::NoLength, "chunked body");
  rejected("HTTP/1.1 200 OK\r\nContent-Length: abc\r\n\r\nabc", Err::Malformed,
           "non-numeric length");
  rejected("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nabc", Err::ShortRead,
           "short body read");
  rejected("HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nabcd", Err::Malformed,
           "trailing bytes after body");
  rejected("HTTP/1.1 200 OK\r\nContent-Length: 9999\r\n\r\n" + std::string(9999, 'x'),
           Err::BodyTooLarge, "declared body over cap");
}

int main() {
  good_responses();
  bad_responses();
  if (g_fail != 0) {
    std::printf("%d FAILED of %d checks\n", g_fail, g_checks);
    return 1;
  }
  std::printf("http_client_tests: ALL %d CHECKS PASS\n", g_checks);
  return 0;
}
