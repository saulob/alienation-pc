// Where the launcher window was left, so it reopens there.
#pragma once

#include <algorithm>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "settings.h"

namespace aln {

struct Rect {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;

    int width() const { return right - left; }
    int height() const { return bottom - top; }
    bool operator==(const Rect&) const = default;
};

// The restored rectangle in screen pixels, whether the window is maximized, and whether it was left in its own F11
// fullscreen. Fullscreen sits on top of the other two, which keep describing the window underneath.
struct WindowPlacement {
    Rect normal;
    bool maximized = false;
    bool fullscreen = false;

    bool operator==(const WindowPlacement&) const = default;
};

// What the window is doing right now. The rectangle means nothing while minimized.
struct WindowState {
    Rect rect;
    bool maximized = false;
    bool minimized = false;
};

inline constexpr int kMinPlacementWidth = 320;
inline constexpr int kMinPlacementHeight = 240;
inline constexpr int kMinVisibleWidth = 100;
inline constexpr int kMinVisibleHeight = 50;
inline constexpr double kPlacementSaveDelaySeconds = 0.5;

inline bool PlacementIsSet(const WindowPlacement& placement) {
    return placement.normal.width() >= kMinPlacementWidth && placement.normal.height() >= kMinPlacementHeight;
}

// A saved window is only restored if enough of it lies on a display to be grabbed.
inline bool PlacementIsVisible(const WindowPlacement& placement, std::span<const Rect> work_areas) {
    if (!PlacementIsSet(placement)) {
        return false;
    }
    for (const Rect& area : work_areas) {
        const int width = std::min(placement.normal.right, area.right) - std::max(placement.normal.left, area.left);
        const int height = std::min(placement.normal.bottom, area.bottom) - std::max(placement.normal.top, area.top);
        if (width >= kMinVisibleWidth && height >= kMinVisibleHeight) {
            return true;
        }
    }
    return false;
}

enum class PlacementSource { kNone, kSaved, kOffscreen };

struct OpenPlacement {
    // The saved maximized and fullscreen states; the rectangle only when it lies on a display.
    std::optional<WindowPlacement> restore;
    PlacementSource source = PlacementSource::kNone;
};

// A saved rectangle no longer on any display is dropped, so the window opens at its default place, but the maximized and
// fullscreen states are kept.
inline OpenPlacement ChooseOpenPlacement(const std::optional<WindowPlacement>& saved, std::span<const Rect> work_areas) {
    if (!saved) {
        return {};
    }
    if (PlacementIsVisible(*saved, work_areas)) {
        return {saved, PlacementSource::kSaved};
    }
    WindowPlacement flags;
    flags.maximized = saved->maximized;
    flags.fullscreen = saved->fullscreen;
    const bool offscreen = PlacementIsSet(*saved);
    if (!offscreen && !flags.maximized && !flags.fullscreen) {
        return {};
    }
    return {flags, offscreen ? PlacementSource::kOffscreen : PlacementSource::kNone};
}

// The stage of the opening placement line: the saved rectangle, the default place, or the default place because the saved
// rectangle lay on no display.
inline const char* OpenPlacementStage(PlacementSource source) {
    switch (source) {
    case PlacementSource::kSaved: return "restored";
    case PlacementSource::kOffscreen: return "offscreen";
    case PlacementSource::kNone: break;
    }
    return "default";
}

// display is 1-based in the Monitor setting's order (primary first), 0 when no display holds the rectangle.
inline std::string PlacementLine(std::string_view stage, int display, int displays, double scale, const Rect& rect,
                                 bool maximized, bool fullscreen) {
    char line[256];
    std::snprintf(line, sizeof(line),
                  "Launcher placement: stage=%.*s display=%d/%d scale=%.2f x=%d y=%d width=%d height=%d maximized=%d "
                  "fullscreen=%d",
                  int(stage.size()), stage.data(), display, displays, scale, rect.left, rect.top, rect.width(),
                  rect.height(), maximized ? 1 : 0, fullscreen ? 1 : 0);
    return line;
}

inline std::string DisplayLine(int display, int displays, bool primary, const Rect& bounds, const Rect& usable, double scale) {
    char line[256];
    std::snprintf(line, sizeof(line),
                  "Launcher display: display=%d/%d primary=%d scale=%.2f x=%d y=%d width=%d height=%d usable_x=%d "
                  "usable_y=%d usable_width=%d usable_height=%d",
                  display, displays, primary ? 1 : 0, scale, bounds.left, bounds.top, bounds.width(), bounds.height(),
                  usable.left, usable.top, usable.width(), usable.height());
    return line;
}

template <typename Settings>
WindowPlacement ReadPlacement(const Settings& settings) {
    WindowPlacement placement;
    placement.normal.left = settings.GetInt(kLauncherXKey, 0);
    placement.normal.top = settings.GetInt(kLauncherYKey, 0);
    placement.normal.right = placement.normal.left + settings.GetInt(kLauncherWidthKey, 0);
    placement.normal.bottom = placement.normal.top + settings.GetInt(kLauncherHeightKey, 0);
    placement.maximized = settings.GetBool(kLauncherMaximizedKey, false);
    placement.fullscreen = settings.GetBool(kLauncherFullscreenKey, false);
    return placement;
}

inline Values PlacementValues(const WindowPlacement& placement) {
    return {
        {kLauncherXKey, std::to_string(placement.normal.left)},
        {kLauncherYKey, std::to_string(placement.normal.top)},
        {kLauncherWidthKey, std::to_string(placement.normal.width())},
        {kLauncherHeightKey, std::to_string(placement.normal.height())},
        {kLauncherMaximizedKey, placement.maximized ? "1" : "0"},
        {kLauncherFullscreenKey, placement.fullscreen ? "1" : "0"},
    };
}

// Follows the window and says when its placement has changed and settled, so it is saved once and not on every move.
// A maximized window keeps the restored rectangle; a fullscreen one keeps both it and the maximized flag, and a minimized
// one keeps everything (SDL clears the maximized flag while the window is minimized).
class PlacementTracker {
public:
    explicit PlacementTracker(std::optional<WindowPlacement> saved = std::nullopt) : saved_(saved), current_(saved) {}

    void Observe(const WindowState& state, bool fullscreen, double now) {
        WindowPlacement next = current_.value_or(WindowPlacement{});
        if (!state.minimized) {
            next.fullscreen = fullscreen;
            if (!fullscreen) {
                next.maximized = state.maximized;
                if (!state.maximized) {
                    next.normal = state.rect;
                }
            }
        }
        if (!saved_) {
            saved_ = next;
        }
        if (!current_ || next != *current_) {
            current_ = next;
            changed_at_ = now;
        }
    }

    const std::optional<WindowPlacement>& Current() const { return current_; }

    std::optional<WindowPlacement> TakeSettled(double now) {
        if (!Dirty() || now - changed_at_ < kPlacementSaveDelaySeconds) {
            return std::nullopt;
        }
        return Flush();
    }

    std::optional<WindowPlacement> Flush() {
        if (!Dirty()) {
            return std::nullopt;
        }
        saved_ = current_;
        return saved_;
    }

private:
    bool Dirty() const { return current_ && current_ != saved_ && PlacementIsSet(*current_); }

    std::optional<WindowPlacement> saved_;
    std::optional<WindowPlacement> current_;
    double changed_at_ = 0.0;
};

} // namespace aln
