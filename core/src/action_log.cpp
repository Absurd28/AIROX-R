// SPDX-License-Identifier: Apache-2.0
#include "airoxr/action_log.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>

#include "airoxr/cdr.hpp"

namespace airoxr {

namespace {
// Bounded strings keep an ActionRecord's encoding under this size.
constexpr std::size_t kRecordCdrMax = 512;
}  // namespace

const char* to_string(LogError error) noexcept {
    switch (error) {
        case LogError::kEncodeFailed:
            return "encode-failed";
        case LogError::kWriteFailed:
            return "write-failed";
    }
    return "unknown";
}

Result<Sha256Digest, LogError> action_record_hash(const ActionRecord& record) noexcept {
    // hash (uint8[32]) is the record's last field and CDR adds no trailing
    // padding, so its bytes are the encoding's last 32. Zeroing them there
    // avoids copying the record (this runs on small task stacks).
    // tests/check_crypto.py checks the result against hashlib independently.
    std::array<std::uint8_t, kRecordCdrMax> buffer{};
    const auto encoded = serialize(record, buffer.data(), buffer.size());
    if (!encoded || encoded.value() < kCdrHeaderSize + kSha256Size) {
        return make_error(LogError::kEncodeFailed);
    }
    const std::size_t hash_at = encoded.value() - kSha256Size;
    std::fill_n(std::next(buffer.begin(), static_cast<std::ptrdiff_t>(hash_at)), kSha256Size,
                std::uint8_t{0});
    return sha256(buffer.data(), encoded.value());
}

}  // namespace airoxr
