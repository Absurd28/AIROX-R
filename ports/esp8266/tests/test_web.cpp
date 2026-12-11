// SPDX-License-Identifier: Apache-2.0
// Host tests for ports/esp8266/lib: paths, MIME types, ETags, WebSocket
// framing, the relay protocol, the scheduler and the health policy.
#include <cstring>

#include "check.hpp"
#include "health_policy.hpp"
#include "http_path.hpp"
#include "relay_proto.hpp"
#include "sched.hpp"
#include "ws_frame.hpp"

using namespace airoxr::web;
namespace relay = airoxr::relay;

namespace {

bool path_ok(const char* in, const char* expect) {
    char out[kMaxPath + 11];
    return sanitize_path(in, out, sizeof out) && std::strcmp(out, expect) == 0;
}

bool path_refused(const char* in) {
    char out[kMaxPath + 11];
    return !sanitize_path(in, out, sizeof out) && out[0] == '\0';
}

void paths() {
    CHECK(path_ok("/", "/index.html"));
    CHECK(path_ok("/index.html", "/index.html"));
    CHECK(path_ok("/projects/", "/projects/index.html"));
    CHECK(path_ok("/img/logo-2_x.svg", "/img/logo-2_x.svg"));
    CHECK(path_refused(""));
    CHECK(path_refused("index.html"));          // no leading slash
    CHECK(path_refused("/../sys/device.key"));  // traversal
    CHECK(path_refused("/a/../b"));
    CHECK(path_refused("/a..b"));
    CHECK(path_refused("//etc"));
    CHECK(path_refused("/.hidden"));
    CHECK(path_refused("/sys/.config"));
    CHECK(path_refused("/a b"));
    CHECK(path_refused("/a?b=1"));
    CHECK(path_refused("/a%2e%2e"));
    CHECK(path_refused("/a\\b"));
    char longp[kMaxPath + 2];
    longp[0] = '/';
    std::memset(longp + 1, 'a', kMaxPath);
    longp[kMaxPath + 1] = '\0';
    CHECK(path_refused(longp));  // 97 characters
    longp[kMaxPath] = '\0';
    char out[kMaxPath + 11];
    CHECK(sanitize_path(longp, out, sizeof out));  // exactly 96
    char tiny[4];
    CHECK(!sanitize_path("/index.html", tiny, sizeof tiny));
}

void mime_and_etag() {
    CHECK_STREQ(mime_type("/index.html"), "text/html; charset=utf-8");
    CHECK_STREQ(mime_type("/style.css"), "text/css; charset=utf-8");
    CHECK_STREQ(mime_type("/favicon.svg"), "image/svg+xml");
    CHECK_STREQ(mime_type("/x.bin"), "application/octet-stream");
    CHECK_STREQ(mime_type("/noext"), "application/octet-stream");

    char etag[32];
    make_etag(0x1a2b3c4dU, 0x1234U, etag, sizeof etag);
    CHECK_STREQ(etag, "\"1a2b3c4d-1234\"");
    CHECK(etag_matches("\"1a2b3c4d-1234\"", etag));
    CHECK(etag_matches("W/\"1a2b3c4d-1234\"", etag));
    CHECK(etag_matches("\"old\", \"1a2b3c4d-1234\"", etag));
    CHECK(etag_matches("*", etag));
    CHECK(!etag_matches("\"1a2b3c4d-12345\"", etag));
    CHECK(!etag_matches("", etag));
    CHECK(!etag_matches(nullptr, etag));
}

void websocket() {
    // RFC 6455 section 1.3 example.
    char accept[32];
    ws_accept_for("dGhlIHNhbXBsZSBub25jZQ==", accept, sizeof accept);
    CHECK_STREQ(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    // SHA-1 of "abc" and of a 2-block message (FIPS 180 examples).
    std::uint8_t d[20];
    sha1(reinterpret_cast<const std::uint8_t*>("abc"), 3, d);
    const std::uint8_t abc[20] = {0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e,
                                  0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d};
    CHECK(std::memcmp(d, abc, 20) == 0);
    const char* two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha1(reinterpret_cast<const std::uint8_t*>(two), std::strlen(two), d);
    const std::uint8_t twod[20] = {0x84, 0x98, 0x3e, 0x44, 0x1c, 0x3b, 0xd2, 0x6e, 0xba, 0xae,
                                   0x4a, 0xa1, 0xf9, 0x51, 0x29, 0xe5, 0xe5, 0x46, 0x70, 0xf1};
    CHECK(std::memcmp(d, twod, 20) == 0);

    char b64[16];
    CHECK(base64_encode(reinterpret_cast<const std::uint8_t*>("foob"), 4, b64, sizeof b64) == 8);
    CHECK_STREQ(b64, "Zm9vYg==");
    CHECK(base64_encode(reinterpret_cast<const std::uint8_t*>("foobar"), 6, b64, 8) == 0);

    // Masked client frame, RFC 6455 section 5.7: "Hello" with mask 37 fa 21 3d.
    const std::uint8_t mask[4] = {0x37, 0xfa, 0x21, 0x3d};
    std::uint8_t hdr[kWsMaxHeader];
    const std::size_t hl = ws_client_header(hdr, WsOpcode::kText, true, 5, mask);
    std::uint8_t payload[5] = {'H', 'e', 'l', 'l', 'o'};
    ws_apply_mask(payload, 2, mask, 0);  // in two chunks
    ws_apply_mask(payload + 2, 3, mask, 2);
    const std::uint8_t expect[] = {0x81, 0x85, 0x37, 0xfa, 0x21, 0x3d,
                                   0x7f, 0x9f, 0x4d, 0x51, 0x58};
    CHECK(hl == 6);
    CHECK(std::memcmp(hdr, expect, 6) == 0);
    CHECK(std::memcmp(payload, expect + 6, 5) == 0);

    // Length encodings 126 and 127.
    CHECK(ws_client_header(hdr, WsOpcode::kBinary, true, 300, mask) == 8);
    CHECK(hdr[1] == (0x80 | 126) && hdr[2] == 0x01 && hdr[3] == 0x2c);
    CHECK(ws_client_header(hdr, WsOpcode::kBinary, true, 70000, mask) == 14);
    CHECK(hdr[1] == (0x80 | 127) && hdr[7] == 0x01 && hdr[8] == 0x11 && hdr[9] == 0x70);

    // Parsing server frames.
    WsHeader h;
    const std::uint8_t text[] = {0x81, 0x05, 'H', 'e', 'l', 'l', 'o'};
    CHECK(ws_parse_header(text, 1, h) == WsParse::kNeedMore);
    CHECK(ws_parse_header(text, sizeof text, h) == WsParse::kOk);
    CHECK(h.fin && h.opcode == WsOpcode::kText && !h.masked && h.payload_len == 5 &&
          h.header_len == 2);
    const std::uint8_t mid[] = {0x82, 126, 0x01, 0x00};
    CHECK(ws_parse_header(mid, 3, h) == WsParse::kNeedMore);
    CHECK(ws_parse_header(mid, 4, h) == WsParse::kOk && h.payload_len == 256 && h.header_len == 4);
    const std::uint8_t big[] = {0x02, 127, 0, 0, 0, 0, 0, 1, 0, 0};
    CHECK(ws_parse_header(big, sizeof big, h) == WsParse::kOk && h.payload_len == 65536 && !h.fin);
    CHECK(ws_parse_header(expect, sizeof expect, h) == WsParse::kOk && h.masked &&
          h.mask[3] == 0x3d && h.header_len == 6);
    const std::uint8_t rsv[] = {0xC1, 0x00};
    CHECK(ws_parse_header(rsv, 2, h) == WsParse::kBad);
    const std::uint8_t badop[] = {0x83, 0x00};
    CHECK(ws_parse_header(badop, 2, h) == WsParse::kBad);
    const std::uint8_t frag_ping[] = {0x09, 0x00};
    CHECK(ws_parse_header(frag_ping, 2, h) == WsParse::kBad);
    const std::uint8_t long_ping[] = {0x89, 126, 0x00, 0x80};
    CHECK(ws_parse_header(long_ping, 4, h) == WsParse::kBad);
}

void relay_protocol() {
    std::uint8_t m[256];
    // CHALLENGE
    m[0] = 0x10;
    m[1] = 1;
    for (int i = 0; i < 32; ++i) {
        m[2 + i] = static_cast<std::uint8_t>(i);
    }
    relay::Challenge c;
    CHECK(relay::decode_challenge(m, 34, c) && c.version == 1 && c.nonce[31] == 31);
    CHECK(!relay::decode_challenge(m, 33, c));  // truncated
    CHECK(!relay::decode_challenge(m, 35, c));  // trailing byte
    m[0] = 0x12;
    CHECK(!relay::decode_challenge(m, 34, c));  // wrong type

    // REQUEST: id 0x01020304, HEAD, gzip, "/a.css", inm "\"x\""
    const std::uint8_t req[] = {0x12, 0x04, 0x03, 0x02, 0x01, 0x01, 0x01, 6,   '/',
                                'a',  '.',  'c',  's',  's',  3,    '"',  'x', '"'};
    relay::Request r;
    CHECK(relay::decode_request(req, sizeof req, r));
    CHECK(r.id == 0x01020304U && r.method == relay::Method::kHead && r.flags == relay::kFlagGzip);
    CHECK_STREQ(r.path, "/a.css");
    CHECK_STREQ(r.if_none_match, "\"x\"");
    CHECK(!relay::decode_request(req, sizeof req - 1, r));
    std::uint8_t badm[sizeof req];
    std::memcpy(badm, req, sizeof req);
    badm[5] = 2;  // unknown method
    CHECK(!relay::decode_request(badm, sizeof badm, r));
    badm[5] = 0;
    badm[7] = 200;  // path length beyond the message
    CHECK(!relay::decode_request(badm, sizeof badm, r));

    // AUTH
    std::uint8_t sig[64];
    for (int i = 0; i < 64; ++i) {
        sig[i] = static_cast<std::uint8_t>(0xA0 + (i & 0x0F));
    }
    const std::size_t an = relay::encode_auth(sig, "0.1.0", m, sizeof m);
    CHECK(an == 1 + 64 + 1 + 5);
    CHECK(m[0] == 0x01 && m[1] == 0xA0 && m[65] == 5 && std::memcmp(m + 66, "0.1.0", 5) == 0);
    CHECK(relay::encode_auth(sig, "0.1.0", m, 70) == 0);  // too small

    // RESP_HEAD / BODY / END
    relay::RespHead h;
    h.id = 7;
    h.status = 304;
    h.flags = relay::kFlagGzip;
    h.length = 0x00010203U;
    h.content_type = "text/css";
    h.etag = "\"e\"";
    const std::size_t hn = relay::encode_resp_head(h, m, sizeof m);
    const std::uint8_t eh[] = {0x02, 7,    0,    0, 0,   0x30, 0x01, 0x01, 0x03,
                               0x02, 0x01, 0x00, 8, 't', 'e',  'x',  't',  '/',
                               'c',  's',  's',  3, '"', 'e',  '"'};
    CHECK(hn == sizeof eh && std::memcmp(m, eh, sizeof eh) == 0);
    CHECK(relay::encode_resp_body_header(7, m, sizeof m) == relay::kBodyHeader && m[0] == 0x03 &&
          m[1] == 7);
    CHECK(relay::encode_resp_end(7, m, sizeof m) == 5 && m[0] == 0x04);

    std::uint8_t sm[relay::kSignedSize];
    relay::signed_message(c.nonce, sm);
    CHECK(std::memcmp(sm, "airoxr-relay-v1", 15) == 0 && sm[15] == 0 && sm[46] == 31);
}

std::uint32_t g_fake_us = 0;
std::uint32_t fake_micros() {
    return g_fake_us;
}
int g_a = 0;
int g_b = 0;
const char* g_over = nullptr;
void task_a(void*) {
    ++g_a;
}
void task_b(void*) {
    ++g_b;
    g_fake_us += 60000;  // pretend this task took 60 ms
}
void on_over(const char* name, std::uint32_t) {
    g_over = name;
}

void scheduler() {
    Scheduler s(fake_micros, 50000);
    s.on_overrun(on_over);
    CHECK(s.add("every-pass", 0, task_a, nullptr));
    CHECK(s.add("slow-1s", 1000, task_b, nullptr));
    CHECK(s.run_due(0) == 2);   // both run first time
    CHECK(s.run_due(10) == 1);  // only the every-pass task
    CHECK(s.run_due(999) == 1);
    CHECK(s.run_due(1000) == 2);
    CHECK(g_a == 4 && g_b == 2);
    CHECK(s.stats(1).runs == 2 && s.stats(1).overruns == 2 && s.stats(1).max_us == 60000);
    CHECK(g_over != nullptr && std::strcmp(g_over, "slow-1s") == 0);
    CHECK(s.stats(0).overruns == 0);
    // millis() wrap: last run just before the wrap, next due 1000 ms later.
    Scheduler w(fake_micros, 50000);
    CHECK(w.add("t", 1000, task_a, nullptr));
    CHECK(w.run_due(0xFFFFFF00U) == 1);
    CHECK(w.run_due(0x00000100U) == 0);  // 512 ms later
    CHECK(w.run_due(0x000002E8U) == 1);  // 1000 ms later
    // Table full.
    Scheduler f(fake_micros, 1);
    for (std::size_t i = 0; i < Scheduler::kMaxTasks; ++i) {
        CHECK(f.add("x", 0, task_a, nullptr));
    }
    CHECK(!f.add("one-too-many", 0, task_a, nullptr));
    CHECK(!f.add("null", 0, nullptr, nullptr) || f.size() == Scheduler::kMaxTasks);
}

void health() {
    HeapPolicy p(4096, 60000);
    CHECK(!p.sample(0, 3000));      // low starts
    CHECK(!p.sample(59999, 3000));  // not long enough
    CHECK(p.sample(60000, 3000));   // 60 s low: restart
    CHECK(!p.sample(60001, 8000));  // recovered
    CHECK(!p.sample(60002, 1000));  // low again: timer restarts
    CHECK(!p.sample(120001, 1000));
    CHECK(p.sample(120002, 1000));

    Backoff b(1000, 60000);
    CHECK(b.next(0) == 1000);
    CHECK(b.next(0) == 2000);
    CHECK(b.next(0) == 4000);
    CHECK(b.next(999999) <= 8000 + 2000);
    for (int i = 0; i < 40; ++i) {
        CHECK(b.next(0xFFFFFFFFU) <= 60000);
    }
    CHECK(b.next(0) == 60000);
    b.reset();
    CHECK(b.attempts() == 0 && b.next(0) == 1000);
}

}  // namespace

int main() {
    paths();
    mime_and_etag();
    websocket();
    relay_protocol();
    scheduler();
    health();
    return airoxr::test::finish("test_web");
}
