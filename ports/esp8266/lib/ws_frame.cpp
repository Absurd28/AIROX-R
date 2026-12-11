// SPDX-License-Identifier: Apache-2.0
#include "ws_frame.hpp"

#include <cstring>

namespace airoxr::web {

std::size_t base64_encode(const std::uint8_t* data, std::size_t n, char* out,
                          std::size_t out_size) noexcept {
    static const char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const std::size_t need = 4 * ((n + 2) / 3) + 1;
    if (out == nullptr || out_size < need) {
        return 0;
    }
    std::size_t o = 0;
    for (std::size_t i = 0; i < n; i += 3) {
        const std::uint32_t b0 = data[i];
        const std::uint32_t b1 = (i + 1 < n) ? data[i + 1] : 0U;
        const std::uint32_t b2 = (i + 2 < n) ? data[i + 2] : 0U;
        const std::uint32_t v = (b0 << 16U) | (b1 << 8U) | b2;
        out[o++] = kAlphabet[(v >> 18U) & 63U];
        out[o++] = kAlphabet[(v >> 12U) & 63U];
        out[o++] = (i + 1 < n) ? kAlphabet[(v >> 6U) & 63U] : '=';
        out[o++] = (i + 2 < n) ? kAlphabet[v & 63U] : '=';
    }
    out[o] = '\0';
    return o;
}

namespace {

std::uint32_t rol(std::uint32_t x, unsigned n) noexcept {
    return (x << n) | (x >> (32U - n));
}

void sha1_block(std::uint32_t h[5], const std::uint8_t* p) noexcept {
    std::uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(p[4 * i]) << 24U) |
               (static_cast<std::uint32_t>(p[4 * i + 1]) << 16U) |
               (static_cast<std::uint32_t>(p[4 * i + 2]) << 8U) |
               static_cast<std::uint32_t>(p[4 * i + 3]);
    }
    for (int i = 16; i < 80; ++i) {
        w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
        std::uint32_t f;
        std::uint32_t k;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999U;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1U;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCU;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6U;
        }
        const std::uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rol(b, 30);
        b = a;
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

}  // namespace

void sha1(const std::uint8_t* data, std::size_t n, std::uint8_t out[20]) noexcept {
    std::uint32_t h[5] = {0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U};
    std::size_t i = 0;
    for (; i + 64 <= n; i += 64) {
        sha1_block(h, data + i);
    }
    std::uint8_t block[128] = {};
    const std::size_t rest = n - i;
    if (rest > 0) {
        std::memcpy(block, data + i, rest);
    }
    block[rest] = 0x80;
    const std::size_t total = (rest + 9 <= 64) ? 64 : 128;
    const std::uint64_t bits = static_cast<std::uint64_t>(n) * 8U;
    for (int k = 0; k < 8; ++k) {
        block[total - 1 - k] = static_cast<std::uint8_t>(bits >> (8U * k));
    }
    sha1_block(h, block);
    if (total == 128) {
        sha1_block(h, block + 64);
    }
    for (int k = 0; k < 5; ++k) {
        out[4 * k] = static_cast<std::uint8_t>(h[k] >> 24U);
        out[4 * k + 1] = static_cast<std::uint8_t>(h[k] >> 16U);
        out[4 * k + 2] = static_cast<std::uint8_t>(h[k] >> 8U);
        out[4 * k + 3] = static_cast<std::uint8_t>(h[k]);
    }
}

void ws_accept_for(const char* client_key, char* out, std::size_t out_size) noexcept {
    static const char kGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::uint8_t buf[128];
    const std::size_t klen = std::strlen(client_key);
    const std::size_t glen = sizeof kGuid - 1;
    if (klen + glen > sizeof buf) {
        if (out_size > 0) {
            out[0] = '\0';
        }
        return;
    }
    std::memcpy(buf, client_key, klen);
    std::memcpy(buf + klen, kGuid, glen);
    std::uint8_t digest[20];
    sha1(buf, klen + glen, digest);
    if (base64_encode(digest, sizeof digest, out, out_size) == 0 && out_size > 0) {
        out[0] = '\0';
    }
}

std::size_t ws_client_header(std::uint8_t out[kWsMaxHeader], WsOpcode op, bool fin,
                             std::uint64_t payload_len, const std::uint8_t mask[4]) noexcept {
    std::size_t n = 0;
    out[n++] = static_cast<std::uint8_t>((fin ? 0x80U : 0U) | static_cast<std::uint8_t>(op));
    if (payload_len < 126) {
        out[n++] = static_cast<std::uint8_t>(0x80U | payload_len);
    } else if (payload_len <= 0xFFFF) {
        out[n++] = 0x80U | 126U;
        out[n++] = static_cast<std::uint8_t>(payload_len >> 8U);
        out[n++] = static_cast<std::uint8_t>(payload_len);
    } else {
        out[n++] = 0x80U | 127U;
        for (int k = 7; k >= 0; --k) {
            out[n++] = static_cast<std::uint8_t>(payload_len >> (8U * static_cast<unsigned>(k)));
        }
    }
    std::memcpy(out + n, mask, 4);
    return n + 4;
}

void ws_apply_mask(std::uint8_t* data, std::size_t n, const std::uint8_t mask[4],
                   std::uint64_t offset) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        data[i] ^= mask[(offset + i) & 3U];
    }
}

WsParse ws_parse_header(const std::uint8_t* buf, std::size_t len, WsHeader& h) noexcept {
    if (len < 2) {
        return WsParse::kNeedMore;
    }
    const std::uint8_t b0 = buf[0];
    const std::uint8_t b1 = buf[1];
    if ((b0 & 0x70U) != 0) {
        return WsParse::kBad;  // RSV bits: no extensions were negotiated
    }
    const std::uint8_t op = b0 & 0x0FU;
    const bool control = (op & 0x08U) != 0;
    if (op != 0x0 && op != 0x1 && op != 0x2 && op != 0x8 && op != 0x9 && op != 0xA) {
        return WsParse::kBad;
    }
    h.fin = (b0 & 0x80U) != 0;
    h.opcode = static_cast<WsOpcode>(op);
    h.masked = (b1 & 0x80U) != 0;
    std::uint64_t plen = b1 & 0x7FU;
    std::size_t n = 2;
    if (plen == 126) {
        if (len < 4) {
            return WsParse::kNeedMore;
        }
        plen = (static_cast<std::uint64_t>(buf[2]) << 8U) | buf[3];
        n = 4;
    } else if (plen == 127) {
        if (len < 10) {
            return WsParse::kNeedMore;
        }
        plen = 0;
        for (int k = 0; k < 8; ++k) {
            plen = (plen << 8U) | buf[2 + k];
        }
        n = 10;
    }
    if (control && (!h.fin || plen > 125)) {
        return WsParse::kBad;
    }
    if (h.masked) {
        if (len < n + 4) {
            return WsParse::kNeedMore;
        }
        std::memcpy(h.mask, buf + n, 4);
        n += 4;
    }
    h.payload_len = plen;
    h.header_len = n;
    return WsParse::kOk;
}

}  // namespace airoxr::web
