// SPDX-License-Identifier: Apache-2.0
#include <EEPROM.h>

#include "os.h"

namespace os {

namespace {

struct Stored {
    uint32_t magic;
    uint16_t layout;
    uint16_t size;
    Config cfg;
    uint32_t crc;
};
constexpr uint32_t kMagic = 0x41584331U;  // "AXC1"
constexpr uint16_t kLayout = 1;
static_assert(sizeof(Stored) <= 1024, "config must fit the EEPROM area we reserve");

Config g_cfg;

uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xFFFFFFFFU;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) {
            c = (c >> 1U) ^ (0xEDB88320U & (0U - (c & 1U)));
        }
    }
    return ~c;
}

void defaults() {
    memset(&g_cfg, 0, sizeof g_cfg);
    strncpy(g_cfg.host, "aryan-portfolio", sizeof g_cfg.host - 1);
}

}  // namespace

Config& config() {
    return g_cfg;
}

bool config_load() {
    EEPROM.begin(sizeof(Stored));
    Stored s;
    EEPROM.get(0, s);
    EEPROM.end();
    const bool ok = s.magic == kMagic && s.layout == kLayout && s.size == sizeof(Stored) &&
                    s.crc == crc32(reinterpret_cast<const uint8_t*>(&s.cfg), sizeof s.cfg);
    if (ok) {
        g_cfg = s.cfg;
        // Strings must be terminated even if a future layout forgot it.
        g_cfg.host[sizeof g_cfg.host - 1] = '\0';
        g_cfg.relay_url[sizeof g_cfg.relay_url - 1] = '\0';
        g_cfg.ota_md5[sizeof g_cfg.ota_md5 - 1] = '\0';
        if (g_cfg.host[0] == '\0') {
            strncpy(g_cfg.host, "aryan-portfolio", sizeof g_cfg.host - 1);
        }
    } else {
        defaults();
    }
    return ok;
}

bool config_save() {
    Stored s;
    memset(&s, 0, sizeof s);
    s.magic = kMagic;
    s.layout = kLayout;
    s.size = sizeof(Stored);
    s.cfg = g_cfg;
    s.crc = crc32(reinterpret_cast<const uint8_t*>(&s.cfg), sizeof s.cfg);
    EEPROM.begin(sizeof(Stored));
    EEPROM.put(0, s);
    const bool ok = EEPROM.commit();
    EEPROM.end();
    // Read back before saying it worked.
    Config saved = g_cfg;
    return ok && config_load() && memcmp(&saved, &g_cfg, sizeof saved) == 0;
}

}  // namespace os
