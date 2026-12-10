// SPDX-License-Identifier: GPL-2.0-or-later
// A buffer readback submits the open command buffer and waits for all of it, work the GPU could not start while it was
// only recorded. While readbacks wait for the GPU, recorded draws and dispatches are submitted early, so the GPU runs
// them while the CPU records more and the next wait covers less. Submission order and contents are unchanged.
// Early submissions only pay off against a readback wait the GPU makes long: each one drains the recording thread and
// the host copies and restarts the command buffer, so a guest submission may spend on them at most a share of the wait
// it is expected to have (a GPU that keeps up and a CPU-bound scene get few).
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>

namespace AlnEarlySubmit {

using Clock = std::chrono::steady_clock;

inline constexpr std::uint32_t MinCommands = 8;
inline constexpr Clock::duration MinRecording = std::chrono::microseconds(500);
/// A wait this short is the GPU keeping up: splitting the frame would only add queue submissions.
inline constexpr std::uint64_t MinWaitNs = 500'000;
/// A long frame with a steady readback cost may flush many times; the cap keeps a stalled guest
/// thread from filling the queue with tiny submissions.
inline constexpr std::uint32_t MaxFlushesPerSubmission = 32;
/// The flushes of one guest submission may take up to 1/BudgetDivisor of its expected readback wait.
inline constexpr std::uint64_t BudgetDivisor = 4;

/// Armed for a guest submission that waited at least MinWaitNs for readbacks. A guest submission
/// is flushed repeatedly while armed, at most MaxFlushesPerSubmission times and within the time budget.
class Policy {
public:
    struct Stats {
        std::uint64_t submissions = 0, waited = 0, below_threshold = 0, flushes = 0, commands_at_flush = 0,
                      armed_unflushed = 0, flush_ns = 0, budget_limited = 0;
    };

    /// After each recorded draw or dispatch; `tick` changes with every submission. True: submit now, then OnFlushed.
    template <typename Now>
    bool OnCommand(std::uint64_t tick, std::uint64_t readback_wait_ns, Now&& now) {
        static_assert((MinCommands & (MinCommands - 1)) == 0);
        if (!Armed(readback_wait_ns) || flushes_this_submission_ >= MaxFlushesPerSubmission) {
            return false;
        }
        if (flush_spent_ns_ != 0 && flush_spent_ns_ >= Budget(readback_wait_ns)) {
            if (!budget_limited_this_submission_) {
                budget_limited_this_submission_ = true;
                ++stats_.budget_limited;
            }
            return false;
        }
        if (tick != tick_) {
            tick_ = tick;
            commands_ = 0;
            started_ = now();
        }
        if (++commands_ < MinCommands || (commands_ & (MinCommands - 1)) != 0) {
            return false;
        }
        if (now() - started_ < MinRecording) {
            return false;
        }
        flushed_since_end_ = true;
        ++flushes_this_submission_;
        ++stats_.flushes;
        stats_.commands_at_flush += commands_;
        return true;
    }

    /// The time the flush OnCommand asked for took, drain of the recording thread and queue submission included.
    void OnFlushed(std::uint64_t ns) {
        flush_spent_ns_ += ns;
        stats_.flush_ns += ns;
    }

    void EndGuestSubmission(std::uint64_t readback_wait_ns) {
        ++stats_.submissions;
        if (armed_ && !flushed_since_end_) {
            ++stats_.armed_unflushed;
        }
        wait_estimate_ns_ = (3 * wait_estimate_ns_ + WaitSinceEnd(readback_wait_ns)) / 4;
        armed_ = Waited(readback_wait_ns);
        if (armed_) {
            ++stats_.waited;
        } else if (readback_wait_ns >= waits_at_end_) {
            ++stats_.below_threshold;
        }
        waits_at_end_ = readback_wait_ns;
        flushes_this_submission_ = 0;
        flush_spent_ns_ = 0;
        flushed_since_end_ = false;
        budget_limited_this_submission_ = false;
    }

    [[nodiscard]] bool Armed(std::uint64_t readback_wait_ns) const {
        return armed_ || Waited(readback_wait_ns);
    }

    [[nodiscard]] Stats GetStats() const {
        return stats_;
    }

private:
    [[nodiscard]] std::uint64_t WaitSinceEnd(std::uint64_t readback_wait_ns) const {
        return readback_wait_ns >= waits_at_end_ ? readback_wait_ns - waits_at_end_ : 0;
    }

    [[nodiscard]] bool Waited(std::uint64_t readback_wait_ns) const {
        return WaitSinceEnd(readback_wait_ns) >= MinWaitNs;
    }

    [[nodiscard]] std::uint64_t Budget(std::uint64_t readback_wait_ns) const {
        return std::max(wait_estimate_ns_, WaitSinceEnd(readback_wait_ns)) / BudgetDivisor;
    }

    std::uint64_t tick_ = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t waits_at_end_ = 0;
    std::uint64_t wait_estimate_ns_ = 0;
    std::uint64_t flush_spent_ns_ = 0;
    std::uint32_t commands_ = 0;
    std::uint32_t flushes_this_submission_ = 0;
    Clock::time_point started_{};
    bool armed_ = false;
    bool flushed_since_end_ = false;
    bool budget_limited_this_submission_ = false;
    Stats stats_{};
};

} // namespace AlnEarlySubmit
