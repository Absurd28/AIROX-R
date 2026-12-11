// SPDX-License-Identifier: Apache-2.0
// apps/update_node's Updater over the loopback transport, with a fake slot:
// the broker gate (no token, a token for another image, no arm input), the
// chunked write with resends, the read-back hash, and the test-boot request.
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

#include "../apps/update_node/src/updater.hpp"
#include "airoxr/broker.hpp"
#include "airoxr/crypto.hpp"
#include "airoxr/node.hpp"
#include "airoxr/pal.hpp"
#include "airoxr/token.hpp"
#include "airoxr/transport.hpp"
#include "check.hpp"
#include "crypto_helpers.hpp"

using namespace airoxr;
using airoxr::test::kSecond;
using airoxr::test::TestSigner;
using airoxr::update::State;
using airoxr::update::Updater;

namespace {

class FakeSlot final : public update::Slot {
  public:
    [[nodiscard]] std::size_t capacity() const noexcept override { return cap; }
    bool open(std::size_t size) noexcept override {
        ++opens;
        bytes.assign(size, 0xFF);
        pos = 0;
        return true;
    }
    bool write(const std::uint8_t* data, std::size_t len) noexcept override {
        if (pos + len > bytes.size()) {
            return false;
        }
        std::copy(data, data + len, bytes.begin() + static_cast<std::ptrdiff_t>(pos));
        pos += len;
        return true;
    }
    bool close() noexcept override {
        if (corrupt && !bytes.empty()) {
            bytes.at(bytes.size() / 2) ^= 0x01U;  // the flash did not keep a bit
        }
        return true;
    }
    bool read(std::size_t offset, std::uint8_t* out, std::size_t len) noexcept override {
        if (offset + len > bytes.size()) {
            return false;
        }
        std::memcpy(out, bytes.data() + offset, len);
        return true;
    }
    bool request_test_boot() noexcept override {
        ++test_boots;
        return true;
    }
    std::size_t cap = 8192;
    std::vector<std::uint8_t> bytes;
    std::size_t pos = 0;
    bool corrupt = false;
    int opens = 0;
    int test_boots = 0;
};

// One chunk's data: 512 bytes where the transport carries it, less on a
// build with a small MTU (nano-coop-host: 512 bytes for the whole message).
constexpr std::size_t kChunk = (CONFIG_AIROXR_TRANSPORT_MTU >= 1024) ? 512 : 256;

bool arm_on(void* ctx) noexcept {
    return *static_cast<bool*>(ctx);
}

template <typename S>
bool text_is(const S& s, const char* text) {
    return s.size() == std::strlen(text) && std::memcmp(s.data(), text, s.size()) == 0;
}

std::vector<std::uint8_t> make_image(std::size_t n, std::uint8_t salt) {
    std::vector<std::uint8_t> v(n);
    for (std::size_t i = 0; i < n; ++i) {
        v.at(i) = static_cast<std::uint8_t>((i * 31U) ^ salt);
    }
    return v;
}

std::array<char, 65> hex_of(const Sha256Digest& d) {
    std::array<char, 65> out{};
    for (std::size_t i = 0; i < d.size(); ++i) {
        (void)std::snprintf(&out.at(2 * i), 3, "%02x", d.at(i));
    }
    return out;
}

struct Rig {
    LoopbackTransport transport;
    ActionLog<64> log;
    TestSigner op{7, 1};
    std::array<TrustedKey, 1> keys{};
    std::array<NonceSlot, 8> nonces{};
    TokenVerifier verifier{Span<const TrustedKey>(keys), Span<NonceSlot>(nonces)};
    Broker broker{"update_node", &verifier, log, &pal::wall_ns};
    Node node{"update_node", transport, &broker, nullptr};
    Node operator_node{"update_cli", transport, nullptr, nullptr};
    FakeSlot slot;
    bool arm = true;
    update::Config config;
    std::optional<Updater> up;
    std::optional<Publisher<airoxr_msgs::msg::UpdateBegin>> begin_pub;
    std::optional<Publisher<airoxr_msgs::msg::UpdateChunk>> chunk_pub;
    airoxr_msgs::msg::UpdateStatus heard{};
    int heard_count = 0;
    std::uint8_t nonce = 1;

    Rig() {
        keys.at(0) = op.trusted();
        config.version = "1.0.0";
        config.arm_input = &arm_on;
        config.arm_ctx = &arm;
        up.emplace(node, slot, log, config);
        CHECK(up->start());
        auto b = operator_node.advertise<airoxr_msgs::msg::UpdateBegin>("/update/begin");
        auto c = operator_node.advertise<airoxr_msgs::msg::UpdateChunk>("/update/chunk");
        CHECK(b.has_value() && c.has_value());
        if (b.has_value() && c.has_value()) {
            begin_pub.emplace(b.value());
            chunk_pub.emplace(c.value());
        }
        CHECK(
            operator_node
                .subscribe<airoxr_msgs::msg::UpdateStatus>("/update/status", &Rig::on_status, this)
                .has_value());
    }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    static void on_status(const airoxr_msgs::msg::UpdateStatus& m, void* self) noexcept {
        auto* r = static_cast<Rig*>(self);
        r->heard = m;
        ++r->heard_count;
    }

    airoxr_msgs::msg::UpdateBegin begin_for(const std::vector<std::uint8_t>& image,
                                            const char* token_target, bool with_token) {
        airoxr_msgs::msg::UpdateBegin m{};
        m.size = static_cast<std::uint32_t>(image.size());
        const auto digest = sha256(image.data(), image.size());
        std::copy(digest.begin(), digest.end(), m.sha256.begin());
        if (with_token) {
            const auto hex = hex_of(digest);
            const char* target = (token_target != nullptr) ? token_target : hex.data();
            m.confirmation.token =
                op.token("update/install", target, nonce++, pal::wall_ns() + 60 * kSecond);
            std::array<std::uint8_t, 256> bytes{};
            const auto n = serialize(m.confirmation.token, bytes.data(), bytes.size());
            CHECK(n.has_value());
            if (n.has_value()) {
                crypto_ed25519_sign(m.confirmation.signature.data(), op.secret.data(), bytes.data(),
                                    n.value());
            }
        }
        return m;
    }
    void begin(const airoxr_msgs::msg::UpdateBegin& m) {
        CHECK(begin_pub && begin_pub->publish(m).has_value());
        up->poll();
    }
    void chunk(const std::vector<std::uint8_t>& image, std::size_t off, std::size_t len) {
        airoxr_msgs::msg::UpdateChunk c{};
        c.offset = static_cast<std::uint32_t>(off);
        CHECK(msg_resize(c.data, len));
        std::copy(image.begin() + static_cast<std::ptrdiff_t>(off),
                  image.begin() + static_cast<std::ptrdiff_t>(off + len), c.data.begin());
        CHECK(chunk_pub && chunk_pub->publish(c).has_value());
        up->poll();
    }
    void send_all(const std::vector<std::uint8_t>& image) {
        for (std::size_t off = 0; off < image.size(); off += kChunk) {
            chunk(image, off, std::min(kChunk, image.size() - off));
        }
    }
    bool logged(const char* action, const char* reason) const {
        for (std::size_t i = 0; i < log.size(); ++i) {
            if (text_is(log.at(i).action, action) && text_is(log.at(i).reason, reason)) {
                return true;
            }
        }
        return false;
    }
};

void test_install_needs_a_token() {
    Rig rig;
    const auto image = make_image(3000, 1);
    rig.begin(rig.begin_for(image, nullptr, false));
    CHECK(rig.up->state() == State::kRefused);
    CHECK(rig.slot.opens == 0);  // nothing written
    CHECK(rig.logged("update/install", "needs-token"));
    CHECK(text_is(rig.heard.state, "refused") && text_is(rig.heard.detail, "needs-token"));
    CHECK(text_is(rig.heard.version, "1.0.0"));

    rig.send_all(image);  // chunks after a refusal are ignored
    CHECK(rig.up->received() == 0 && rig.slot.test_boots == 0);
}

void test_token_names_one_image() {
    Rig rig;
    const auto image = make_image(3000, 2);
    const auto other = hex_of(sha256(make_image(3000, 3).data(), 3000));
    rig.begin(rig.begin_for(image, other.data(), true));  // a token for another image
    CHECK(rig.up->state() == State::kRefused);
    CHECK(rig.slot.opens == 0);
}

void test_install_needs_the_arm_input() {
    Rig rig;
    rig.arm = false;
    const auto image = make_image(3000, 4);
    rig.begin(rig.begin_for(image, nullptr, true));
#ifdef CONFIG_AIROXR_REQUIRE_PHYSICAL_ARM
    CHECK(rig.up->state() == State::kRefused);
    CHECK(rig.logged("update/install", "no-physical-arm"));
    CHECK(rig.slot.opens == 0);
#else
    CHECK(rig.up->state() == State::kReceiving);  // this variant needs a token only
#endif
}

void test_good_install() {
    Rig rig;
    const auto image = make_image(3000, 5);
    rig.begin(rig.begin_for(image, nullptr, true));
    CHECK(rig.up->state() == State::kReceiving);
    CHECK(rig.slot.opens == 1);

    rig.chunk(image, kChunk, kChunk);  // out of order: ignored
    CHECK(rig.up->received() == 0);
    rig.chunk(image, 0, kChunk);
    CHECK(rig.up->received() == kChunk && rig.heard.received == kChunk);
    const int before = rig.heard_count;
    rig.chunk(image, 0, kChunk);  // a resend: acknowledged again, not written twice
    CHECK(rig.up->received() == kChunk && rig.heard_count == before + 1);
    for (std::size_t off = kChunk; off < image.size(); off += kChunk) {
        rig.chunk(image, off, std::min(kChunk, image.size() - off));
    }
    CHECK(rig.up->state() == State::kRebooting);
    CHECK(rig.up->reboot_requested());
    CHECK(rig.slot.bytes == image);
    CHECK(rig.slot.test_boots == 1);
    CHECK(rig.logged("update/install", "none"));
    CHECK(rig.logged("update/test-boot", "none"));
    CHECK(text_is(rig.heard.state, "rebooting"));

    rig.begin(rig.begin_for(image, nullptr, true));  // nothing more once rebooting
    CHECK(rig.up->state() == State::kRebooting && rig.slot.opens == 1);
}

void test_read_back_catches_bad_flash() {
    Rig rig;
    rig.slot.corrupt = true;
    const auto image = make_image(3000, 6);
    rig.begin(rig.begin_for(image, nullptr, true));
    rig.send_all(image);
    CHECK(rig.up->state() == State::kFailed);
    CHECK(rig.slot.test_boots == 0);  // never asked to boot it
    CHECK(rig.logged("health/update", "hash-mismatch"));
    CHECK(text_is(rig.heard.state, "failed") && text_is(rig.heard.detail, "hash-mismatch"));
}

void test_size_limits() {
    Rig rig;
    rig.slot.cap = 1000;
    const auto image = make_image(3000, 7);
    rig.begin(rig.begin_for(image, nullptr, true));
    CHECK(rig.up->state() == State::kFailed && rig.slot.opens == 0);
    CHECK(text_is(rig.heard.detail, "bad-size"));
}

}  // namespace

AIROXR_TEST_MAIN(update_node) {
    test_install_needs_a_token();
    test_token_names_one_image();
    test_install_needs_the_arm_input();
    test_good_install();
    test_read_back_catches_bad_flash();
    test_size_limits();
    return airoxr::test::finish("test_update_node");
}
