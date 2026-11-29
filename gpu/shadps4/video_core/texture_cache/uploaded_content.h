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

    /// At the first write fault next to the image since its upload, before the write lands.
    void BeforeFirstWrite(const void* bytes, std::size_t size) noexcept {
        if (hash_ == 0) {
            hash_ = Hash(bytes, size);
        }
    }

    /// Whether the image's whole guest bytes still equal the upload: a change anywhere, or bytes back to an older
    /// generation, is not.
    bool Unchanged(const void* bytes, std::size_t size) const noexcept {
        return hash_ != 0 && hash_ == Hash(bytes, size);
    }

    void Uploaded() noexcept {
        hash_ = 0;
    }

private:
    u64 hash_ = 0;
};

} // namespace VideoCore
