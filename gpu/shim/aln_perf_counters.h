// SPDX-License-Identifier: GPL-2.0-or-later
// Always-on counters and timings the performance monitor (aln_perf_monitor.h) reads once a guest frame. Each site
// costs one or two clock reads and relaxed atomics, and only where the work itself takes microseconds or more.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace AlnPerfCounters {

// Set on the GPU command thread: work there holds back the guest's frames; elsewhere it runs beside them.
inline thread_local bool gpu_command_thread = false;

struct Timed {
    std::atomic<std::uint64_t> count{0}, ns{0};
};

inline Timed acquire, queue_submit, present, image_upload, translation_blocking, translation_background,
    pipeline_blocking, pipeline_background, pipeline_restored;
inline std::atomic<std::uint64_t> invalidations{0}, gc_passes{0}, evictions{0}, recreations{0}, expansions{0},
    allocation_fallbacks{0}, video_starts{0};

inline std::uint64_t NowNs() {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count());
}

inline void Add(Timed& t, std::uint64_t ns) {
    t.count.fetch_add(1, std::memory_order_relaxed);
    t.ns.fetch_add(ns, std::memory_order_relaxed);
}

class Scoped {
public:
    explicit Scoped(Timed& t) : t_(t), start_(NowNs()) {}
    ~Scoped() { Add(t_, NowNs() - start_); }
    Scoped(const Scoped&) = delete;
    Scoped& operator=(const Scoped&) = delete;

private:
    Timed& t_;
    std::uint64_t start_;
};

// Shader translation and pipeline compilation, split by whether they held back the GPU command thread.
inline Timed& Translation() {
    return gpu_command_thread ? translation_blocking : translation_background;
}
inline Timed& PipelineCompile() {
    return gpu_command_thread ? pipeline_blocking : pipeline_background;
}

}  // namespace AlnPerfCounters
