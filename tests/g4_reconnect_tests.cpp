// G4 Phase 3 — WS reconnect reliability: connector-level integration.
// A real WsShell (loopback plain-TCP scripted server, no TLS, no public
// Internet) drives the frozen BinanceConnector through a live disconnect:
//   connect -> S1 -> apply U=1..20 -> abrupt FIN -> reconnect ->
//   U=35..40 (gap vs the old head) -> fresh snapshot S2 -> recovery.
// Verifies the frozen protocol: the new connection NEVER continues from
// the obsolete sequence number; the gap forces a resync from a FRESH
// snapshot; no stale level from the pre-disconnect chain survives; and
// the canonical log/trace records the interior S in arrival order.
#include "aegis/binance.hpp"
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
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using aegis::g4::ByteTransport;

static int g_fail = 0;
static int g_checks = 0;

#define CHECK(cond)                                                        \
  do {                                                                     \
    ++g_checks;                                                            \
    if (!(cond)) {                                                          \
      ++g_fail;                                                             \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
    }                                                                       \
  } while (0)

// ---- unmasked server-frame encoder + plain-TCP transport (loopback) ------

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

// ---- scripted loopback server (same shape as ws_shell_tests) -------------

struct ServerStep {
  enum Kind { SendText, RawClose, Silence } kind;
  std::string payload;
  int ms = 0;
};

class ScriptedServer {
 public:
  std::vector<ServerStep> steps;
  std::atomic<bool> done{false};
  int client_count = 0;

  bool start() {
    lfd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (lfd_ < 0) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (::bind(lfd_, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0)
      return false;
    if (::listen(lfd_, 4) != 0) return false;
    socklen_t sl = sizeof(a);
    if (::getsockname(lfd_, reinterpret_cast<sockaddr*>(&a), &sl) != 0)
      return false;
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
      if (r <= 0) break;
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

  bool handshake(int fd) {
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
    const std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " +
        aegis::ws::websocket_accept_value(key) + "\r\n\r\n";
    return send_all(fd, resp);
  }

  void handle(int fd) {
    if (!handshake(fd)) {
      ::close(fd);
      return;
    }
    for (const ServerStep& s : steps) {
      switch (s.kind) {
        case ServerStep::SendText:
          if (!send_all(fd, encode_server_frame(aegis::ws::Opcode::Text,
                                                s.payload)))
            return;
          break;
        case ServerStep::RawClose:
          ::close(fd);
          return;
        case ServerStep::Silence:
          std::this_thread::sleep_for(std::chrono::milliseconds(s.ms));
          break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ::close(fd);
  }

  int lfd_ = -1;
  int port_ = 0;
};

// ---- scripted snapshot source: S1 first, S2 on every later fetch ----------

class QueuedSource : public aegis::SnapshotSource {
 public:
  aegis::FeedSnapshot first;
  aegis::FeedSnapshot rest;
  std::atomic<int> fetches{0};
  aegis::FeedSnapshot fetch_snapshot() override {
    return (fetches.fetch_add(1) == 0) ? first : rest;
  }
};

static aegis::L2Level lvl(aegis::PriceTicks p, aegis::QuantityLots q) {
  return aegis::L2Level{p, q};
}

// Venue frame text for TESTUSDT, scales 2/3 (hand-built, like the M3 tests).
static std::string frame(std::uint64_t U, std::uint64_t u,
                         const std::string& bids, const std::string& asks) {
  return "{\"e\":\"depthUpdate\",\"E\":1,\"s\":\"TESTUSDT\",\"U\":" +
         std::to_string(U) + ",\"u\":" + std::to_string(u) +
         ",\"b\":" + bids + ",\"a\":" + asks + "}";
}

static std::vector<std::string> read_lines(const std::string& path) {
  std::ifstream in(path);
  std::vector<std::string> out;
  std::string line;
  while (std::getline(in, line)) out.push_back(line);
  return out;
}

int main() {
  const std::string dir = "/tmp/aegis_g4_reconnect";

  aegis::BinanceConfig cfg{"TESTUSDT", 2, 3};

  QueuedSource rest;
  rest.first.last_update_id = 0;
  rest.first.bids = {lvl(10000, 5000)};
  rest.first.asks = {lvl(10010, 5000)};
  rest.rest.last_update_id = 34;  // fresh boundary past the gap
  rest.rest.bids = {lvl(10000, 5000), lvl(10005, 2500)};
  rest.rest.asks = {lvl(10010, 5000)};

  aegis::L2Book book;
  aegis::BinanceConnector::Options opt;
  opt.log_path = dir + ".log";
  opt.trace_path = dir + ".trace";
  opt.final_path = dir + ".final";
  aegis::BinanceConnector conn(cfg, book, &rest, opt);
  CHECK(conn.artifacts_ok());

  ScriptedServer server;
  server.steps = {
      {ServerStep::SendText,
       frame(1, 10, "[[\"100.00\",\"5.000\"]]", "[[\"100.10\",\"5.000\"]]")},
      {ServerStep::SendText,
       frame(11, 20, "[[\"100.01\",\"3.000\"]]", "[]")},
      {ServerStep::RawClose, ""},
  };
  CHECK(server.start());

  std::atomic<bool> second_ready{false};
  std::thread feeder([&server, &second_ready]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    server.steps = {
        {ServerStep::SendText,
         frame(35, 40, "[[\"100.02\",\"7.000\"]]", "[[\"100.20\",\"1.000\"]]")},
        {ServerStep::Silence, "", 300},
    };
    second_ready.store(true);
  });

  aegis::g4::WsShell::Options wopt;
  wopt.host = "127.0.0.1";
  wopt.port = server.port();
  wopt.path = "/ws/test";
  wopt.watchdog_ms = 1500;
  wopt.connect_timeout_s = 2;
  wopt.sleep = [](int) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  };
  wopt.unit01 = [] { return 0.0; };
  std::atomic<int> connect_calls{0};
  wopt.make_transport = [&]() -> std::unique_ptr<ByteTransport> {
    if (connect_calls.fetch_add(1) == 0) {
      sockaddr_in a{};
      a.sin_family = AF_INET;
      a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      a.sin_port = htons(server.port());
      const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
      if (fd < 0 || ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        if (fd >= 0) ::close(fd);
        return nullptr;
      }
      return std::make_unique<TcpTransport>(fd);
    }
    for (int waited = 0; !second_ready.load() && waited < 5000; waited += 5)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!second_ready.load()) return nullptr;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(server.port());
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
      if (fd >= 0) ::close(fd);
      return nullptr;
    }
    return std::make_unique<TcpTransport>(fd);
  };

  std::thread server_thread([&server]() { server.serve(); });

  std::atomic<bool> stop{false};
  aegis::g4::WsCallbacks cb;
  cb.on_open = [&conn]() { conn.on_ws_connected(); };
  cb.on_text = [&conn](std::string_view p) { conn.on_ws_message(p); };
  cb.on_close = [&conn](const std::string&) { conn.on_ws_disconnected(); };

  aegis::g4::WsShell shell;
  // Stop once the recovery chain is complete: 3 frames delivered and the
  // sequencer is live at the new boundary u=40.
  std::thread stopper([&]() {
    while (!(shell.counters().text_frames >= 3 &&
             conn.sequencer().state() == aegis::SyncState::Synced &&
             conn.sequencer().last_update_id() == 40) &&
           !stop.load())
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    stop.store(true);
  });
  shell.run(stop, cb, wopt);
  stopper.join();
  feeder.join();
  server.done.store(true);
  if (server_thread.joinable()) server_thread.join();
  conn.flush_artifacts();

  // ---- shell + server: exactly one disconnect, one reconnect, 3 frames
  const aegis::g4::WsShell::Counters sc = shell.counters();
  CHECK(sc.connections == 2);
  CHECK(sc.disconnects >= 1);
  CHECK(sc.text_frames == 3);
  CHECK(server.client_count == 2);

  // ---- frozen protocol: recovery from the NEW boundary, no stale carry
  const aegis::SyncCounters k = conn.sequencer().counters();
  CHECK(k.snapshots_applied == 2);      // start snapshot + interior resync
  CHECK(k.diffs_applied == 3);          // 1..10, 11..20, 35..40
  CHECK(k.resyncs == 1);                // the reconnect gap
  CHECK(k.stale_dropped == 0);
  CHECK(k.malformed == 0);
  CHECK(k.resync_exhausted == 0);
  CHECK(conn.sequencer().state() == aegis::SyncState::Synced);
  CHECK(conn.sequencer().last_update_id() == 40);
  CHECK(rest.fetches.load() == 2);      // fresh snapshot WAS fetched on resync

  // Book = S2 + the post-gap diff. The 100.01 level from the OBSOLETE
  // pre-disconnect chain must be gone (no stale carry-over), and the
  // post-gap levels must be present.
  const aegis::L2Book& b = conn.sequencer().book();
  CHECK(!b.quantity_at(aegis::Side::Buy, 10001).has_value());
  CHECK(b.quantity_at(aegis::Side::Buy, 10002).has_value() &&
        *b.quantity_at(aegis::Side::Buy, 10002) == 7000);
  CHECK(b.quantity_at(aegis::Side::Buy, 10000).has_value() &&
        *b.quantity_at(aegis::Side::Buy, 10000) == 5000);
  CHECK(b.quantity_at(aegis::Side::Buy, 10005).has_value() &&
        *b.quantity_at(aegis::Side::Buy, 10005) == 2500);
  CHECK(b.quantity_at(aegis::Side::Sell, 10010).has_value() &&
        *b.quantity_at(aegis::Side::Sell, 10010) == 5000);
  CHECK(b.quantity_at(aegis::Side::Sell, 10020).has_value() &&
        *b.quantity_at(aegis::Side::Sell, 10020) == 1000);

  // ---- canonical artifacts: continuous, interior S after the gap frame
  const std::vector<std::string> log = read_lines(opt.log_path);
  int n_s = 0, n_d = 0;
  std::size_t pos_gap_d = std::string::npos, pos_interior_s = std::string::npos;
  for (std::size_t i = 0; i < log.size(); ++i) {
    if (log[i].rfind("S\t", 0) == 0) {
      ++n_s;
      if (log[i].find("\t34\t") != std::string::npos)
        pos_interior_s = i;  // the fresh S(L=34) fetched during the resync
    } else if (log[i].rfind("D\t", 0) == 0) {
      ++n_d;
      if (log[i].find("\t35\t40") != std::string::npos) pos_gap_d = i;
    }
  }
  CHECK(n_s == 2);
  CHECK(n_d == 3);
  CHECK(pos_gap_d != std::string::npos);
  CHECK(pos_interior_s != std::string::npos);
  CHECK(pos_interior_s > pos_gap_d);  // fresh snapshot AFTER the gap frame

  // ---- V trace: last line is Synced at u=40 with the full counters, and
  // NO V line ever shows Synced at a stale (obsolete-chain) boundary.
  const std::vector<std::string> trace = read_lines(opt.trace_path);
  CHECK(!trace.empty());
  bool last_ok = false, stale_synced_seen = false, final_v_ok = false;
  for (const std::string& v : trace) {
    std::istringstream is(v);
    std::string tag;
    std::uint64_t header, luid, snaps, diffs, stale, resyncs, malformed,
        exhausted;
    int state;
    if (!(is >> tag >> header >> state >> luid >> snaps >> diffs >> stale >>
          resyncs >> malformed >> exhausted))
      continue;
    if (tag == "V" && state == 1 && luid == 20) {
      // Synced at 20 is legitimate ONLY as the last pre-disconnect state,
      // i.e. diffs==2 (frames 1..10 and 11..20 applied). A Synced V with
      // luid==20 and diffs>2 would be a stale exposure after the gap.
      if (diffs > 2) stale_synced_seen = true;
    }
    if (tag == "V" && state == 1 && luid == 40 && snaps == 2 && diffs == 3 &&
        resyncs == 1 && stale == 0 && malformed == 0 && exhausted == 0)
      final_v_ok = true;
    if (tag == "V") last_ok = true;
  }
  CHECK(last_ok);
  CHECK(!stale_synced_seen);
  CHECK(final_v_ok);

  if (g_fail != 0) {
    std::printf("%d FAILED of %d checks\n", g_fail, g_checks);
    return 1;
  }
  std::printf("g4_reconnect_tests: ALL %d CHECKS PASS\n", g_checks);
  return 0;
}