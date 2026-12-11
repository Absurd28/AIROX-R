// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>
#include <user_interface.h>

#include "os.h"

namespace os {

namespace {

constexpr size_t kLines = 24;
constexpr size_t kLineLen = 88;
char g_ring[kLines][kLineLen];
size_t g_next = 0;
size_t g_count = 0;

// RTC user memory survives a reset (not a power cut). Offset 0 is ours.
struct RtcState {
    uint32_t magic;
    uint32_t boots;
    uint32_t crashes;
    uint32_t planned;
    uint32_t planned_flag;  ///< set right before a planned restart
};
constexpr uint32_t kMagic = 0x41585231U;  // "AXR1"
BootInfo g_boot{};

}  // namespace

void log_init() {
    RtcState s{};
    if (!ESP.rtcUserMemoryRead(0, reinterpret_cast<uint32_t*>(&s), sizeof s) || s.magic != kMagic) {
        s = RtcState{};
        s.magic = kMagic;
    }
    const rst_info* ri = ESP.getResetInfoPtr();
    const int reason = (ri != nullptr) ? static_cast<int>(ri->reason) : -1;
    ++s.boots;
    const bool crash =
        reason == REASON_WDT_RST || reason == REASON_EXCEPTION_RST || reason == REASON_SOFT_WDT_RST;
    if (crash) {
        ++s.crashes;
    }
    if (reason == REASON_SOFT_RESTART && s.planned_flag != 0) {
        ++s.planned;
    }
    s.planned_flag = 0;
    ESP.rtcUserMemoryWrite(0, reinterpret_cast<uint32_t*>(&s), sizeof s);
    g_boot = BootInfo{s.boots, s.crashes, s.planned, reason};
}

const BootInfo& boot_info() {
    return g_boot;
}

void note_planned_restart() {
    RtcState s{};
    if (ESP.rtcUserMemoryRead(0, reinterpret_cast<uint32_t*>(&s), sizeof s) && s.magic == kMagic) {
        s.planned_flag = 1;
        ESP.rtcUserMemoryWrite(0, reinterpret_cast<uint32_t*>(&s), sizeof s);
    }
}

void logf(const char* fmt, ...) {
    // Serial gets the whole line; the RAM ring keeps the first kLineLen - 1 characters.
    char full[192];
    const unsigned long ms = millis();
    int n = snprintf(full, sizeof full, "%6lu.%03lu ", ms / 1000UL, ms % 1000UL);
    if (n < 0) {
        n = 0;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(full + n, sizeof full - static_cast<size_t>(n), fmt, ap);
    va_end(ap);
    Serial.println(full);
    strncpy(g_ring[g_next], full, kLineLen - 1);
    g_ring[g_next][kLineLen - 1] = '\0';
    g_next = (g_next + 1) % kLines;
    if (g_count < kLines) {
        ++g_count;
    }
}

void log_dump(Print& out) {
    const size_t first = (g_next + kLines - g_count) % kLines;
    for (size_t i = 0; i < g_count; ++i) {
        out.println(g_ring[(first + i) % kLines]);
    }
}

}  // namespace os
