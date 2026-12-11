// SPDX-License-Identifier: Apache-2.0
// A small serial shell (115200 baud) for status and maintenance.
#include <ESP8266WiFi.h>

#include "os.h"
#include "relay_proto.hpp"

namespace os {

namespace {

char g_line[160];
size_t g_len = 0;

void help() {
    Serial.print(
        F("commands:\n"
          "  status          health, memory, Wi-Fi and counters (JSON)\n"
          "  ps              scheduler tasks: runs, longest run, overruns\n"
          "  log             recent log lines\n"
          "  config          current settings (no secrets)\n"
          "  host <name>     set the mDNS name (restart to apply)\n"
          "  relay <url>     set the relay URL (wss://...), or 'relay off'\n"
          "  key             show this board's public key for the relay\n"
          "  sign <hex>      sign a 32-byte relay challenge (test)\n"
          "  bus             the AIROX-R bus: state, router, node, counters\n"
          "  bus <locator>   set the Zenoh router (tcp/<IPv4>:7447), or 'bus off'\n"
          "  bus key <hex>   set the operator's Ed25519 public key (64 hex digits)\n"
          "  setup           start the Wi-Fi setup access point, or show its password\n"
          "  drop            drop Wi-Fi for 5 s (recovery test)\n"
          "  reboot          restart the board\n"));
}

void cmd_ps() {
    airoxr::web::Scheduler& s = scheduler();
    Serial.printf("%-10s %8s %10s %9s %8s\n", "task", "period", "runs", "max_us", "overrun");
    for (size_t i = 0; i < s.size(); ++i) {
        const airoxr::web::TaskStats& t = s.stats(i);
        Serial.printf("%-10s %6lums %10lu %9lu %8lu\n", t.name,
                      static_cast<unsigned long>(t.period_ms), static_cast<unsigned long>(t.runs),
                      static_cast<unsigned long>(t.max_us), static_cast<unsigned long>(t.overruns));
    }
}

void cmd_config() {
    const Config& c = config();
    Serial.printf("host       %s\nrelay      %s\nota        %s\nkey        %s\nwifi       \"%s\"\n",
                  c.host, c.relay_url[0] != '\0' ? c.relay_url : "(off)",
                  c.ota_md5[0] != '\0' ? "password set" : "(off)",
                  c.key_valid != 0 ? "generated" : "(none yet)", WiFi.SSID().c_str());
}

void cmd_key() {
    const Config& c = config();
    if (c.key_valid == 0 && !key_ensure()) {
        Serial.println(F("key generation FAILED"));
        return;
    }
    Serial.print(F("public key (uncompressed P-256, hex): "));
    for (uint8_t b : c.key_pub) {
        Serial.printf("%02x", b);
    }
    Serial.println();
}

bool parse_hex(const char* hex, uint8_t* out, size_t n) {
    if (strlen(hex) != 2 * n) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        if (!isxdigit(static_cast<unsigned char>(hex[2 * i])) ||
            !isxdigit(static_cast<unsigned char>(hex[2 * i + 1]))) {
            return false;
        }
        char h[3] = {hex[2 * i], hex[2 * i + 1], '\0'};
        out[i] = static_cast<uint8_t>(strtoul(h, nullptr, 16));
    }
    return true;
}

void cmd_bus(char* arg) {
    BusConfig& b = bus_config();
    if (arg == nullptr || *arg == '\0') {
        bus_print_status(Serial);
        return;
    }
    if (strncmp(arg, "key ", 4) == 0) {
        const char* hex = arg + 4;
        if (strcmp(hex, "off") == 0) {
            b.key_valid = 0;
            memset(b.operator_key, 0, sizeof b.operator_key);
        } else if (parse_hex(hex, b.operator_key, sizeof b.operator_key)) {
            b.key_valid = 1;
        } else {
            Serial.println(F("bus key: give 64 hex digits (airoxr-token.py keygen), or 'off'"));
            return;
        }
    } else if (strcmp(arg, "off") == 0) {
        b.locator[0] = '\0';
    } else if (strncmp(arg, "tcp/", 4) == 0 && strlen(arg) < sizeof b.locator &&
               strchr(arg + 4, ':') != nullptr) {
        strcpy(b.locator, arg);
    } else {
        Serial.println(
            F("bus: give tcp/<IPv4>:<port> (under 48 characters), 'off' or 'key <hex>'"));
        return;
    }
    Serial.println(bus_config_save() ? F("saved; restart to apply") : F("save FAILED"));
}

void run(char* line) {
    char* arg = strchr(line, ' ');
    if (arg != nullptr) {
        *arg++ = '\0';
        while (*arg == ' ') {
            ++arg;
        }
    }
    if (strcmp(line, "help") == 0) {
        help();
    } else if (strcmp(line, "status") == 0) {
        char json[640];
        status_json(json, sizeof json, true);
        Serial.println(json);
    } else if (strcmp(line, "ps") == 0) {
        cmd_ps();
    } else if (strcmp(line, "log") == 0) {
        log_dump(Serial);
    } else if (strcmp(line, "config") == 0) {
        cmd_config();
    } else if (strcmp(line, "host") == 0 && arg != nullptr && *arg != '\0') {
        const size_t n = strlen(arg);
        bool ok = n < sizeof config().host;
        for (size_t i = 0; ok && i < n; ++i) {
            ok = isalnum(static_cast<unsigned char>(arg[i])) || arg[i] == '-';
        }
        if (!ok) {
            Serial.println(F("host: letters, digits and '-', at most 31"));
            return;
        }
        strcpy(config().host, arg);
        Serial.println(config_save() ? F("saved; restart to apply") : F("save FAILED"));
#ifdef AIROXR_NANO_BUS
    } else if (strcmp(line, "relay") == 0) {
        Serial.println(F("relay: not in the bus build; flash the web build for the relay"));
#else
    } else if (strcmp(line, "relay") == 0 && arg != nullptr && *arg != '\0') {
        if (strcmp(arg, "off") == 0) {
            config().relay_url[0] = '\0';
        } else if (strncmp(arg, "wss://", 6) == 0 && strlen(arg) < sizeof config().relay_url) {
            strcpy(config().relay_url, arg);
        } else {
            Serial.println(F("relay: give a wss:// URL (under 112 characters) or 'off'"));
            return;
        }
        Serial.println(config_save() ? F("saved; the relay client picks it up now")
                                     : F("save FAILED"));
#endif
    } else if (strcmp(line, "key") == 0) {
        cmd_key();
    } else if (strcmp(line, "sign") == 0 && arg != nullptr && strlen(arg) == 64) {
        // Test hook: sign a relay challenge nonce (64 hex digits) exactly as the
        // relay client does, so the relay's verifier can be checked offline.
        uint8_t msg[airoxr::relay::kSignedSize];
        uint8_t nonce[airoxr::relay::kNonceSize];
        for (size_t i = 0; i < sizeof nonce; ++i) {
            char h[3] = {arg[2 * i], arg[2 * i + 1], '\0'};
            nonce[i] = static_cast<uint8_t>(strtoul(h, nullptr, 16));
        }
        airoxr::relay::signed_message(nonce, msg);
        uint8_t sig[64];
        if (!key_ensure() || !key_sign(msg, sizeof msg, sig)) {
            Serial.println(F("sign FAILED"));
            return;
        }
        Serial.print(F("signature: "));
        for (uint8_t b : sig) {
            Serial.printf("%02x", b);
        }
        Serial.println();
    } else if (strcmp(line, "bus") == 0) {
        cmd_bus(arg);
    } else if (strcmp(line, "setup") == 0) {
        enter_setup_mode("asked on the serial shell");
    } else if (strcmp(line, "drop") == 0) {
        wifi_drop_for_test();
    } else if (strcmp(line, "reboot") == 0) {
        restart("asked on the serial shell");
    } else if (line[0] != '\0') {
        Serial.printf("unknown command '%s'; type help\n", line);
    }
}

}  // namespace

void shell_task(void*) {
    while (Serial.available() > 0) {
        const int c = Serial.read();
        if (c == '\r' || c == '\n') {
            if (g_len > 0 || c == '\r') {
                Serial.println();
                g_line[g_len] = '\0';
                run(g_line);
                g_len = 0;
                Serial.print(F("airoxr> "));
            }
        } else if (c == 8 || c == 127) {
            if (g_len > 0) {
                --g_len;
                Serial.print(F("\b \b"));
            }
        } else if (c >= 32 && c < 127 && g_len + 1 < sizeof g_line) {
            g_line[g_len++] = static_cast<char>(c);
            Serial.write(static_cast<char>(c));
        }
    }
}

}  // namespace os
