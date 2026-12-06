// SPDX-License-Identifier: Apache-2.0
// SHA-256 against FIPS 180-4 / NIST example vectors; Ed25519 against RFC 8032
// section 7.1, tests 1-3. tests/check_crypto.py adds 200 random inputs
// compared with Python's hashlib.
#include <array>
#include <cstring>

#include "airoxr/crypto.hpp"
#include "check.hpp"
#include "crypto_helpers.hpp"

namespace {

using airoxr::Sha256Digest;
using airoxr::test::hex_array;

Sha256Digest digest_of(const char* text) {
    return airoxr::sha256(reinterpret_cast<const std::uint8_t*>(text), std::strlen(text));
}

Sha256Digest hex_digest(const char* hex) {
    return hex_array<32>(hex);
}

void test_sha256_vectors() {
    CHECK(digest_of("") ==
          hex_digest("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK(digest_of("abc") ==
          hex_digest("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK(digest_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          hex_digest("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    CHECK(digest_of(
              "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqk"
              "lmnopqrlmnopqrsmnopqrstnopqrstu") ==
          hex_digest("cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"));

    // One million 'a', fed in uneven pieces.
    std::array<std::uint8_t, 1024> as{};  // pieces are at most 1009 bytes
    as.fill('a');
    airoxr::Sha256 h;
    std::size_t fed = 0;
    std::size_t piece = 1;
    while (fed < 1000000) {
        const std::size_t n = (1000000 - fed < piece) ? 1000000 - fed : piece;
        h.update(as.data(), n);
        fed += n;
        piece = (piece % 997) + 13;
    }
    CHECK(h.finish() ==
          hex_digest("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

void test_sha256_incremental_matches_one_shot() {
    std::array<std::uint8_t, 200> data{};
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<std::uint8_t>(i * 7 + 3);
    }
    for (std::size_t len = 0; len <= data.size(); ++len) {
        const Sha256Digest whole = airoxr::sha256(data.data(), len);
        for (std::size_t split = 0; split <= len; split += 17) {
            airoxr::Sha256 h;
            h.update(data.data(), split);
            h.update(data.data() + split, len - split);
            CHECK(h.finish() == whole);
        }
    }
}

struct Rfc8032Vector {
    const char* secret;
    const char* public_key;
    const char* message;
    const char* signature;
};

// RFC 8032, section 7.1 (Ed25519), tests 1, 2 and 3.
constexpr std::array<Rfc8032Vector, 3> kRfc8032 = {{
    {"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
     "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
     "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e3970"
     "1cf9b46bd25bf5f0595bbe24655141438e7a100b"},
    {"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
     "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
     "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613"
     "d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"},
    {"c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
     "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
     "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760"
     "984dc6594a7c15e9716ed28dc027beceea1ec40a"},
}};

void test_ed25519_rfc8032() {
    for (const Rfc8032Vector& v : kRfc8032) {
        const auto pub = hex_array<32>(v.public_key);
        auto sig = hex_array<64>(v.signature);
        std::array<std::uint8_t, 2> msg{};
        const std::size_t msg_len = airoxr::test::from_hex(v.message, msg.data(), msg.size());

        CHECK(airoxr::verify_ed25519(sig, pub, msg.data(), msg_len));

        // The key pair and signature Monocypher derives from the seed match the RFC too.
        auto seed = hex_array<32>(v.secret);
        std::array<std::uint8_t, 64> secret{};
        std::array<std::uint8_t, 32> derived_pub{};
        crypto_ed25519_key_pair(secret.data(), derived_pub.data(), seed.data());
        CHECK(derived_pub == pub);
        std::array<std::uint8_t, 64> made{};
        crypto_ed25519_sign(made.data(), secret.data(), msg.data(), msg_len);
        CHECK(made == sig);

        // Any change is rejected: message, signature, key.
        std::array<std::uint8_t, 2> other = msg;
        other[0] ^= 0x01U;
        CHECK(!airoxr::verify_ed25519(sig, pub, other.data(), (msg_len == 0) ? 1 : msg_len));
        sig[10] ^= 0x01U;
        CHECK(!airoxr::verify_ed25519(sig, pub, msg.data(), msg_len));
        sig[10] ^= 0x01U;
        auto wrong_pub = pub;
        wrong_pub[0] ^= 0x01U;
        CHECK(!airoxr::verify_ed25519(sig, wrong_pub, msg.data(), msg_len));
    }
    // A null message with a length is refused, not read.
    const auto pub = hex_array<32>(kRfc8032[0].public_key);
    const auto sig = hex_array<64>(kRfc8032[0].signature);
    CHECK(!airoxr::verify_ed25519(sig, pub, nullptr, 4));
}

void test_equal_constant_time() {
    const std::array<std::uint8_t, 4> a = {1, 2, 3, 4};
    std::array<std::uint8_t, 4> b = a;
    CHECK(airoxr::equal_constant_time(a.data(), b.data(), 4));
    b[3] = 5;
    CHECK(!airoxr::equal_constant_time(a.data(), b.data(), 4));
    CHECK(airoxr::equal_constant_time(a.data(), b.data(), 3));
}

}  // namespace

AIROXR_TEST_MAIN(crypto) {
    test_sha256_vectors();
    test_sha256_incremental_matches_one_shot();
    test_ed25519_rfc8032();
    test_equal_constant_time();
    return airoxr::test::finish("test_crypto");
}
