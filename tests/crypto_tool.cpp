// SPDX-License-Identifier: Apache-2.0
// Host-only helper for tests/check_crypto.py, which compares Core's crypto with
// Python (hashlib, PyNaCl, scripts/airoxr-token.py).
//
//   crypto_tool sha256 < data                 -> hex digest
//   crypto_tool verify-tokens PUBKEY KEY_ID NOW_NS ACTION TARGET TOKEN_HEX...
//                                             -> one line per token: ok or the error
//   crypto_tool record-hash                   -> CDR of a sample ActionRecord with
//                                                hash zeroed, then its hash (hex)
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "airoxr/action_log.hpp"
#include "airoxr/cdr.hpp"
#include "airoxr/token.hpp"
#include "crypto_helpers.hpp"
#include "sample_msgs.hpp"

namespace {

void print_hex(const std::uint8_t* data, std::size_t len) {
    for (std::size_t i = 0; i < len; ++i) {
        std::printf("%02x", data[i]);
    }
}

int cmd_sha256() {
    airoxr::Sha256 h;
    std::array<std::uint8_t, 4096> buf{};
    std::size_t n = 0;
    while ((n = std::fread(buf.data(), 1, buf.size(), stdin)) > 0) {
        h.update(buf.data(), n);
    }
    const auto d = h.finish();
    print_hex(d.data(), d.size());
    std::printf("\n");
    return 0;
}

int cmd_verify_tokens(int argc, char** argv) {
    if (argc < 8) {
        return 2;
    }
    airoxr::TrustedKey key{};
    key.id = static_cast<std::uint8_t>(std::atoi(argv[3]));
    if (airoxr::test::from_hex(argv[2], key.public_key.data(), 32) != 32) {
        return 2;
    }
    const std::int64_t now = std::strtoll(argv[4], nullptr, 10);
    const std::array<airoxr::TrustedKey, 1> keys = {key};
    std::array<airoxr::NonceSlot, 16> slots{};
    airoxr::TokenVerifier verifier(keys, slots);
    for (int i = 7; i < argc; ++i) {
        std::vector<std::uint8_t> bytes(std::strlen(argv[i]) / 2 + 1);
        const std::size_t len = airoxr::test::from_hex(argv[i], bytes.data(), bytes.size());
        const auto s = verifier.verify(bytes.data(), len, argv[5], argv[6], now);
        std::printf("%s\n", s ? "ok" : airoxr::to_string(s.error()));
    }
    return 0;
}

int cmd_record_hash() {
    airoxr_msgs::msg::ActionRecord r{};
    if (!airoxr::test::fill_sample(r)) {
        return 2;
    }
    r.hash = {};
    std::array<std::uint8_t, 512> buf{};
    const auto n = airoxr::serialize(r, buf.data(), buf.size());
    const auto h = airoxr::action_record_hash(r);
    if (!n || !h) {
        return 2;
    }
    print_hex(buf.data(), n.value());
    std::printf(" ");
    print_hex(h.value().data(), h.value().size());
    std::printf("\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "sha256") == 0) {
        return cmd_sha256();
    }
    if (argc >= 2 && std::strcmp(argv[1], "verify-tokens") == 0) {
        return cmd_verify_tokens(argc, argv);
    }
    if (argc >= 2 && std::strcmp(argv[1], "record-hash") == 0) {
        return cmd_record_hash();
    }
    std::fprintf(stderr, "usage: crypto_tool sha256|verify-tokens|record-hash ...\n");
    return 2;
}
