// SPDX-License-Identifier: GPL-2.0-or-later
// Mouse aiming: player 1's right stick towards the cursor.
// In a mission the game's own camera tells where the character stands on screen and which spot of the ground the cursor is
// over (StickInWorld). Elsewhere, and when the camera is not known, one fixed point of the game's image stands for the
// character (StickFrom).
#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

#include "aln_aim_world.h"
#include "aln_pad_axes.h"
#include "aln_present_blit.h"

namespace AlnMouseAim {

struct Stick {
    std::uint8_t x = 128, y = 128; ///< PS4 stick bytes: 128 is centre, y grows downwards
};

struct View {
    float cursor_x = 0.0f, cursor_y = 0.0f;   ///< in the window's own units, as SDL reports them
    int window_width = 0, window_height = 0;  ///< in pixels, as the image is placed
    int image_width = 0, image_height = 0;    ///< the game's image; 0 until its first frame
    bool stretch = false;                     ///< the image fills the window instead of keeping its shape
    float density = 1.0f;                     ///< pixels for each of the cursor's units; the window is in pixels
};

/// A point of the game's image: 0..1 from its top left corner, outside that beside the image.
struct Spot {
    float across = 0.0f, down = 0.0f;
    float aspect = 1.0f; ///< the image's width in image heights
};

struct Tuning {
    int origin_x = 50, origin_y = 50; ///< where the character stands, in percent of the game's image
    /// Percent the vertical distance counts for. The camera looks down at an angle, which shortens the ground's depth on
    /// screen: 100 / sin(pitch) undoes that, 100 takes the screen as it is.
    int vertical_scale = 100;
};

/// Closer to the character than this (in image heights) the cursor gives no usable direction.
inline constexpr float kDeadRadius = 0.02f;

/// Where the cursor is on the game's image; nothing without a window.
inline std::optional<Spot> OnImage(const View& view) {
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
    const float density = view.density > 0.0f ? view.density : 1.0f;
    // The image's own shape, so a stretched image still gives the direction the game drew.
    return Spot{(view.cursor_x * density - static_cast<float>(shown.x0)) / width,
                (view.cursor_y * density - static_cast<float>(shown.y0)) / height,
                known ? static_cast<float>(view.image_width) / static_cast<float>(view.image_height) : width / height};
}

/// The right stick at full deflection from the fixed origin towards the cursor; nothing when there is no direction to aim in.
inline std::optional<Stick> StickFrom(const Spot& cursor, const Tuning& tuning) {
    const float x = (cursor.across - static_cast<float>(tuning.origin_x) / 100.0f) * cursor.aspect;
    const float y = cursor.down - static_cast<float>(tuning.origin_y) / 100.0f;
    if (!(std::hypot(x, y) > kDeadRadius)) {
        return std::nullopt;
    }
    const float ground_y = y * static_cast<float>(tuning.vertical_scale) / 100.0f;
    const float length = std::hypot(x, ground_y);
    return Stick{aln_axis_byte(x / length), aln_axis_byte(ground_y / length)};
}

inline std::optional<Stick> StickTowards(const View& view, const Tuning& tuning) {
    const auto cursor = OnImage(view);
    return cursor ? StickFrom(*cursor, tuning) : std::nullopt;
}

struct WorldAim {
    bool usable = false;        ///< false: the camera gives no answer here, use the fixed origin
    std::optional<Stick> stick; ///< nothing with the cursor on the character
    Spot origin;                ///< the character's weapon on the image
};

struct ClipPoint {
    float x, y, w;
};

/// The point `height` above the player's feet in clip space.
inline ClipPoint ClipOf(const AlnAimWorld& world, float height) {
    const float* m = world.clip;
    const float x = world.player[0], y = world.player[1] + height, z = world.player[2];
    const auto column = [&](int c) { return x * m[c] + y * m[4 + c] + z * m[8 + c] + m[12 + c]; };
    return {column(0), column(1), column(3)};
}

/// The same point on the image; nothing when it is not in front of the camera.
inline std::optional<Spot> OnScreen(const AlnAimWorld& world, float height) {
    const ClipPoint p = ClipOf(world, height);
    if (!(p.w > 0.01f)) {
        return std::nullopt;
    }
    return Spot{(p.x / p.w + 1.0f) * 0.5f, (1.0f - p.y / p.w) * 0.5f, 1.0f};
}

/// The right stick at full deflection from the character towards the spot under the cursor. The weapon fires level, so that
/// spot is taken on the plane at the weapon's height above the player's feet. The game reads the stick along the camera's
/// right and forward directions on the ground.
inline WorldAim StickInWorld(const Spot& cursor, const AlnAimWorld& world, float height) {
    const auto origin = OnScreen(world, height);
    if (!origin) {
        return {};
    }
    // The cursor is where clip.x = screen_x * clip.w and clip.y = screen_y * clip.w. Both are linear in a step (dx, dz) from
    // the weapon over the plane: a * dx + b * dz = c.
    const float* m = world.clip;
    const float screen_x = cursor.across * 2.0f - 1.0f, screen_y = 1.0f - cursor.down * 2.0f;
    const ClipPoint weapon = ClipOf(world, height);
    const float a1 = m[0] - screen_x * m[3], b1 = m[8] - screen_x * m[11], c1 = screen_x * weapon.w - weapon.x;
    const float a2 = m[1] - screen_y * m[3], b2 = m[9] - screen_y * m[11], c2 = screen_y * weapon.w - weapon.y;
    const float determinant = a1 * b2 - b1 * a2;
    const float dx = (c1 * b2 - b1 * c2) / determinant, dz = (a1 * c2 - c1 * a2) / determinant;
    // At or above the horizon the cursor is over no ground: the solution lies behind the camera or nowhere.
    if (!std::isfinite(dx) || !std::isfinite(dz) || !(weapon.w + dx * m[3] + dz * m[11] > 0.01f)) {
        return {};
    }
    // clip.w grows along the view direction and clip.x to the right.
    const float ahead = std::hypot(m[3], m[11]);
    if (!(ahead > 1e-4f)) {
        return {};
    }
    const float forward_x = m[3] / ahead, forward_z = m[11] / ahead;
    const float side = forward_z * m[0] - forward_x * m[8] < 0.0f ? -1.0f : 1.0f;
    const float right_x = forward_z * side, right_z = -forward_x * side;

    WorldAim aim{.usable = true, .stick = std::nullopt, .origin = *origin};
    aim.origin.aspect = cursor.aspect;
    const float distance = std::hypot(dx, dz);
    if (std::hypot((cursor.across - origin->across) * cursor.aspect, cursor.down - origin->down) > kDeadRadius &&
        distance > 0.0f) {
        aim.stick = Stick{aln_axis_byte((dx * right_x + dz * right_z) / distance),
                          aln_axis_byte(-(dx * forward_x + dz * forward_z) / distance)};
    }
    return aim;
}

} // namespace AlnMouseAim
