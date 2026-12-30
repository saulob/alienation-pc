// SPDX-License-Identifier: GPL-2.0-or-later
// The Frame rate setting as presentation timing. The game runs at least one simulation step per frame and waits for
// each flip, which completes on the 60 Hz guest vblank, so the vblank and the flips stay exactly as they are: the
// setting only chooses which flips reach the window and how often the last frame is shown again between two flips.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace AlnFramePacing {

// The values alienation.ini stores; 0 is Unlimited.
inline constexpr std::array kFrameRateModes{30, 60, 90, 120, 144, 165, 240, 0};

// The ceiling of the repeat cadence when the setting is Unlimited and nothing else bounds it.
inline constexpr int kUnlimitedCadenceHz = 480;
inline constexpr int kGameHz = 60;

constexpr bool IsFrameRateMode(int setting) {
    for (const int mode : kFrameRateModes) {
        if (mode == setting) {
            return true;
        }
    }
    return false;
}

constexpr bool IsUnlimited(int setting) {
    return setting == 0;
}

// Anything but a stored value exactly is the original 60, as in the launcher.
inline int ParseFrameRate(const std::string& value) {
    for (const int mode : kFrameRateModes) {
        if (value == std::to_string(mode)) {
            return mode;
        }
    }
    return kGameHz;
}

// The rate the setting asks for; 0 = uncapped.
constexpr int RenderFps(int setting) {
    if (IsUnlimited(setting)) {
        return 0;
    }
    return IsFrameRateMode(setting) ? setting : kGameHz;
}

constexpr bool IsHighRate(int setting) {
    return IsUnlimited(setting) || RenderFps(setting) > kGameHz;
}

// The display's refresh rounded to the rate its modes are named by (59.94 -> 60, 143.856 -> 144).
constexpr int NominalHz(double hz) {
    return static_cast<int>(hz + 0.5);
}

// The rate frames can actually reach the screen at; 0 = uncapped. A repeat is the same image again, so in any present
// mode (VSync, Mailbox, Immediate, a compositor) no more than one a refresh can be seen: a known refresh is the ceiling.
constexpr int EffectiveRenderHz(int setting, double display_hz = 0.0) {
    if (!IsHighRate(setting) || display_hz <= 0.0) {
        return RenderFps(setting);
    }
    const int display = NominalHz(display_hz);
    return IsUnlimited(setting) ? display : std::min(RenderFps(setting), display);
}

// Presentations per second the host schedules, new frames and repeats together; 0 = only the game's own flips.
constexpr unsigned RepeatCadenceHz(int setting, double display_hz = 0.0) {
    if (!IsHighRate(setting)) {
        return 0u;
    }
    const int hz = EffectiveRenderHz(setting, display_hz);
    const int cadence = hz == 0 ? kUnlimitedCadenceHz : std::min(hz, kUnlimitedCadenceHz);
    return cadence > kGameHz ? static_cast<unsigned>(cadence) : 0u;
}

// Which flips reach the window; every flip is still consumed. 30 shows a flip once two vblanks have passed since the
// last one shown: a game flipping every vblank shows every second flip, and one already at 30 or slower, by its flip
// rate or by its own frame time, is shown whole and never halved.
class FlipFilter {
public:
    bool Presents(int setting, std::uint64_t vblank) {
        // The vblank count restarts when the port is reopened.
        const bool show = RenderFps(setting) != 30 || !shown_ || vblank < last_ || vblank - last_ >= 2;
        if (show) {
            shown_ = true;
            last_ = vblank;
        }
        return show;
    }

private:
    bool shown_ = false;
    std::uint64_t last_ = 0;
};

// The presents of each vblank interval, the new frame included: a whole number from the exact cadence to vblank ratio
// (90 on 60 alternates 1 and 2), spread evenly over the interval. A repeat is never closer to the next new frame than
// the interval allows, the average never drifts, and repeats missed by a late wake are dropped, never shown in a burst.
class RepeatPlan {
public:
    using Clock = std::chrono::steady_clock;

    RepeatPlan() = default;
    RepeatPlan(unsigned cadence_hz, unsigned vblank_hz) : cadence_(cadence_hz), vblank_hz_(vblank_hz) {}

    bool Enabled() const { return vblank_hz_ != 0 && cadence_ > vblank_hz_; }

    // At each vblank, after its flip; `new_frame` is a flip presented at `start`.
    void BeginInterval(Clock::time_point start, Clock::duration period, bool new_frame) {
        start_ = start;
        period_ = period;
        presents_ = 0;
        next_ = 0;
        if (!Enabled()) {
            return;
        }
        credit_ += cadence_;
        presents_ = credit_ / vblank_hz_;
        credit_ %= vblank_hz_;
        next_ = new_frame ? 1 : 0;
    }

    unsigned Presents() const { return presents_; }

    std::optional<Clock::time_point> NextRepeat() const {
        if (next_ >= presents_) {
            return std::nullopt;
        }
        return Slot(next_);
    }

    void Repeated(Clock::time_point now) {
        ++next_;
        while (next_ < presents_ && Slot(next_) <= now) {
            ++next_;
        }
    }

private:
    Clock::time_point Slot(unsigned index) const { return start_ + period_ * index / presents_; }

    unsigned cadence_ = 0;
    unsigned vblank_hz_ = 0;
    unsigned credit_ = 0;
    unsigned presents_ = 0;
    unsigned next_ = 0;
    Clock::time_point start_{};
    Clock::duration period_{};
};

// A new frame shown between two vblanks takes the place of the next repeat: the rate on screen stays the cadence.
class LateFrame {
public:
    void Shown() { shown_.store(true, std::memory_order_relaxed); }
    bool TakesRepeat() { return shown_.exchange(false, std::memory_order_relaxed); }

private:
    std::atomic<bool> shown_{false};
};

inline std::string ModeName(int setting) {
    return setting == 0 ? "Unlimited" : std::to_string(setting);
}

} // namespace AlnFramePacing
