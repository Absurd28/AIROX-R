// SPDX-License-Identifier: Apache-2.0
// update_cli: installs a firmware image on apps/update_node over the bus (Linux).
//
//   update_cli hash IMAGE
//       Print the image's SHA-256 (hex): the target of the install token,
//       scripts/airoxr-token.py sign --action update/install --target <hash>.
//   update_cli install IMAGE [TOKEN_HEX]
//       Send /update/begin (with the signed confirmation, if given), then the
//       image in 512-byte chunks, each acknowledged on /update/status.
//       Exit 0: the node verified the image and restarts into it.
//       Exit 3: refused (the reason is printed). Exit 4: failed or timed out.
//   update_cli status [SECONDS]
//       Print the /update/status messages heard (default 5 s). Exit 0 if any.
//
// Router: AIROXR_ZENOH_LOCATOR, or the Kconfig default.
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "airoxr/cdr.hpp"
#include "airoxr/crypto.hpp"
#include "airoxr/node.hpp"
#include "airoxr/pal.hpp"
#include "airoxr/zenoh_transport.hpp"
#include "airoxr_msgs/msg/update_begin.hpp"
#include "airoxr_msgs/msg/update_chunk.hpp"
#include "airoxr_msgs/msg/update_status.hpp"

namespace {

using airoxr_msgs::msg::UpdateStatus;

constexpr std::size_t kChunk = 512;
constexpr std::int64_t kMs = 1'000'000;

airoxr::ZenohTransport g_transport;

int usage() {
    std::fprintf(stderr,
                 "usage: update_cli hash IMAGE\n"
                 "       update_cli install IMAGE [TOKEN_HEX]\n"
                 "       update_cli status [SECONDS]\n");
    return 2;
}

bool read_file(const char* path, std::vector<std::uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

std::string hex(const airoxr::Sha256Digest& d) {
    std::string s;
    std::array<char, 3> b{};
    for (const auto byte : d) {
        (void)std::snprintf(b.data(), b.size(), "%02x", byte);
        s += b.data();
    }
    return s;
}

bool from_hex(const char* text, std::vector<std::uint8_t>& out) {
    const std::size_t n = std::strlen(text);
    if (n % 2 != 0) {
        return false;
    }
    out.clear();
    for (std::size_t i = 0; i < n; i += 2) {
        std::array<char, 3> byte = {text[i], text[i + 1], '\0'};
        char* end = nullptr;
        const unsigned long v = std::strtoul(byte.data(), &end, 16);
        if (end != byte.data() + 2) {
            return false;
        }
        out.push_back(static_cast<std::uint8_t>(v));
    }
    return true;
}

template <typename S>
std::string text(const S& s) {
    return std::string(s.data(), s.size());
}

/// The last /update/status heard, from the transport's thread.
struct Heard {
    airoxr::pal::Mutex mutex;
    UpdateStatus last{};
    std::uint64_t count = 0;

    static void on(const UpdateStatus& m, void* self) noexcept {
        auto* h = static_cast<Heard*>(self);
        const airoxr::pal::LockGuard lock(h->mutex);
        h->last = m;
        ++h->count;
    }
    std::uint64_t snapshot(UpdateStatus& out) {
        const airoxr::pal::LockGuard lock(mutex);
        out = last;
        return count;
    }
};

/// Wait up to timeout_ms for a status newer than seen that satisfies done.
template <typename Done>
bool wait_status(Heard& heard, std::uint64_t& seen, UpdateStatus& out, std::int64_t timeout_ms,
                 Done done) {
    const std::int64_t end = airoxr::pal::monotonic_ns() + timeout_ms * kMs;
    while (airoxr::pal::monotonic_ns() < end) {
        const std::uint64_t n = heard.snapshot(out);
        if (n != seen) {
            seen = n;
            if (done(out)) {
                return true;
            }
        }
        airoxr::pal::sleep_ns(2 * kMs);
    }
    return false;
}

void print_status(const UpdateStatus& s) {
    std::printf("status: state=%s received=%u version=%s confirmed=%s detail=%s\n",
                text(s.state).c_str(), s.received, text(s.version).c_str(),
                s.confirmed ? "yes" : "no", text(s.detail).c_str());
    std::fflush(stdout);
}

int install(airoxr::Node& node, Heard& heard, const std::vector<std::uint8_t>& image,
            const char* token_hex) {
    airoxr_msgs::msg::UpdateBegin begin{};
    begin.size = static_cast<std::uint32_t>(image.size());
    const auto digest = airoxr::sha256(image.data(), image.size());
    std::copy(digest.begin(), digest.end(), begin.sha256.begin());
    if (token_hex != nullptr) {
        std::vector<std::uint8_t> bytes;
        if (!from_hex(token_hex, bytes) ||
            !airoxr::deserialize(bytes.data(), bytes.size(), begin.confirmation)) {
            std::fprintf(stderr, "update_cli: not a signed confirmation\n");
            return 2;
        }
    }
    auto begin_pub = node.advertise<airoxr_msgs::msg::UpdateBegin>("/update/begin");
    auto chunk_pub = node.advertise<airoxr_msgs::msg::UpdateChunk>("/update/chunk");
    if (!begin_pub || !chunk_pub) {
        return 4;
    }
    airoxr::pal::sleep_ns(500 * kMs);  // let the router learn the new publishers

    UpdateStatus s{};
    std::uint64_t seen = heard.snapshot(s);
    bool answered = false;
    for (int attempt = 0; attempt < 5 && !answered; ++attempt) {
        if (!begin_pub.value().publish(begin).has_value()) {
            return 4;
        }
        answered = wait_status(heard, seen, s, 3000, [](const UpdateStatus& m) {
            const std::string st = text(m.state);
            return st == "receiving" || st == "refused" || st == "failed";
        });
    }
    if (!answered) {
        std::fprintf(stderr, "update_cli: no answer from update_node\n");
        return 4;
    }
    print_status(s);
    if (text(s.state) == "refused") {
        std::printf("update_cli: refused: %s\n", text(s.detail).c_str());
        return 3;
    }
    if (text(s.state) != "receiving") {
        return 4;
    }

    const std::int64_t t0 = airoxr::pal::monotonic_ns();
    std::size_t off = 0;
    int resends = 0;
    while (off < image.size()) {
        airoxr_msgs::msg::UpdateChunk c{};
        const std::size_t len = std::min(kChunk, image.size() - off);
        c.offset = static_cast<std::uint32_t>(off);
        if (!airoxr::msg_resize(c.data, len)) {
            return 4;
        }
        std::copy(image.begin() + static_cast<std::ptrdiff_t>(off),
                  image.begin() + static_cast<std::ptrdiff_t>(off + len), c.data.begin());
        if (!chunk_pub.value().publish(c).has_value()) {
            return 4;
        }
        const std::size_t want = off + len;
        const bool acked = wait_status(heard, seen, s, 2000, [want](const UpdateStatus& m) {
            const std::string st = text(m.state);
            return m.received >= want || st == "failed" || st == "rebooting";
        });
        if (text(s.state) == "failed") {
            print_status(s);
            return 4;
        }
        if (!acked) {
            if (++resends > 20) {
                std::fprintf(stderr, "update_cli: no acknowledgement at offset %zu\n", off);
                return 4;
            }
            off = std::min<std::size_t>(s.received, off);  // resend from what it has
            continue;
        }
        off = std::max<std::size_t>(s.received, want);
        if (text(s.state) == "rebooting") {
            break;
        }
    }
    // The last chunk's acknowledgement can be "receiving" with everything
    // received if the check has not finished yet: wait for the verdict.
    if (text(s.state) != "rebooting" && text(s.state) != "failed") {
        (void)wait_status(heard, seen, s, 30000, [](const UpdateStatus& m) {
            const std::string st = text(m.state);
            return st == "rebooting" || st == "failed";
        });
    }
    print_status(s);
    const double secs = static_cast<double>(airoxr::pal::monotonic_ns() - t0) / 1e9;
    if (text(s.state) != "rebooting") {
        return 4;
    }
    std::printf("update_cli: %zu bytes sent in %.1f s (%d resends); the node restarts into it\n",
                image.size(), secs, resends);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        return usage();
    }
    const std::string cmd = argv[1];
    std::vector<std::uint8_t> image;
    if ((cmd == "hash" && argc == 3) || (cmd == "install" && (argc == 3 || argc == 4))) {
        if (!read_file(argv[2], image) || image.empty()) {
            std::fprintf(stderr, "update_cli: cannot read %s\n", argv[2]);
            return 2;
        }
        if (cmd == "hash") {
            std::printf("%s\n", hex(airoxr::sha256(image.data(), image.size())).c_str());
            return 0;
        }
    } else if (!(cmd == "status" && argc <= 3)) {
        return usage();
    }

    const char* env = std::getenv("AIROXR_ZENOH_LOCATOR");
    const char* locator = (env != nullptr) ? env : CONFIG_AIROXR_ZENOH_LOCATOR;
    if (!g_transport.open(locator)) {
        std::fprintf(stderr, "update_cli: cannot connect to %s\n", locator);
        return 1;
    }
    airoxr::Node node("update_cli", g_transport, nullptr, nullptr);
    static Heard heard;
    if (!node.subscribe<UpdateStatus>("/update/status", &Heard::on, &heard)) {
        g_transport.close();
        return 4;
    }
    int rc = 0;
    if (cmd == "install") {
        rc = install(node, heard, image, argc == 4 ? argv[3] : nullptr);
    } else {
        const double secs = (argc == 3) ? std::strtod(argv[2], nullptr) : 5.0;
        const std::int64_t end =
            airoxr::pal::monotonic_ns() + static_cast<std::int64_t>(secs * 1e9);
        UpdateStatus s{};
        std::uint64_t seen = 0;
        while (airoxr::pal::monotonic_ns() < end) {
            const std::uint64_t n = heard.snapshot(s);
            if (n != seen) {
                seen = n;
                print_status(s);
            }
            airoxr::pal::sleep_ns(20 * kMs);
        }
        rc = (seen > 0) ? 0 : 4;
    }
    g_transport.close();
    return rc;
}
