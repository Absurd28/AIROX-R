// SPDX-License-Identifier: Apache-2.0
// The relay client: one outgoing WebSocket over TLS (BearSSL, certificates
// checked against Mozilla's root list on LittleFS) to the Cloudflare relay.
// It answers the relay's challenge with the device key, then serves the
// relay's requests from the same files as the LAN server, one at a time.
//
// States: off -> wait for Wi-Fi -> wait for the clock (NTP, needed to check
// certificates) -> connect -> HTTP upgrade -> authenticate -> ready.
// Any failure closes the connection and retries with backoff (1 s .. 60 s).
//
// Only in the web build: the bus build (scripts/build.sh --bus) leaves the
// relay out, because the ESP8266 has not the RAM for both (decision 0006).
#ifndef AIROXR_NANO_BUS
#include <CertStoreBearSSL.h>
#include <LittleFS.h>
#include <WiFiClientSecureBearSSL.h>
#include <time.h>

#include "health_policy.hpp"
#include "http_path.hpp"
#include "os.h"
#include "relay_proto.hpp"
#include "ws_frame.hpp"

namespace os {

namespace {

namespace rp = airoxr::relay;
namespace ws = airoxr::web;

enum class St : uint8_t { kOff, kWaitWifi, kWaitTime, kBackoff, kHandshake, kAuth, kReady };
const char* const kStName[] = {"off",      "waiting for Wi-Fi", "waiting for the clock",
                               "backoff",  "handshake",         "authenticating",
                               "connected"};

constexpr uint32_t kHandshakeMs = 10000;
constexpr uint32_t kPingEveryMs = 30000;
constexpr uint32_t kSilentMs = 75000;
constexpr time_t kSaneTime = 1704067200;  // 2024-01-01

St g_st = St::kOff;
BearSSL::WiFiClientSecure* g_tls = nullptr;
BearSSL::CertStore g_certs;
int g_cert_count = -1;
bool g_ntp_started = false;
ws::Backoff g_backoff(1000, 60000);
uint32_t g_next_ms = 0;
uint32_t g_deadline_ms = 0;
uint32_t g_last_rx_ms = 0;
uint32_t g_last_ping_ms = 0;
uint32_t g_connects = 0;
char g_host[64];
char g_path[48];
uint16_t g_port = 443;
char g_ws_key[25];
char g_http[160];  // one line of the handshake response (longer lines are cut)
size_t g_http_len = 0;
size_t g_http_total = 0;
bool g_status_ok = false;
bool g_accept_ok = false;
BearSSL::Session g_session;  // TLS session resumption: reconnects skip the full handshake
uint8_t g_rx[600];           // relay -> board frames are small (REQUEST <= 266 bytes)
size_t g_rx_len = 0;
// Outgoing frame: header (right-aligned into the first 14 bytes) + payload.
uint8_t g_tx[ws::kWsMaxHeader + rp::kBodyHeader + rp::kBodyChunk];

bool parse_url(const char* url) {
    if (strncmp(url, "wss://", 6) != 0) {
        return false;
    }
    const char* h = url + 6;
    const char* slash = strchr(h, '/');
    const char* colon = strchr(h, ':');
    const size_t hlen =
        static_cast<size_t>((colon != nullptr && (slash == nullptr || colon < slash))
                                ? colon - h
                                : (slash != nullptr ? slash - h : strlen(h)));
    if (hlen == 0 || hlen >= sizeof g_host) {
        return false;
    }
    memcpy(g_host, h, hlen);
    g_host[hlen] = '\0';
    g_port = (colon != nullptr && (slash == nullptr || colon < slash))
                 ? static_cast<uint16_t>(atoi(colon + 1))
                 : 443;
    const char* p = (slash != nullptr) ? slash : "/";
    if (strlen(p) >= sizeof g_path || g_port == 0) {
        return false;
    }
    strcpy(g_path, p);
    return true;
}

void drop(const char* why) {
    if (g_tls != nullptr) {
        g_tls->stop();
        delete g_tls;
        g_tls = nullptr;
    }
    const uint32_t wait = g_backoff.next(ESP.random());
    g_next_ms = millis() + wait;
    g_st = St::kBackoff;
    logf("relay: %s; retry %u in %u s", why, static_cast<unsigned>(g_backoff.attempts()),
         static_cast<unsigned>(wait / 1000));
}

bool send_frame(ws::WsOpcode op, size_t payload_len) {
    // The payload is already at g_tx + kWsMaxHeader.
    uint8_t mask[4];
    const uint32_t r = ESP.random();
    memcpy(mask, &r, 4);
    uint8_t hdr[ws::kWsMaxHeader];
    const size_t hl = ws::ws_client_header(hdr, op, true, payload_len, mask);
    uint8_t* start = g_tx + ws::kWsMaxHeader - hl;
    memcpy(start, hdr, hl);
    ws::ws_apply_mask(g_tx + ws::kWsMaxHeader, payload_len, mask, 0);
    const size_t n = hl + payload_len;
    return g_tls != nullptr && g_tls->write(start, n) == n;
}

uint8_t* payload() {
    return g_tx + ws::kWsMaxHeader;
}
constexpr size_t kPayloadCap = sizeof g_tx - ws::kWsMaxHeader;

bool send_head(uint32_t id, uint16_t status, bool gzip, uint32_t len, const char* type,
               const char* etag) {
    rp::RespHead h;
    h.id = id;
    h.status = status;
    h.flags = gzip ? rp::kFlagGzip : 0;
    h.length = len;
    h.content_type = type;
    h.etag = etag;
    const size_t n = rp::encode_resp_head(h, payload(), kPayloadCap);
    return n > 0 && send_frame(ws::WsOpcode::kBinary, n);
}

bool send_end(uint32_t id) {
    const size_t n = rp::encode_resp_end(id, payload(), kPayloadCap);
    return n > 0 && send_frame(ws::WsOpcode::kBinary, n);
}

bool send_body(uint32_t id, const uint8_t* data, size_t len) {
    if (len > rp::kBodyChunk || rp::encode_resp_body_header(id, payload(), kPayloadCap) == 0) {
        return false;
    }
    if (data != payload() + rp::kBodyHeader) {
        memcpy(payload() + rp::kBodyHeader, data, len);
    }
    return send_frame(ws::WsOpcode::kBinary, rp::kBodyHeader + len);
}

bool serve(const rp::Request& r) {
    ++stats().relay_requests;
    const bool get = r.method == rp::Method::kGet;
    if (strcmp(r.path, "/api/status") == 0) {
        char json[400];
        status_json(json, sizeof json, false);
        const size_t n = strlen(json);
        if (!send_head(r.id, 200, false, n, "application/json", "")) {
            return false;
        }
        for (size_t off = 0; get && off < n; off += rp::kBodyChunk) {
            const size_t k = (n - off < rp::kBodyChunk) ? n - off : rp::kBodyChunk;
            if (!send_body(r.id, reinterpret_cast<const uint8_t*>(json) + off, k)) {
                return false;
            }
        }
        return send_end(r.id);
    }
    SiteFile f;
    if (!site_open(r.path, (r.flags & rp::kFlagGzip) != 0, f)) {
        return send_head(r.id, 500, false, 0, "text/plain", "") && send_end(r.id);
    }
    if (f.status == 200 && ws::etag_matches(r.if_none_match, f.etag)) {
        ++stats().not_modified;
        f.file.close();
        return send_head(r.id, 304, f.gzip, 0, f.type, f.etag) && send_end(r.id);
    }
    if (f.status == 404) {
        ++stats().not_found;
    }
    bool ok = send_head(r.id, static_cast<uint16_t>(f.status), f.gzip, f.size, f.type, f.etag);
    uint32_t left = get ? f.size : 0;
    while (ok && left > 0) {
        const size_t want = left < rp::kBodyChunk ? left : rp::kBodyChunk;
        uint8_t* dst = payload() + rp::kBodyHeader;
        const size_t got = f.file.read(dst, want);
        if (got != want) {
            ok = false;
            break;
        }
        ok = send_body(r.id, dst, got);
        left -= got;
    }
    f.file.close();
    return ok && send_end(r.id);
}

void on_binary(const uint8_t* m, size_t n) {
    if (g_st == St::kAuth) {
        rp::Challenge c;
        if (rp::decode_challenge(m, n, c)) {
            uint8_t msg[rp::kSignedSize];
            uint8_t sig[rp::kSignatureSize];
            rp::signed_message(c.nonce, msg);
            const size_t an = key_sign(msg, sizeof msg, sig)
                                  ? rp::encode_auth(sig, AIROXR_WEB_VERSION, payload(), kPayloadCap)
                                  : 0;
            if (an == 0 || !send_frame(ws::WsOpcode::kBinary, an)) {
                drop("could not sign the challenge");
            }
            return;
        }
        if (n == 1 && m[0] == static_cast<uint8_t>(rp::Type::kAuthOk)) {
            g_st = St::kReady;
            g_backoff.reset();
            ++g_connects;
            g_last_ping_ms = millis();
            logf("relay: connected to %s (free heap %u)", g_host, ESP.getFreeHeap());
            return;
        }
        drop("unexpected message before authentication");
        return;
    }
    rp::Request req;
    if (!rp::decode_request(m, n, req)) {
        drop("malformed request from the relay");
        return;
    }
    if (!serve(req)) {
        drop("could not send a response");
    }
}

/// Read and handle whole frames. Returns false if the connection was dropped.
bool pump_frames() {
    while (g_tls != nullptr && g_tls->available() > 0 && g_rx_len < sizeof g_rx) {
        const int got = g_tls->read(g_rx + g_rx_len, sizeof g_rx - g_rx_len);
        if (got <= 0) {
            break;
        }
        g_rx_len += static_cast<size_t>(got);
        g_last_rx_ms = millis();
    }
    for (;;) {
        ws::WsHeader h;
        const ws::WsParse p = ws::ws_parse_header(g_rx, g_rx_len, h);
        if (p == ws::WsParse::kNeedMore) {
            return true;
        }
        if (p == ws::WsParse::kBad || h.masked || !h.fin ||
            h.header_len + h.payload_len > sizeof g_rx) {
            drop("bad frame from the relay");
            return false;
        }
        const size_t total = h.header_len + static_cast<size_t>(h.payload_len);
        if (g_rx_len < total) {
            return true;
        }
        const uint8_t* pl = g_rx + h.header_len;
        const size_t pn = static_cast<size_t>(h.payload_len);
        switch (h.opcode) {
            case ws::WsOpcode::kBinary:
                on_binary(pl, pn);
                break;
            case ws::WsOpcode::kPing:
                memcpy(payload(), pl, pn);
                send_frame(ws::WsOpcode::kPong, pn);
                break;
            case ws::WsOpcode::kClose: {
                const unsigned code = pn >= 2 ? (static_cast<unsigned>(pl[0]) << 8U) | pl[1] : 0;
                char why[48];
                snprintf(why, sizeof why, "closed by the relay (code %u)", code);
                drop(why);
                return false;
            }
            default:  // text "pong", pong frames
                break;
        }
        if (g_tls == nullptr) {
            return false;  // a handler dropped the connection
        }
        memmove(g_rx, g_rx + total, g_rx_len - total);
        g_rx_len -= total;
    }
}

void start_connect() {
    if (!parse_url(config().relay_url)) {
        logf("relay: bad URL; set one with 'relay wss://...'");
        g_st = St::kOff;
        return;
    }
    if (!key_ensure()) {
        drop("no device key");
        return;
    }
    if (g_cert_count < 0) {
        g_cert_count = g_certs.initCertStore(LittleFS, PSTR("/certs.idx"), PSTR("/certs.ar"));
        logf("relay: %d root certificates loaded", g_cert_count);
    }
    if (g_cert_count <= 0) {
        drop("no root certificates on the file system");
        return;
    }
    g_tls = new BearSSL::WiFiClientSecure();
    g_tls->setCertStore(&g_certs);
    g_tls->setSession(&g_session);
    g_tls->setTimeout(5000);
    const uint32_t t0 = millis();
    if (!g_tls->connect(g_host, g_port)) {
        char err[64] = "";
        const int code = g_tls->getLastSSLError(err, sizeof err);
        char why[112];
        snprintf(why, sizeof why, "TLS connect to %s failed (%d %s)", g_host, code, err);
        drop(why);
        return;
    }
    uint8_t raw[16];
    for (size_t i = 0; i < sizeof raw; i += 4) {
        const uint32_t r = ESP.random();
        memcpy(raw + i, &r, 4);
    }
    ws::base64_encode(raw, sizeof raw, g_ws_key, sizeof g_ws_key);
    char req[256];
    const int n =
        snprintf(req, sizeof req,
                 "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                 "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n"
                 "User-Agent: AIROX-R-Nano-Lite/" AIROXR_WEB_VERSION "\r\n\r\n",
                 g_path, g_host, g_ws_key);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof req ||
        g_tls->write(reinterpret_cast<const uint8_t*>(req), static_cast<size_t>(n)) !=
            static_cast<size_t>(n)) {
        drop("could not send the upgrade request");
        return;
    }
    logf("relay: TLS up in %u ms, upgrading", static_cast<unsigned>(millis() - t0));
    g_http_len = 0;
    g_http_total = 0;
    g_status_ok = false;
    g_accept_ok = false;
    g_rx_len = 0;
    g_deadline_ms = millis() + kHandshakeMs;
    g_st = St::kHandshake;
}

/// One complete header line of the upgrade response (without CRLF; long lines truncated).
/// Returns false if the handshake failed and the connection was dropped.
bool handshake_line(const char* line) {
    if (!g_status_ok) {
        if (strncmp(line, "HTTP/1.1 101", 12) != 0) {
            char why[64];
            snprintf(why, sizeof why, "upgrade refused: %.40s", line);
            drop(why);
            return false;
        }
        g_status_ok = true;
        return true;
    }
    if (line[0] == '\0') {  // end of headers
        if (!g_accept_ok) {
            drop("upgrade answer has a wrong Sec-WebSocket-Accept");
            return false;
        }
        g_st = St::kAuth;
        g_last_rx_ms = millis();
        g_deadline_ms = millis() + kHandshakeMs;
        return false;  // stop reading: what follows is WebSocket frames
    }
    static const char kName[] = "Sec-WebSocket-Accept:";
    if (strncasecmp(line, kName, sizeof kName - 1) == 0) {
        const char* v = line + sizeof kName - 1;
        while (*v == ' ') {
            ++v;
        }
        char accept[32];
        ws::ws_accept_for(g_ws_key, accept, sizeof accept);
        g_accept_ok = strcmp(v, accept) == 0;
    }
    return true;
}

void step_handshake() {
    while (g_tls->available() > 0) {
        const int c = g_tls->read();
        if (c < 0) {
            break;
        }
        if (++g_http_total > 8192) {
            drop("upgrade response too long");
            return;
        }
        if (c == '\n') {
            if (g_http_len > 0 && g_http[g_http_len - 1] == '\r') {
                --g_http_len;
            }
            g_http[g_http_len] = '\0';
            g_http_len = 0;
            if (!handshake_line(g_http)) {
                return;
            }
        } else if (g_http_len + 1 < sizeof g_http) {
            g_http[g_http_len++] = static_cast<char>(c);
        }
    }
    if (static_cast<int32_t>(millis() - g_deadline_ms) >= 0) {
        drop("upgrade timed out");
    }
}

}  // namespace

const char* relay_state() {
    return kStName[static_cast<int>(g_st)];
}
uint32_t relay_connects() {
    return g_connects;
}

void relay_task(void*) {
    const uint32_t now = millis();
    if (config().relay_url[0] == '\0' || in_setup_mode()) {
        if (g_st != St::kOff) {
            if (g_tls != nullptr) {
                g_tls->stop();
                delete g_tls;
                g_tls = nullptr;
            }
            g_st = St::kOff;
        }
        return;
    }
    switch (g_st) {
        case St::kOff:
            g_st = St::kWaitWifi;
            break;
        case St::kWaitWifi:
            if (wifi_connected()) {
                if (!g_ntp_started) {
                    configTime(0, 0, "time.cloudflare.com", "pool.ntp.org");
                    g_ntp_started = true;
                }
                g_st = St::kWaitTime;
            }
            break;
        case St::kWaitTime:
            if (time(nullptr) > kSaneTime) {
                logf("relay: clock set by NTP");
                g_next_ms = now;
                g_st = St::kBackoff;
            }
            break;
        case St::kBackoff:
            if (static_cast<int32_t>(now - g_next_ms) >= 0) {
                if (!wifi_connected()) {
                    g_st = St::kWaitWifi;
                } else {
                    start_connect();
                }
            }
            break;
        case St::kHandshake:
            step_handshake();
            break;
        case St::kAuth:
        case St::kReady:
            if (!g_tls->connected() && g_tls->available() == 0) {
                drop("connection lost");
                break;
            }
            if (!pump_frames()) {
                break;
            }
            // Fresh time: pump_frames() may have just set g_last_rx_ms after `now`.
            const uint32_t t = millis();
            if (g_st == St::kAuth && static_cast<int32_t>(t - g_deadline_ms) >= 0) {
                drop("authentication timed out");
            } else if (g_st == St::kReady) {
                if (static_cast<int32_t>(t - g_last_rx_ms) > static_cast<int32_t>(kSilentMs)) {
                    drop("relay went silent");
                } else if (static_cast<int32_t>(t - g_last_ping_ms) >=
                           static_cast<int32_t>(kPingEveryMs)) {
                    g_last_ping_ms = t;
                    memcpy(payload(), "ping", 4);
                    if (!send_frame(ws::WsOpcode::kText, 4)) {
                        drop("keep-alive failed");
                    }
                }
            }
            break;
    }
}

}  // namespace os

#else  // AIROXR_NANO_BUS: no relay in the bus build

#include "os.h"

namespace os {
const char* relay_state() {
    return "not in this build";
}
uint32_t relay_connects() {
    return 0;
}
void relay_task(void*) {}
}  // namespace os

#endif  // AIROXR_NANO_BUS
