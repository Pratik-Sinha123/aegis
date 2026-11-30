// G4 T4 / I1 + F5 — WsShell loopback tests. An in-process scripted server
// speaks the server side via the same frozen codec over plain TCP on
// 127.0.0.1 — no TLS, no public Internet, no external dependencies.
#include "aegis/ws_shell.hpp"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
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

using aegis::g4::ByteTransport;

// Unmasked server-frame encoder (loopback only — the production codec
// encodes client frames; the venue never needs a client-side server
// encoder). Minimal length encoding, ≤ 64 KB payloads like the codec.
static std::string encode_server_frame(std::uint8_t opcode,
                                        std::string_view payload) {
  std::string out;
  out.push_back(static_cast<char>(0x80 | opcode));
  if (payload.size() <= 125)
    out.push_back(static_cast<char>(payload.size()));
  else if (payload.size() <= 65535) {
    out.push_back(static_cast<char>(126));
    out.push_back(static_cast<char>((payload.size() >> 8) & 0xff));
    out.push_back(static_cast<char>(payload.size() & 0xff));
  } else {
    out.push_back(static_cast<char>(127));
    for (int i = 7; i >= 0; --i)
      out.push_back(static_cast<char>((payload.size() >> (8 * i)) & 0xff));
  }
  out.append(payload);
  return out;
}

// ---- plain-TCP ByteTransport (client side of the loopback) ----------------

class TcpTransport : public ByteTransport {
 public:
  explicit TcpTransport(int fd) : fd_(fd) {}
  ~TcpTransport() override { shutdown(); }
  int read(std::uint8_t* buf, std::size_t cap, int timeout_ms) override {
    pollfd p{};
    p.fd = fd_;
    p.events = POLLIN | POLLERR | POLLHUP;
    const int r = ::poll(&p, 1, timeout_ms);
    if (r == 0) return -1;
    if (r < 0) return -2;
    const int n = ::recv(fd_, buf, cap, 0);
    if (n > 0) return n;
    if (n == 0) return 0;
    return (errno == EAGAIN || errno == EWOULDBLOCK) ? -1 : -2;
  }
  bool write_all(const std::uint8_t* d, std::size_t n) override {
    std::size_t off = 0;
    while (off < n) {
      const ssize_t w = ::send(fd_, d + off, n - off, MSG_NOSIGNAL);
      if (w <= 0) return false;
      off += static_cast<std::size_t>(w);
    }
    return true;
  }
  void shutdown() override {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

 private:
  int fd_ = -1;
};

// ---- scripted server -------------------------------------------------------
// Each accepted connection: complete server handshake, then run the
// scenario script; then close (FIN) unless the script says otherwise.

struct ServerStep {
  enum Kind {
    SendText,      // send an unmasked text frame (payload)
    SendPing,      // send a ping; expect a pong (recorded)
    SendClose,     // send a close frame, then FIN
    RawClose,      // abrupt TCP FIN (mid-stream disconnect — F5)
    RawBytes,      // inject garbage bytes (protocol error — F5)
    Silence,      // do nothing for ms (watchdog — F5)
    SendPipelined, // handshake response + first text in ONE write
    BadHandshake,  // reply 503 (non-101) and close — handshake failure
  } kind;
  std::string payload;
  int ms = 0;
};

class ScriptedServer {
 public:
  std::vector<ServerStep> steps;
  std::vector<std::string> received_pongs;
  std::vector<std::string> received_texts_from_client;
  std::atomic<bool> done{false};
  int client_count = 0;
  int good_handshakes = 0;  // connections that completed a real 101

  bool start() {
    lfd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (lfd_ < 0) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (::bind(lfd_, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) return false;
    if (::listen(lfd_, 4) != 0) return false;
    socklen_t sl = sizeof(a);
    if (::getsockname(lfd_, reinterpret_cast<sockaddr*>(&a), &sl) != 0) return false;
    port_ = ntohs(a.sin_port);
    return true;
  }

  int port() const { return port_; }

  void serve() {
    for (;;) {
      pollfd p{};
      p.fd = lfd_;
      p.events = POLLIN;
      const int r = ::poll(&p, 1, 500);
      if (r <= 0) break;  // no more connections within 0.5 s
      const int cfd = ::accept(lfd_, nullptr, nullptr);
      if (cfd < 0) break;
      ++client_count;
      handle(cfd);
      if (done.load()) break;
    }
    ::close(lfd_);
  }

 private:
  static bool send_all(int fd, const std::string& s) {
    std::size_t off = 0;
    while (off < s.size()) {
      const ssize_t w = ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
      if (w <= 0) return false;
      off += static_cast<std::size_t>(w);
    }
    return true;
  }
  static std::string recv_some(int fd, int timeout_ms) {
    pollfd p{};
    p.fd = fd;
    p.events = POLLIN | POLLERR | POLLHUP;
    if (::poll(&p, 1, timeout_ms) <= 0) return {};
    char buf[4096];
    const int n = ::recv(fd, buf, sizeof(buf), 0);
    if (n <= 0) return {};
    return std::string(buf, static_cast<std::size_t>(n));
  }

  // Read the client upgrade request; reply 101 with the correct accept.
  bool handshake(int fd, bool pipelined_extra, const std::string& first_payload) {
    std::string req;
    while (req.find("\r\n\r\n") == std::string::npos) {
      const std::string got = recv_some(fd, 3000);
      if (got.empty()) return false;
      req += got;
      if (req.size() > 16 * 1024) return false;
    }
    std::string key;
    const std::size_t k = req.find("Sec-WebSocket-Key: ");
    if (k != std::string::npos) {
      const std::size_t e = req.find("\r\n", k);
      key = req.substr(k + 19, e - (k + 19));
    }
    std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + aegis::ws::websocket_accept_value(key) + "\r\n\r\n";
    if (pipelined_extra)
      resp += encode_server_frame(aegis::ws::Opcode::Text, first_payload);
    return send_all(fd, resp);
  }

  void handle(int fd) {
    if (!steps.empty() && steps[0].kind == ServerStep::BadHandshake) {
      send_all(fd, "HTTP/1.1 503 Service Unavailable\r\n"
                   "Content-Length: 0\r\nConnection: close\r\n\r\n");
      ::close(fd);
      return;
    }
    const bool pipelined =
        !steps.empty() && steps[0].kind == ServerStep::SendPipelined;
    std::string first_payload = pipelined ? steps[0].payload : "";
    if (!handshake(fd, pipelined, first_payload)) {
      ::close(fd);
      return;
    }
    ++good_handshakes;
    std::string acc;
    size_t next = pipelined ? 1 : 0;
    for (; next < steps.size(); ++next) {
      const ServerStep& s = steps[next];
      switch (s.kind) {
        case ServerStep::SendText:
          if (!send_all(fd, encode_server_frame(aegis::ws::Opcode::Text, s.payload)))
            return;
          break;
        case ServerStep::SendPing:
          if (!send_all(fd, encode_server_frame(aegis::ws::Opcode::Ping, s.payload)))
            return;
          // read the pong (masked client frame)
          for (;;) {
            acc += recv_some(fd, 2000);
            const aegis::ws::DecodeOut d = aegis::ws::decode_frame(
                reinterpret_cast<const std::uint8_t*>(acc.data()), acc.size(), true);
            if (d.status == aegis::ws::CodecError::Ok) {
              acc.erase(0, d.consumed);
              if (d.frame.opcode == aegis::ws::Opcode::Pong) {
                received_pongs.push_back(d.frame.payload);
                break;
              }
            } else if (d.status == aegis::ws::CodecError::ProtocolError) {
              break;
            }
          }
          break;
        case ServerStep::SendClose:
          send_all(fd, encode_server_frame(aegis::ws::Opcode::Close, ""));
          ::close(fd);
          return;
        case ServerStep::RawClose:
          ::close(fd);
          return;
        case ServerStep::RawBytes:
          send_all(fd, s.payload);
          break;
        case ServerStep::Silence:
          std::this_thread::sleep_for(std::chrono::milliseconds(s.ms));
          // drain any client bytes silently (e.g. pongs) — ignored here
          recv_some(fd, 0);
          break;
        case ServerStep::SendPipelined:
          break;  // handled in the handshake
        case ServerStep::BadHandshake:
          break;  // handled before the handshake (unreachable here)
      }
    }
    // End of script: linger briefly for close frames from client, then FIN.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ::close(fd);
  }

  int lfd_ = -1;
  int port_ = 0;
};

// Test driver: connect a shell to the scripted server.
struct ShellHarness {
  ScriptedServer server;
  std::vector<std::string> texts;
  std::vector<std::string> closes;
  std::atomic<int> opens{0};
  std::atomic<bool> stop{false};
  std::vector<int> sleeps;
  aegis::g4::WsShell::Options opt;
  std::thread server_thread;

  ShellHarness() {
    opt.host = "127.0.0.1";
    opt.path = "/ws/test";
    opt.watchdog_ms = 1500;
    opt.connect_timeout_s = 2;
    opt.sleep = [this](int ms) {
      sleeps.push_back(ms);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    opt.unit01 = [] { return 0.0; };  // deterministic: minimal backoff
  }

  bool start_server() {
    if (!server.start()) return false;
    opt.port = server.port();
    opt.make_transport = [this]() -> std::unique_ptr<ByteTransport> {
      sockaddr_in a{};
      a.sin_family = AF_INET;
      a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      a.sin_port = htons(server.port());
      const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
      if (fd < 0) return nullptr;
      if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        ::close(fd);
        return nullptr;
      }
      return std::make_unique<TcpTransport>(fd);
    };
    server_thread = std::thread([this] { server.serve(); });
    return true;
  }

  void run_until_texts(size_t want) {
    aegis::g4::WsCallbacks cb;
    cb.on_open = [this]() { ++opens; };
    cb.on_text = [this](std::string_view p) { texts.push_back(std::string(p)); };
    cb.on_close = [this](const std::string& r) { closes.push_back(r); };
    aegis::g4::WsShell shell;
    std::thread stopper([this, want, &shell]() {
      while (texts.size() < want && !stop.load())
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      stop.store(true);
    });
    // stop is observed only between frames in the loop; watchdog guarantees
    // an exit within watchdog_ms of the last frame.
    shell.run(stop, cb, opt);
    stopper.join();
    stop.store(false);
  }

  ~ShellHarness() {
    server.done.store(true);
    stop.store(true);
    if (server_thread.joinable()) server_thread.join();
  }
};

static void text_frames_and_ping() {
  ShellHarness h;
  h.server.steps = {
      {ServerStep::SendPing, "heartbeat"},
      {ServerStep::SendText, "{\"a\":1}"},
      {ServerStep::SendText, "{\"a\":2}"},
  };
  CHECK(h.start_server());
  h.run_until_texts(2);
  CHECK(h.opens.load() == 1);
  CHECK(h.texts.size() == 2);
  CHECK(h.texts[0] == "{\"a\":1}");
  CHECK(h.texts[1] == "{\"a\":2}");
  // The ping was answered with a matching pong before the texts flowed.
  CHECK(h.server.received_pongs.size() == 1);
  CHECK(h.server.received_pongs[0] == "heartbeat");
}

static void pipelined_first_frame() {
  ShellHarness h;
  h.server.steps = {
      {ServerStep::SendPipelined, "{\"first\":true}"},
      {ServerStep::SendText, "{\"second\":true}"},
  };
  CHECK(h.start_server());
  h.run_until_texts(2);
  CHECK(h.texts.size() == 2);
  CHECK(h.texts[0] == "{\"first\":true}");
  CHECK(h.texts[1] == "{\"second\":true}");
}

static void server_close_reconnect() {
  ShellHarness h;
  // Two scripted connections: server closes cleanly on the first; the
  // shell must reconnect and continue (inert for the driver). The second
  // transport is gated so the new script is guaranteed to be in place
  // before the reconnect is attempted (no race).
  h.server.steps = {
      {ServerStep::SendText, "{\"conn\":1}"},
      {ServerStep::SendClose, ""},
  };
  CHECK(h.start_server());
  std::atomic<bool> second_script_ready{false};
  std::atomic<int> connect_calls{0};
  std::thread feeder([&h, &second_script_ready]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    h.server.steps = {
        {ServerStep::SendText, "{\"conn\":2}"},
        {ServerStep::RawClose, ""},
    };
    second_script_ready.store(true);
  });
  auto inner = h.opt.make_transport;
  h.opt.make_transport = [&connect_calls, &second_script_ready,
                           inner]() -> std::unique_ptr<ByteTransport> {
    if (connect_calls.fetch_add(1) == 0) return inner();
    for (int waited = 0; !second_script_ready.load() && waited < 5000;
         waited += 5)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return second_script_ready.load() ? inner() : nullptr;
  };
  h.run_until_texts(2);
  feeder.join();
  CHECK(h.texts.size() >= 2);
  CHECK(h.texts[0] == "{\"conn\":1}");
  CHECK(h.texts[1] == "{\"conn\":2}");
  CHECK(h.opens.load() >= 2);  // reconnected
  CHECK(h.closes.size() >= 1);
}

static void watchdog_fires() {
  ShellHarness h;
  h.opt.watchdog_ms = 300;
  h.server.steps = {
      {ServerStep::SendText, "{\"x\":1}"},
      {ServerStep::Silence, "", 2000},  // longer than the watchdog
  };
  CHECK(h.start_server());
  // The 2nd text can only arrive after a watchdog disconnect →
  // reconnect → script replay. Reaching texts==2 proves the watchdog
  // fired AND the shell reconnected.
  h.run_until_texts(2);
  CHECK(h.texts.size() >= 2);
  CHECK(h.texts[0] == "{\"x\":1}");
  CHECK(h.closes.size() >= 1);
  CHECK(h.opens.load() >= 2);
}

static void protocol_error_reconnects() {
  ShellHarness h;
  h.opt.watchdog_ms = 400;
  h.server.steps = {
      {ServerStep::SendText, "{\"ok\":1}"},
      {ServerStep::RawBytes, "\xb0\x00"},  // RSV bits set → protocol garbage
  };
  CHECK(h.start_server());
  h.run_until_texts(2);  // reconnect replays the script
  CHECK(h.texts.size() >= 2);
  CHECK(h.texts[0] == "{\"ok\":1}");
}

static void failed_connect_backoff() {
  // make_transport returns nullptr twice, then a working server.
  ShellHarness h;
  std::atomic<int> fails{0};
  h.opt.unit01 = [] { return 0.5; };
  h.server.steps = {
      {ServerStep::SendText, "{\"late\":1}"},
  };
  CHECK(h.start_server());
  auto inner = h.opt.make_transport;
  h.opt.make_transport = [inner, &fails]() -> std::unique_ptr<ByteTransport> {
    if (fails.fetch_add(1) < 2) return nullptr;  // two failed connects
    return inner();
  };
  h.run_until_texts(1);
  CHECK(h.texts.size() == 1);
  CHECK(fails.load() >= 3);
  CHECK(h.sleeps.size() >= 2);
  CHECK(h.sleeps[0] == 250);   // 0.5 × 500 base, attempt 0
  CHECK(h.sleeps[1] == 500);  // 0.5 × 1000, attempt 1
}

// Transport wrapper that turns the next read into a hard I/O error (-2)
// once armed — a network read failure, distinct from a clean FIN (0) and
// from protocol garbage (RawBytes). Armed via a file-scope flag so the
// factory can return a plain owning unique_ptr.
static std::atomic<bool> g_fail_next_read{false};

class FlakyTransport : public ByteTransport {
 public:
  explicit FlakyTransport(std::unique_ptr<ByteTransport> inner)
      : inner_(std::move(inner)) {}
  int read(std::uint8_t* buf, std::size_t cap, int timeout_ms) override {
    if (g_fail_next_read.exchange(false)) return -2;
    return inner_->read(buf, cap, timeout_ms);
  }
  bool write_all(const std::uint8_t* d, std::size_t n) override {
    return inner_->write_all(d, n);
  }
  void shutdown() override { inner_->shutdown(); }

 private:
  std::unique_ptr<ByteTransport> inner_;
};

static void read_failure_reconnects() {
  // A read error (-2, not a clean FIN and not garbage bytes) must be
  // treated like any other disconnect: close, reconnect, continue.
  ShellHarness h;
  h.server.steps = {
      {ServerStep::SendText, "{\"a\":1}"},
      {ServerStep::RawClose, ""},
  };
  CHECK(h.start_server());
  auto inner = h.opt.make_transport;
  h.opt.make_transport = [inner]() -> std::unique_ptr<ByteTransport> {
    return std::make_unique<FlakyTransport>(inner());
  };
  std::thread feeder([&h]() {
    while (h.texts.empty() && !h.stop.load())
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    g_fail_next_read.store(true);
  });
  h.run_until_texts(2);
  feeder.join();
  CHECK(h.texts.size() >= 2);
  CHECK(h.texts[0] == "{\"a\":1}");
  CHECK(h.opens.load() >= 2);   // read failure forced a reconnect
  CHECK(h.closes.size() >= 1);
}

static void handshake_failure_backoff() {
  // Connection 1 gets a non-101 response: a handshake failure. The shell
  // must count it as a failed connect (on_open NEVER fires), back off, and
  // succeed on the next attempt against a good script.
  ShellHarness h;
  h.opt.unit01 = [] { return 0.5; };
  h.server.steps = {
      {ServerStep::BadHandshake, ""},
  };
  CHECK(h.start_server());
  std::atomic<bool> good_ready{false};
  std::thread feeder([&h, &good_ready]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    h.server.steps = {
        {ServerStep::SendText, "{\"ok\":1}"},
        {ServerStep::RawClose, ""},
    };
    good_ready.store(true);
  });
  std::atomic<int> connect_calls{0};
  auto inner = h.opt.make_transport;
  h.opt.make_transport = [&connect_calls, &good_ready,
                           inner]() -> std::unique_ptr<ByteTransport> {
    if (connect_calls.fetch_add(1) == 0) return inner();  // -> 503
    for (int waited = 0; !good_ready.load() && waited < 5000; waited += 5)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return good_ready.load() ? inner() : nullptr;
  };
  h.run_until_texts(1);
  feeder.join();
  // Let the server thread finish any in-flight handshake accounting
  // before comparing its 101 count against the client's open count.
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  // The 503 attempt never fired on_open: every counted open corresponds
  // exactly to a server-side 101, and at least one 503 connection was seen
  // (client_count > good_handshakes). Backoff ran after the failure.
  CHECK(h.texts.size() >= 1);
  CHECK(h.opens.load() == h.server.good_handshakes);
  CHECK(h.opens.load() >= 1);
  CHECK(h.sleeps.size() >= 1);
  CHECK(h.server.client_count > h.server.good_handshakes);
}

static void repeated_disconnects() {
  // Three full connect → text → abrupt-FIN cycles: every cycle must
  // reconnect and deliver its frame; the shell must not degrade or
  // wedge across repeated disconnects.
  ShellHarness h;
  h.server.steps = {
      {ServerStep::SendText, "{\"n\":1}"},
      {ServerStep::RawClose, ""},
  };
  CHECK(h.start_server());
  h.run_until_texts(3);
  // Three full cycles delivered (>= because the shell may finish one more
  // cycle before observing stop between frames); the shell must not wedge.
  CHECK(h.texts.size() >= 3);
  CHECK(h.opens.load() >= 3);
  CHECK(h.closes.size() >= 2);
  CHECK(h.server.good_handshakes >= 3);
}

int main() {
  text_frames_and_ping();
  pipelined_first_frame();
  server_close_reconnect();
  watchdog_fires();
  protocol_error_reconnects();
  failed_connect_backoff();
  read_failure_reconnects();
  handshake_failure_backoff();
  repeated_disconnects();
  if (g_fail != 0) {
    std::printf("%d FAILED of %d checks\n", g_fail, g_checks);
    return 1;
  }
  std::printf("ws_shell_tests: ALL %d CHECKS PASS\n", g_checks);
  return 0;
}
