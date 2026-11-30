// G4 T1 / U1+U2 — RFC 6455 codec unit tests. No network, no sockets.
#include "aegis/ws_codec.hpp"

#include <cstdio>
#include <string>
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

using aegis::ws::CodecError;
using aegis::ws::DecodeOut;
using aegis::ws::Opcode;

static std::string pattern(std::size_t n) {
  std::string s;
  s.reserve(n);
  for (std::size_t i = 0; i < n; ++i)
    s.push_back(static_cast<char>('A' + (i % 26)));
  return s;
}

static const std::uint8_t* bptr(const std::string& s) {
  return reinterpret_cast<const std::uint8_t*>(s.data());
}

static void roundtrips() {
  const std::uint8_t ops[] = {Opcode::Text, Opcode::Binary, Opcode::Ping,
                              Opcode::Pong, Opcode::Close};
  const std::size_t sizes[] = {0, 1, 125, 126, 65535, 65536};
  for (std::uint8_t op : ops) {
    for (std::size_t n : sizes) {
      // Control frames are capped at 125 by RFC 6455 §5.5.
      if (Opcode::control(op) && n > 125) continue;
      const std::string payload = pattern(n);
      const std::string enc =
          aegis::ws::encode_client_frame(op, payload, 0x37FA213Du);
      const DecodeOut d = aegis::ws::decode_frame(bptr(enc), enc.size(), true);
      CHECK(d.status == CodecError::Ok);
      if (d.status != CodecError::Ok) continue;
      CHECK(d.frame.opcode == op);
      CHECK(d.frame.fin);
      CHECK(d.frame.payload == payload);
      CHECK(d.consumed == enc.size());
    }
  }

  // Payload above the G4 frame cap is a protocol error (declared length is
  // enough — the error must not wait for the payload bytes).
  const std::string big_decl = std::string("\x81\xFF\x00\x00\x00\x00\x00\x01\x00\x01", 10);
  const DecodeOut d = aegis::ws::decode_frame(bptr(big_decl), big_decl.size(), false);
  CHECK(d.status == CodecError::ProtocolError);
}

static void rfc_vectors() {
  // RFC 6455 §5.8: masked "Hello" with key 37 fa 21 3d.
  const std::string expected = std::string("\x81\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58", 11);
  const std::string enc =
      aegis::ws::encode_client_frame(Opcode::Text, "Hello", 0x37FA213Du);
  CHECK(enc == expected);
  const DecodeOut d = aegis::ws::decode_frame(bptr(enc), enc.size(), true);
  CHECK(d.status == CodecError::Ok);
  CHECK(d.frame.payload == "Hello");

  // Unmasked server text "Hello" (decode with expect_masked=false).
  const std::string srv = std::string("\x81\x05Hello", 7);
  const DecodeOut s = aegis::ws::decode_frame(bptr(srv), srv.size(), false);
  CHECK(s.status == CodecError::Ok);
  CHECK(s.frame.payload == "Hello");
}

static void handshake() {
  // RFC 4648 base64 test vectors.
  CHECK(aegis::ws::base64_encode(bptr(""), 0) == "");
  CHECK(aegis::ws::base64_encode(bptr("f"), 1) == "Zg==");
  CHECK(aegis::ws::base64_encode(bptr("fo"), 2) == "Zm8=");
  CHECK(aegis::ws::base64_encode(bptr("foo"), 3) == "Zm9v");
  CHECK(aegis::ws::base64_encode(bptr("foob"), 4) == "Zm9vYg==");
  CHECK(aegis::ws::base64_encode(bptr("fooba"), 5) == "Zm9vYmE=");
  CHECK(aegis::ws::base64_encode(bptr("foobar"), 6) == "Zm9vYmFy");

  // RFC 6455 §4.2.2 example: this key must yield exactly this accept.
  const std::string accept =
      aegis::ws::websocket_accept_value("dGhlIHNhbXBsZSBub25jZQ==");
  CHECK(accept == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
  // Negative: a different key must NOT produce the same accept.
  CHECK(aegis::ws::websocket_accept_value("dGhlIHNhbXBsZSBub25jZQ== ") !=
        "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

static void malformed() {
  auto bad = [](const std::string& s, bool masked, const char* why) {
    const DecodeOut d =
        aegis::ws::decode_frame(bptr(s), s.size(), masked);
    ++g_checks;
    if (d.status != CodecError::ProtocolError) {
      ++g_fail;
      std::printf("FAIL malformed(%s): expected ProtocolError, got %s\n", why,
                  aegis::ws::codec_error_name(d.status));
    }
  };

  bad(std::string("\xC1\x00", 2), false, "rsv1 set");
  bad(std::string("\xA1\x00", 2), false, "rsv2 set");
  bad(std::string("\x91\x00", 2), false, "rsv3 set");
  bad(std::string("\x81\x85\x00\x00\x00\x00" "abcde", 11), false,
      "masked server frame");
  bad(std::string("\x81\x05Hello", 7), true, "unmasked client frame");
  bad(std::string("\x80\x00", 2), false, "continuation opcode");
  bad(std::string("\x01\x81", 2), true, "fin=0 text");  // FIN=0, masked, len1
  bad(std::string("\x83\x00", 2), false, "reserved opcode 0x3");
  bad(std::string("\x8B\x00", 2), false, "reserved opcode 0xB");
  bad(std::string("\x0F\x00", 2), false, "reserved opcode 0xF");
  bad(std::string("\x81\xFE\x00\x05", 4), false, "non-minimal 16-bit length");
  bad(std::string("\x81\xFF\x00\x00\x00\x00\x00\x00\x01\x00", 10), false,
      "non-minimal 64-bit length");
  bad(std::string("\x81\xFF\x80\x00\x00\x00\x00\x00\x00\x00", 10), false,
      "64-bit length MSB set");
  bad(std::string("\x89\xFE\x00\x7E", 4), false, "ping with extended length");
  bad(std::string("\x88\xFE\x00\x82", 4), false, "close with extended length");
}

static void truncation_every_offset() {
  const std::size_t sizes[] = {0, 1, 125, 126, 130, 65535, 65536};
  for (std::size_t n : sizes) {
    const std::string enc =
        aegis::ws::encode_client_frame(Opcode::Text, pattern(n), 0xDEADBEEFu);
    for (std::size_t cut = 0; cut < enc.size(); ++cut) {
      const DecodeOut d = aegis::ws::decode_frame(bptr(enc), cut, true);
      ++g_checks;
      if (d.status != CodecError::NeedMoreData) {
        ++g_fail;
        std::printf("FAIL truncation(n=%zu, cut=%zu): expected NeedMoreData, got %s\n",
                    n, cut, aegis::ws::codec_error_name(d.status));
      }
    }
  }
}

static void control_echo() {
  const std::string ping = aegis::ws::encode_client_frame(Opcode::Ping, "pingdata", 0x0BADF00Du);
  const DecodeOut d = aegis::ws::decode_frame(bptr(ping), ping.size(), true);
  CHECK(d.status == CodecError::Ok);
  CHECK(d.frame.opcode == Opcode::Ping);
  CHECK(d.frame.payload == "pingdata");

  const std::string close =
      aegis::ws::encode_client_frame(Opcode::Close, std::string("\x03\xE8", 2), 0x0BADF00Du);
  const DecodeOut c = aegis::ws::decode_frame(bptr(close), close.size(), true);
  CHECK(c.status == CodecError::Ok);
  CHECK(c.frame.opcode == Opcode::Close);
  CHECK(c.frame.payload == std::string("\x03\xE8", 2));
}

int main() {
  roundtrips();
  rfc_vectors();
  handshake();
  malformed();
  truncation_every_offset();
  control_echo();
  if (g_fail != 0) {
    std::printf("%d FAILED of %d checks\n", g_fail, g_checks);
    return 1;
  }
  std::printf("ws_codec_tests: ALL %d CHECKS PASS\n", g_checks);
  return 0;
}
