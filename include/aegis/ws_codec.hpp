#pragma once

// G4 T1 — RFC 6455 client-side frame codec + handshake helpers
// (G4_DESIGN.md v1.1 CR-3). Deliberate scope: FIN=1 frames only (no
// fragmentation — a FIN=0 data frame or a Continuation opcode is a
// protocol error → disconnect), no RSV bits (no extensions negotiated),
// masked client→server frames, unmasked server→client frames, minimal
// length encodings only, payloads capped at kMaxFrameBytes.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace aegis::ws {

// Single unfragmented frame payload cap (CR-3 limits).
constexpr std::size_t kMaxFrameBytes = 65536;
// RFC 6455 §1.3 GUID for Sec-WebSocket-Accept.
constexpr char kWsGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

class Opcode {
 public:
  static constexpr std::uint8_t Continuation = 0x0;
  static constexpr std::uint8_t Text = 0x1;
  static constexpr std::uint8_t Binary = 0x2;
  static constexpr std::uint8_t Close = 0x8;
  static constexpr std::uint8_t Ping = 0x9;
  static constexpr std::uint8_t Pong = 0xA;

  static bool known(std::uint8_t op) {
    return op == Continuation || op == Text || op == Binary || op == Close ||
           op == Ping || op == Pong;
  }
  static bool control(std::uint8_t op) { return (op & 0x8) != 0; }
};

enum class CodecError : std::uint8_t {
  Ok = 0,
  NeedMoreData = 1,  // valid prefix of a frame; call again with more bytes
  ProtocolError = 2, // RSV set, wrong mask direction, non-minimal length,
                     // unknown opcode, fragmentation, control-frame rules,
                     // payload cap exceeded
};

const char* codec_error_name(CodecError e);

struct Frame {
  std::uint8_t opcode = Opcode::Text;
  bool fin = true;
  std::string payload;
};

// Encode a client→server frame: FIN=1, no RSV, masked payload with the
// given key (RFC 6455 §5.3: every byte of payload XOR key[i mod 4], key
// transmitted big-endian). Minimal length encoding (§5.2).
std::string encode_client_frame(std::uint8_t opcode, std::string_view payload,
                                std::uint32_t mask_key);

struct DecodeOut {
  CodecError status = CodecError::Ok;
  Frame frame;
  std::size_t consumed = 0;  // bytes of `data` used (only when status == Ok)
  std::string detail;        // short reason text for ProtocolError
};

// Decode one frame from `data`.
//   expect_masked=false → decoding a SERVER frame (client role): the mask
//     bit must be 0; a masked server frame is a protocol error (RFC §5.1).
//   expect_masked=true  → decoding a CLIENT frame (loopback test server):
//     the mask bit must be 1.
// Header validation happens before length-waiting: a structurally invalid
// frame reports ProtocolError even when truncated.
DecodeOut decode_frame(const std::uint8_t* data, std::size_t len,
                        bool expect_masked);

// -------------------------------------------------------- handshake (U2)

// Standard base64 (RFC 4648) with '=' padding.
std::string base64_encode(const std::uint8_t* data, std::size_t len);

// SHA-1 over the input (OpenSSL EVP), then base64 — the exact
// Sec-WebSocket-Accept computation of RFC 6455 §4.2.2.
std::string sha1_base64(std::string_view input);

// The accept value the server must return for a given Sec-WebSocket-Key:
// base64(SHA-1(key + GUID)).
std::string websocket_accept_value(std::string_view client_key);

}  // namespace aegis::ws
