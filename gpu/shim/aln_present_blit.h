// SPDX-License-Identifier: GPL-2.0-or-later
// Where the presenter's frame lands in the swapchain image: the frame size for a surface, its fitted (letterboxed or
// pillarboxed) rectangle, and whether that rectangle writes every pixel of the image.
#pragma once

#include <cstdint>

namespace AlnPresentBlit {

struct Size {
    std::uint32_t width = 0, height = 0;
};

struct Rect {
    std::int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

// The presentation frame for a surface: the surface size reduced to the game image's aspect ratio.
inline Size FrameSize(std::int32_t surface_width, std::int32_t surface_height, float image_ratio) {
    const float ratio = static_cast<float>(surface_width) / static_cast<float>(surface_height);
    Size size{std::uint32_t(surface_width), std::uint32_t(surface_height)};
    if (ratio > image_ratio) {
        size.width = static_cast<std::uint32_t>(surface_height * image_ratio);
    } else {
        size.height = static_cast<std::uint32_t>(surface_width / image_ratio);
    }
    return size;
}

inline Rect Fit(std::int32_t frame_width, std::int32_t frame_height, std::int32_t swapchain_width,
                std::int32_t swapchain_height) {
    const float frame_aspect = static_cast<float>(frame_width) / frame_height;
    const float swapchain_aspect = static_cast<float>(swapchain_width) / swapchain_height;
    std::int32_t width = swapchain_width, height = swapchain_height;
    if (frame_aspect > swapchain_aspect) {
        height = static_cast<std::int32_t>(swapchain_width / frame_aspect);
    } else {
        width = static_cast<std::int32_t>(swapchain_height * frame_aspect);
    }
    const std::int32_t x = (swapchain_width - width) / 2, y = (swapchain_height - height) / 2;
    return {x, y, x + width, y + height};
}

inline Rect Stretch(std::int32_t swapchain_width, std::int32_t swapchain_height) {
    return {0, 0, swapchain_width, swapchain_height};
}

// A blit writing every pixel leaves nothing of the swapchain image's undefined contents to clear.
inline bool Covers(const Rect& rect, std::uint32_t swapchain_width, std::uint32_t swapchain_height) {
    return rect.x0 <= 0 && rect.y0 <= 0 && rect.x1 >= std::int64_t(swapchain_width) &&
           rect.y1 >= std::int64_t(swapchain_height);
}

} // namespace AlnPresentBlit
