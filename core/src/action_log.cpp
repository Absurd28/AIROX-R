// SPDX-License-Identifier: Apache-2.0
#include "airoxr/action_log.hpp"

#include "airoxr/cdr.hpp"

namespace airoxr {

namespace {
// Bounded strings keep an ActionRecord's encoding under this size.
constexpr std::size_t kRecordCdrMax = 512;
}  // namespace

const char* to_string(LogError error) noexcept {
    return (error == LogError::kEncodeFailed) ? "encode-failed" : "unknown";
}

Result<Sha256Digest, LogError> action_record_hash(const ActionRecord& record) noexcept {
    ActionRecord unhashed = record;
    unhashed.hash = {};
    std::array<std::uint8_t, kRecordCdrMax> buffer{};
    const auto encoded = serialize(unhashed, buffer.data(), buffer.size());
    if (!encoded) {
        return make_error(LogError::kEncodeFailed);
    }
    return sha256(buffer.data(), encoded.value());
}

}  // namespace airoxr
