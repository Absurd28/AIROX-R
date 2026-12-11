// SPDX-License-Identifier: Apache-2.0
#include <LittleFS.h>

#include "http_path.hpp"
#include "os.h"

namespace os {

namespace {
uint32_t g_version = 0;

bool open_variant(const char* fs_path, bool accept_gzip, SiteFile& out) {
    char gz[airoxr::web::kMaxPath + 20];
    snprintf(gz, sizeof gz, "%s.gz", fs_path);
    if (accept_gzip && LittleFS.exists(gz)) {
        out.file = LittleFS.open(gz, "r");
        out.gzip = true;
    } else if (LittleFS.exists(fs_path)) {
        out.file = LittleFS.open(fs_path, "r");
        out.gzip = false;
    }
    if (!out.file || out.file.isDirectory()) {
        return false;
    }
    out.size = static_cast<uint32_t>(out.file.size());
    out.type = airoxr::web::mime_type(fs_path);
    airoxr::web::make_etag(g_version, out.size, out.etag, sizeof out.etag);
    return true;
}
}  // namespace

bool site_init() {
    if (!LittleFS.begin()) {
        logf("site: LittleFS mount failed");
        return false;
    }
    File v = LittleFS.open("/site/.version", "r");
    if (v) {
        char buf[12] = {};
        v.readBytes(buf, sizeof buf - 1);
        g_version = static_cast<uint32_t>(strtoul(buf, nullptr, 16));
        v.close();
    }
    FSInfo info{};
    LittleFS.info(info);
    logf("site: version %08lx, %u of %u KB used", static_cast<unsigned long>(g_version),
         static_cast<unsigned>(info.usedBytes / 1024),
         static_cast<unsigned>(info.totalBytes / 1024));
    return LittleFS.exists("/site/index.html");
}

uint32_t site_version() {
    return g_version;
}

bool site_open(const char* path, bool accept_gzip, SiteFile& out) {
    char clean[airoxr::web::kMaxPath + 11];
    char fs_path[airoxr::web::kMaxPath + 20];
    if (airoxr::web::sanitize_path(path, clean, sizeof clean)) {
        snprintf(fs_path, sizeof fs_path, "/site%s", clean);
        if (open_variant(fs_path, accept_gzip, out)) {
            out.status = 200;
            return true;
        }
    }
    out.status = 404;
    return open_variant("/site/404.html", accept_gzip, out);
}

}  // namespace os
