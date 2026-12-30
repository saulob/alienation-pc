// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/passes/spawn_loop_bound.h"
#include "shader_recompiler/ir/passes/wave64_revision.h"

namespace Vulkan {

/// Revision of the translation passes that may change this shader, part of its cached SPIR-V name.
inline u32 SpirvRevision(const Shader::Info& info) {
    const u32 spawn = Shader::Optimization::SpawnLoopBoundRevision(info);
    const u32 wave64 = info.cached_wave64_revision.value_or(
        Shader::Optimization::Wave64BinaryRevision(info));
    return wave64 ? spawn + wave64 : spawn;
}

} // namespace Vulkan
