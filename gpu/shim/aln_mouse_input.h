// SPDX-License-Identifier: GPL-2.0-or-later
// Mouse aiming input: what the mouse holds, and whether the mouse or the right stick aims. The window thread feeds it the
// mouse events, the pad sampler reads it. Times are in milliseconds.
#pragma once

#include <array>
#include <cstdint>
#include <cstdlib>
#include <mutex>

#include "aln_mouse_binds.h"

namespace AlnMouseInput {

enum class Source { None, Mouse, Stick };

/// Cursor travel, in window units, that counts as the player moving the mouse.
inline constexpr float kMoveClaim = 6.0f;
/// Right stick travel from centre, in stick bytes, that takes the aim back from the mouse; drift stays below it.
inline constexpr int kStickClaim = 38;
/// A click or wheel notch shorter than a game frame stays down this long, so the game sees it.
inline constexpr std::uint64_t kShortestPress = 50;
inline constexpr std::uint64_t kWheelGap = 35;
/// A press nobody sampled for this long is dropped.
inline constexpr std::uint64_t kStale = 500;
inline constexpr std::uint64_t kInPlayFresh = 250;

class State {
public:
    void Button(int input, bool down, std::uint64_t now) {
        std::scoped_lock lock{mutex_};
        if (input < 0 || input >= ALN_MOUSE_WHEEL_UP || (blocked_ && down)) return;
        Press& press = presses_[input];
        press.held = down;
        if (down) {
            press.since = now;
            press.unsampled = true;
            press.outside = !InPlayLocked(now);
            source_ = Source::Mouse;
        }
    }

    void Wheel(bool up, int notches, std::uint64_t now) {
        std::scoped_lock lock{mutex_};
        if (blocked_) return;
        Notches& wheel = wheels_[up ? 0 : 1];
        wheel.pending = notches > kMaxNotches - wheel.pending ? kMaxNotches : wheel.pending + notches;
        wheel.queued = now;
        wheel.outside = !InPlayLocked(now);
        source_ = Source::Mouse;
    }

    void Motion(float x, float y) {
        std::scoped_lock lock{mutex_};
        if (blocked_) return;
        if (anchored_) {
            const float dx = x - anchor_x_, dy = y - anchor_y_;
            if (dx * dx + dy * dy < kMoveClaim * kMoveClaim) return;
            source_ = Source::Mouse;
        }
        anchored_ = true;
        anchor_x_ = x;
        anchor_y_ = y;
    }

    /// The window moved under the cursor (resize, focus, fullscreen): the next position is not a movement.
    void Forget() {
        std::scoped_lock lock{mutex_};
        anchored_ = false;
    }

    /// While an overlay or another window has the mouse it does nothing here, and nothing stays held: a button down then
    /// counts only when pressed again.
    void Block(bool blocked) {
        std::scoped_lock lock{mutex_};
        blocked_ = blocked;
        if (blocked) {
            presses_ = {};
            wheels_ = {};
            anchored_ = false;
        }
    }

    void Reset() {
        std::scoped_lock lock{mutex_};
        presses_ = {};
        wheels_ = {};
        anchored_ = false;
        blocked_ = false;
        source_ = Source::None;
        stick_out_ = false;
        in_play_at_ = 0;
    }

    /// The bound inputs that are down, one bit each. What was pressed in a menu of the game stays there: with a character in
    /// play it counts only when pressed again.
    std::uint32_t Sample(bool in_play, std::uint64_t now) {
        std::scoped_lock lock{mutex_};
        std::uint32_t down = 0;
        for (int input = 0; input < ALN_MOUSE_WHEEL_UP; ++input) {
            Press& press = presses_[input];
            const bool tail = now - press.since < kShortestPress || (press.unsampled && now - press.since < kStale);
            if (press.since && (press.held || tail) && !(in_play && press.outside)) down |= 1u << input;
            press.unsampled = false;
        }
        for (int side = 0; side < 2; ++side) {
            Notches& wheel = wheels_[side];
            if (in_play && wheel.outside) wheel = {};
            if (wheel.pending && now - wheel.queued >= kStale) wheel.pending = 0;
            if (wheel.pending && (!wheel.started || now - wheel.started >= kShortestPress + kWheelGap)) {
                wheel.started = now;
                --wheel.pending;
            }
            if (wheel.started && now - wheel.started < kShortestPress) down |= 1u << (ALN_MOUSE_WHEEL_UP + side);
        }
        return down;
    }

    /// The right stick as the gamepad and the keys leave it. `keys` when a right stick key is held. True when the mouse
    /// drives the stick. A stick takes over only by leaving the centre, so one that rests off centre or is let go never
    /// does; without a character in play the mouse drives nothing.
    bool Aim(std::uint8_t x, std::uint8_t y, bool keys, bool in_play, std::uint64_t now) {
        std::scoped_lock lock{mutex_};
        const int dx = x - 128, dy = y - 128;
        const bool out = dx * dx + dy * dy >= kStickClaim * kStickClaim;
        const bool turned = out && stick_out_ && (std::abs(x - stick_x_) >= kStickClaim || std::abs(y - stick_y_) >= kStickClaim);
        if (keys || (out && !stick_out_) || turned) {
            source_ = Source::Stick;
        }
        if (!out || !stick_out_ || turned) {
            stick_x_ = x;
            stick_y_ = y;
        }
        stick_out_ = out;
        if (in_play) in_play_at_ = now ? now : 1;
        else in_play_at_ = 0;
        return source_ == Source::Mouse && in_play;
    }

    Source Current() const {
        std::scoped_lock lock{mutex_};
        return source_;
    }

    /// Whether the last pad samples saw a character in play.
    bool InPlay(std::uint64_t now) const {
        std::scoped_lock lock{mutex_};
        return InPlayLocked(now);
    }

private:
    bool InPlayLocked(std::uint64_t now) const { return in_play_at_ && now - in_play_at_ < kInPlayFresh; }

    static constexpr int kMaxNotches = 4;
    struct Press {
        bool held = false, unsampled = false, outside = false;
        std::uint64_t since = 0;
    };
    struct Notches {
        int pending = 0;
        std::uint64_t queued = 0, started = 0;
        bool outside = false;
    };

    mutable std::mutex mutex_;
    std::array<Press, ALN_MOUSE_WHEEL_UP> presses_{};
    std::array<Notches, 2> wheels_{};
    Source source_ = Source::None;
    float anchor_x_ = 0.0f, anchor_y_ = 0.0f;
    bool anchored_ = false, stick_out_ = false, blocked_ = false;
    int stick_x_ = 128, stick_y_ = 128;
    std::uint64_t in_play_at_ = 0;
};

enum class Shape { Policy, Hidden, Crosshair };

/// The cursor while mouse aiming is on. Policy: the port's usual cursor rules.
inline Shape CursorShape(Source source, bool in_play, bool overlay, bool focused) {
    if (overlay || !focused || !in_play || source == Source::None) return Shape::Policy;
    return source == Source::Mouse ? Shape::Crosshair : Shape::Hidden;
}

} // namespace AlnMouseInput
