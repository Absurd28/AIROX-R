// SPDX-License-Identifier: Apache-2.0
#include "http_path.hpp"

#include <cstdio>
#include <cstring>

namespace airoxr::web {

namespace {

bool allowed(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
           c == '_' || c == '/' || c == '-';
}

bool ends_with(const char* s, const char* suffix) noexcept {
    const std::size_t n = std::strlen(s);
    const std::size_t m = std::strlen(suffix);
    return n >= m && std::strcmp(s + n - m, suffix) == 0;
}

}  // namespace

bool sanitize_path(const char* in, char* out, std::size_t out_size) noexcept {
    if (out == nullptr || out_size == 0) {
        return false;
    }
    out[0] = '\0';
    if (in == nullptr || in[0] != '/') {
        return false;
    }
    const std::size_t n = std::strlen(in);
    if (n > kMaxPath) {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (!allowed(in[i])) {
            return false;
        }
        if (in[i] == '/' && i + 1 < n && (in[i + 1] == '/' || in[i + 1] == '.')) {
            return false;  // "//", "/..", "/.hidden"
        }
    }
    if (std::strstr(in, "..") != nullptr) {
        return false;
    }
    const char* index = (in[n - 1] == '/') ? "index.html" : "";
    if (n + std::strlen(index) + 1 > out_size) {
        return false;
    }
    std::memcpy(out, in, n);
    std::strcpy(out + n, index);
    return true;
}

const char* mime_type(const char* path) noexcept {
    struct Entry {
        const char* ext;
        const char* type;
    };
    static const Entry kTypes[] = {
        {".html", "text/html; charset=utf-8"},
        {".css", "text/css; charset=utf-8"},
        {".js", "text/javascript; charset=utf-8"},
        {".json", "application/json"},
        {".svg", "image/svg+xml"},
        {".png", "image/png"},
        {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"},
        {".webp", "image/webp"},
        {".ico", "image/x-icon"},
        {".txt", "text/plain; charset=utf-8"},
        {".xml", "application/xml"},
        {".woff2", "font/woff2"},
    };
    if (path != nullptr) {
        for (const Entry& e : kTypes) {
            if (ends_with(path, e.ext)) {
                return e.type;
            }
        }
    }
    return "application/octet-stream";
}

void make_etag(std::uint32_t site_version, std::uint32_t size, char* out,
               std::size_t out_size) noexcept {
    if (out == nullptr || out_size == 0) {
        return;
    }
    std::snprintf(out, out_size, "\"%08lx-%lx\"", static_cast<unsigned long>(site_version),
                  static_cast<unsigned long>(size));
}

bool etag_matches(const char* if_none_match, const char* etag) noexcept {
    if (if_none_match == nullptr || etag == nullptr || if_none_match[0] == '\0') {
        return false;
    }
    if (std::strcmp(if_none_match, "*") == 0) {
        return true;
    }
    // A list such as "a", W/"b": match any entry, ignoring a weak prefix.
    const std::size_t elen = std::strlen(etag);
    const char* p = if_none_match;
    while (*p != '\0') {
        while (*p == ' ' || *p == ',') {
            ++p;
        }
        if (p[0] == 'W' && p[1] == '/') {
            p += 2;
        }
        if (std::strncmp(p, etag, elen) == 0 &&
            (p[elen] == '\0' || p[elen] == ',' || p[elen] == ' ')) {
            return true;
        }
        while (*p != '\0' && *p != ',') {
            ++p;
        }
    }
    return false;
}

}  // namespace airoxr::web
