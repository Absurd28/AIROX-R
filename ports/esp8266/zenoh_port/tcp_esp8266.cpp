// SPDX-License-Identifier: Apache-2.0
// zenoh-pico's TCP link for the ESP8266, over the Arduino core's WiFiClient.
// Client only (no listen/accept), IPv4 addresses only (no DNS).
//
// Reads never block: _z_tcp_read returns what has arrived, or SIZE_MAX when
// nothing has (zenoh-pico treats that as a timeout). _z_tcp_read_exact, used
// only while a session opens, waits up to kExactWaitMs for the rest of a
// message once its first byte is there, yielding to the SDK meanwhile, and
// fails at once if the router closed the connection.
//
// zenoh-pico's own reconnect task (Z_FEATURE_AUTO_RECONNECT) tries to reopen
// the session every second, and each try blocks the cooperative loop (the LAN
// site included) for up to the connect timeout. So _z_tcp_open backs off by
// itself: after a connection that never received a byte, the next real try
// waits 1 s, then 2, 4 ... up to kBackoffMaxMs; earlier tries fail at once.
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiClient.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>

extern "C" {
#include "zenoh-pico/link/transport/tcp.h"
#include "zenoh-pico/system/platform.h"
#include "zenoh-pico/utils/result.h"
}

namespace {

constexpr uint32_t kConnectTimeoutMs = 2000;  // a router that is off: fail fast
constexpr uint32_t kWriteTimeoutMs = 1000;
constexpr uint32_t kExactWaitMs = 3000;
constexpr uint32_t kBackoffMaxMs = 30000;

uint32_t g_backoff_ms = 0;  // 0: no failed try since bytes last arrived
uint32_t g_next_try_ms = 0;

bool closed(WiFiClient* c) {
    return !c->connected() && c->available() <= 0;
}

size_t read_some(WiFiClient* c, uint8_t* ptr, size_t len) {
    if (c == nullptr) {
        return SIZE_MAX;
    }
    const int avail = c->available();
    if (avail <= 0) {
        return SIZE_MAX;  // nothing yet, or closed: both look like a timeout
    }
    const size_t want = len < static_cast<size_t>(avail) ? len : static_cast<size_t>(avail);
    const int rb = c->read(ptr, want);
    if (rb <= 0) {
        return SIZE_MAX;
    }
    g_backoff_ms = 0;  // the router is answering
    return static_cast<size_t>(rb);
}

}  // namespace

extern "C" {

z_result_t _z_tcp_endpoint_init(_z_sys_net_endpoint_t* ep, const char* address, const char* port) {
    IPAddress ip;
    char* end = nullptr;
    const unsigned long p = std::strtoul(port, &end, 10);
    ep->_err = !ip.fromString(address) || !ip.isV4() || end == port || *end != '\0' || p < 1UL ||
               p > 65535UL;
    if (ep->_err) {
        return _Z_ERR_GENERIC;
    }
    ep->_iptcp._addr = static_cast<uint32_t>(ip);
    ep->_iptcp._port = static_cast<uint16_t>(p);
    return _Z_RES_OK;
}

void _z_tcp_endpoint_clear(_z_sys_net_endpoint_t* ep) {
    (void)ep;
}

z_result_t _z_tcp_open(_z_sys_net_socket_t* sock, const _z_sys_net_endpoint_t endpoint,
                       uint32_t tout) {
    (void)tout;  // the session's socket timeout (1 ms) is for reads
    sock->_tcp = nullptr;
    if (endpoint._err) {
        return _Z_ERR_GENERIC;
    }
    const uint32_t now = millis();
    if (g_backoff_ms != 0 && static_cast<int32_t>(now - g_next_try_ms) < 0) {
        return _Z_ERR_GENERIC;  // backing off: zenoh-pico retries in 1 s
    }
    // Counted as failed until the router sends a byte (read_some resets it).
    g_backoff_ms = g_backoff_ms == 0 ? 1000 : std::min(g_backoff_ms * 2, kBackoffMaxMs);
    g_next_try_ms = now + g_backoff_ms;
    WiFiClient* c = new (std::nothrow) WiFiClient();
    if (c == nullptr) {
        return _Z_ERR_SYSTEM_OUT_OF_MEMORY;
    }
    c->setTimeout(kConnectTimeoutMs);
    if (!c->connect(IPAddress(endpoint._iptcp._addr), endpoint._iptcp._port)) {
        delete c;
        return _Z_ERR_GENERIC;
    }
    c->setNoDelay(true);
    c->setTimeout(kWriteTimeoutMs);
    sock->_tcp = c;
    return _Z_RES_OK;
}

z_result_t _z_tcp_listen(_z_sys_net_socket_t* sock, const _z_sys_net_endpoint_t endpoint) {
    (void)sock;
    (void)endpoint;
    return _Z_ERR_GENERIC;
}

z_result_t _z_tcp_accept(const _z_sys_net_socket_t* sock_in, _z_sys_net_socket_t* sock_out) {
    (void)sock_in;
    (void)sock_out;
    return _Z_ERR_GENERIC;
}

void _z_tcp_close(_z_sys_net_socket_t* sock) {
    if (sock->_tcp != nullptr) {
        sock->_tcp->stop();
        delete sock->_tcp;
        sock->_tcp = nullptr;
    }
}

size_t _z_tcp_read(_z_sys_net_socket_t sock, uint8_t* ptr, size_t len) {
    return read_some(sock._tcp, ptr, len);
}

size_t _z_tcp_read_exact(_z_sys_net_socket_t sock, uint8_t* ptr, size_t len) {
    size_t n = read_some(sock._tcp, ptr, len);
    if (n == SIZE_MAX) {
        if (sock._tcp == nullptr || closed(sock._tcp)) {
            return 0;  // the router closed it: a read failure, not a timeout
        }
        delay(1);  // let Wi-Fi run (and feed the watchdog) between the caller's retries
        return SIZE_MAX;
    }
    const uint32_t start = millis();
    while (n < len) {
        if (closed(sock._tcp)) {
            break;
        }
        if (millis() - start > kExactWaitMs) {
            break;
        }
        const size_t rb = read_some(sock._tcp, ptr + n, len - n);
        if (rb == SIZE_MAX) {
            delay(1);
        } else {
            n += rb;
        }
    }
    return n;  // less than len: zenoh-pico reports the failure
}

size_t _z_tcp_write(_z_sys_net_socket_t sock, const uint8_t* ptr, size_t len) {
    if (sock._tcp == nullptr || !sock._tcp->connected()) {
        return SIZE_MAX;
    }
    const size_t wb = sock._tcp->write(ptr, len);
    return wb == 0 ? SIZE_MAX : wb;
}

}  // extern "C"
