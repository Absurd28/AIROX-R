// SPDX-License-Identifier: Apache-2.0
#include "relay_proto.hpp"

#include <cstring>

namespace airoxr::relay {

namespace {

class Reader {
  public:
    Reader(const std::uint8_t* m, std::size_t n) noexcept : m_(m), n_(n) {}
    bool u8(std::uint8_t& v) noexcept {
        if (pos_ + 1 > n_) {
            return false;
        }
        v = m_[pos_++];
        return true;
    }
    bool u32(std::uint32_t& v) noexcept {
        if (pos_ + 4 > n_) {
            return false;
        }
        v = static_cast<std::uint32_t>(m_[pos_]) |
            (static_cast<std::uint32_t>(m_[pos_ + 1]) << 8U) |
            (static_cast<std::uint32_t>(m_[pos_ + 2]) << 16U) |
            (static_cast<std::uint32_t>(m_[pos_ + 3]) << 24U);
        pos_ += 4;
        return true;
    }
    bool bytes(std::uint8_t* out, std::size_t k) noexcept {
        if (pos_ + k > n_) {
            return false;
        }
        std::memcpy(out, m_ + pos_, k);
        pos_ += k;
        return true;
    }
    /// u8 length + bytes into a NUL-terminated buffer of kMaxString + 1.
    bool str(char* out) noexcept {
        std::uint8_t k = 0;
        if (!u8(k) || k > kMaxString || pos_ + k > n_) {
            return false;
        }
        std::memcpy(out, m_ + pos_, k);
        out[k] = '\0';
        pos_ += k;
        return true;
    }
    [[nodiscard]] bool at_end() const noexcept { return pos_ == n_; }

  private:
    const std::uint8_t* m_;
    std::size_t n_;
    std::size_t pos_ = 0;
};

class Writer {
  public:
    Writer(std::uint8_t* out, std::size_t cap) noexcept : out_(out), cap_(cap) {}
    void u8(std::uint8_t v) noexcept {
        if (ok_ && pos_ + 1 <= cap_) {
            out_[pos_++] = v;
        } else {
            ok_ = false;
        }
    }
    void u16(std::uint16_t v) noexcept {
        u8(static_cast<std::uint8_t>(v));
        u8(static_cast<std::uint8_t>(v >> 8U));
    }
    void u32(std::uint32_t v) noexcept {
        for (unsigned k = 0; k < 4; ++k) {
            u8(static_cast<std::uint8_t>(v >> (8U * k)));
        }
    }
    void bytes(const std::uint8_t* p, std::size_t k) noexcept {
        if (ok_ && pos_ + k <= cap_) {
            std::memcpy(out_ + pos_, p, k);
            pos_ += k;
        } else {
            ok_ = false;
        }
    }
    void str(const char* s) noexcept {
        const std::size_t k = (s == nullptr) ? 0 : std::strlen(s);
        if (k > kMaxString) {
            ok_ = false;
            return;
        }
        u8(static_cast<std::uint8_t>(k));
        bytes(reinterpret_cast<const std::uint8_t*>(s), k);
    }
    [[nodiscard]] std::size_t done() const noexcept { return ok_ ? pos_ : 0; }

  private:
    std::uint8_t* out_;
    std::size_t cap_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

}  // namespace

bool decode_challenge(const std::uint8_t* m, std::size_t n, Challenge& out) noexcept {
    Reader r(m, n);
    std::uint8_t type = 0;
    return r.u8(type) && type == static_cast<std::uint8_t>(Type::kChallenge) && r.u8(out.version) &&
           r.bytes(out.nonce, kNonceSize) && r.at_end();
}

bool decode_request(const std::uint8_t* m, std::size_t n, Request& out) noexcept {
    Reader r(m, n);
    std::uint8_t type = 0;
    std::uint8_t method = 0;
    if (!r.u8(type) || type != static_cast<std::uint8_t>(Type::kRequest) || !r.u32(out.id) ||
        !r.u8(method) || method > 1 || !r.u8(out.flags) || !r.str(out.path) ||
        !r.str(out.if_none_match) || !r.at_end()) {
        return false;
    }
    out.method = static_cast<Method>(method);
    return true;
}

std::size_t encode_auth(const std::uint8_t sig[kSignatureSize], const char* firmware,
                        std::uint8_t* out, std::size_t cap) noexcept {
    Writer w(out, cap);
    w.u8(static_cast<std::uint8_t>(Type::kAuth));
    w.bytes(sig, kSignatureSize);
    w.str(firmware);
    return w.done();
}

std::size_t encode_resp_head(const RespHead& h, std::uint8_t* out, std::size_t cap) noexcept {
    Writer w(out, cap);
    w.u8(static_cast<std::uint8_t>(Type::kRespHead));
    w.u32(h.id);
    w.u16(h.status);
    w.u8(h.flags);
    w.u32(h.length);
    w.str(h.content_type);
    w.str(h.etag);
    return w.done();
}

std::size_t encode_resp_body_header(std::uint32_t id, std::uint8_t* out, std::size_t cap) noexcept {
    Writer w(out, cap);
    w.u8(static_cast<std::uint8_t>(Type::kRespBody));
    w.u32(id);
    return w.done();
}

std::size_t encode_resp_end(std::uint32_t id, std::uint8_t* out, std::size_t cap) noexcept {
    Writer w(out, cap);
    w.u8(static_cast<std::uint8_t>(Type::kRespEnd));
    w.u32(id);
    return w.done();
}

void signed_message(const std::uint8_t nonce[kNonceSize], std::uint8_t out[kSignedSize]) noexcept {
    const std::size_t c = sizeof kAuthContext - 1;
    std::memcpy(out, kAuthContext, c);
    std::memcpy(out + c, nonce, kNonceSize);
}

}  // namespace airoxr::relay
