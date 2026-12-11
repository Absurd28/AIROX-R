// SPDX-License-Identifier: Apache-2.0
// The client side of WebSocket framing (RFC 6455), without I/O: handshake key
// check, frame headers, masking and header parsing. Plain C++17, host-tested.
#pragma once

#include <cstddef>
#include <cstdint>

namespace airoxr::web {

enum class WsOpcode : std::uint8_t {
    kContinuation = 0x0,
    kText = 0x1,
    kBinary = 0x2,
    kClose = 0x8,
    kPing = 0x9,
    kPong = 0xA,
};

/// Base64 (standard alphabet, padded). out needs 4*ceil(n/3)+1 bytes.
/// Returns the length written (without the NUL), or 0 if out is too small.
std::size_t base64_encode(const std::uint8_t* data, std::size_t n, char* out,
                          std::size_t out_size) noexcept;

/// SHA-1 (only for the WebSocket handshake, as RFC 6455 requires).
void sha1(const std::uint8_t* data, std::size_t n, std::uint8_t out[20]) noexcept;

/// The Sec-WebSocket-Accept value a server must send for client_key
/// (the base64 key the client sent). out needs 29 bytes.
void ws_accept_for(const char* client_key, char* out, std::size_t out_size) noexcept;

/// Maximum header size of a client frame (2 + 8 length + 4 mask).
inline constexpr std::size_t kWsMaxHeader = 14;

/// Write a masked client frame header for payload_len bytes. Returns its size.
std::size_t ws_client_header(std::uint8_t out[kWsMaxHeader], WsOpcode op, bool fin,
                             std::uint64_t payload_len, const std::uint8_t mask[4]) noexcept;

/// XOR data with the mask, starting at payload offset (for chunked writes).
void ws_apply_mask(std::uint8_t* data, std::size_t n, const std::uint8_t mask[4],
                   std::uint64_t offset) noexcept;

struct WsHeader {
    bool fin = false;
    WsOpcode opcode = WsOpcode::kContinuation;
    bool masked = false;
    std::uint8_t mask[4] = {0, 0, 0, 0};
    std::uint64_t payload_len = 0;
    std::size_t header_len = 0;  ///< bytes the header took
};

enum class WsParse : std::uint8_t {
    kNeedMore,  ///< buf does not hold the whole header yet
    kOk,
    kBad,  ///< reserved bits set, unknown opcode or bad control frame
};

/// Parse a frame header from the start of buf.
WsParse ws_parse_header(const std::uint8_t* buf, std::size_t len, WsHeader& h) noexcept;

}  // namespace airoxr::web
