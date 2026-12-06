// SPDX-License-Identifier: Apache-2.0
#include "airoxr/cdr.hpp"

namespace airoxr {

const char* to_string(CdrError error) noexcept {
    switch (error) {
        case CdrError::kBufferFull:
            return "buffer-full";
        case CdrError::kTruncated:
            return "truncated";
        case CdrError::kBadHeader:
            return "bad-header";
        case CdrError::kBoundExceeded:
            return "bound-exceeded";
        case CdrError::kBadString:
            return "bad-string";
    }
    return "unknown";
}

}  // namespace airoxr
