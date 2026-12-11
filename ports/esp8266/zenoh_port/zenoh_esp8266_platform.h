// SPDX-License-Identifier: Apache-2.0
// zenoh-pico's platform types for the ESP8266 (Espressif's Arduino core 3.1.2).
// zenoh-pico 1.10.2 has no ESP8266 platform; it includes this header through
// its ZP_SYSTEM_PLATFORM_HEADER hook (ports/esp8266/scripts/build.sh adds the
// define to the generated config.h). Single-threaded only: the firmware calls
// zp_spin_once() from its cooperative scheduler. TCP client only, over the
// core's WiFiClient (the core has no BSD sockets).
#ifndef AIROXR_ZENOH_ESP8266_PLATFORM_H
#define AIROXR_ZENOH_ESP8266_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/time.h>

#include "zenoh-pico/config.h"

#if Z_FEATURE_MULTI_THREAD == 1
#error "The ESP8266 port is single-threaded: build zenoh-pico with Z_FEATURE_MULTI_THREAD=0"
#endif
#if Z_FEATURE_LINK_UDP_MULTICAST == 1 || Z_FEATURE_LINK_UDP_UNICAST == 1 || Z_FEATURE_SCOUTING == 1
#error "The ESP8266 port has TCP only: build zenoh-pico without UDP and scouting"
#endif
#if Z_FEATURE_LINK_TLS == 1 || Z_FEATURE_LINK_WS == 1 || Z_FEATURE_LINK_SERIAL == 1 || \
    Z_FEATURE_LINK_BLUETOOTH == 1 || Z_FEATURE_RAWETH_TRANSPORT == 1 ||                \
    Z_FEATURE_UNICAST_PEER == 1
#error "The ESP8266 port has TCP client links only"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/// Monotonic time in microseconds since boot (the core's micros64()).
typedef struct {
    uint64_t us;
} z_clock_t;
typedef struct timeval z_time_t;

/// A connected TCP client; a pointer so the type can cross from C to C++.
typedef struct WiFiClient WiFiClient;
typedef struct {
    WiFiClient* _tcp;
} _z_sys_net_socket_t;

typedef struct {
    uint32_t _addr;  ///< IPv4 address, as the core's IPAddress stores it
    uint16_t _port;
} __z_net_iptcp_addr_t;

typedef struct {
    __z_net_iptcp_addr_t _iptcp;
    bool _err;
} _z_sys_net_endpoint_t;

#ifdef __cplusplus
}
#endif

#endif  // AIROXR_ZENOH_ESP8266_PLATFORM_H
