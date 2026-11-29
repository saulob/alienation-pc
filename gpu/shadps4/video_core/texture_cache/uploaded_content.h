// SPDX-License-Identifier: GPL-2.0-or-later
// ALN-GNXP8B: what guest memory held when an image was last uploaded, for writes the texture cache only saw nearby.
#pragma once

#include <cstddef>
#include <xxhash.h>

#include "common/types.h"

namespace VideoCore {

class UploadedContent {
public:
    static u64 Hash(const void* bytes, std::size_t size) noexcept {
        return XXH3_64bits(bytes, size);
    }

    /// The bytes the last upload read; invalid when the image was last written by the GPU.
    void Uploaded(u64 hash) noexcept {
        hash_ = hash;
        valid_ = true;
    }

    void Invalidate() noexcept {
        hash_ = 0;
        valid_ = false;
    }

    /// Whether the image's whole guest bytes still equal the last upload: only that content can be skipped.
    bool Unchanged(const void* bytes, std::size_t size) const noexcept {
        return valid_ && hash_ == Hash(bytes, size);
    }

    bool Valid() const noexcept {
        return valid_;
    }

private:
    u64 hash_ = 0;
    bool valid_ = false;
};

} // namespace VideoCore
