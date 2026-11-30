#include "aegis/ws_codec.hpp"

#include <openssl/evp.h>

#include <cstring>

namespace aegis::ws {

const char* codec_error_name(CodecError e) {
  switch (e) {
    case CodecError::Ok: return "ok";
    case CodecError::NeedMoreData: return "need-more-data";
    case CodecError::ProtocolError: return "protocol-error";
  }
  return "?";
}

std::string encode_client_frame(std::uint8_t opcode, std::string_view payload,
                                std::uint32_t mask_key) {
  std::string out;
  const std::size_t n = payload.size();

  std::uint8_t b0 = static_cast<std::uint8_t>(0x80 | (opcode & 0x0F));  // FIN=1, RSV=0
  out.push_back(static_cast<char>(b0));
  std::uint8_t mask_bit = 0x80;  // client→server frames are always masked

  if (n <= 125) {
    out.push_back(static_cast<char>(mask_bit | n));
  } else if (n <= 65535) {
    out.push_back(static_cast<char>(mask_bit | 126));
    out.push_back(static_cast<char>((n >> 8) & 0xFF));
    out.push_back(static_cast<char>(n & 0xFF));
  } else {
    out.push_back(static_cast<char>(mask_bit | 127));
    for (int shift = 56; shift >= 0; shift -= 8)
      out.push_back(static_cast<char>((n >> shift) & 0xFF));
  }

  const std::uint8_t key[4] = {static_cast<std::uint8_t>(mask_key >> 24),
                               static_cast<std::uint8_t>(mask_key >> 16),
                               static_cast<std::uint8_t>(mask_key >> 8),
                               static_cast<std::uint8_t>(mask_key)};
  out.push_back(static_cast<char>(key[0]));
  out.push_back(static_cast<char>(key[1]));
  out.push_back(static_cast<char>(key[2]));
  out.push_back(static_cast<char>(key[3]));
  for (std::size_t i = 0; i < n; ++i)
    out.push_back(static_cast<char>(static_cast<std::uint8_t>(payload[i]) ^ key[i % 4]));
  return out;
}

namespace {

DecodeOut protocol_error(const char* why) {
  DecodeOut o;
  o.status = CodecError::ProtocolError;
  o.detail = why;
  return o;
}

}  // namespace

DecodeOut decode_frame(const std::uint8_t* data, std::size_t len,
                        bool expect_masked) {
  DecodeOut wait;  // valid prefix, insufficient bytes
  wait.status = CodecError::NeedMoreData;

  if (len == 0) return wait;
  const std::uint8_t b0 = data[0];

  const bool fin = (b0 & 0x80) != 0;
  const bool rsv = (b0 & 0x70) != 0;
  const std::uint8_t opcode = b0 & 0x0F;

  if (rsv) return protocol_error("rsv bits set (no extensions negotiated)");
  if (!Opcode::known(opcode)) return protocol_error("unknown opcode");
  if (opcode == Opcode::Continuation)
    return protocol_error("continuation opcode (fragmentation unsupported)");
  if (!fin) return protocol_error("fragmented frame (FIN=0 unsupported)");

  if (len == 1) return wait;
  const std::uint8_t b1 = data[1];
  const bool masked = (b1 & 0x80) != 0;

  if (masked != expect_masked)
    return protocol_error(masked ? "unexpectedly masked server frame"
                                 : "client frame not masked");

  const std::uint8_t len7 = b1 & 0x7F;
  // A control frame never uses an extended length (RFC 6455 §5.5).
  if (Opcode::control(opcode) && len7 >= 126)
    return protocol_error("control frame payload > 125");

  std::size_t header = 2;
  std::uint64_t n = len7;
  if (len7 == 126) {
    if (len < 4) return wait;
    n = (static_cast<std::uint64_t>(data[2]) << 8) | data[3];
    if (n < 126) return protocol_error("non-minimal 16-bit length");
    header = 4;
  } else if (len7 == 127) {
    if (len < 10) return wait;
    if (data[2] & 0x80) return protocol_error("64-bit length MSB set");
    n = 0;
    for (int i = 2; i < 10; ++i) n = (n << 8) | data[i];
    if (n < 65536) return protocol_error("non-minimal 64-bit length");
    header = 10;
  }

  if (n > kMaxFrameBytes) return protocol_error("payload exceeds frame cap");

  const std::size_t mask_len = expect_masked ? 4 : 0;
  const std::size_t total = header + mask_len + static_cast<std::size_t>(n);
  if (len < total) {
    DecodeOut o;
    o.status = CodecError::NeedMoreData;
    return o;
  }

  Frame f;
  f.opcode = opcode;
  f.fin = true;
  const std::uint8_t* payload_at = data + header + mask_len;
  if (expect_masked) {
    const std::uint8_t* key = data + header;
    f.payload.resize(n);
    for (std::size_t i = 0; i < n; ++i)
      f.payload[i] = static_cast<char>(payload_at[i] ^ key[i % 4]);
  } else {
    f.payload.assign(reinterpret_cast<const char*>(payload_at), n);
  }

  DecodeOut o;
  o.status = CodecError::Ok;
  o.frame = std::move(f);
  o.consumed = total;
  return o;
}

std::string base64_encode(const std::uint8_t* data, std::size_t len) {
  static const char tbl[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((len + 2) / 3 * 4);
  std::size_t i = 0;
  for (; i + 2 < len; i += 3) {
    const std::uint32_t v = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
    out.push_back(tbl[(v >> 18) & 63]);
    out.push_back(tbl[(v >> 12) & 63]);
    out.push_back(tbl[(v >> 6) & 63]);
    out.push_back(tbl[v & 63]);
  }
  if (len - i == 1) {
    const std::uint32_t v = data[i] << 16;
    out.push_back(tbl[(v >> 18) & 63]);
    out.push_back(tbl[(v >> 12) & 63]);
    out.push_back('=');
    out.push_back('=');
  } else if (len - i == 2) {
    const std::uint32_t v = (data[i] << 16) | (data[i + 1] << 8);
    out.push_back(tbl[(v >> 18) & 63]);
    out.push_back(tbl[(v >> 12) & 63]);
    out.push_back(tbl[(v >> 6) & 63]);
    out.push_back('=');
  }
  return out;
}

std::string sha1_base64(std::string_view input) {
  std::uint8_t digest[EVP_MAX_MD_SIZE];
  unsigned int dlen = 0;
  const EVP_MD* md = EVP_sha1();
  if (EVP_Digest(input.data(), input.size(), digest, &dlen, md, nullptr) != 1)
    return {};  // unreachable with a valid OpenSSL; callers treat empty as failure
  return base64_encode(digest, dlen);
}

std::string websocket_accept_value(std::string_view client_key) {
  std::string in;
  in.reserve(client_key.size() + std::strlen(kWsGuid));
  in.append(client_key);
  in.append(kWsGuid);
  return sha1_base64(in);
}

}  // namespace aegis::ws
