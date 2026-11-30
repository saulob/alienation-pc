// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"

namespace Shader {
struct Info;
}

namespace Shader::Optimization {

/// SPIR-V generated before the wave64 ballot lowering read the wrong shared word must not be
/// reused. The added scratch is recorded in Info, so only those shaders get a new binary name.
inline constexpr u32 Wave64LoweringRevision = 100;

u32 Wave64BinaryRevision(const Info& info);

} // namespace Shader::Optimization
