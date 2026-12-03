// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <optional>

#include "video_core/texture_cache/types.h"

namespace VideoCore {

struct ImageInfo;

[[nodiscard]] std::optional<Extent3D> GetAliasCopyExtent(const ImageInfo& src,
                                                         const ImageInfo& dst);

/// Layers each side of an alias copy takes: a 2D array side copies one slice per layer, the
/// volume side takes them all as depth.
struct AliasCopyRegion {
    u32 src_layers;
    u32 dst_layers;
    Extent3D extent;
};

[[nodiscard]] AliasCopyRegion MakeAliasCopyRegion(const ImageInfo& src, const ImageInfo& dst,
                                                  const Extent3D& extent);

} // namespace VideoCore
