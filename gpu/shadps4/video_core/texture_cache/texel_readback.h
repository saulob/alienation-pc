// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <optional>
#include <tuple>
#include <utility>

#include "common/types.h"
#include "video_core/renderer_opengl/gl_detile.h"
#include "video_core/texture_cache/tile.h"

namespace VideoCore {

// aln: the engine's Node_Read_Pixel (Country map selection) DMA-copies one 32-bit texel from the tiled guest
// address of a render target, whose rendered contents only the host image holds.
constexpr u32 TexelReadbackBytes = 4;

struct TexelTarget {
    u64 address;
    u64 guest_bytes;
    u32 bits;
    u32 samples;
    u32 levels;
    u32 layers;
    u32 depth;
    bool color;
    bool block;
    bool render_target;
    bool holds_gpu_data;
};

enum class TexelRefusal : u32 {
    None,
    NotTarget,
    Layout,
    Stale,
    BufferWritten,
    Padding,
};

constexpr const char* TexelRefusalText(TexelRefusal refusal) {
    switch (refusal) {
    case TexelRefusal::Layout:
        return "unsupported image layout";
    case TexelRefusal::Stale:
        return "memory changed after the image was drawn";
    case TexelRefusal::BufferWritten:
        return "a buffer wrote it after the last draw";
    case TexelRefusal::Padding:
        return "not a texel of the image";
    default:
        return "none";
    }
}

/// Whether the 4 bytes at `source` are a texel of this target's rendered contents.
constexpr TexelRefusal CheckTexel(const TexelTarget& target, u64 source) {
    if (!target.render_target || !target.color || source < target.address ||
        source - target.address + TexelReadbackBytes > target.guest_bytes) {
        return TexelRefusal::NotTarget;
    }
    if (target.block || target.bits != TexelReadbackBytes * 8 || target.samples != 1 || target.levels != 1 ||
        target.layers != 1 || target.depth != 1 || (source - target.address) % TexelReadbackBytes != 0) {
        return TexelRefusal::Layout;
    }
    return target.holds_gpu_data ? TexelRefusal::None : TexelRefusal::Stale;
}

/// Of two targets over the same address, the most recently drawn holds the memory; a usable one wins a tie.
constexpr bool PreferTexelTarget(u64 drawn_order, TexelRefusal refusal, u64 best_order, TexelRefusal best) {
    return drawn_order > best_order ||
           (drawn_order == best_order && refusal == TexelRefusal::None && best != TexelRefusal::None);
}

/// Buffer-written marks outlive the memory's earlier use (gameplay leaves them behind), so a marked texel
/// belongs to the buffer only when that write is newer than the target's last draw.
constexpr bool TargetOwnsTexel(bool source_buffer_written, u64 drawn_order, u64 buffer_write_order) {
    return !source_buffer_written || drawn_order > buffer_write_order;
}

struct TexelSurface {
    OpenGL::TilingParams tiling;
    u32 pitch;
    u32 rows;
    bool tiled;
};

struct TexelPosition {
    u32 x;
    u32 y;
};

/// The element stored `offset` bytes into a one-slice, one-sample surface of 32-bit elements.
inline std::optional<TexelPosition> LocateTexel(const TexelSurface& surface, u64 offset) {
    constexpr u32 MicroSize = 8;
    constexpr u32 MicroBytes = MicroSize * MicroSize * TexelReadbackBytes;
    if (surface.pitch == 0 || offset % TexelReadbackBytes != 0 ||
        offset >= u64{surface.pitch} * surface.rows * TexelReadbackBytes) {
        return std::nullopt;
    }
    const u32 element = static_cast<u32>(offset / TexelReadbackBytes);
    if (!surface.tiled) {
        return TexelPosition{element % surface.pitch, element / surface.pitch};
    }
    const OpenGL::SurfaceTiler tiler{surface.tiling, surface.pitch, surface.rows};
    if (!tiler.UsesMicroTileCopies()) {
        return std::nullopt;
    }
    // Macro tiles are stored whole, in row order; a 1D tiled surface is a run of micro tiles.
    u32 width = MicroSize;
    u32 height = MicroSize;
    if (AmdGpu::IsMacroTiled(surface.tiling.array_mode)) {
        std::tie(width, height) =
            GetMacroTileExtents(surface.tiling.tile_mode, TexelReadbackBytes * 8, 1, surface.tiling.alt_tile);
    }
    if (width == 0 || surface.pitch % width != 0) {
        return std::nullopt;
    }
    const u32 block = element / (width * height);
    const u32 columns = surface.pitch / width;
    const u32 left = block % columns * width;
    const u32 top = block / columns * height;
    for (u32 tile_y = top; tile_y < top + height && tile_y < surface.rows; tile_y += MicroSize) {
        for (u32 tile_x = left; tile_x < left + width; tile_x += MicroSize) {
            const u32 base = tiler.Address(tile_x, tile_y, 0);
            if (offset < base || offset >= u64{base} + MicroBytes) {
                continue;
            }
            for (u32 i = 0; i < MicroSize * MicroSize; ++i) {
                const u32 x = tile_x + i % MicroSize;
                const u32 y = tile_y + i / MicroSize;
                if (tiler.Address(x, y, 0) == offset) {
                    return TexelPosition{x, y};
                }
            }
        }
    }
    return std::nullopt;
}

} // namespace VideoCore
