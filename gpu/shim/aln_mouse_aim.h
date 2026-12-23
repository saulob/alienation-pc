// SPDX-License-Identifier: GPL-2.0-or-later
// Mouse aiming: player 1's right stick as the direction on screen from the character to the cursor.
// The port does not know where the game draws the character. The game's camera follows it, so one fixed point of the
// game's image (the centre, unless alienation.ini moves it) stands for it.
#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

#include "aln_pad_axes.h"
#include "aln_present_blit.h"

namespace AlnMouseAim {

struct Stick {
    std::uint8_t x = 128, y = 128; ///< PS4 stick bytes: 128 is centre, y grows downwards
};

struct View {
    float cursor_x = 0.0f, cursor_y = 0.0f;   ///< in the window's own units, as SDL reports them
    int window_width = 0, window_height = 0;  ///< in the same units
    int image_width = 0, image_height = 0;    ///< the game's image; 0 until its first frame
    bool stretch = false;                     ///< the image fills the window instead of keeping its shape
};

struct Tuning {
    int origin_x = 50, origin_y = 50; ///< where the character stands, in percent of the game's image
    /// Percent the vertical distance counts for. The camera looks down at an angle, which shortens the ground's depth on
    /// screen: 100 / sin(pitch) undoes that, 100 takes the screen as it is.
    int vertical_scale = 100;
};

/// Closer to the character than this (in image heights) the cursor gives no usable direction.
inline constexpr float kDeadRadius = 0.02f;

/// The right stick at full deflection towards the cursor; nothing when there is no direction to aim in.
inline std::optional<Stick> StickTowards(const View& view, const Tuning& tuning) {
    if (view.window_width <= 0 || view.window_height <= 0) {
        return std::nullopt;
    }
    const bool known = view.image_width > 0 && view.image_height > 0;
    const AlnPresentBlit::Rect shown =
        known && !view.stretch
            ? AlnPresentBlit::Fit(view.image_width, view.image_height, view.window_width, view.window_height)
            : AlnPresentBlit::Stretch(view.window_width, view.window_height);
    const float width = static_cast<float>(shown.x1 - shown.x0), height = static_cast<float>(shown.y1 - shown.y0);
    if (width <= 0.0f || height <= 0.0f) {
        return std::nullopt;
    }
    // Distances in image heights, so a stretched image still gives the direction the game drew.
    const float aspect =
        known ? static_cast<float>(view.image_width) / static_cast<float>(view.image_height) : width / height;
    const float across = (view.cursor_x - static_cast<float>(shown.x0)) / width;
    const float down = (view.cursor_y - static_cast<float>(shown.y0)) / height;
    const float x = (across - static_cast<float>(tuning.origin_x) / 100.0f) * aspect;
    const float y = down - static_cast<float>(tuning.origin_y) / 100.0f;
    if (!(std::hypot(x, y) > kDeadRadius)) {
        return std::nullopt;
    }
    const float ground_y = y * static_cast<float>(tuning.vertical_scale) / 100.0f;
    const float length = std::hypot(x, ground_y);
    return Stick{aln_axis_byte(x / length), aln_axis_byte(ground_y / length)};
}

} // namespace AlnMouseAim
