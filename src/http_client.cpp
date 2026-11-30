#include "aegis/http_client.hpp"

#include <netdb.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>  // SSL_set1_hostname (SNI + name check)
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>

namespace aegis::http {

const char* err_name(Err e) {
  switch (e) {
    case Err::Resolve: return "resolve";
    case Err::Connect: return "connect";
    case Err::Tls: return "tls";
    case Err::Write: return "write";
    case Err::Read: return "read";
    case Err::Timeout: return "timeout";
    case Err::Malformed: return "malformed";
    case Err::NoLength: return "no-content-length";
    case Err::BodyTooLarge: return "body-too-large";
    case Err::ShortRead: return "short-read";
    case Err::Unsupported: return "unsupported";
  }
  return "?";
}

namespace {

std::string to_lower(std::string_view s) {
  std::string out(s);
  for (char& c : out)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return out;
}

std::uint64_t steady_ms() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

}  // namespace

bool HttpResponse::has(std::string_view name) const {
  const std::string n = to_lower(name);
  for (const auto& [k, v] : headers)
    if (k == n) return true;
  return false;
}

std::string HttpResponse::header(std::string_view name) const {
  const std::string n = to_lower(name);
  for (const auto& [k, v] : headers)
    if (k == n) return v;
  return {};
}

bool parse_response(std::string_view raw, std::size_t max_body,
                    HttpResponse* out, Err* code_out, std::string* err) {
  const auto fail = [&](Err code, const char* msg) {
    if (code_out) *code_out = code;
    if (err) *err = msg;
    return false;
  };
  out->status = 0;
  out->headers.clear();
  out->body.clear();

  // Status line: HTTP/1.x SP code SP reason CRLF.
  const std::size_t line1 = raw.find("\r\n");
  if (line1 == std::string_view::npos)
    return fail(Err::Malformed, "missing CRLF after status line");
  const std::string_view status_line = raw.substr(0, line1);
  if (status_line.size() < 12 || status_line.substr(0, 5) != "HTTP/")
    return fail(Err::Malformed, "bad status line");
  if (status_line[5] != '1' || status_line[6] != '.')
    return fail(Err::Unsupported, "unsupported HTTP version");
  const char minor = status_line[7];
  if (minor != '0' && minor != '1')
    return fail(Err::Unsupported, "unsupported HTTP version");
  if (status_line[8] != ' ')
    return fail(Err::Malformed, "bad status line spacing");
  int status = 0;
  std::size_t i = 9;
  for (; i < status_line.size() && status_line[i] != ' '; ++i) {
    const char c = status_line[i];
    if (c < '0' || c > '9')
      return fail(Err::Malformed, "non-numeric status");
    status = status * 10 + (c - '0');
  }
  if (i == 9 || status < 100 || status > 599)
    return fail(Err::Malformed, "bad status code");
  out->status = status;

  // Headers until the empty line.
  std::size_t pos = line1 + 2;
  for (;;) {
    const std::size_t eol = raw.find("\r\n", pos);
    if (eol == std::string_view::npos)
      return fail(Err::Malformed, "unterminated headers");
    if (eol == pos) break;  // empty header line -> body next
    const std::string_view line = raw.substr(pos, eol - pos);
    const std::size_t colon = line.find(':');
    if (colon == std::string_view::npos || colon == 0)
      return fail(Err::Malformed, "malformed header line");
    std::string name = to_lower(line.substr(0, colon));
    std::size_t vs = colon + 1;
    while (vs < line.size() && (line[vs] == ' ' || line[vs] == '\t')) ++vs;
    std::string value(line.substr(vs));
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
      value.pop_back();
    out->headers.emplace_back(std::move(name), std::move(value));
    pos = eol + 2;
  }
  pos += 2;  // skip the empty line

  // Body policy: Content-Length only (chunked or missing = failure).
  const std::string cl = out->header("content-length");
  if (cl.empty())
    return fail(Err::NoLength, "missing Content-Length (chunked not supported)");
  if (cl.find_first_not_of("0123456789") != std::string::npos)
    return fail(Err::Malformed, "non-numeric Content-Length");
  std::size_t declared = 0;
  for (char c : cl) {
    if (declared > (max_body - static_cast<std::size_t>(c - '0')) / 10)
      return fail(Err::BodyTooLarge, "declared body over cap");
    declared = declared * 10 + static_cast<std::size_t>(c - '0');
  }
  if (declared > max_body)
    return fail(Err::BodyTooLarge, "declared body over cap");
  const std::size_t body_at = pos;
  if (body_at > raw.size() || raw.size() - body_at < declared)
    return fail(Err::ShortRead, "short body read");
  // Extra bytes after the declared body are not tolerated: Connection:
  // close means exactly this response, nothing else.
  if (raw.size() - body_at != declared)
    return fail(Err::Malformed, "trailing bytes after body");
  out->body.assign(raw.substr(body_at, declared));
  return true;
}

namespace {

struct AddrGuard {
  addrinfo* info = nullptr;
  ~AddrGuard() {
    if (info) freeaddrinfo(info);
  }
};

struct FdGuard {
  int fd = -1;
  ~FdGuard() {
    if (fd >= 0) ::close(fd);
  }
};

struct SslGuard {
  SSL_CTX* ctx = nullptr;
  SSL* ssl = nullptr;
  ~SslGuard() {
    if (ssl) {
      SSL_shutdown(ssl);
      SSL_free(ssl);
    }
    if (ctx) SSL_CTX_free(ctx);
  }
};

bool wait_fd(int fd, bool write, int timeout_ms) {
  pollfd p{};
  p.fd = fd;
  p.events = write ? (POLLOUT | POLLERR | POLLHUP) : (POLLIN | POLLERR | POLLHUP);
  const int r = ::poll(&p, 1, timeout_ms);
  return r == 1;  // 0 = timeout, <0 handled by caller as error
}

}  // namespace

HttpResponse Client::get(const std::string& host, const std::string& path,
                         const Options& opt) const {
  const std::uint64_t t0 = steady_ms();
  const std::uint64_t total_deadline = t0 + static_cast<std::uint64_t>(opt.total_timeout_s) * 1000;

  // ---- resolve ---------------------------------------------------------
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  AddrGuard ai;
  if (::getaddrinfo(host.c_str(), "443", &hints, &ai.info) != 0)
    throw HttpError(Err::Resolve, host);

  // ---- TCP connect (non-blocking + poll, per-address) ------------------
  FdGuard g_fd;
  for (addrinfo* p = ai.info; p != nullptr; p = p->ai_next) {
    const int fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (fd < 0) continue;
    const long nb = 1;
    ::ioctl(fd, FIONBIO, &nb);
    const int c = ::connect(fd, p->ai_addr, p->ai_addrlen);
    if (c == 0 || (c < 0 && errno == EINPROGRESS)) {
      const std::uint64_t now = steady_ms();
      const int budget = static_cast<int>(
          std::min<std::uint64_t>(
              static_cast<std::uint64_t>(opt.connect_timeout_s) * 1000,
              total_deadline > now ? total_deadline - now : 0));
      if (wait_fd(fd, true, budget)) {
        int soerr = 0;
        socklen_t sl = sizeof(soerr);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0) {
          g_fd.fd = fd;
          break;
        }
      }
    }
    ::close(fd);
  }
  if (g_fd.fd < 0) throw HttpError(Err::Connect, host + ":443");

  // ---- TLS --------------------------------------------------------------
  SslGuard g;
  g.ctx = SSL_CTX_new(TLS_client_method());
  if (g.ctx == nullptr) throw HttpError(Err::Tls, "SSL_CTX_new");
  SSL_CTX_set_min_proto_version(g.ctx, TLS1_2_VERSION);
  if (SSL_CTX_set_default_verify_paths(g.ctx) != 1)
    throw HttpError(Err::Tls, "system CA store unavailable");
  SSL_CTX_set_verify(g.ctx, SSL_VERIFY_PEER, nullptr);  // failure = handshake error
  g.ssl = SSL_new(g.ctx);
  SSL_set_fd(g.ssl, g_fd.fd);
  if (SSL_set_tlsext_host_name(g.ssl, host.c_str()) != 1)  // SNI
    throw HttpError(Err::Tls, "SNI set failed");
  if (SSL_set1_host(g.ssl, host.c_str()) != 1)  // expected name for verification
    throw HttpError(Err::Tls, "hostname verification set failed");

  for (;;) {
    const int r = SSL_connect(g.ssl);
    if (r == 1) break;
    const int why = SSL_get_error(g.ssl, r);
    if (why == SSL_ERROR_WANT_READ || why == SSL_ERROR_WANT_WRITE) {
      const std::uint64_t now = steady_ms();
      if (now >= total_deadline)
        throw HttpError(Err::Timeout, "TLS handshake deadline");
      const int budget = static_cast<int>(total_deadline - now);
      if (!wait_fd(g_fd.fd, why == SSL_ERROR_WANT_WRITE, budget))
        throw HttpError(Err::Timeout, "TLS handshake poll");
      continue;
    }
    std::string detail("TLS_connect failed");
    if (SSL_get_verify_result(g.ssl) != X509_V_OK)
      detail = "certificate verification failed";
    throw HttpError(Err::Tls, detail);
  }

  // ---- request -----------------------------------------------------------
  const std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host +
                          "\r\nAccept: application/json\r\n"
                          "Connection: close\r\n\r\n";
  {
    std::size_t off = 0;
    while (off < req.size()) {
      const int n = SSL_write(g.ssl, req.data() + off, static_cast<int>(req.size() - off));
      if (n > 0) {
        off += static_cast<std::size_t>(n);
        continue;
      }
      const int why = SSL_get_error(g.ssl, n);
      if (why == SSL_ERROR_WANT_READ || why == SSL_ERROR_WANT_WRITE) {
        const std::uint64_t now = steady_ms();
        if (now >= total_deadline) throw HttpError(Err::Timeout, "request send deadline");
        wait_fd(g_fd.fd, why == SSL_ERROR_WANT_WRITE,
                static_cast<int>(total_deadline - now));
        continue;
      }
      throw HttpError(Err::Write, "SSL_write failed");
    }
  }

  // ---- read to EOF (Connection: close) ----------------------------------
  std::string raw;
  raw.reserve(64 * 1024);
  char buf[16 * 1024];
  for (;;) {
    const std::uint64_t now = steady_ms();
    if (now >= total_deadline)
      throw HttpError(Err::Timeout, "response deadline");
    const int n = SSL_read(g.ssl, buf, sizeof(buf));
    if (n > 0) {
      raw.append(buf, static_cast<std::size_t>(n));
      if (raw.size() > 64 * 1024 * 1024)  // absolute wire cap before parse
        throw HttpError(Err::BodyTooLarge, "wire read over 64 MB");
      continue;
    }
    if (n == 0) break;  // clean EOF
    const int why = SSL_get_error(g.ssl, n);
    if (why == SSL_ERROR_WANT_READ || why == SSL_ERROR_WANT_WRITE) {
      wait_fd(g_fd.fd, false, static_cast<int>(total_deadline - now));
      continue;
    }
    if (why == SSL_ERROR_ZERO_RETURN) break;
    if (why == SSL_ERROR_SYSCALL && ERR_get_error() == 0 && raw.empty())
      throw HttpError(Err::Read, "connection closed before any response");
    break;  // unclean EOF: parse what we have; short reads fail there
  }

  // ---- parse -------------------------------------------------------------
  HttpResponse resp;
  std::string perr;
  Err pcode = Err::Malformed;
  if (!parse_response(raw, opt.max_body, &resp, &pcode, &perr))
    throw HttpError(pcode, perr.empty() ? "parse_response" : perr);
  return resp;
}

}  // namespace aegis::http
