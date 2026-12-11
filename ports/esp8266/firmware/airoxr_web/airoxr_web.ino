// SPDX-License-Identifier: Apache-2.0
// AIROX-R Nano-lite web server for the ESP8266.
//
// The "OS" is a service layer on Espressif's Arduino core (no new kernel, no
// drivers): a cooperative scheduler, log, config store, health policy, serial
// shell, Wi-Fi with a setup portal, the LAN web server, the Cloudflare relay
// client with its device key, and OTA updates. See ports/esp8266/README.md.
#include <ESP8266WiFi.h>
#include <coredecls.h>
#include <user_interface.h>

#include "health_policy.hpp"
#include "os.h"

namespace os {

namespace {
Stats g_stats;
airoxr::web::Scheduler g_sched([]() -> uint32_t { return micros(); }, 50000);
airoxr::web::HeapPolicy g_heap(4096, 60000);
}  // namespace

Stats& stats() { return g_stats; }
airoxr::web::Scheduler& scheduler() { return g_sched; }

void restart(const char* why) {
    logf("restart: %s", why);
    Serial.flush();
    note_planned_restart();
    delay(100);
    ESP.restart();
}

void status_json(char* out, size_t cap, bool detailed) {
    const BootInfo& b = boot_info();
    int n = snprintf(out, cap,
                     "{\"name\":\"AIROX-R Nano-lite\",\"version\":\"" AIROXR_WEB_VERSION
                     "\",\"build\":\"" AIROXR_WEB_BUILD "\",\"board\":\"ESP8266\",\"uptime_s\":%lu,\"requests\":%lu,"
                     "\"free_heap\":%lu,\"site\":\"%08lx\",\"boots\":%lu,\"bus\":\"%s\","
                     "\"bus_published\":%lu",
                     millis() / 1000UL,
                     static_cast<unsigned long>(g_stats.lan_requests + g_stats.relay_requests),
                     static_cast<unsigned long>(ESP.getFreeHeap()),
                     static_cast<unsigned long>(site_version()), static_cast<unsigned long>(b.boots),
                     bus_state(), static_cast<unsigned long>(bus_published()));
    if (detailed && n > 0 && static_cast<size_t>(n) < cap) {
        n += snprintf(out + n, cap - static_cast<size_t>(n),
                      ",\"lan_requests\":%lu,\"relay_requests\":%lu,\"not_modified\":%lu,"
                      "\"not_found\":%lu,\"min_free_heap\":%lu,\"max_block\":%lu,\"frag_pct\":%u,"
                      "\"crashes\":%lu,\"planned_restarts\":%lu,\"reset_reason\":\"%s\","
                      "\"wifi\":\"%s\",\"ip\":\"%s\",\"rssi\":%d,\"wifi_reconnects\":%lu,"
                      "\"setup_mode\":%s,\"core\":\"%s\",\"relay\":\"%s\",\"relay_connects\":%lu",
                      static_cast<unsigned long>(g_stats.lan_requests),
                      static_cast<unsigned long>(g_stats.relay_requests),
                      static_cast<unsigned long>(g_stats.not_modified),
                      static_cast<unsigned long>(g_stats.not_found),
                      static_cast<unsigned long>(std::min<uint32_t>(g_stats.min_free_heap, ESP.getFreeHeap())),
                      static_cast<unsigned long>(ESP.getMaxFreeBlockSize()),
                      static_cast<unsigned>(ESP.getHeapFragmentation()),
                      static_cast<unsigned long>(b.crashes), static_cast<unsigned long>(b.planned),
                      ESP.getResetReason().c_str(), wifi_connected() ? "connected" : "down",
                      WiFi.localIP().toString().c_str(),
                      wifi_connected() ? static_cast<int>(WiFi.RSSI()) : 0,
                      static_cast<unsigned long>(g_stats.wifi_reconnects),
                      in_setup_mode() ? "true" : "false", ESP.getCoreVersion().c_str(),
                      relay_state(), static_cast<unsigned long>(relay_connects()));
    }
    if (n > 0 && static_cast<size_t>(n) + 2 <= cap) {
        out[n] = '}';
        out[n + 1] = '\0';
    }
}

namespace {

void health_task(void*) {
    const uint32_t heap = ESP.getFreeHeap();
    if (heap < g_stats.min_free_heap) {
        g_stats.min_free_heap = heap;
    }
    if (g_heap.sample(millis(), ESP.getMaxFreeBlockSize())) {
        restart("largest free heap block under 4 KB for 60 s");
    }
#ifndef AIROXR_NANO_BUS  // the bus build gives GPIO2 to /nano/led (bus.cpp)
    if (wifi_connected()) {  // short heartbeat blink: the board is alive and online
        digitalWrite(2, LOW);
        delay(15);
        digitalWrite(2, HIGH);
    }
#endif
}

void on_overrun(const char* name, uint32_t us) {
    logf("sched: task %s ran %lu ms (budget 50 ms)", name, static_cast<unsigned long>(us / 1000U));
}

}  // namespace

}  // namespace os

void setup() {
#ifdef AIROXR_NANO_BUS
    // The loop stack goes in RAM with CONT_STACKSIZE (6 KB, from build.sh),
    // not in the system stack area, where it would be 4 KB.
    disable_extra4k_at_link_time();
#endif
    Serial.begin(115200);
    delay(50);
    Serial.println();
    os::log_init();
    const os::BootInfo& b = os::boot_info();
    os::logf("AIROX-R Nano-lite " AIROXR_WEB_VERSION " (" AIROXR_WEB_BUILD ") on ESP8266 %08x: boot %lu, reset reason %s",
             ESP.getChipId(), static_cast<unsigned long>(b.boots), ESP.getResetReason().c_str());
    if (!os::config_load()) {
        os::logf("config: none stored yet, using defaults");
    }
    if (!os::site_init()) {
        os::logf("site: /site/index.html missing; flash the file system image");
    }
    os::net_init();

    airoxr::web::Scheduler& s = os::scheduler();
    s.on_overrun(os::on_overrun);
    s.add("net", 0, os::net_task, nullptr);
    s.add("shell", 0, os::shell_task, nullptr);
    s.add("button", 100, os::button_task, nullptr);
    s.add("wifi", 1000, os::wifi_task, nullptr);
#ifdef AIROXR_NANO_BUS
    s.add("bus", 0, os::bus_task, nullptr);
#else
    s.add("relay", 0, os::relay_task, nullptr);
#endif
    s.add("health", 5000, os::health_task, nullptr);
    Serial.print(F("type 'help' for commands\nairoxr> "));
}

void loop() {
    os::scheduler().run_due(millis());
    // Returning from loop() lets the SDK run Wi-Fi and TCP/IP.
}
