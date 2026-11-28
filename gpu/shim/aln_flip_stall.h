// Where a guest flip is held when the game's own flip wait times out (one bounded line, see
// boot_diagnostic.c). Stamps are steady_clock ns; 0 means "not now".
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include "aln_toggles.h"

namespace AlnFlipStall {

inline std::atomic<std::uint64_t> request_pushed_ns{0}, flip_taken_ns{0}, deferrals{0}, deferred_since_ns{0},
    swap_busy_since_ns{0}, label_wait_since_ns{0}, frame_wait_since_ns{0}, tick_waits_running{0},
    tick_wait_since_ns{0};

// One thread at a time per stamp (the GPU command thread, the presenter thread).
class Waiting {
public:
    explicit Waiting(std::atomic<std::uint64_t>& since) : since_(since) {
        since_.store(AlnStats::SteadyNs(), std::memory_order_relaxed);
    }
    ~Waiting() { since_.store(0, std::memory_order_relaxed); }
    Waiting(const Waiting&) = delete;
    Waiting& operator=(const Waiting&) = delete;

private:
    std::atomic<std::uint64_t>& since_;
};

// Any number of threads; the stamp is the start of the current run of waits. The count and the stamp change together
// under one lock: the last wait ending while another begins must not leave a running wait without its stamp.
inline std::mutex tick_wait_lock;

class TickWait {
public:
    TickWait() {
        const std::lock_guard<std::mutex> hold(tick_wait_lock);
        if (tick_waits_running.fetch_add(1, std::memory_order_relaxed) == 0) {
            tick_wait_since_ns.store(AlnStats::SteadyNs(), std::memory_order_relaxed);
        }
    }
    ~TickWait() {
        const std::lock_guard<std::mutex> hold(tick_wait_lock);
        if (tick_waits_running.fetch_sub(1, std::memory_order_relaxed) == 1) {
            tick_wait_since_ns.store(0, std::memory_order_relaxed);
        }
    }
    TickWait(const TickWait&) = delete;
    TickWait& operator=(const TickWait&) = delete;
};

inline void NoteDeferral(bool deferred) {
    if (!deferred) {
        deferred_since_ns.store(0, std::memory_order_relaxed);
        return;
    }
    deferrals.fetch_add(1, std::memory_order_relaxed);
    std::uint64_t none = 0;
    deferred_since_ns.compare_exchange_strong(none, AlnStats::SteadyNs(), std::memory_order_relaxed);
}

// Counts the driver reads under its own locks; -1 when a lock was busy and the value was not read.
struct DriverState {
    std::uint64_t flips = 0, vblanks = 0;
    std::int64_t pending = -1, gc_queue = -1, requests = -1, swap_queue = -1;
    int flip_rate = 0, frame_rate = 0;
    unsigned cadence = 0;
    double display_hz = 0.0;
    bool gamescope = false;
};

inline std::int64_t AgeMs(std::uint64_t since_ns, std::uint64_t now_ns) {
    if (since_ns == 0) {
        return -1;
    }
    return now_ns > since_ns ? std::int64_t((now_ns - since_ns) / 1000000) : 0;
}

inline void FormatAge(char* out, std::size_t size, std::int64_t ms, const char* none, const char* suffix = "") {
    if (ms < 0) {
        std::snprintf(out, size, "%s", none);
    } else {
        std::snprintf(out, size, "%lld ms%s", static_cast<long long>(ms), suffix);
    }
}

inline void Format(const DriverState& s, std::uint64_t now_ns, char* out, std::size_t size) {
    char pushed[40], taken[40], deferred[32], busy[32], label[32], frame[32], ticks[48];
    FormatAge(pushed, sizeof(pushed), AgeMs(request_pushed_ns.load(std::memory_order_relaxed), now_ns), "never", " ago");
    FormatAge(taken, sizeof(taken), AgeMs(flip_taken_ns.load(std::memory_order_relaxed), now_ns), "never", " ago");
    FormatAge(deferred, sizeof(deferred), AgeMs(deferred_since_ns.load(std::memory_order_relaxed), now_ns), "not now");
    FormatAge(busy, sizeof(busy), AgeMs(swap_busy_since_ns.load(std::memory_order_relaxed), now_ns), "idle");
    FormatAge(label, sizeof(label), AgeMs(label_wait_since_ns.load(std::memory_order_relaxed), now_ns), "no");
    FormatAge(frame, sizeof(frame), AgeMs(frame_wait_since_ns.load(std::memory_order_relaxed), now_ns), "no");
    const std::uint64_t running = tick_waits_running.load(std::memory_order_relaxed);
    const std::int64_t tick_ms = AgeMs(tick_wait_since_ns.load(std::memory_order_relaxed), now_ns);
    if (running == 0) {
        std::snprintf(ticks, sizeof(ticks), "none");
    } else {
        std::snprintf(ticks, sizeof(ticks), "%llu for %lld ms", static_cast<unsigned long long>(running),
                      static_cast<long long>(tick_ms < 0 ? 0 : tick_ms));
    }
    std::snprintf(out, size,
                  "VideoOut flips %llu, pending %lld (EOP %lld), requests queued %lld, last request %s, last flip taken "
                  "%s, vblank %llu, flip rate %d; presenter queue %lld, busy %s; Gamescope deferrals %llu "
                  "(deferring for %s); GPU command thread: display buffer label wait %s, free frame wait %s; GPU tick "
                  "waits %s; frame rate %d, repeat cadence %u, Gamescope %s, display %.2f Hz",
                  static_cast<unsigned long long>(s.flips), static_cast<long long>(s.pending),
                  static_cast<long long>(s.gc_queue), static_cast<long long>(s.requests), pushed, taken,
                  static_cast<unsigned long long>(s.vblanks), s.flip_rate, static_cast<long long>(s.swap_queue), busy,
                  static_cast<unsigned long long>(deferrals.load(std::memory_order_relaxed)), deferred, label, frame,
                  ticks, s.frame_rate, s.cadence, s.gamescope ? "yes" : "no", s.display_hz);
}

} // namespace AlnFlipStall
