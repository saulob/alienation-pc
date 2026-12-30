// SPDX-License-Identifier: GPL-2.0-or-later
// Whether the game's buffers get their memory as src/effect_counts.h describes.
#pragma once

#include "aln_renderer.h"

namespace AlnEffectCounts {

/// Only the Vulkan backend tracks the GPU's writes by page and can write to a new buffer without waiting.
inline bool Wanted(bool setting, AlnRenderer::Backend backend) {
    return setting && backend == AlnRenderer::Backend::Vulkan;
}

} // namespace AlnEffectCounts
