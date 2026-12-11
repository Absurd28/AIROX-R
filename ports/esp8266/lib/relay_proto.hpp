// SPDX-License-Identifier: Apache-2.0
// Messages between the ESP8266 and the Cloudflare relay, one per binary
// WebSocket message. All integers little-endian. The JavaScript side is
// ports/esp8266/relay/src/proto.js; tests/relay_vectors.json pins both.
//
//   relay -> board  CHALLENGE  0x10  u8 version, 32 bytes nonce
//   board -> relay  AUTH       0x01  64 bytes ECDSA P-256 signature (r||s) over
//                                    "airoxr-relay-v1" || nonce, then u8 n + firmware version
//   relay -> board  AUTH_OK    0x11  (empty)
//   relay -> board  REQUEST    0x12  u32 id, u8 method, u8 flags, u8 n + path,
//                                    u8 n + if-none-match
//   board -> relay  RESP_HEAD  0x02  u32 id, u16 status, u8 flags, u32 length,
//                                    u8 n + content type, u8 n + etag
//   board -> relay  RESP_BODY  0x03  u32 id, then body bytes
//   board -> relay  RESP_END   0x04  u32 id
#pragma once

#include <cstddef>
#include <cstdint>

namespace airoxr::relay {

inline constexpr std::uint8_t kVersion = 1;
inline constexpr char kAuthContext[] = "airoxr-relay-v1";  // signed before the nonce
inline constexpr std::size_t kNonceSize = 32;
inline constexpr std::size_t kSignatureSize = 64;
inline constexpr std::size_t kMaxString = 128;
inline constexpr std::size_t kBodyChunk = 1024;

enum class Type : std::uint8_t {
    kAuth = 0x01,
    kRespHead = 0x02,
    kRespBody = 0x03,
    kRespEnd = 0x04,
    kChallenge = 0x10,
    kAuthOk = 0x11,
    kRequest = 0x12,
};

enum class Method : std::uint8_t { kGet = 0, kHead = 1 };

inline constexpr std::uint8_t kFlagGzip = 0x01;  // request: accepts gzip; head: body is gzip

struct Challenge {
    std::uint8_t version = 0;
    std::uint8_t nonce[kNonceSize] = {};
};

struct Request {
    std::uint32_t id = 0;
    Method method = Method::kGet;
    std::uint8_t flags = 0;
    char path[kMaxString + 1] = {};
    char if_none_match[kMaxString + 1] = {};
};

struct RespHead {
    std::uint32_t id = 0;
    std::uint16_t status = 0;
    std::uint8_t flags = 0;
    std::uint32_t length = 0;
    const char* content_type = "";
    const char* etag = "";
};

/// Decoders return false on a wrong type, a truncated message or an over-long string.
bool decode_challenge(const std::uint8_t* m, std::size_t n, Challenge& out) noexcept;
bool decode_request(const std::uint8_t* m, std::size_t n, Request& out) noexcept;

/// Encoders return the encoded size, or 0 if out is too small or a string too long.
std::size_t encode_auth(const std::uint8_t sig[kSignatureSize], const char* firmware,
                        std::uint8_t* out, std::size_t cap) noexcept;
std::size_t encode_resp_head(const RespHead& h, std::uint8_t* out, std::size_t cap) noexcept;
/// RESP_BODY header (type + id); the caller appends the body bytes after it.
inline constexpr std::size_t kBodyHeader = 5;
std::size_t encode_resp_body_header(std::uint32_t id, std::uint8_t* out, std::size_t cap) noexcept;
std::size_t encode_resp_end(std::uint32_t id, std::uint8_t* out, std::size_t cap) noexcept;

/// The bytes the board signs: kAuthContext followed by the nonce.
inline constexpr std::size_t kSignedSize = sizeof kAuthContext - 1 + kNonceSize;
void signed_message(const std::uint8_t nonce[kNonceSize], std::uint8_t out[kSignedSize]) noexcept;

}  // namespace airoxr::relay
