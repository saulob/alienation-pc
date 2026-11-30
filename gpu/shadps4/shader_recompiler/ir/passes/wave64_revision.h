// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <span>
#include "common/types.h"

namespace Shader {
struct Info;
}

namespace Shader::Optimization {

inline constexpr u32 Wave64LoweringRevision = 104;

u32 Wave64BinaryRevision(const Info& info);
bool LegacyWave64SpirvNeedsRecompile(std::span<const u32> spirv);

} // namespace Shader::Optimization
