// SPDX-License-Identifier: GPL-2.0-or-later
// Where the game's frames spend their time, always on: each value costs one or two clock reads and one relaxed add, a few
// times a frame. The present thread reads and empties the window once a minute for two log lines.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace AlnPacingStats {

enum Series : unsigned {
    GameWork,      // the game's submitting thread, one frame without its waits below
    FlipWait,      // its waits for events: the flip of an earlier frame
    SubmitWait,    // its waits for the GPU command thread to finish the last frame
    VblankWait,    // its whole-vblank waits while submissions are closed
    CommandFinish, // GPU command thread, from a frame's last submission until it is through with the frame
    LabelWait,     // within that: a display buffer that is still shown
    FlipLate,      // flips completed after their vblank, by how much
    VblankInterval,
    Acquire,
    Present,
    QueueLock, // submissions that found the Vulkan queue in use by another thread
    SeriesCount
};

struct Summary {
    std::uint64_t count = 0;
    double total_ms = 0, average_ms = 0, p95_ms = 0, p99_ms = 0, worst_ms = 0;
};

inline std::uint64_t NowNs() {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count());
}

// Quarter milliseconds up to 100 ms, the rest in the last bucket. A percentile is its bucket's upper edge.
class Histogram {
public:
    static constexpr std::uint64_t kBucketNs = 250'000;
    static constexpr std::size_t kBuckets = 401;

    void Add(std::uint64_t ns) {
        buckets_[std::min<std::uint64_t>(ns / kBucketNs, kBuckets - 1)].fetch_add(1, std::memory_order_relaxed);
        total_ns_.fetch_add(ns, std::memory_order_relaxed);
        std::uint64_t worst = worst_ns_.load(std::memory_order_relaxed);
        while (ns > worst && !worst_ns_.compare_exchange_weak(worst, ns, std::memory_order_relaxed)) {
        }
    }

    Summary Take() {
        std::array<std::uint32_t, kBuckets> counts;
        Summary s;
        for (std::size_t i = 0; i < kBuckets; ++i) {
            counts[i] = buckets_[i].exchange(0, std::memory_order_relaxed);
            s.count += counts[i];
        }
        s.total_ms = double(total_ns_.exchange(0, std::memory_order_relaxed)) / 1e6;
        s.worst_ms = double(worst_ns_.exchange(0, std::memory_order_relaxed)) / 1e6;
        if (s.count != 0) {
            s.average_ms = s.total_ms / double(s.count);
            s.p95_ms = Percentile(counts, s, 95);
            s.p99_ms = Percentile(counts, s, 99);
        }
        return s;
    }

private:
    static double Percentile(const std::array<std::uint32_t, kBuckets>& counts, const Summary& s, unsigned percent) {
        const std::uint64_t rank = (s.count * percent + 99) / 100;
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i + 1 < kBuckets; ++i) {
            seen += counts[i];
            if (seen >= rank) {
                return std::min(double((i + 1) * kBucketNs) / 1e6, s.worst_ms);
            }
        }
        return s.worst_ms;
    }

    std::array<std::atomic<std::uint32_t>, kBuckets> buckets_{};
    std::atomic<std::uint64_t> total_ns_{0}, worst_ns_{0};
};

inline std::array<Histogram, SeriesCount> series;
inline std::atomic<std::uint32_t> present_queue_worst{0};
inline std::atomic<std::uint64_t> replaced{0}; ///< frames a newer one replaced before the presenter took them, all session
inline std::atomic<int> present_mode{-1}; ///< VkPresentModeKHR of the swapchain

inline void Add(Series which, std::uint64_t ns) {
    series[which].Add(ns);
}

inline void NotePresentQueue(std::size_t size) {
    std::uint32_t worst = present_queue_worst.load(std::memory_order_relaxed);
    while (size > worst &&
           !present_queue_worst.compare_exchange_weak(worst, std::uint32_t(size), std::memory_order_relaxed)) {
    }
}

class Scoped {
public:
    explicit Scoped(Series which) : which_(which), start_(NowNs()) {}
    ~Scoped() { Add(which_, NowNs() - start_); }
    Scoped(const Scoped&) = delete;
    Scoped& operator=(const Scoped&) = delete;

private:
    Series which_;
    std::uint64_t start_;
};

// One frame of the thread that submits it, from sceGnmSubmitDone to the next: what it waited for, and the rest as work.
class GameFrame {
public:
    void Waited(Series wait, std::uint64_t ns) { waits_[wait - FlipWait] += ns; }

    void End(std::uint64_t now) {
        if (start_ != 0) {
            std::uint64_t waited = 0;
            for (unsigned i = 0; i < waits_.size(); ++i) {
                Add(Series(FlipWait + i), waits_[i]);
                waited += waits_[i];
            }
            const std::uint64_t frame = now - start_;
            Add(GameWork, frame > waited ? frame - waited : 0);
        }
        start_ = now;
        waits_ = {};
    }

private:
    std::uint64_t start_ = 0;
    std::array<std::uint64_t, VblankWait - FlipWait + 1> waits_{};
};

inline thread_local GameFrame game_frame;

class GameWait {
public:
    explicit GameWait(Series wait) : wait_(wait), start_(NowNs()) {}
    ~GameWait() { game_frame.Waited(wait_, NowNs() - start_); }
    GameWait(const GameWait&) = delete;
    GameWait& operator=(const GameWait&) = delete;

private:
    Series wait_;
    std::uint64_t start_;
};

// A span that begins on one thread and ends on another; an end without a beginning counts nothing.
class Span {
public:
    void Begin() { since_.store(NowNs(), std::memory_order_relaxed); }
    void End(Series which) {
        if (const std::uint64_t since = since_.exchange(0, std::memory_order_relaxed)) {
            Add(which, NowNs() - since);
        }
    }

private:
    std::atomic<std::uint64_t> since_{0};
};

struct Window {
    std::array<Summary, SeriesCount> s{};
    std::uint64_t on_time = 0, late = 0, missed = 0, replaced = 0;
    std::uint32_t present_queue = 0;
    int present_mode = -1;
    double display_hz = 0;
};

inline Window TakeWindow() {
    Window w;
    for (unsigned i = 0; i < SeriesCount; ++i) {
        w.s[i] = series[i].Take();
    }
    w.present_queue = present_queue_worst.exchange(0, std::memory_order_relaxed);
    w.present_mode = present_mode.load(std::memory_order_relaxed);
    return w;
}

inline std::string Text(const Summary& s) {
    char text[96];
    std::snprintf(text, sizeof(text), "%.1f/%.1f/%.1f/%.1f (%.1f s)", s.average_ms, s.p95_ms, s.p99_ms, s.worst_ms,
                  s.total_ms / 1000.0);
    return text;
}

inline std::string FrameLine(const Window& w) {
    char text[768];
    std::snprintf(text, sizeof(text),
                  "Frame time, ms a frame, average/P95/P99/worst (total): game thread work %s, waiting for its flip %s, for "
                  "the GPU command thread %s, for a whole vblank %s; GPU command thread after the submission %s, of it "
                  "display buffer waits %s in %llu frames; the threads overlap",
                  Text(w.s[GameWork]).c_str(), Text(w.s[FlipWait]).c_str(), Text(w.s[SubmitWait]).c_str(),
                  Text(w.s[VblankWait]).c_str(), Text(w.s[CommandFinish]).c_str(), Text(w.s[LabelWait]).c_str(),
                  static_cast<unsigned long long>(w.s[LabelWait].count));
    return text;
}

inline std::string PaceLine(const Window& w) {
    const char* mode = w.present_mode == 0   ? "Immediate"
                       : w.present_mode == 1 ? "Mailbox"
                       : w.present_mode == 2 ? "Fifo"
                                             : "not known";
    char text[1024];
    std::snprintf(text, sizeof(text),
                  "Frame pacing: %llu flips on their vblank, %llu after it by %s ms, %llu slots missed, %llu frames not shown "
                  "(the presenter still had an older one); vblank interval %s; acquire %s, present %s, queue lock contended %llu "
                  "times %s; present queue at most %u; present mode %s, display %.2f Hz",
                  static_cast<unsigned long long>(w.on_time), static_cast<unsigned long long>(w.late),
                  Text(w.s[FlipLate]).c_str(), static_cast<unsigned long long>(w.missed),
                  static_cast<unsigned long long>(w.replaced),
                  Text(w.s[VblankInterval]).c_str(), Text(w.s[Acquire]).c_str(), Text(w.s[Present]).c_str(),
                  static_cast<unsigned long long>(w.s[QueueLock].count), Text(w.s[QueueLock]).c_str(), w.present_queue,
                  mode, w.display_hz);
    return text;
}

} // namespace AlnPacingStats
