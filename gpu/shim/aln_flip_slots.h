// SPDX-License-Identifier: GPL-2.0-or-later
// When the game's flips complete and when it may submit its next frame. Every flip_rate + 1 vblanks open a slot for one
// flip: on time at the vblank or, for a frame that just missed it, as soon as the frame is ready. An unused slot is lost
// and never made up, so the game cannot run faster than its own rate.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>

namespace AlnFlipSlots {

using Clock = std::chrono::steady_clock;

// Whether the game uses its slots, for the thread that submits its frames.
class Pace {
public:
    static constexpr std::uint32_t kSettledSlots = 60;

    // Waiting for the next vblank costs nothing while a finished flip waits for it too, or while no slot was lost lately.
    bool VblankWaitIsFree() const {
        return ready.load(std::memory_order_relaxed) != 0 || kept.load(std::memory_order_relaxed) >= kSettledSlots;
    }

    std::atomic<std::uint32_t> ready{0}; ///< finished flips waiting for a slot
    std::atomic<std::uint32_t> kept{0};  ///< slots since the last unused one
    std::atomic<std::uint64_t> on_time{0}, late{0};
    std::atomic<std::uint64_t> missed{0}; ///< unused slots between two flips; a longer gap is a pause
};

inline Pace pace;

struct Slot {
    std::uint64_t vblank = 0; ///< the count of the vblank that opened it
    std::chrono::nanoseconds late{0};
};

// The finished flips in the order the game made them. `held` tells that the presenter has no room yet; `complete` ends
// one flip. Neither runs on two threads at once.
template <typename Request>
class FlipQueue {
public:
    enum class Result { NoSlot, Held, Empty, Completed };
    static constexpr std::uint64_t kPauseSlots = 30;

    explicit FlipQueue(Pace& pace) : pace_(pace) {}

    void Push(Request request) {
        std::scoped_lock lock{queue_mutex_};
        ready_.push_back(std::move(request));
        pace_.ready.store(static_cast<std::uint32_t>(ready_.size()), std::memory_order_relaxed);
    }

    // The vblank thread, once a vblank. Empty only at a vblank that opens a slot.
    template <typename Held, typename Complete>
    Result AtVblank(std::uint64_t vblank, int flip_rate, Clock::time_point now, Held&& held, Complete&& complete) {
        std::scoped_lock turn{turn_mutex_};
        const bool due = vblank % (static_cast<std::uint64_t>(flip_rate) + 1) == 0;
        if (due) {
            OpenSlot(vblank, now);
        }
        const Result result = UseSlot(now, held, complete);
        return result == Result::Empty && !due ? Result::NoSlot : result;
    }

    // The thread that finished a frame, after Push.
    template <typename Held, typename Complete>
    Result AtReady(Clock::time_point now, Held&& held, Complete&& complete) {
        std::scoped_lock turn{turn_mutex_};
        return UseSlot(now, held, complete);
    }

    // The rest of the current slot is not used.
    void CloseSlot() {
        std::scoped_lock turn{turn_mutex_};
        open_ = false;
    }

    // No flip completes while this is held.
    std::unique_lock<std::mutex> Hold() { return std::unique_lock{turn_mutex_}; }

private:
    void OpenSlot(std::uint64_t vblank, Clock::time_point now) {
        const std::uint32_t kept = pace_.kept.load(std::memory_order_relaxed);
        if (open_) {
            ++unused_;
            pace_.kept.store(0, std::memory_order_relaxed);
        } else {
            pace_.kept.store(std::min(kept + 1, Pace::kSettledSlots), std::memory_order_relaxed);
        }
        open_ = true;
        vblank_ = vblank;
        opened_ = now;
    }

    template <typename Held, typename Complete>
    Result UseSlot(Clock::time_point now, Held& held, Complete& complete) {
        if (!open_) {
            return Result::NoSlot;
        }
        if (held()) {
            return Result::Held;
        }
        Request request;
        {
            std::scoped_lock lock{queue_mutex_};
            if (ready_.empty()) {
                return Result::Empty;
            }
            request = std::move(ready_.front());
            ready_.pop_front();
            pace_.ready.store(static_cast<std::uint32_t>(ready_.size()), std::memory_order_relaxed);
        }
        open_ = false;
        if (unused_ <= kPauseSlots) {
            pace_.missed.fetch_add(unused_, std::memory_order_relaxed);
        }
        unused_ = 0;
        const Slot slot{vblank_, std::max<std::chrono::nanoseconds>(now - opened_, std::chrono::nanoseconds(0))};
        (slot.late.count() > 0 ? pace_.late : pace_.on_time).fetch_add(1, std::memory_order_relaxed);
        complete(request, slot);
        return Result::Completed;
    }

    Pace& pace_;
    std::mutex turn_mutex_; ///< before every other lock of a flip
    std::mutex queue_mutex_;
    std::deque<Request> ready_;
    bool open_ = false; ///< with the rest, under turn_mutex_
    std::uint64_t vblank_ = 0, unused_ = 0;
    Clock::time_point opened_{};
};

// sceGnmSubmitDone closes submissions until the GPU command thread has finished the frame.
class SubmitLock {
public:
    enum class Answer { Allowed, WaitForVblank, WaitForOpen };

    // The engine meets a "no" with a wait for the next vblank. Submissions that open just after one then stay unused for
    // nearly a whole vblank, so a game that loses slots waits for exactly the opening.
    static Answer Ask(bool closed, const Pace& pace) {
        if (!closed) {
            return Answer::Allowed;
        }
        return pace.VblankWaitIsFree() ? Answer::WaitForVblank : Answer::WaitForOpen;
    }

    void Close() {
        std::scoped_lock lock{mutex_};
        closed_ = true;
    }

    void Open() {
        std::scoped_lock lock{mutex_};
        closed_ = false;
        opened_.notify_all();
    }

    void Wait() {
        std::unique_lock lock{mutex_};
        opened_.wait(lock, [this] { return !closed_; });
    }

    bool Allowed(const Pace& pace) {
        std::unique_lock lock{mutex_};
        const Answer answer = Ask(closed_, pace);
        if (answer == Answer::WaitForOpen) {
            opened_.wait(lock, [this] { return !closed_; });
        }
        return answer != Answer::WaitForVblank;
    }

private:
    std::mutex mutex_;
    std::condition_variable opened_;
    bool closed_ = false;
};

} // namespace AlnFlipSlots
