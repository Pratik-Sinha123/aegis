#include "aegis/ws_shell.hpp"

#include <netdb.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <random>

namespace aegis::g4 {

namespace {

std::uint64_t steady_ms() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

std::string to_lower(std::string_view s) {
  std::string out(s);
  for (char& c : out)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return out;
}

std::uint32_t rand_mask() {
  static thread_local std::mt19937 rng(std::random_device{}());
  std::uniform_int_distribution<std::uint32_t> dist;
  return dist(rng);
}

std::string rand_ws_key() {
  std::uint8_t raw[16];
  std::mt19937_64 rng(std::random_device{}());
  for (int i = 0; i < 16; i += 8) {
    const std::uint64_t v = rng();
    std::memcpy(raw + i, &v, 8);
  }
  return aegis::ws::base64_encode(raw, sizeof(raw));
}

}  // namespace

// ---------------------------------------------------------- TLS transport

bool TlsByteTransport::connect(const std::string& host, int port,
                                int connect_timeout_s) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  addrinfo* info = nullptr;
  const std::string port_s = std::to_string(port);
  if (::getaddrinfo(host.c_str(), port_s.c_str(), &hints, &info) != 0)
    return false;
  int fd = -1;
  for (addrinfo* p = info; p != nullptr; p = p->ai_next) {
    const int s = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (s < 0) continue;
    const long nb = 1;
    ::ioctl(s, FIONBIO, &nb);
    const int c = ::connect(s, p->ai_addr, p->ai_addrlen);
    if (c == 0 || (c < 0 && errno == EINPROGRESS)) {
      pollfd pf{};
      pf.fd = s;
      pf.events = POLLOUT | POLLERR | POLLHUP;
      if (::poll(&pf, 1, connect_timeout_s * 1000) == 1) {
        int soerr = 0;
        socklen_t sl = sizeof(soerr);
        if (::getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0) {
          fd = s;
          break;
        }
      }
    }
    ::close(s);
  }
  ::freeaddrinfo(info);
  if (fd < 0) return false;
  fd_ = fd;

  ctx_ = SSL_CTX_new(TLS_client_method());
  if (ctx_ == nullptr) return false;
  SSL_CTX_set_min_proto_version(static_cast<SSL_CTX*>(ctx_), TLS1_2_VERSION);
  if (SSL_CTX_set_default_verify_paths(static_cast<SSL_CTX*>(ctx_)) != 1)
    return false;
  SSL_CTX_set_verify(static_cast<SSL_CTX*>(ctx_), SSL_VERIFY_PEER, nullptr);
  ssl_ = SSL_new(static_cast<SSL_CTX*>(ctx_));
  SSL_set_fd(static_cast<SSL*>(ssl_), fd_);
  if (SSL_set_tlsext_host_name(static_cast<SSL*>(ssl_), host.c_str()) != 1)
    return false;
  if (SSL_set1_host(static_cast<SSL*>(ssl_), host.c_str()) != 1) return false;

  // The fd is non-blocking: drive the handshake with poll until the
  // connect deadline. Any handshake failure (including certificate
  // verification) = false — never an insecure fallback.
  const std::uint64_t deadline = steady_ms() + static_cast<std::uint64_t>(connect_timeout_s) * 1000;
  for (;;) {
    const int r = SSL_connect(static_cast<SSL*>(ssl_));
    if (r == 1) return true;
    const int why = SSL_get_error(static_cast<SSL*>(ssl_), r);
    if (why == SSL_ERROR_WANT_READ || why == SSL_ERROR_WANT_WRITE) {
      const std::uint64_t now = steady_ms();
      if (now >= deadline) return false;
      pollfd pf{};
      pf.fd = fd_;
      pf.events = (why == SSL_ERROR_WANT_WRITE ? POLLOUT : POLLIN) | POLLERR | POLLHUP;
      if (::poll(&pf, 1, static_cast<int>(deadline - now)) != 1) return false;
      continue;
    }
    return false;
  }
}

int TlsByteTransport::read(std::uint8_t* buf, std::size_t cap, int timeout_ms) {
  auto* ssl = static_cast<SSL*>(ssl_);
  for (;;) {
    const int n = SSL_read(ssl, buf, static_cast<int>(cap));
    if (n > 0) return n;
    if (n == 0) return 0;
    const int why = SSL_get_error(ssl, n);
    if (why == SSL_ERROR_WANT_READ || why == SSL_ERROR_WANT_WRITE) {
      pollfd pf{};
      pf.fd = fd_;
      pf.events = (why == SSL_ERROR_WANT_WRITE ? POLLOUT : POLLIN) | POLLERR | POLLHUP;
      const int r = ::poll(&pf, 1, timeout_ms);
      if (r == 0) return -1;  // timeout
      if (r < 0) return -2;
      continue;
    }
    return -2;
  }
}

bool TlsByteTransport::write_all(const std::uint8_t* data, std::size_t n) {
  auto* ssl = static_cast<SSL*>(ssl_);
  std::size_t off = 0;
  while (off < n) {
    const int w = SSL_write(ssl, data + off, static_cast<int>(n - off));
    if (w > 0) {
      off += static_cast<std::size_t>(w);
      continue;
    }
    const int why = SSL_get_error(ssl, w);
    if (why == SSL_ERROR_WANT_READ || why == SSL_ERROR_WANT_WRITE) {
      pollfd pf{};
      pf.fd = fd_;
      pf.events = (why == SSL_ERROR_WANT_WRITE ? POLLOUT : POLLIN) | POLLERR | POLLHUP;
      if (::poll(&pf, 1, 5000) != 1) return false;
      continue;
    }
    return false;
  }
  return true;
}

void TlsByteTransport::shutdown() {
  if (ssl_ != nullptr) {
    SSL_shutdown(static_cast<SSL*>(ssl_));
    SSL_free(static_cast<SSL*>(ssl_));
    ssl_ = nullptr;
  }
  if (ctx_ != nullptr) {
    SSL_CTX_free(static_cast<SSL_CTX*>(ctx_));
    ctx_ = nullptr;
  }
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

TlsByteTransport::~TlsByteTransport() { shutdown(); }

namespace ws {

bool client_handshake(ByteTransport& t, const std::string& host,
                      const std::string& path, std::string* err,
                      std::string* leftover) {
  const std::string key = rand_ws_key();
  const std::string req =
      "GET " + path + " HTTP/1.1\r\n"
      "Host: " + host + "\r\n"
      "Upgrade: websocket\r\n"
      "Connection: Upgrade\r\n"
      "Sec-WebSocket-Key: " + key + "\r\n"
      "Sec-WebSocket-Version: 13\r\n\r\n";
  if (!t.write_all(reinterpret_cast<const std::uint8_t*>(req.data()), req.size())) {
    if (err) *err = "upgrade request send failed";
    return false;
  }

  std::string acc;
  acc.reserve(4096);
  const std::uint64_t deadline = steady_ms() + 10000;
  std::size_t hdr_end = std::string::npos;
  while (hdr_end == std::string::npos) {
    if (steady_ms() >= deadline) {
      if (err) *err = "handshake response timeout";
      return false;
    }
    std::uint8_t buf[1024];
    const int n = t.read(buf, sizeof(buf), 2000);
    if (n < 0) continue;
    if (n == 0) {
      if (err) *err = "connection closed during handshake";
      return false;
    }
    acc.append(reinterpret_cast<const char*>(buf), static_cast<std::size_t>(n));
    if (acc.size() > 64 * 1024) {
      if (err) *err = "oversized handshake response";
      return false;
    }
    hdr_end = acc.find("\r\n\r\n");
  }
  // Bytes after the header are a pipelined first (partial) frame — hand
  // them to the frame loop, never discard.
  if (leftover != nullptr) leftover->assign(acc, hdr_end + 4, std::string::npos);
  acc.resize(hdr_end + 4);

  const std::size_t line1 = acc.find("\r\n");
  const std::string_view status_line = std::string_view(acc).substr(0, line1);
  if (status_line.rfind("HTTP/1.1 101", 0) != 0) {
    if (err) *err = "status is not 101: " + std::string(status_line);
    return false;
  }

  std::string accept_value;
  bool saw_upgrade = false;
  std::size_t pos = line1 + 2;
  while (pos < hdr_end) {
    const std::size_t eol = acc.find("\r\n", pos);
    const std::string_view line = std::string_view(acc).substr(pos, eol - pos);
    const std::size_t colon = line.find(':');
    if (colon != std::string_view::npos) {
      const std::string name = to_lower(line.substr(0, colon));
      std::size_t vs = colon + 1;
      while (vs < line.size() && line[vs] == ' ') ++vs;
      const std::string value(line.substr(vs));
      if (name == "sec-websocket-accept") accept_value = value;
      if (name == "upgrade" && to_lower(value) == "websocket") saw_upgrade = true;
    }
    pos = eol + 2;
  }
  if (!saw_upgrade) {
    if (err) *err = "missing Upgrade: websocket";
    return false;
  }
  if (accept_value != aegis::ws::websocket_accept_value(key)) {
    if (err) *err = "Sec-WebSocket-Accept mismatch";
    return false;
  }
  return true;
}

FrameResult read_text_frame(ByteTransport& t, std::string* acc,
                            std::string* payload, int watchdog_ms,
                            std::string* detail) {
  const std::uint64_t started = steady_ms();
  std::string buf;
  buf.resize(16 * 1024);

  for (;;) {
    // Drain any buffered bytes first.
    while (!acc->empty()) {
      const aegis::ws::DecodeOut d = aegis::ws::decode_frame(
          reinterpret_cast<const std::uint8_t*>(acc->data()), acc->size(), false);
      if (d.status == aegis::ws::CodecError::Ok) {
        acc->erase(0, d.consumed);
        if (d.frame.opcode == aegis::ws::Opcode::Text) {
          *payload = std::move(d.frame.payload);
          return FrameResult::Text;
        }
        if (d.frame.opcode == aegis::ws::Opcode::Ping) {
          if (!send_frame(t, aegis::ws::Opcode::Pong, d.frame.payload, rand_mask())) {
            if (detail) *detail = "pong send failed";
            return FrameResult::IoError;
          }
          continue;  // keep draining
        }
        if (d.frame.opcode == aegis::ws::Opcode::Pong) continue;  // ignored
        if (d.frame.opcode == aegis::ws::Opcode::Close) {
          send_frame(t, aegis::ws::Opcode::Close, d.frame.payload, rand_mask());
          if (detail) *detail = "server sent close";
          return FrameResult::Closed;
        }
        if (d.frame.opcode == aegis::ws::Opcode::Binary) {
          if (detail) *detail = "binary frame (venue never sends it for depth)";
          return FrameResult::ProtocolError;
        }
      }
      if (d.status == aegis::ws::CodecError::ProtocolError) {
        if (detail) *detail = d.detail;
        return FrameResult::ProtocolError;
      }
      break;  // NeedMoreData → read from the transport
    }

    const std::uint64_t now = steady_ms();
    if (now - started >= static_cast<std::uint64_t>(watchdog_ms)) {
      if (detail) *detail = "no text frame within watchdog window";
      return FrameResult::Watchdog;
    }
    const int remaining = static_cast<int>(
        static_cast<std::uint64_t>(watchdog_ms) - (now - started));
    const int n = t.read(reinterpret_cast<std::uint8_t*>(buf.data()), buf.size(),
                          std::max(remaining, 1));
    if (n > 0) {
      acc->append(buf.data(), static_cast<std::size_t>(n));
      if (acc->size() > 2 * aegis::ws::kMaxFrameBytes + 16 * 1024) {
        if (detail) *detail = "receive buffer over cap";
        return FrameResult::ProtocolError;
      }
      continue;
    }
    if (n == 0) {
      if (detail) *detail = "connection closed by peer";
      return FrameResult::Closed;
    }
    if (n == -1) continue;  // poll timeout → re-check watchdog
    if (detail) *detail = "transport read error";
    return FrameResult::IoError;
  }
}

bool send_frame(ByteTransport& t, std::uint8_t opcode, std::string_view payload,
                std::uint32_t mask_key) {
  const std::string enc = aegis::ws::encode_client_frame(opcode, payload, mask_key);
  return t.write_all(reinterpret_cast<const std::uint8_t*>(enc.data()), enc.size());
}

}  // namespace ws

// ------------------------------------------------------------- WsShell loop

void WsShell::run(const std::atomic<bool>& stop, const WsCallbacks& cb,
                  const Options& opt) {
  std::function<void(int)> do_sleep = opt.sleep;
  if (!do_sleep)
    do_sleep = [](int ms) {
      struct timespec ts {static_cast<time_t>(ms / 1000), static_cast<long>(ms % 1000) * 1000000L};
      nanosleep(&ts, nullptr);
    };
  std::function<double()> unit = opt.unit01;
  if (!unit) {
    unit = []() {
      static thread_local std::mt19937 rng(std::random_device{}());
      static thread_local std::uniform_real_distribution<double> dist(0.0, 1.0);
      return dist(rng);
    };
  }

  for (int attempt = 0; !stop.load(); ++attempt) {
    if (opt.max_attempts >= 0 && attempt >= opt.max_attempts) return;

    std::unique_ptr<ByteTransport> t = opt.make_transport ? opt.make_transport() : nullptr;
    if (t == nullptr) {
      if (opt.sidecar) opt.sidecar("connect_failed attempt=" + std::to_string(attempt));
    } else {
      std::string err;
      std::string acc;
      if (ws::client_handshake(*t, opt.host, opt.path, &err, &acc)) {
        ++counters_.connections;
        if (opt.sidecar) opt.sidecar("connected attempt=" + std::to_string(attempt));
        if (cb.on_open) cb.on_open();

        std::string payload;
        std::string detail;
        for (;;) {
          if (stop.load()) {
            ws::send_frame(*t, aegis::ws::Opcode::Close, "", rand_mask());  // clean close
            if (opt.sidecar) opt.sidecar("clean_close stop");
            ++counters_.disconnects;
            if (cb.on_close) cb.on_close("stop");
            return;
          }
          const ws::FrameResult r =
              ws::read_text_frame(*t, &acc, &payload, opt.watchdog_ms, &detail);
          if (r == ws::FrameResult::Text) {
            ++counters_.text_frames;
            if (cb.on_text) cb.on_text(payload);
            continue;
          }
          if (r == ws::FrameResult::Watchdog) {
            ++counters_.watchdogs;
            if (opt.sidecar) opt.sidecar("watchdog reconnect");
          } else if (r == ws::FrameResult::ProtocolError) {
            ++counters_.protocol_errors;
            if (opt.sidecar) opt.sidecar("protocol_error " + detail + " reconnect");
          } else {
            if (opt.sidecar) opt.sidecar("disconnected " + detail);
          }
          ++counters_.disconnects;
          t->shutdown();
          if (cb.on_close) cb.on_close(detail);
          break;
        }
      } else {
        if (opt.sidecar) opt.sidecar("handshake_failed: " + err);
      }
    }

    if (stop.load()) return;
    const int delay =
        backoff_ms_full_jitter(attempt, opt.backoff_base_ms, opt.backoff_cap_ms, unit);
    if (opt.sidecar)
      opt.sidecar("backoff_ms=" + std::to_string(delay) + " attempt=" + std::to_string(attempt + 1));
    do_sleep(delay);
  }
}

}  // namespace aegis::g4
