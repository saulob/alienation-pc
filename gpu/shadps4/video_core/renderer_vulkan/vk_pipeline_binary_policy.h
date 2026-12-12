// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace Vulkan::PipelineBinaryPolicy {

// The extension is chained only with maintenance5 and the pipeline binary feature; the capability check never
// depends on a vendor, GPU model or driver version.
constexpr bool Usable(bool maintenance5_extension, bool maintenance5_feature,
                      bool pipeline_binaries_feature, bool pipeline_binary_extension) noexcept {
    return maintenance5_extension && maintenance5_feature && pipeline_binaries_feature &&
           pipeline_binary_extension;
}

} // namespace Vulkan::PipelineBinaryPolicy
