// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>

#include "common/types.h"

namespace VideoCore {

struct RecheckRange {
    VAddr begin;
    VAddr end;

    bool operator==(const RecheckRange&) const = default;

    [[nodiscard]] bool Empty() const noexcept {
        return end <= begin;
    }
};

/// The image bytes in the first page, hashed before a neighbour's fault unprotects that page.
inline RecheckRange HeadRecheckRange(VAddr image_begin, VAddr image_end, VAddr next_page) {
    return {image_begin, std::min(image_end, next_page)};
}

/// The image bytes in the last page, hashed before a neighbour's fault unprotects that page.
inline RecheckRange TailRecheckRange(VAddr image_begin, VAddr image_end, VAddr page_of_end) {
    return {std::max(image_begin, page_of_end), image_end};
}

} // namespace VideoCore
