// SPDX-License-Identifier: Apache-2.0
// Request paths, MIME types and ETags for the ESP8266 web server. Plain C++17,
// no Arduino code, so it is unit-tested on the host (ports/esp8266/tests).
#pragma once

#include <cstddef>
#include <cstdint>

namespace airoxr::web {

inline constexpr std::size_t kMaxPath = 96;

/// Turn a request path into a file path on the site, or refuse it.
/// Accepts only "/" followed by [A-Za-z0-9._/-], at most kMaxPath characters,
/// with no "..", no "//" and no hidden names ("/."). "/" and paths ending in
/// "/" get "index.html". out must hold kMaxPath + 11 bytes.
/// Returns false (and leaves out empty) for anything else.
bool sanitize_path(const char* in, char* out, std::size_t out_size) noexcept;

/// MIME type from the file extension; "application/octet-stream" if unknown.
const char* mime_type(const char* path) noexcept;

/// ETag for a file: "<site version>-<size in hex>", quoted. out needs 32 bytes.
/// The site version changes whenever any file of the site changes.
void make_etag(std::uint32_t site_version, std::uint32_t size, char* out,
               std::size_t out_size) noexcept;

/// True if an If-None-Match header value matches etag (exact or "*").
bool etag_matches(const char* if_none_match, const char* etag) noexcept;

}  // namespace airoxr::web
