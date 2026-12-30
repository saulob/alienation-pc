// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/serdes.h"
#include "common/types.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/passes/wave64_revision.h"

namespace Vulkan {

inline constexpr u32 Wave64MetaTag = 0x34365657; // WV64

/// What a stored compute shader keeps of the wave64 lowering that translated it.
inline void WriteWave64Meta(Serialization::Archive& ar, const Shader::Info& info) {
    Serialization::Writer meta{ar};
    meta.Write(Wave64MetaTag);
    meta.Write(Shader::Optimization::Wave64BinaryRevision(info));
    meta.Write(u32(info.lane_masks));
}

/// False where another lowering than the current one changed the shader. Entries of older versions may end early.
inline bool ReadWave64Meta(Serialization::Archive& ar, Shader::Info& info) {
    if (ar.Remaining() < sizeof(u32) * 2) {
        return true;
    }
    Serialization::Reader meta{ar};
    u32 tag{};
    meta.Read(tag);
    u32 revision{};
    meta.Read(revision);
    if (tag != Wave64MetaTag) {
        return true;
    }
    if (revision != 0 && revision != Shader::Optimization::Wave64LoweringRevision) {
        return false;
    }
    info.cached_wave64_revision = revision;
    if (ar.Remaining() >= sizeof(u32)) {
        u32 lane_masks{};
        meta.Read(lane_masks);
        info.lane_masks = Common::LaneMasks(lane_masks);
    }
    return true;
}

} // namespace Vulkan
