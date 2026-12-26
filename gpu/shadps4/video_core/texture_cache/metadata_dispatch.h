// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include "shader_recompiler/resource.h"

namespace VideoCore {

enum class MetadataDispatch {
    None,   ///< runs like any other dispatch
    Clear,  ///< only clears surface metadata: the tracked state stands in for it
    Reused, ///< runs: it has other results too, so its memory no longer belongs to the surface registered there
};

/// Tells a metadata clear, which is not executed, from a dispatch that writes where a released surface had its metadata.
/// `address_of` gives the guest address of a buffer; `surfaces` tracks the metadata.
template <typename Info, typename AddressOf, typename Surfaces>
[[nodiscard]] MetadataDispatch NoteMetadataDispatch(const Info& info, AddressOf&& address_of, Surfaces& surfaces) {
    // Metadata is tiled: a shader that encodes it computes the tile address with an xor, a clear does not.
    if (info.has_bitwise_xor) {
        return MetadataDispatch::None;
    }
    bool writes_metadata = false;
    bool other_results = std::ranges::any_of(info.images, [](const auto& image) { return image.is_written; });
    for (const auto& desc : info.buffers) {
        if (desc.IsSpecial()) {
            other_results |= desc.buffer_type == Shader::BufferType::GdsBuffer;
            continue;
        }
        const bool metadata = surfaces.IsMeta(address_of(desc)).has_value();
        if (metadata && !desc.is_written) {
            return MetadataDispatch::None; // a copy
        }
        writes_metadata |= metadata;
        other_results |= desc.is_written && !metadata;
    }
    if (!writes_metadata) {
        return MetadataDispatch::None;
    }
    for (const auto& desc : info.buffers) {
        if (desc.IsSpecial() || !desc.is_written) {
            continue;
        }
        if (other_results) {
            surfaces.ForgetMeta(address_of(desc));
        } else {
            surfaces.ClearMeta(address_of(desc));
        }
    }
    return other_results ? MetadataDispatch::Reused : MetadataDispatch::Clear;
}

} // namespace VideoCore
