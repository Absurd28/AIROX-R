// SPDX-License-Identifier: Apache-2.0
// zenoh-pico's system functions for the ESP8266: random numbers from the
// hardware generator, the heap, sleeps, clocks, and the socket helpers a
// single-threaded TCP client needs. See zenoh_esp8266_platform.h.
#include <Arduino.h>
#include <sys/time.h>

#include <cstdio>
#include <cstring>
#include <ctime>

extern "C" {
#include "zenoh-pico/system/platform.h"
#include "zenoh-pico/utils/result.h"

// ---- random -------------------------------------------------------------------
// The ESP8266's hardware random number generator (ESP.random reads RANDOM_REG32).
void z_random_fill(void* buf, size_t len) {
    ESP.random(static_cast<uint8_t*>(buf), len);
}
uint8_t z_random_u8(void) {
    uint8_t v = 0;
    z_random_fill(&v, sizeof v);
    return v;
}
uint16_t z_random_u16(void) {
    uint16_t v = 0;
    z_random_fill(&v, sizeof v);
    return v;
}
uint32_t z_random_u32(void) {
    return ESP.random();
}
uint64_t z_random_u64(void) {
    uint64_t v = 0;
    z_random_fill(&v, sizeof v);
    return v;
}

// ---- memory -------------------------------------------------------------------
void* z_malloc(size_t size) {
    return malloc(size);
}
void* z_realloc(void* ptr, size_t size) {
    return realloc(ptr, size);
}
void z_free(void* ptr) {
    free(ptr);
}

// ---- sleep ------------------------------------------------------------------------
// delay() lets the SDK run Wi-Fi meanwhile; a single-threaded session only
// sleeps while it opens (handshake retries), never in zp_spin_once's fast path.
z_result_t z_sleep_us(size_t time) {
    if (time >= 1000) {
        delay(time / 1000);
        time %= 1000;
    }
    delayMicroseconds(static_cast<unsigned int>(time));
    return _Z_RES_OK;
}
z_result_t z_sleep_ms(size_t time) {
    delay(time);
    return _Z_RES_OK;
}
z_result_t z_sleep_s(size_t time) {
    for (size_t i = 0; i < time; ++i) {
        delay(1000);
    }
    return _Z_RES_OK;
}

// ---- monotonic clock ------------------------------------------------------------------
z_clock_t z_clock_now(void) {
    z_clock_t now;
    now.us = micros64();
    return now;
}
static unsigned long since_us(const z_clock_t* instant, const z_clock_t* epoch) {
    return instant->us > epoch->us ? static_cast<unsigned long>(instant->us - epoch->us) : 0UL;
}
unsigned long zp_clock_elapsed_us_since(z_clock_t* instant, z_clock_t* epoch) {
    return since_us(instant, epoch);
}
unsigned long zp_clock_elapsed_ms_since(z_clock_t* instant, z_clock_t* epoch) {
    return since_us(instant, epoch) / 1000UL;
}
unsigned long zp_clock_elapsed_s_since(z_clock_t* instant, z_clock_t* epoch) {
    return since_us(instant, epoch) / 1000000UL;
}
unsigned long z_clock_elapsed_us(z_clock_t* time) {
    z_clock_t now = z_clock_now();
    return since_us(&now, time);
}
unsigned long z_clock_elapsed_ms(z_clock_t* time) {
    return z_clock_elapsed_us(time) / 1000UL;
}
unsigned long z_clock_elapsed_s(z_clock_t* time) {
    return z_clock_elapsed_us(time) / 1000000UL;
}
void z_clock_advance_us(z_clock_t* clock, unsigned long duration) {
    clock->us += duration;
}
void z_clock_advance_ms(z_clock_t* clock, unsigned long duration) {
    clock->us += 1000ULL * duration;
}
void z_clock_advance_s(z_clock_t* clock, unsigned long duration) {
    clock->us += 1000000ULL * duration;
}

// ---- wall clock (set by SNTP in the firmware) ---------------------------------------------
z_time_t z_time_now(void) {
    z_time_t now;
    gettimeofday(&now, nullptr);
    return now;
}
const char* z_time_now_as_str(char* const buf, unsigned long buflen) {
    z_time_t tv = z_time_now();
    std::snprintf(buf, buflen, "%lld.%06ld", static_cast<long long>(tv.tv_sec),
                  static_cast<long>(tv.tv_usec));
    return buf;
}
static unsigned long time_elapsed_us(const z_time_t* time) {
    z_time_t now = z_time_now();
    const long long us = (static_cast<long long>(now.tv_sec) - time->tv_sec) * 1000000LL +
                         (now.tv_usec - time->tv_usec);
    return us > 0 ? static_cast<unsigned long>(us) : 0UL;
}
unsigned long z_time_elapsed_us(z_time_t* time) {
    return time_elapsed_us(time);
}
unsigned long z_time_elapsed_ms(z_time_t* time) {
    return time_elapsed_us(time) / 1000UL;
}
unsigned long z_time_elapsed_s(z_time_t* time) {
    return time_elapsed_us(time) / 1000000UL;
}
z_result_t _z_get_time_since_epoch(_z_time_since_epoch* t) {
    z_time_t now = z_time_now();
    t->secs = static_cast<uint32_t>(now.tv_sec);
    t->nanos = static_cast<uint32_t>(now.tv_usec) * 1000U;
    return _Z_RES_OK;
}

// ---- sockets ----------------------------------------------------------------------------
// WiFiClient reads never block (they return what has arrived), which is what
// a single-threaded client needs; there is nothing to switch.
z_result_t _z_socket_set_blocking(const _z_sys_net_socket_t* sock, bool blocking) {
    (void)sock;
    (void)blocking;
    return _Z_RES_OK;
}
void _z_socket_close(_z_sys_net_socket_t* sock) {
    (void)sock;
}

// _z_ip_port_to_endpoint is zenoh-pico's own (link/transport/common/address.c).

}  // extern "C"
