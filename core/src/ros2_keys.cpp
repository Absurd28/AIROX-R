// SPDX-License-Identifier: Apache-2.0
#include "airoxr/ros2_keys.hpp"

#include <algorithm>
#include <cstring>

namespace airoxr::ros2 {

namespace {

/// v as 8 little-endian bytes.
std::array<std::uint8_t, 8> le_bytes(std::int64_t v) noexcept {
    const auto u = static_cast<std::uint64_t>(v);
    std::array<std::uint8_t, 8> out{};
    for (std::size_t i = 0; i < out.size(); ++i) {
        out.at(i) = static_cast<std::uint8_t>(u >> (8U * i));
    }
    return out;
}

/// The little-endian int64 in bytes[at, at + 8). Precondition: in range.
std::int64_t from_le(const Attachment& bytes, std::size_t at) noexcept {
    std::uint64_t u = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        u |= static_cast<std::uint64_t>(bytes.at(at + i)) << (8U * i);
    }
    return static_cast<std::int64_t>(u);
}

bool append_number(Key& out, std::uint64_t v) noexcept {
    std::array<char, 21> digits{};
    std::size_t n = 0;
    for (bool first = true; first || v != 0; first = false) {
        digits.at(n) = static_cast<char>('0' + static_cast<int>(v % 10U));
        ++n;
        v /= 10U;
    }
    bool ok = true;
    while (n > 0) {
        --n;
        ok = out.push_back(digits.at(n)) && ok;
    }
    return ok;
}

/// A name with '/' written as '%' (rmw_zenoh's mangle_name).
bool append_mangled(Key& out, const char* name) noexcept {
    bool ok = true;
    for (const char* p = name; *p != '\0';
         ++p) {  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        ok = out.push_back((*p == '/') ? '%' : *p) && ok;
    }
    return ok;
}

/// The topic without one leading and one trailing '/' (rmw_zenoh's strip_slashes).
bool append_stripped(Key& out, const char* topic) noexcept {
    std::size_t len = std::strlen(topic);
    const char* start = topic;
    if (len > 0 && topic[0] == '/') {  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        ++start;                       // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        --len;
    }
    if (len > 0 &&
        start[len - 1] == '/') {  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        --len;
    }
    return out.append(start, len);
}

bool valid(const char* s) noexcept {
    return s != nullptr && *s != '\0';
}

bool append_node_part(Key& out, const NodeId& node, std::uint32_t eid, const char* kind) noexcept {
    bool ok = out.append("@ros2_lv/");
    ok = append_number(out, node.domain) && ok;
    ok = out.push_back('/') && out.append(node.zid) && out.push_back('/') && ok;
    ok = append_number(out, node.nid) && out.push_back('/') && ok;
    ok = append_number(out, eid) && out.push_back('/') && ok;
    ok = out.append(kind) && out.push_back('/') && ok;
    ok = append_mangled(out, node.enclave) && out.push_back('/') && ok;
    ok = append_mangled(out, node.ns) && out.push_back('/') && ok;
    ok = append_mangled(out, node.name) && ok;
    return ok;
}

bool node_valid(const NodeId& node) noexcept {
    return valid(node.zid) && valid(node.enclave) && valid(node.ns) && valid(node.name);
}

}  // namespace

Attachment make_attachment(std::int64_t sequence, std::int64_t timestamp_ns,
                           const Gid& gid) noexcept {
    Attachment a{};
    const auto seq = le_bytes(sequence);
    const auto stamp = le_bytes(timestamp_ns);
    for (std::size_t i = 0; i < 8; ++i) {
        a.at(i) = seq.at(i);
        a.at(8 + i) = stamp.at(i);
    }
    a.at(16) = static_cast<std::uint8_t>(kGidSize);  // length of the GID that follows
    for (std::size_t i = 0; i < kGidSize; ++i) {
        a.at(17 + i) = gid.at(i);
    }
    return a;
}

bool parse_attachment(Span<const std::uint8_t> bytes, AttachmentInfo& out) noexcept {
    if (bytes.size() != kAttachmentSize) {
        return false;
    }
    Attachment a{};
    std::copy(bytes.begin(), bytes.end(), a.begin());
    if (a.at(16) != kGidSize) {
        return false;
    }
    out.sequence = from_le(a, 0);
    out.timestamp_ns = from_le(a, 8);
    for (std::size_t i = 0; i < kGidSize; ++i) {
        out.gid.at(i) = a.at(17 + i);
    }
    return true;
}

bool topic_key(Key& out, std::uint32_t domain, const char* topic, const char* dds_type,
               const char* type_hash) noexcept {
    out.clear();
    if (!valid(topic) || !valid(dds_type) || !valid(type_hash)) {
        return false;
    }
    bool ok = append_number(out, domain) && out.push_back('/');
    ok = append_stripped(out, topic) && out.push_back('/') && ok;
    ok = out.append(dds_type) && out.push_back('/') && out.append(type_hash) && ok;
    return ok;
}

bool node_token(Key& out, const NodeId& node) noexcept {
    out.clear();
    // A node's own entity id is its node id.
    return node_valid(node) && append_node_part(out, node, node.nid, "NN");
}

bool endpoint_token(Key& out, const NodeId& node, std::uint32_t eid, EndpointKind kind,
                    const char* topic, const char* dds_type, const char* type_hash,
                    std::uint32_t depth) noexcept {
    out.clear();
    if (!node_valid(node) || !valid(topic) || !valid(dds_type) || !valid(type_hash)) {
        return false;
    }
    const char* kind_str = (kind == EndpointKind::kPublisher) ? "MP" : "MS";
    bool ok = append_node_part(out, node, eid, kind_str) && out.push_back('/');
    ok = append_mangled(out, topic) && out.push_back('/') && ok;
    ok = append_mangled(out, dds_type) && out.push_back('/') && ok;
    ok = append_mangled(out, type_hash) && out.push_back('/') && ok;
    // QoS (rmw_zenoh's qos_to_keyexpr): only values that differ from rmw_zenoh's
    // defaults are written. Reliable, volatile and keep-last are its defaults;
    // the depth is written unless it is 42.
    // reliability : durability : history,depth : deadline : lifespan : liveliness,lease
    ok = out.append("::,") && ok;
    if (depth != 42U) {
        ok = append_number(out, depth) && ok;
    }
    ok = out.append(":,:,:,,") && ok;
    return ok;
}

}  // namespace airoxr::ros2
