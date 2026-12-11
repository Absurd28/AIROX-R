// SPDX-License-Identifier: Apache-2.0
// AIROX-R Nano-lite for the ESP8266: the service layer ("OS") on top of
// Espressif's Arduino core. Shared declarations for the firmware modules.
#pragma once

#include <Arduino.h>
#include <FS.h>

#include "sched.hpp"

#define AIROXR_WEB_VERSION "0.2.0"
// Two builds from one source: "web" (LAN site and the public relay) and "bus"
// (LAN site and the AIROX-R bus; scripts/build.sh --bus). See decision 0006.
#ifdef AIROXR_NANO_BUS
#define AIROXR_WEB_BUILD "bus"
#else
#define AIROXR_WEB_BUILD "web"
#endif

namespace os {

// ---- log (os_log.cpp) -------------------------------------------------------
// A RAM ring of recent lines, also printed on serial. Boot and crash counters
// survive restarts in RTC memory.
void log_init();
void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void log_dump(Print& out);
struct BootInfo {
    uint32_t boots;
    uint32_t crashes;  ///< resets by exception or watchdog
    uint32_t planned;  ///< restarts the OS asked for (health policy, setup, reboot)
    int reason;        ///< rst_info reason of this boot
};
const BootInfo& boot_info();
void note_planned_restart();  ///< call right before ESP.restart()

// ---- config (os_config.cpp) -------------------------------------------------
// Kept in the 4 KB EEPROM sector, so reflashing firmware or site keeps it.
// Wi-Fi credentials are kept by Espressif's SDK, not here.
struct Config {
    char host[32];        ///< mDNS name, e.g. "aryan-portfolio"
    char relay_url[112];  ///< wss://host/path, empty = relay off
    char ota_md5[33];     ///< MD5 (hex) of the OTA password, empty = OTA off
    uint8_t key_valid;
    uint8_t key_priv[32];  ///< ECDSA P-256 private key (never leaves the board)
    uint8_t key_pub[65];   ///< uncompressed public key
};
bool config_load();  ///< false: defaults were set (blank or corrupt sector)
bool config_save();
Config& config();
/// The bus settings: a second record in the same sector, so boards that
/// already have a Config keep it unchanged.
struct BusConfig {
    char locator[48];  ///< "tcp/<IPv4>:7447", empty = bus off
    uint8_t key_valid;
    uint8_t operator_key[32];  ///< Ed25519 public key that signs arming tokens
};
BusConfig& bus_config();
bool bus_config_save();

// ---- site (site.cpp) ---------------------------------------------------------
// Files under /site on LittleFS. Each text file also has a .gz twin.
struct SiteFile {
    File file;
    int status = 0;  ///< 200 or 404
    bool gzip = false;
    uint32_t size = 0;
    const char* type = "";
    char etag[32] = {};
};
bool site_init();  ///< mounts LittleFS, reads /site/.version
uint32_t site_version();
/// Open the file for a request path, or the 404 page. false only when even
/// the 404 page is missing (empty file system).
bool site_open(const char* path, bool accept_gzip, SiteFile& out);

// ---- network (net.cpp) -------------------------------------------------------
void net_init();
void net_task(void*);     ///< every pass: HTTP, DNS (setup), mDNS
void wifi_task(void*);    ///< every second: reconnect with backoff
void button_task(void*);  ///< FLASH held 3 s: setup mode
void enter_setup_mode(const char* why);
bool in_setup_mode();
bool wifi_connected();
void wifi_drop_for_test();

// ---- device key (device_key.cpp) --------------------------------------------
bool key_ensure();  ///< generate and save the ECDSA P-256 key if there is none
bool key_sign(const uint8_t* msg, size_t n, uint8_t sig[64]);  ///< raw r||s over SHA-256(msg)

// ---- relay client (relay.cpp) -------------------------------------------------
void relay_task(void*);  ///< every pass: connect, authenticate, serve the relay
const char* relay_state();
uint32_t relay_connects();

// ---- bus (bus.cpp) --------------------------------------------------------------
void bus_task(void*);  ///< every pass: open the Zenoh session, run Core's tasks
const char* bus_state();
uint32_t bus_published();  ///< /diagnostics messages sent
void bus_print_status(Print& out);

// ---- shell (shell.cpp) -------------------------------------------------------
void shell_task(void*);

// ---- health and stats (airoxr_web.ino) --------------------------------------
struct Stats {
    uint32_t lan_requests = 0;
    uint32_t relay_requests = 0;
    uint32_t not_modified = 0;
    uint32_t not_found = 0;
    uint32_t wifi_reconnects = 0;
    uint32_t min_free_heap = 0xFFFFFFFFU;
};
Stats& stats();
airoxr::web::Scheduler& scheduler();
void status_json(char* out, size_t cap, bool detailed);
void restart(const char* why);

}  // namespace os
