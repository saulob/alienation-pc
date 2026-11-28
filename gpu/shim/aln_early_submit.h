// SPDX-License-Identifier: GPL-2.0-or-later
// A buffer readback submits the open command buffer and waits for all of it, work the GPU could not start while it was
// only recorded. While readbacks wait for the GPU, recorded draws and dispatches are submitted early, so the GPU runs
// them while the CPU records more and the next wait covers less. Submission order and contents are unchanged.
#pragma once

#include <chrono>
#include <cstdint>
#include <limits>

namespace AlnEarlySubmit {

using Clock = std::chrono::steady_clock;

inline constexpr std::uint32_t MinCommands = 8;
inline constexpr Clock::duration MinRecording = std::chrono::microseconds(500);

/// Armed for a guest submission that waited for readbacks and for the one after it. Used only by the thread that
/// records at the time (the draw pipeline hands recording over with a drain).
class Policy {
public:
    /// After each recorded draw or dispatch; `tick` changes with every submission. True: submit now.
    template <typename Now>
    bool OnCommand(std::uint64_t tick, std::uint64_t readback_waits, Now&& now) {
        if (!armed_ && readback_waits == waits_at_end_) {
            return false;
        }
        if (tick != tick_) {
            tick_ = tick;
            commands_ = 0;
            started_ = now();
        }
        if (++commands_ < MinCommands) {
            return false;
        }
        return now() - started_ >= MinRecording;
    }

    void EndGuestSubmission(std::uint64_t readback_waits) {
        armed_ = readback_waits != waits_at_end_;
        waits_at_end_ = readback_waits;
    }

    [[nodiscard]] bool Armed(std::uint64_t readback_waits) const {
        return armed_ || readback_waits != waits_at_end_;
    }

private:
    std::uint64_t tick_ = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t waits_at_end_ = 0;
    std::uint32_t commands_ = 0;
    Clock::time_point started_{};
    bool armed_ = false;
};

} // namespace AlnEarlySubmit
