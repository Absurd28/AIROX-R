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

// The bus record follows at 1024. Every begin() covers both records, because
// commit() rewrites the whole area it was given.
struct StoredBus {
    uint32_t magic;
    uint16_t size;
    uint16_t reserved;
    BusConfig cfg;
    uint32_t crc;
};
constexpr uint32_t kBusMagic = 0x41584231U;  // "AXB1"
constexpr size_t kBusOffset = 1024;
constexpr size_t kEepromSize = kBusOffset + sizeof(StoredBus);
static_assert(kEepromSize <= 4096, "the EEPROM sector is 4 KB");

Config g_cfg;
BusConfig g_bus;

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
    EEPROM.begin(kEepromSize);
    Stored s;
    EEPROM.get(0, s);
    StoredBus b;
    EEPROM.get(kBusOffset, b);
    EEPROM.end();
    if (b.magic == kBusMagic && b.size == sizeof(StoredBus) &&
        b.crc == crc32(reinterpret_cast<const uint8_t*>(&b.cfg), sizeof b.cfg)) {
        g_bus = b.cfg;
        g_bus.locator[sizeof g_bus.locator - 1] = '\0';
    } else {
        memset(&g_bus, 0, sizeof g_bus);
    }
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
    StoredBus b;
    memset(&b, 0, sizeof b);
    b.magic = kBusMagic;
    b.size = sizeof(StoredBus);
    b.cfg = g_bus;
    b.crc = crc32(reinterpret_cast<const uint8_t*>(&b.cfg), sizeof b.cfg);
    EEPROM.begin(kEepromSize);
    EEPROM.put(0, s);
    EEPROM.put(kBusOffset, b);
    const bool ok = EEPROM.commit();
    EEPROM.end();
    // Read back before saying it worked.
    Config saved = g_cfg;
    BusConfig saved_bus = g_bus;
    return ok && config_load() && memcmp(&saved, &g_cfg, sizeof saved) == 0 &&
           memcmp(&saved_bus, &g_bus, sizeof saved_bus) == 0;
}

BusConfig& bus_config() {
    return g_bus;
}

bool bus_config_save() {
    return config_save();  // one commit writes both records
}

}  // namespace os
