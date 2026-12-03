// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <span>
#include <boost/container/static_vector.hpp>
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

struct AttachmentUse {
    vk::ImageView view;
    bool writes;
};

/// Render pass instances are not ordered with each other: an attachment that one instance wrote
/// and a later instance loads or writes again needs a dependency between the two. The image
/// layout tracking emits none when the layout and access stay the same.
class AttachmentReuse {
public:
    static constexpr vk::PipelineStageFlags2 Stages =
        vk::PipelineStageFlagBits2::eColorAttachmentOutput |
        vk::PipelineStageFlagBits2::eEarlyFragmentTests |
        vk::PipelineStageFlagBits2::eLateFragmentTests;

    static constexpr vk::MemoryBarrier2 Barrier{
        .srcStageMask = Stages,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite |
                         vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        .dstStageMask = Stages,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentRead |
                         vk::AccessFlagBits2::eColorAttachmentWrite |
                         vk::AccessFlagBits2::eDepthStencilAttachmentRead |
                         vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
    };

    /// Called when a new instance starts (never when one continues); true when Barrier must be
    /// recorded before it.
    bool BeginInstance(std::span<const AttachmentUse> uses) {
        bool reused = overflow;
        for (const auto& use : uses) {
            reused |= use.view && Written(use.view);
        }
        if (reused) {
            written.clear();
            overflow = false;
        }
        for (const auto& use : uses) {
            if (use.view && use.writes && !Written(use.view)) {
                if (written.size() == written.capacity()) {
                    overflow = true;
                } else {
                    written.push_back(use.view);
                }
            }
        }
        return reused;
    }

private:
    bool Written(vk::ImageView view) const {
        for (const auto written_view : written) {
            if (written_view == view) {
                return true;
            }
        }
        return false;
    }

    boost::container::static_vector<vk::ImageView, 32> written;
    bool overflow{};
};

} // namespace Vulkan
