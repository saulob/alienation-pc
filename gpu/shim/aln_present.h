// SPDX-License-Identifier: GPL-2.0-or-later
// Swapchain and flip pacing choices that need no Vulkan device (tests/present_tests.cpp).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <optional>
#include <string>
#include <utility>

namespace AlnPresent {

#ifdef _WIN32
inline constexpr bool kWindows = true;
#else
inline constexpr bool kWindows = false;
#endif

/// Values of VkPresentModeKHR.
enum class Mode : int { Immediate = 0, Mailbox = 1, Fifo = 2 };

/// VSync on is Fifo (no tearing, waits for the display); off is Mailbox when the surface has it, else Immediate
/// (tearing allowed), else Fifo.
inline Mode ChooseMode(bool vsync, bool has_mailbox, bool has_immediate) {
    if (vsync) {
        return Mode::Fifo;
    }
    if (has_mailbox) {
        return Mode::Mailbox;
    }
    return has_immediate ? Mode::Immediate : Mode::Fifo;
}

/// Gamescope (Steam Deck Gaming Mode) sets GAMESCOPE_WAYLAND_DISPLAY for the processes it runs.
inline bool IsGamescope(const char* gamescope_wayland_display, bool windows) {
    return !windows && gamescope_wayland_display && *gamescope_wayland_display;
}

/// This process runs under Gamescope: the only switch for the low-latency swapchain and flip pacing.
inline bool GamescopeSession() {
    static const bool session = IsGamescope(std::getenv("GAMESCOPE_WAYLAND_DISPLAY"), kWindows);
    return session;
}

/// A Gamescope session, Proton's included, shows only this game and may not report it focused.
inline bool SessionAlwaysFocused(const char* gamescope_wayland_display, const char* current_desktop) {
    return IsGamescope(gamescope_wayland_display, false) || (current_desktop && std::strstr(current_desktop, "gamescope"));
}

inline bool SessionAlwaysFocused() {
    static const bool session =
        SessionAlwaysFocused(std::getenv("GAMESCOPE_WAYLAND_DISPLAY"), std::getenv("XDG_CURRENT_DESKTOP"));
    return session;
}

/// One image beyond the surface minimum to work on. Gamescope queues frames in its compositor and already reports a
/// 3-image minimum, so there the extra image only adds a frame of latency; never a single image.
inline std::uint32_t ImageCount(std::uint32_t surface_min, std::uint32_t surface_max, bool gamescope) {
    std::uint32_t count = gamescope ? std::max(surface_min, 2u) : surface_min + 1;
    if (surface_max > 0) {
        count = std::min(count, surface_max);
    }
    return count;
}

/// Work for the swap thread; the caller locks. A flip takes the place of one that still waits, so a display, frame limit
/// or layer slower than the game shows fewer frames and never holds the game back.
template <typename Work>
class SwapQueue {
public:
    /// The flip that will not be shown any more, if one was waiting.
    std::optional<Work> PushFlip(Work work) {
        for (Entry& entry : entries) {
            if (entry.flip) {
                return std::exchange(entry.work, std::move(work));
            }
        }
        entries.push_back({std::move(work), true});
        return std::nullopt;
    }

    /// Refused while anything is queued or running.
    bool PushRedraw(Work work) {
        if (busy || !entries.empty()) {
            return false;
        }
        entries.push_back({std::move(work), false});
        return true;
    }

    Work Take() {
        Entry entry = std::move(entries.front());
        entries.pop_front();
        busy = true;
        return std::move(entry.work);
    }

    void Finished() {
        busy = false;
    }

    bool Empty() const {
        return entries.empty();
    }

    std::size_t Size() const {
        return entries.size();
    }

private:
    struct Entry {
        Work work;
        bool flip;
    };

    std::deque<Entry> entries;
    bool busy = false;
};

/// A swapchain acquire or present result as the frame sees it. OutOfDate also covers a lost surface.
enum class SwapResult { Success, Suboptimal, OutOfDate, Failure };

struct SwapStep {
    bool usable;   ///< acquire: the image can be drawn and presented; present: the image was queued for display
    bool recreate; ///< the swapchain is to be recreated once the frame in hand is presented
};

/// Values of VkResult.
inline constexpr int kVkSuccess = 0;
inline constexpr int kVkErrorUnknown = -13;
inline constexpr int kVkErrorSurfaceLost = -1000000000;
inline constexpr int kVkSuboptimal = 1000001003;
inline constexpr int kVkErrorOutOfDate = -1000001004;

inline SwapResult ClassifyAcquire(int vk_result) {
    switch (vk_result) {
    case kVkSuccess:
        return SwapResult::Success;
    case kVkSuboptimal:
        return SwapResult::Suboptimal;
    case kVkErrorOutOfDate:
    case kVkErrorSurfaceLost:
    case kVkErrorUnknown:
        return SwapResult::OutOfDate;
    default:
        return SwapResult::Failure;
    }
}

inline SwapResult ClassifyPresent(int vk_result) {
    switch (vk_result) {
    case kVkSuccess:
        return SwapResult::Success;
    case kVkSuboptimal:
        return SwapResult::Suboptimal;
    case kVkErrorOutOfDate:
        return SwapResult::OutOfDate;
    default:
        return SwapResult::Failure;
    }
}

/// The acquire handed out an image and will signal its semaphore: it is drawn and presented, suboptimal or not.
inline bool AcquireHandsOutImage(SwapResult result) {
    return result == SwapResult::Success || result == SwapResult::Suboptimal;
}

/// Suboptimal is a success code that asks for one recreation. A replacement that is suboptimal again is kept until a
/// clean frame, or a compositor that always reports it (Gamescope) would get a new swapchain every frame. Suboptimal
/// recreations are also kept kOptionalSpacing presents apart, so a surface alternating clean and suboptimal frames
/// cannot recreate every other frame. A required recreation (out of date, resize, VSync, HDR) is never held back.
class SwapchainHealth {
public:
    static constexpr std::uint32_t kOptionalSpacing = 240;

    SwapStep Acquire(SwapResult result) {
        clean_acquire = result == SwapResult::Success;
        return Step(result);
    }

    SwapStep Present(SwapResult result) {
        presents_since_optional = std::min(presents_since_optional + 1, kOptionalSpacing);
        if (result == SwapResult::Success && clean_acquire) {
            replaced_suboptimal = false;
        }
        return Step(result);
    }

    void Recreated() {
        const bool optional = recreate && suboptimal_only;
        replaced_suboptimal = optional;
        presents_since_optional = optional ? 0 : kOptionalSpacing;
        recreate = false;
        suboptimal_only = false;
        clean_acquire = false;
    }

    bool NeedsRecreation() const {
        return recreate;
    }

private:
    SwapStep Step(SwapResult result) {
        switch (result) {
        case SwapResult::Success:
            return {true, recreate};
        case SwapResult::Suboptimal:
            if (!replaced_suboptimal && !recreate && presents_since_optional >= kOptionalSpacing) {
                recreate = true;
                suboptimal_only = true;
            }
            return {true, recreate};
        case SwapResult::OutOfDate:
            recreate = true;
            suboptimal_only = false;
            return {false, true};
        case SwapResult::Failure:
            break;
        }
        return {false, recreate};
    }

    bool recreate = false;
    bool suboptimal_only = false;     ///< only a suboptimal result asked for the pending recreation
    bool replaced_suboptimal = false; ///< this swapchain replaced a suboptimal one and stays even if suboptimal
    bool clean_acquire = false;
    std::uint32_t presents_since_optional = kOptionalSpacing;
};

/// Linux session facts that change presentation; values that look like paths are not shown.
template <typename GetEnv>
std::string DescribeSession(bool gamescope, GetEnv get_env) {
    static constexpr const char* names[] = {
        "GAMESCOPE_WAYLAND_DISPLAY", "XDG_CURRENT_DESKTOP", "XDG_SESSION_TYPE", "SteamDeck", "SteamGamepadUI",
        "ENABLE_GAMESCOPE_WSI", "DISABLE_GAMESCOPE_WSI", "GAMESCOPE_WSI_MIN_IMAGE_COUNT",
        "GAMESCOPE_WSI_ENSURE_MIN_IMAGE_COUNT", "GAMESCOPE_WSI_FRAME_LIMITER_AWARE", "GAMESCOPE_LIMITER_FILE",
        "MESA_VK_WSI_PRESENT_MODE", "vk_x11_override_min_image_count", "vk_xwayland_wait_ready", "MANGOHUD",
        "LD_PRELOAD", "VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE", "VK_LOADER_LAYERS_DISABLE", "OBS_VKCAPTURE",
    };
    std::string text = gamescope ? "Gamescope yes (flip pacing on)" : "Gamescope no";
    for (const char* name : names) {
        const char* value = get_env(name);
        if (!value) {
            continue;
        }
        const bool hidden = std::strpbrk(value, "/\\") || std::strlen(value) > 40;
        text += std::string(", ") + name + "=" + (hidden ? "(set)" : value);
    }
    return text;
}

} // namespace AlnPresent
