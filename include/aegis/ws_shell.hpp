#pragma once

// G4 T4 — WsTransportShell (G4_DESIGN.md v1.1 §3). One dedicated
// connection per stream; RFC 6455 client scope exactly as CR-3 (no
// fragmentation, no extensions, unmasked server frames, ≤ 64 KB
// payloads); 30 s no-text-frame watchdog; bounded exponential backoff
// reconnect (0.5 s base, ×2, 30 s cap, full jitter, unbounded attempts);
// clean shutdown; all errors surfaced to the driver — the shell never
// aborts the process and NEVER sequences, buffers-for-sequencing or
// writes anything canonical.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "aegis/backoff.hpp"
#include "aegis/ws_codec.hpp"

namespace aegis::g4 {

// Byte-stream seam. Live: TLS over POSIX sockets; tests: a loopback
// plain-TCP server built from the same codec.
class ByteTransport {
 public:
  virtual ~ByteTransport() = default;
  // Read up to `cap` bytes; ≥ 1 on progress, 0 on EOF,
  // -1 on timeout, -2 on error.
  virtual int read(std::uint8_t* buf, std::size_t cap, int timeout_ms) = 0;
  virtual bool write_all(const std::uint8_t* data, std::size_t n) = 0;
  virtual void shutdown() = 0;  // force close (watchdog, stop)
};

class TlsByteTransport : public ByteTransport {
 public:
  // Connects TCP + TLS (SNI, system CA, TLS 1.2+, verification failure =
  // failure). Returns false on any failure — never an insecure fallback.
  bool connect(const std::string& host, int port, int connect_timeout_s);
  ~TlsByteTransport() override;
  int read(std::uint8_t* buf, std::size_t cap, int timeout_ms) override;
  bool write_all(const std::uint8_t* data, std::size_t n) override;
  void shutdown() override;

 private:
  int fd_ = -1;
  void* ssl_ = nullptr;    // SSL*
  void* ctx_ = nullptr;    // SSL_CTX*
};

// One WebSocket connection over a connected transport. The shell's
// handshake + frame-loop primitives, exposed for loopback tests.
namespace ws {

// Sends the HTTP/1.1 Upgrade request and verifies the 101 +
// Sec-WebSocket-Accept. Returns false (with reason) on any mismatch —
// handshake failure = connection failure. Any bytes already received
// after the response header (a pipelined first frame) are handed back
// via `leftover` for the frame loop's accumulator.
bool client_handshake(ByteTransport& t, const std::string& host,
                      const std::string& path, std::string* err,
                      std::string* leftover = nullptr);

enum class FrameResult : std::uint8_t {
  Text = 0,        // a text frame was delivered
  Closed = 1,      // clean close (close frame or EOF)
  ProtocolError = 2,  // codec rejected the stream → reconnect
  Watchdog = 3,    // no text frame within the deadline
  IoError = 4,     // transport failure
};

// Reads one complete text frame (auto-answers pings, ignores pongs,
// replies to close). `acc` carries unconsumed bytes between calls.
FrameResult read_text_frame(ByteTransport& t, std::string* acc,
                             std::string* payload, int watchdog_ms,
                             std::string* detail);

// Sends one masked client frame (pong, close).
bool send_frame(ByteTransport& t, std::uint8_t opcode,
                std::string_view payload, std::uint32_t mask_key);

}  // namespace ws

struct WsCallbacks {
  std::function<void()> on_open;                  // → on_ws_connected()
  std::function<void(std::string_view)> on_text;  // → driver wrap → on_ws_message
  std::function<void(const std::string&)> on_close;  // → on_ws_disconnected()
};

class WsShell {
 public:
  struct Options {
    std::string host = "data-stream.binance.vision";
    int port = 9443;
    std::string path;  // e.g. /ws/btcusdt@depth@100ms
    int watchdog_ms = 30000;
    int connect_timeout_s = 5;
    int backoff_base_ms = 500;
    int backoff_cap_ms = 30000;
    int max_attempts = -1;  // unbounded (design §3)
    std::function<void(int ms)> sleep;   // injectable for tests
    std::function<double()> unit01;      // injectable jitter source
    std::function<void(const std::string&)> sidecar;  // conn.tsv lines
    // Factory returning a CONNECTED transport, or nullptr on failure
    // (live: TCP+TLS; tests: loopback socket). Recorded on the sidecar.
    std::function<std::unique_ptr<ByteTransport>()> make_transport;
  };

  struct Counters {
    std::uint64_t connections = 0;
    std::uint64_t disconnects = 0;
    std::uint64_t text_frames = 0;
    std::uint64_t pings_answered = 0;
    std::uint64_t protocol_errors = 0;
    std::uint64_t watchdogs = 0;
  };

  // Blocking run loop: connect → handshake → frames, reconnect with
  // bounded exponential backoff on any disconnect (network close, venue
  // close, watchdog, protocol error). Returns only when `stop` is set or
  // `max_attempts` (if ≥ 0) is exhausted.
  void run(const std::atomic<bool>& stop, const WsCallbacks& cb,
           const Options& opt);

  const Counters& counters() const { return counters_; }

 private:
  Counters counters_;
};

}  // namespace aegis::g4
