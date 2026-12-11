// SPDX-License-Identifier: GPL-2.0-or-later
// Automatic performance incidents, always on: guest frame completion times against the game's own frame rate
// (vblank rate / (flip rate + 1)). Slow single frames, FPS drops in 250 ms and 1 s windows and periods without frames
// each become a PERFORMANCE INCIDENT in the log with the 5 s before and after, the slow frames and the measured costs.
// The GPU command thread only stores a frame sample; the monitor's own thread detects and writes.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace AlnPerf {

// Cumulative counters, read once a frame. Time is in nanoseconds unless named otherwise.
enum Metric : unsigned {
    GpuCpuUs,  // GPU command thread CPU time (user + system)
    GpuIdleNs, // GPU command thread waiting for guest submissions
    GpuTickWaitNs,
    RecordingWaitNs,
    HostCopyWaitNs,
    PresentWaits,
    PresentWaitNs,
    Draws,
    Dispatches,
    Submissions,
    Readbacks,
    ReadbackWaits,
    ReadbackWaitNs,
    ReadbackBytes,
    BatchedWaits,
    FullOverwrites,
    EarlySubmits,
    ImageUploadBytes,
    BufferUploadBytes,
    PipelinesBuilt,
    IndirectDraws,
    IndirectDispatches,
    MissedInvalidations,
    StaleTextures,
    Steps,
    SkippedSteps,
    StepperUs,
    Captures,
    DeviceImageBytes, // a level, not a count
    AcquireNs,
    QueueSubmitNs,
    PresentNs,
    Uploads,
    UploadNs,
    Invalidations,
    GcPasses,
    Evictions,
    Recreations,
    Expansions,
    AllocationFallbacks,
    TranslationsBlocking,
    TranslationBlockingNs,
    TranslationsBackground,
    TranslationBackgroundNs,
    PipelinesBlocking,
    PipelineBlockingNs,
    PipelinesBackground,
    PipelineBackgroundNs,
    PipelinesRestored,
    FileReads,
    FileReadBytes,
    FileReadNs,
    SaveOps,
    SaveNs,
    VideoStarts,
    GpuCpuCycles, // exact thread cycles (Windows QueryThreadCycleTime); 0 elsewhere
    DrawRecordingBusyNs, // draw recording thread running packets
    DrawRecordingWaitNs, // GPU command thread waiting for the draw recording thread
    RecorderBusyNs,      // Vulkan recording thread executing chunks
    EarlySubmitNs,       // flushes of early submission, their waits included
    GpuBusyNs,           // GPU execution of draw submissions, from GPU timestamps (AlnGpuTime)
    GpuTimedSubmissions,
    GpuUntimedSubmissions,
    GpuDetailFrames,     // frames that also stamped categories
    GpuDetailBusyNs,
    GpuOtherNs,          // per category on those frames, in AlnGpuTime::Category order
    GpuRenderPassNs,
    GpuComputeNs,
    GpuGdsComputeNs,
    GpuPostProcessNs,
    MetricCount
};

enum ContextBit : std::uint32_t {
    Video = 1,     // the game plays a video (AvPlayer)
    Unfocused = 2, // the window lost focus
    Minimized = 4,
    ShuttingDown = 8,
};
inline constexpr std::uint32_t ExpectedPause = Video | Unfocused | Minimized | ShuttingDown;

inline std::atomic<std::uint32_t> context{0};
// Bits set since the last guest frame: a window minimized and restored between two frames still explains the gap.
inline std::atomic<std::uint32_t> context_recent{0};
inline void SetContext(std::uint32_t bit, bool on) {
    if (on) {
        context.fetch_or(bit, std::memory_order_relaxed);
        context_recent.fetch_or(bit, std::memory_order_relaxed);
    } else {
        context.fetch_and(~bit, std::memory_order_relaxed);
    }
}

// The context of the frame that completes now.
inline std::uint32_t FrameContext() {
    return context.load(std::memory_order_relaxed) | context_recent.exchange(0, std::memory_order_relaxed);
}

using Metrics = std::array<std::uint64_t, MetricCount>;

struct Sample {
    std::uint64_t ns = 0, frame = 0;
    double target = 0;
    std::uint32_t context = 0;
    Metrics m{};
};

// The live state while no frame completes: what the GPU command thread does and the counters right now.
struct StallProbe {
    std::uint64_t gpu_idle_since_ns = 0, pipeline_builds_running = 0;
    bool has_metrics = false;
    Metrics m{};
};

struct Options {
    double warning = 0.85, severe = 0.70, recovered = 0.92;
    double stutter = 1.95; // one missed refresh at a vblank-locked rate is just under 2x after timer jitter
    double late = 1.15;    // a frame this much over its time counts toward a short drop
    std::uint64_t late_frames = 4; // a 250 ms window below the warning rate needs this many late frames
    std::uint64_t major_ns = 100000000, stall_ns = 250000000;
    std::uint64_t before_ns = 5000000000ull, after_ns = 5000000000ull, recovery_ns = 1000000000;
    std::uint64_t settle_ns = 1000000000; // after a target change or a pause, before windows are compared
    std::size_t full_stutters = 60, full_warnings = 40, full_severe = 200, compact_lines = 600, rows = 48;
    std::size_t slow_frames_kept = 6;
    std::uint64_t aggregate_ns = 60000000000ull, summary_ns = 300000000000ull;
};

inline std::string Fmt(const char* format, auto... args) {
    char text[900];
    const int n = std::snprintf(text, sizeof(text), format, args...);
    return std::string(text, std::size_t(std::clamp(n, 0, int(sizeof(text)) - 1)));
}

inline double Ms(std::uint64_t ns) {
    return double(ns) / 1e6;
}

inline unsigned long long U(std::uint64_t v) {
    return static_cast<unsigned long long>(v);
}

// A stretch of frames: how many, how long, the slowest, and what the counters did.
struct Span {
    std::uint64_t start_ns = 0, end_ns = 0, frames = 0, worst_ns = 0, worst_frame = 0, stutters = 0, over_major = 0,
                  over_stall = 0, first_frame = 0, last_frame = 0, busy_ns = 0;
    double expected_frames = 0, target = 0;
    Metrics d{};
    std::uint64_t vram = 0;

    void Add(std::uint64_t ns, std::uint64_t frame, double target_fps, std::uint64_t dt, double expected_ns,
             const Metrics& delta, std::uint64_t vram_now, const Options& o) {
        if (frames == 0) {
            start_ns = ns - dt;
            first_frame = frame;
        }
        end_ns = ns;
        last_frame = frame;
        ++frames;
        busy_ns += dt;
        expected_frames += double(dt) / expected_ns;
        target = target_fps;
        if (dt > worst_ns) {
            worst_ns = dt;
            worst_frame = frame;
        }
        stutters += double(dt) >= o.stutter * expected_ns;
        over_major += dt >= o.major_ns;
        over_stall += dt >= o.stall_ns;
        for (unsigned i = 0; i < MetricCount; ++i) d[i] += delta[i];
        vram = vram_now;
    }
    void Merge(const Span& b) {
        if (b.frames == 0) return;
        if (frames == 0) {
            *this = b;
            return;
        }
        end_ns = b.end_ns;
        last_frame = b.last_frame;
        frames += b.frames;
        busy_ns += b.busy_ns;
        expected_frames += b.expected_frames;
        if (b.worst_ns > worst_ns) {
            worst_ns = b.worst_ns;
            worst_frame = b.worst_frame;
        }
        stutters += b.stutters;
        over_major += b.over_major;
        over_stall += b.over_stall;
        for (unsigned i = 0; i < MetricCount; ++i) d[i] += b.d[i];
        vram = b.vram;
        target = b.target;
    }
    double Seconds() const { return double(end_ns - start_ns) / 1e9; }
    double Fps() const { return end_ns > start_ns ? double(frames) * 1e9 / double(end_ns - start_ns) : 0; }
    double PerFrame(Metric m) const { return frames ? double(d[m]) / double(frames) : 0; }
    double FrameMs() const { return frames ? Ms(busy_ns) / double(frames) : 0; }
    std::uint64_t Missed() const {
        const double missing = expected_frames - double(frames);
        return missing > 0.5 ? std::uint64_t(missing + 0.5) : 0;
    }
};

// Measured time a frame, grouped by the thread it holds back.
enum class Group { GpuThread, GameThread, PresentThread, Background, DrawPipeline, GpuExecution };
inline constexpr unsigned NumGroups = 6;

struct Cost {
    const char* name;
    Group group;
    double before, during;
    bool waits_for_gpu = false;
    double Growth() const { return during - before; }
};

inline double PerFrameMs(const Span& s, Metric m, double to_ms) {
    return s.frames ? double(s.d[m]) * to_ms / double(s.frames) : 0;
}

inline std::vector<Cost> Costs(const Span& b, const Span& d) {
    const auto ms = [](const Span& s, Metric m) { return PerFrameMs(s, m, 1e-6); };
    // CPU time of the GPU command thread includes the compilation, translation and upload work done on it.
    const auto other_cpu = [&](const Span& s) {
        return std::max(0.0, PerFrameMs(s, GpuCpuUs, 1e-3) - ms(s, PipelineBlockingNs) - ms(s, TranslationBlockingNs) -
                                 ms(s, UploadNs));
    };
    const auto other_waits = [&](const Span& s) { return std::max(0.0, ms(s, GpuTickWaitNs) - ms(s, ReadbackWaitNs)); };
    return {
        {"GPU buffer readback waits", Group::GpuThread, ms(b, ReadbackWaitNs), ms(d, ReadbackWaitNs), true},
        {"other GPU tick waits", Group::GpuThread, other_waits(b), other_waits(d), true},
        {"waits for the draw recording thread", Group::GpuThread, ms(b, DrawRecordingWaitNs),
         ms(d, DrawRecordingWaitNs)},
        {"host copy waits", Group::GpuThread, ms(b, HostCopyWaitNs), ms(d, HostCopyWaitNs)},
        {"recording thread waits", Group::GpuThread, ms(b, RecordingWaitNs), ms(d, RecordingWaitNs)},
        {"presentation slot waits", Group::GpuThread, ms(b, PresentWaitNs), ms(d, PresentWaitNs)},
        {"pipeline compilation on the GPU command thread", Group::GpuThread, ms(b, PipelineBlockingNs),
         ms(d, PipelineBlockingNs)},
        {"shader translation on the GPU command thread", Group::GpuThread, ms(b, TranslationBlockingNs),
         ms(d, TranslationBlockingNs)},
        {"texture upload preparation", Group::GpuThread, ms(b, UploadNs), ms(d, UploadNs)},
        {"queue submission", Group::GpuThread, ms(b, QueueSubmitNs), ms(d, QueueSubmitNs)},
        {"other GPU command thread CPU", Group::GpuThread, other_cpu(b), other_cpu(d)},
        {"early submissions (waits above included)", Group::DrawPipeline, ms(b, EarlySubmitNs), ms(d, EarlySubmitNs)},
        {"draw recording thread work", Group::DrawPipeline, ms(b, DrawRecordingBusyNs), ms(d, DrawRecordingBusyNs)},
        {"Vulkan recording thread work", Group::DrawPipeline, ms(b, RecorderBusyNs), ms(d, RecorderBusyNs)},
        {"simulation stepper", Group::GameThread, PerFrameMs(b, StepperUs, 1e-3), PerFrameMs(d, StepperUs, 1e-3)},
        {"file reads (asset streaming)", Group::GameThread, ms(b, FileReadNs), ms(d, FileReadNs)},
        {"save data operations", Group::GameThread, ms(b, SaveNs), ms(d, SaveNs)},
        {"swapchain acquire", Group::PresentThread, ms(b, AcquireNs), ms(d, AcquireNs)},
        {"queue present", Group::PresentThread, ms(b, PresentNs), ms(d, PresentNs)},
        {"background pipeline compilation", Group::Background, ms(b, PipelineBackgroundNs), ms(d, PipelineBackgroundNs)},
        {"background shader translation", Group::Background, ms(b, TranslationBackgroundNs),
         ms(d, TranslationBackgroundNs)},
        {"GPU execution (timestamps; the GPU command thread's waits overlap it)", Group::GpuExecution,
         ms(b, GpuBusyNs), ms(d, GpuBusyNs)},
    };
}

// GPU timestamps settle what waits alone cannot: a GPU busy for nearly the whole frame is the bottleneck, a GPU idle
// for much of it while the GPU command thread waits means the work is serialized.
inline constexpr double GpuBoundShare = 0.85, SerializedShare = 0.6;

struct Attribution {
    std::string costs, cause, short_cause;
};

// The cause is the cost that grew most on the thread that holds back frames, said only as far as it is measured:
// "measured" covers at least half of the time the frames ran over, "suspected" a fifth; background work never is.
inline Attribution Attribute(const Span& before, const Span& slow, double expected_ms) {
    Attribution a;
    const std::vector<Cost> costs = Costs(before, slow);
    const double excess = std::max(0.0, slow.FrameMs() - expected_ms);
    const Cost* best[NumGroups] = {};
    for (const Cost& c : costs) {
        if (c.before > 0.005 || c.during > 0.005)
            a.costs += Fmt("%s%s %.2f -> %.2f", a.costs.empty() ? "" : ", ", c.name, c.before, c.during);
        const Cost*& b = best[unsigned(c.group)];
        if (!b || c.Growth() > b->Growth()) b = &c;
    }
    const Cost* gpu = best[unsigned(Group::GpuThread)];
    const char* where = "the GPU command thread";
    if (const Cost* pipe = best[unsigned(Group::DrawPipeline)];
        pipe && pipe->Growth() > std::max(0.0, gpu ? gpu->Growth() : 0.0)) {
        gpu = pipe;
        where = "the draw pipeline threads";
    }
    const Cost* game = best[unsigned(Group::GameThread)];
    const Cost* present = best[unsigned(Group::PresentThread)];
    const Cost* background = best[unsigned(Group::Background)];
    a.costs += Fmt("; the slow frames took %.2f ms against %.2f ms", slow.FrameMs(), expected_ms);
    const bool timed = slow.d[GpuTimedSubmissions] != 0;
    const double busy = PerFrameMs(slow, GpuBusyNs, 1e-6);
    if (excess <= 0) {
        a.cause = "unknown (the frames did not run over on average)";
    } else if (timed && busy >= GpuBoundShare * slow.FrameMs()) {
        a.cause = Fmt("GPU execution (measured by GPU timestamps: busy %.2f ms of the %.2f ms a slow frame took, "
                      "%.2f ms before; the GPU command thread's waits are this work, not added to it)",
                      busy, slow.FrameMs(), PerFrameMs(before, GpuBusyNs, 1e-6));
    } else if (gpu && gpu->Growth() >= 0.5 * excess) {
        a.cause = Fmt("%s (measured on %s: +%.2f ms a slow frame, at least half of the %.2f ms "
                      "they ran over)",
                      gpu->name, where, gpu->Growth(), excess);
    } else if (gpu && gpu->Growth() >= 0.2 * excess) {
        a.cause = Fmt("%s suspected (+%.2f ms of the %.2f ms over; the rest is not measured)", gpu->name, gpu->Growth(),
                      excess);
    } else if (game && game->Growth() >= 0.5 * excess) {
        a.cause = Fmt("%s suspected (+%.2f ms a slow frame on the game's threads, which run beside the GPU command "
                      "thread: a relation, not a proof)",
                      game->name, game->Growth());
    } else if (present && present->Growth() >= 0.5 * excess) {
        a.cause = Fmt("%s suspected (+%.2f ms on the present thread)", present->name, present->Growth());
    } else {
        a.cause = Fmt("unknown (no measured cost grew enough to explain the %.2f ms the slow frames ran over; not "
                      "measured: GPU execution time and the game's own CPU work)",
                      excess);
    }
    if (excess > 0 && timed && gpu && gpu->waits_for_gpu && busy < SerializedShare * slow.FrameMs())
        a.cause += Fmt("; GPU timestamps: busy only %.2f of the %.2f ms, so these waits include GPU idle time "
                       "(serialization, not GPU work)",
                       busy, slow.FrameMs());
    a.short_cause = a.cause.substr(0, a.cause.find(" ("));
    if (background && background->during > 0.05)
        a.cause += Fmt("; %s ran meanwhile (%.2f ms a frame, off the GPU command thread: not counted as the cause)",
                       background->name, background->during);
    return a;
}

// Measured GPU time of a span: all of it from timestamps; the categories only from the frames that also stamped them.
inline std::string GpuExecutionText(const Span& s) {
    if (s.d[GpuTimedSubmissions] == 0) {
        return s.d[GpuUntimedSubmissions] ? Fmt("not measured (%llu submissions had no free query block)",
                                                U(s.d[GpuUntimedSubmissions]))
                                          : std::string("not measured (no GPU timestamps on this GPU)");
    }
    const double frame_ms = s.FrameMs(), busy = PerFrameMs(s, GpuBusyNs, 1e-6);
    std::string out = Fmt("busy %.2f ms a frame of %.2f ms (%.0f%%, GPU timestamps around every draw submission), "
                          "%llu submissions timed, %llu not timed",
                          busy, frame_ms, frame_ms > 0 ? 100.0 * busy / frame_ms : 0.0, U(s.d[GpuTimedSubmissions]),
                          U(s.d[GpuUntimedSubmissions]));
    const std::uint64_t sampled = s.d[GpuDetailFrames];
    if (sampled == 0) {
        return out + "; no frame sampled by category";
    }
    const double n = double(sampled);
    const auto per = [&](Metric m) { return Ms(s.d[m]) / n; };
    const std::uint64_t rest_frames = s.frames > sampled ? s.frames - sampled : 0;
    const std::uint64_t rest_busy = s.d[GpuBusyNs] > s.d[GpuDetailBusyNs] ? s.d[GpuBusyNs] - s.d[GpuDetailBusyNs] : 0;
    out += Fmt("; sampled %llu frames by category: %.2f ms busy a sampled frame against %.2f ms unsampled (the "
               "difference estimates the sampling's own cost); a sampled frame: render passes %.2f, compute %.2f (GDS "
               "%.2f), copies, barriers and other %.2f, presentation post-processing %.2f ms",
               U(sampled), per(GpuDetailBusyNs), rest_frames ? Ms(rest_busy) / double(rest_frames) : 0.0,
               per(GpuRenderPassNs), per(GpuComputeNs) + per(GpuGdsComputeNs), per(GpuGdsComputeNs), per(GpuOtherNs),
               per(GpuPostProcessNs));
    return out;
}

inline std::string EventsText(const Span& s) {
    std::string out = Fmt("texture uploads %llu (%.1f MiB, %.1f ms), invalidations %llu, evictions %llu in %llu GC "
                          "passes, recreations %llu, expansions %llu, allocation fallbacks %llu; pipelines compiled %llu "
                          "on the GPU command thread and %llu in the background, %llu restored from the cache; shader "
                          "translations %llu + %llu in the background; file reads %llu (%.1f MiB, %.1f ms); save data "
                          "operations %llu (%.1f ms); videos started %llu; Visual Diagnostics captures %llu",
                          U(s.d[Uploads]), double(s.d[ImageUploadBytes]) / 1048576, Ms(s.d[UploadNs]), U(s.d[Invalidations]),
                          U(s.d[Evictions]), U(s.d[GcPasses]), U(s.d[Recreations]), U(s.d[Expansions]),
                          U(s.d[AllocationFallbacks]), U(s.d[PipelinesBlocking]), U(s.d[PipelinesBackground]),
                          U(s.d[PipelinesRestored]), U(s.d[TranslationsBlocking]), U(s.d[TranslationsBackground]),
                          U(s.d[FileReads]), double(s.d[FileReadBytes]) / 1048576, Ms(s.d[FileReadNs]), U(s.d[SaveOps]),
                          Ms(s.d[SaveNs]), U(s.d[VideoStarts]), U(s.d[Captures]));
    return out;
}

class Monitor {
public:
    using Sink = std::function<void(const std::string&)>;
    using Probe = std::function<StallProbe()>;
    static constexpr std::size_t RingFrames = 512;
    static constexpr std::size_t HistoryFrames = 1024;

    explicit Monitor(Options o = {}) : o_(o) {}

    void SetSink(Sink sink) { sink_ = std::move(sink); }
    void SetProbe(Probe probe) { probe_ = std::move(probe); }
    // Lines appended to each full incident (GPU memory, settings), asked on the monitor's thread when it is written.
    void SetExtras(std::function<std::vector<std::string>()> extras) { extras_ = std::move(extras); }

    // The open incident still degraded, 0 when none: the GPU samples time categories only then.
    std::uint64_t OpenIncident() const { return open_incident_.load(std::memory_order_relaxed); }

    // GPU command thread, at each guest flip: one sample into a single-producer ring, no allocation, no lock.
    void OnFrame(std::uint64_t ns, std::uint64_t frame, double target_fps, std::uint32_t ctx, const Metrics& m) noexcept {
        const std::uint64_t head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) >= RingFrames) {
            overrun_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        Sample& s = ring_[head % RingFrames];
        s.ns = ns;
        s.frame = frame;
        s.target = target_fps;
        s.context = ctx;
        s.m = m;
        head_.store(head + 1, std::memory_order_release);
    }

    // Monitor thread: takes the new frames, follows a stall still going on, writes what is finished.
    void Poll(std::uint64_t now_ns) {
        Ingest();
        CheckStall(now_ns);
        if (state_ == State::After && have_last_ && last_.ns - recovered_ns_ >= o_.after_ns) Emit(false);
        if (aggregate_.count && now_ns - aggregate_.since_ns >= o_.aggregate_ns) WriteAggregate();
        if (have_last_ && totals_.incidents > summarized_ && now_ns - summary_ns_ >= o_.summary_ns) {
            summary_ns_ = now_ns;
            summarized_ = totals_.incidents;
            Write("Performance incidents so far: " + TotalsText());
        }
        Flush();
    }

    // Game close: an open incident is written with what it has, marked incomplete; then the run's totals.
    void Finish(std::uint64_t now_ns) {
        Poll(now_ns);
        if (state_ != State::Idle) Emit(true);
        if (aggregate_.count) WriteAggregate();
        Write("Performance incidents this run: " + TotalsText());
        Flush();
    }

    std::uint64_t Incidents() const { return totals_.incidents; }
    std::uint64_t WrittenBytes() const { return written_bytes_; }

private:
    enum class State { Idle, Active, After };
    enum Severity { Stutter, Warning, Severe };

    struct Frame {
        std::uint64_t ns = 0, dt = 0, frame = 0;
        double target = 0;
        std::uint32_t context = 0;
        Metrics d{};
        std::uint64_t vram = 0;
    };

    struct SlowFrame {
        std::uint64_t ns = 0, frame = 0, dt = 0;
        Metrics d{};
    };

    struct Incident {
        std::uint64_t id = 0, recovered_ns = 0, merged = 0, rows_merged = 0, first_sub = 0, last_sub = 0;
        Severity severity = Stutter;
        bool drop = false, stall = false, gap = false, target_changed = false, live_stall = false;
        double min_fps250 = 1e9, min_fps1 = 1e9, target = 0;
        std::uint64_t live_stall_ns = 0, live_since_ns = 0, live_frame = 0, milestones = 0;
        StallProbe live_probe{};
        Span before, during, after, slow;
        std::vector<Span> rows;
        std::vector<SlowFrame> worst;
        std::uint32_t contexts = 0;
    };

    double ExpectedNs(double target) const { return 1e9 / (target > 1 ? target : 59.94); }

    // Frames a second over the last `window_ns`, with how many took 1.5x their time (slow) and 1.15x (late);
    // -1 until the monitor has seen that long.
    double WindowFps(std::uint64_t window_ns, std::uint64_t* slow = nullptr, std::uint64_t* late = nullptr) const {
        if (!have_last_ || last_.ns - window_from_ns_ < window_ns) return -1;
        std::uint64_t n = 0, s = 0, l = 0;
        for (std::size_t i = 0; i < count_; ++i) {
            const Frame& f = history_[(next_ + HistoryFrames - 1 - i) % HistoryFrames];
            if (last_.ns - f.ns >= window_ns) break;
            ++n;
            const double expected = ExpectedNs(f.target);
            s += double(f.dt) >= 1.5 * expected;
            l += double(f.dt) >= o_.late * expected;
        }
        if (slow) *slow = s;
        if (late) *late = l;
        return double(n) * 1e9 / double(window_ns);
    }

    void Ingest() {
        const std::uint64_t head = head_.load(std::memory_order_acquire);
        for (std::uint64_t t = tail_.load(std::memory_order_relaxed); t < head; ++t) {
            const Sample s = ring_[t % RingFrames];
            tail_.store(t + 1, std::memory_order_release);
            Process(s);
        }
        if (const std::uint64_t lost = overrun_.exchange(0, std::memory_order_relaxed)) lost_frames_ += lost;
    }

    // A slow log never fills the GPU command thread's ring: the new frames are taken between two lines.
    void Flush() {
        while (!pending_.empty()) {
            const std::string line = std::move(pending_.front());
            pending_.pop_front();
            if (sink_) sink_(line);
            Ingest();
        }
    }

    void Process(const Sample& s) {
        if (!have_last_) {
            last_ = s;
            have_last_ = true;
            first_ns_ = window_from_ns_ = s.ns;
            summary_ns_ = s.ns;
            return;
        }
        Frame f;
        f.ns = s.ns;
        f.dt = s.ns > last_.ns ? s.ns - last_.ns : 0;
        f.frame = s.frame;
        f.target = s.target;
        f.context = s.context;
        f.vram = s.m[DeviceImageBytes];
        for (unsigned i = 0; i < MetricCount; ++i) f.d[i] = s.m[i] >= last_.m[i] ? s.m[i] - last_.m[i] : 0;
        f.d[DeviceImageBytes] = 0;
        if (std::abs(s.target - last_.target) > 0.5) {
            window_from_ns_ = s.ns;
            if (state_ != State::Idle) incident_.target_changed = true;
        }
        last_ = s;
        history_[next_] = f;
        next_ = (next_ + 1) % HistoryFrames;
        count_ = std::min(count_ + 1, HistoryFrames);
        Judge(f, s);
    }

    void Judge(const Frame& f, const Sample& s) {
        // The 5 s after ends by frame time, not by when the monitor polls: a later frame starts a new incident.
        if (state_ == State::After && f.ns - recovered_ns_ >= o_.after_ns) Emit(false);
        const double expected = ExpectedNs(f.target);
        const bool settled = f.ns - window_from_ns_ >= o_.settle_ns;
        std::uint64_t slow250 = 0, late250 = 0;
        const double fps250 = settled ? WindowFps(250000000, &slow250, &late250) : -1;
        const double fps1 = settled ? WindowFps(1000000000) : -1;
        const bool stutter = double(f.dt) >= o_.stutter * expected;
        if (f.context & ExpectedPause) {
            if (f.dt >= o_.stall_ns) {
                Transition(f, "a video, an unfocused or minimized window, or closing");
                window_from_ns_ = f.ns; // the windows would still hold the pause
            }
            if (state_ != State::Idle) {
                incident_.live_stall = false; // this frame ended any stall
                Feed(f, s, fps250, fps1);
            }
            return;
        }
        const bool severe_drop = (fps250 >= 0 && slow250 >= 3 && fps250 < o_.severe * f.target) ||
                                 (fps1 >= 0 && fps1 < o_.severe * f.target);
        // A short drop below the warning rate: confirmed by several late frames, so timer jitter never counts.
        const bool warning_drop = (fps1 >= 0 && fps1 < o_.warning * f.target) ||
                                  (fps250 >= 0 && late250 >= o_.late_frames && fps250 < o_.warning * f.target);
        const bool trigger = severe_drop || warning_drop || stutter || f.dt >= o_.major_ns;
        if (state_ == State::Idle && trigger) Open(f, s);
        if (state_ == State::Idle) return;
        Incident& in = incident_;
        in.live_stall = false; // this frame ended any stall; its time is now measured
        // Most of the gap the GPU command thread waited for the game: the game submitted nothing, for a reason the
        // monitor cannot see (loading, its own threads, synchronization), so it stays a gap of unknown cause.
        const bool gap = f.dt >= o_.stall_ns && 2 * f.d[GpuIdleNs] >= f.dt;
        if (severe_drop || f.dt >= o_.stall_ns) in.severity = Severe;
        else if ((warning_drop || f.dt >= o_.major_ns) && in.severity < Warning) in.severity = Warning;
        in.drop |= severe_drop || warning_drop;
        in.stall |= f.dt >= o_.major_ns && !gap;
        in.gap |= gap;
        if (state_ == State::After && trigger) {
            state_ = State::Active;
            open_incident_.store(in.id, std::memory_order_relaxed);
            in.during.Merge(in.after);
            in.rows.push_back(in.after);
            in.after = {};
            ++in.merged;
        }
        Feed(f, s, fps250, fps1);
        if (state_ != State::Active) return;
        const bool healthy = (fps1 < 0 || fps1 >= o_.recovered * f.target) &&
                             (fps250 < 0 || fps250 >= o_.warning * f.target) && !stutter;
        if (!healthy) {
            healthy_since_ns_ = 0;
            return;
        }
        if (!healthy_since_ns_) healthy_since_ns_ = f.ns;
        if (f.ns - healthy_since_ns_ >= o_.recovery_ns) {
            state_ = State::After;
            open_incident_.store(0, std::memory_order_relaxed);
            recovered_ns_ = f.ns;
            in.recovered_ns = healthy_since_ns_;
        }
    }

    void Open(const Frame& f, const Sample& s) {
        state_ = State::Active;
        healthy_since_ns_ = 0;
        incident_ = {};
        incident_.id = ++totals_.incidents;
        open_incident_.store(incident_.id, std::memory_order_relaxed);
        incident_.target = f.target;
        const double expected = ExpectedNs(f.target);
        // The late frames just before the trigger belong to the degraded interval; earlier ones are the 5 s before.
        std::uint64_t during_from = f.ns - std::min(f.ns, f.dt);
        for (std::size_t i = 1; i < count_; ++i) {
            const Frame& h = history_[(next_ + HistoryFrames - 1 - i) % HistoryFrames];
            if (f.ns - h.ns > 1000000000 || double(h.dt) < o_.late * ExpectedNs(h.target)) break;
            during_from = h.ns - h.dt;
        }
        for (std::size_t i = count_; i-- > 1;) {
            const Frame& h = history_[(next_ + HistoryFrames - 1 - i) % HistoryFrames];
            if (h.ns + o_.before_ns < during_from) continue;
            if (h.ns <= during_from) {
                incident_.before.Add(h.ns, h.frame, h.target, h.dt, expected, h.d, h.vram, o_);
            } else {
                AddDuring(h);
            }
        }
        incident_.first_sub = s.m[Submissions] - std::min(s.m[Submissions], incident_.during.d[Submissions] + f.d[Submissions]);
    }

    void AddDuring(const Frame& f) {
        Incident& in = incident_;
        const double expected = ExpectedNs(f.target);
        in.during.Add(f.ns, f.frame, f.target, f.dt, expected, f.d, f.vram, o_);
        if (in.rows.empty() || f.ns - in.rows.back().start_ns >= 1000000000ull * MergedSeconds()) {
            in.rows.push_back({});
            if (in.rows.size() > o_.rows) CompactRows();
        }
        in.rows.back().Add(f.ns, f.frame, f.target, f.dt, expected, f.d, f.vram, o_);
        if (double(f.dt) >= o_.late * expected) {
            in.slow.Add(f.ns, f.frame, f.target, f.dt, expected, f.d, f.vram, o_);
            in.worst.push_back({f.ns, f.frame, f.dt, f.d});
            std::sort(in.worst.begin(), in.worst.end(), [](const SlowFrame& a, const SlowFrame& b) { return a.dt > b.dt; });
            if (in.worst.size() > o_.slow_frames_kept) in.worst.pop_back();
        }
    }

    void Feed(const Frame& f, const Sample& s, double fps250, double fps1) {
        Incident& in = incident_;
        in.contexts |= f.context;
        in.last_sub = s.m[Submissions];
        if (state_ == State::After) {
            in.after.Add(f.ns, f.frame, f.target, f.dt, ExpectedNs(f.target), f.d, f.vram, o_);
            return;
        }
        AddDuring(f);
        if (fps250 >= 0) in.min_fps250 = std::min(in.min_fps250, fps250);
        if (fps1 >= 0) in.min_fps1 = std::min(in.min_fps1, fps1);
    }

    std::uint64_t MergedSeconds() const { return std::uint64_t(1) << incident_.rows_merged; }

    // Long incidents keep their whole span at a coarser step: neighbours merge, oldest first.
    void CompactRows() {
        std::vector<Span> merged;
        for (std::size_t i = 0; i < incident_.rows.size(); i += 2) {
            Span s = incident_.rows[i];
            if (i + 1 < incident_.rows.size()) s.Merge(incident_.rows[i + 1]);
            merged.push_back(s);
        }
        incident_.rows = std::move(merged);
        ++incident_.rows_merged;
    }

    // No frame for a while: recorded as it goes, whatever the GPU command thread does, so a hang leaves lines behind.
    void CheckStall(std::uint64_t now_ns) {
        if (!have_last_ || now_ns <= last_.ns) return;
        const std::uint64_t waiting = now_ns - last_.ns;
        const std::uint32_t ctx = context.load(std::memory_order_relaxed) | context_recent.load(std::memory_order_relaxed);
        if (waiting < o_.stall_ns || (ctx & ExpectedPause)) return;
        if (state_ == State::Idle) {
            Frame f;
            f.ns = now_ns;
            f.dt = waiting;
            f.target = last_.target;
            Open(f, last_);
        }
        if (state_ == State::After) state_ = State::Active;
        Incident& in = incident_;
        open_incident_.store(in.id, std::memory_order_relaxed);
        in.severity = Severe;
        in.live_stall = true;
        in.live_stall_ns = waiting;
        in.live_since_ns = last_.ns;
        in.live_frame = last_.frame;
        if (probe_) in.live_probe = probe_();
        static constexpr std::uint64_t milestones_s[] = {1, 5, 30, 120, 600, 1800};
        while (in.milestones < std::size(milestones_s) && waiting >= milestones_s[in.milestones] * 1000000000ull) {
            ++in.milestones;
            Write(OngoingLine(now_ns));
        }
    }

    std::string OngoingLine(std::uint64_t now_ns) const {
        return Fmt("PERFORMANCE STALL ONGOING P%llu: ", U(incident_.id)) + OngoingText(now_ns);
    }

    std::string OngoingText(std::uint64_t now_ns) const {
        const Incident& in = incident_;
        const StallProbe& p = in.live_probe;
        std::string gpu = p.gpu_idle_since_ns ? Fmt("the GPU command thread waits for the game since %.1f s (idle: the game "
                                                    "submitted nothing; that alone does not say why)",
                                                    double(p.gpu_idle_since_ns - std::min(p.gpu_idle_since_ns, first_ns_)) / 1e9)
                                              : std::string("the GPU command thread is busy or blocked");
        std::string since;
        if (p.has_metrics) {
            Metrics d{};
            for (unsigned i = 0; i < MetricCount; ++i) d[i] = p.m[i] >= last_.m[i] ? p.m[i] - last_.m[i] : 0;
            since = Fmt("; since the last frame: readback waits %.1f ms, GPU tick waits %.1f ms, pipelines compiled %llu "
                        "(%.1f ms on the GPU command thread), file reads %llu (%.1f ms), save data %llu (%.1f ms), stepper "
                        "steps %llu",
                        Ms(d[ReadbackWaitNs]), Ms(d[GpuTickWaitNs]), U(d[PipelinesBlocking] + d[PipelinesBackground]),
                        Ms(d[PipelineBlockingNs]), U(d[FileReads]), Ms(d[FileReadNs]), U(d[SaveOps]), Ms(d[SaveNs]),
                        U(d[Steps]));
        }
        return Fmt("%.1f s without a guest frame since %.1f s of play (after frame %llu); %s; %llu pipeline builds "
                   "running; cause unknown so far",
                   double(now_ns - in.live_since_ns) / 1e9, double(in.live_since_ns - first_ns_) / 1e9,
                   U(in.live_frame), gpu.c_str(), U(p.pipeline_builds_running)) +
               since;
    }

    void Transition(const Frame& f, const char* why) {
        ++totals_.transitions;
        if (totals_.transitions > 200 && totals_.transitions % 100 != 0) return;
        Write(Fmt("PERFORMANCE TRANSITION %.1f s without a guest frame before frame %llu at %.1f s: expected pause (%s)",
                  double(f.dt) / 1e9, U(f.frame), double(f.ns - first_ns_) / 1e9, why));
    }

    std::string Label(const Incident& in) const {
        if (in.gap) return in.severity == Severe ? "severe frame gap" : "frame gap";
        if (in.stall) return in.severity == Severe ? "severe stall" : "stall";
        if (in.drop) return in.severity == Severe ? "severe FPS drop" : "FPS drop";
        return in.severity == Severe ? "severe stutter" : in.severity == Warning ? "stutter (warning)" : "stutter";
    }

    double Clamp(double fps) const { return fps >= 1e8 ? 0 : fps; }

    std::string RowText(const Span& s) const {
        if (!s.frames) return "no frames";
        return Fmt("%.1f s: %.1f FPS, worst %.1f ms, %llu missed; a frame: readback waits %.2f ms, GPU tick waits %.2f ms, "
                   "host copies %.2f ms, present waits %.2f ms, GPU thread CPU %.2f ms, uploads %.2f ms, pipelines %llu "
                   "(%.2f ms), file reads %.2f ms, stepper %.2f ms, %.0f draws, GPU busy %.2f ms",
                   s.Seconds(), s.Fps(), Ms(s.worst_ns), U(s.Missed()), s.PerFrame(ReadbackWaitNs) / 1e6,
                   s.PerFrame(GpuTickWaitNs) / 1e6, s.PerFrame(HostCopyWaitNs) / 1e6, s.PerFrame(PresentWaitNs) / 1e6,
                   s.PerFrame(GpuCpuUs) / 1e3, s.PerFrame(UploadNs) / 1e6, U(s.d[PipelinesBlocking] + s.d[PipelinesBackground]),
                   s.PerFrame(PipelineBlockingNs) / 1e6, s.PerFrame(FileReadNs) / 1e6, s.PerFrame(StepperUs) / 1e3,
                   s.PerFrame(Draws), s.PerFrame(GpuBusyNs) / 1e6);
    }

    std::string SlowFrameText(const SlowFrame& w) const {
        std::string text = Fmt("f%llu %.1f ms at %.1f s (GPU thread idle %.1f, readback waits %.1f, other GPU waits %.1f, GPU thread "
                           "CPU %.1f, uploads %llu "
                           "%.1f ms, evictions %llu, pipelines %llu %.1f ms, translations %llu, file reads %.1f ms, save %.1f ms, "
                           "stepper %.1f ms",
                           U(w.frame), Ms(w.dt), double(w.ns - first_ns_) / 1e9, Ms(w.d[GpuIdleNs]), Ms(w.d[ReadbackWaitNs]),
                           Ms(w.d[GpuTickWaitNs] - std::min(w.d[GpuTickWaitNs], w.d[ReadbackWaitNs])), double(w.d[GpuCpuUs]) / 1e3,
                           U(w.d[Uploads]), Ms(w.d[UploadNs]), U(w.d[Evictions]), U(w.d[PipelinesBlocking]),
                           Ms(w.d[PipelineBlockingNs]), U(w.d[TranslationsBlocking]), Ms(w.d[FileReadNs]), Ms(w.d[SaveNs]),
                           double(w.d[StepperUs]) / 1e3);
        // The thread timer above is quantized to ~15.6 ms; cycles are exact and let a slow frame be matched to CPU work.
        if (w.d[GpuCpuCycles]) {
            text += Fmt(", GPU cycles %llu", U(w.d[GpuCpuCycles]));
        }
        text += ")";
        return text;
    }

    std::vector<std::string> Lines(bool incomplete, const Attribution& a) const {
        const Incident& in = incident_;
        const Span& d = in.during;
        const double target = in.target;
        const double expected_ms = 1e3 / (target > 1 ? target : 59.94);
        const std::string id = Fmt("P%llu", U(in.id));
        const bool stutter_only = !in.drop && !in.stall && !in.gap;
        std::vector<std::string> out;
        out.push_back("PERFORMANCE INCIDENT BEGIN " + id);
        out.push_back(Fmt("%s: %s at %.1f s of play (monotonic %.3f s), guest frames %llu-%llu, submissions %llu-%llu; "
                          "target %.2f FPS (warning below %.2f, severe below %.2f, slow frame from %.1f ms)%s",
                          id.c_str(), Label(in).c_str(), double(d.start_ns - std::min(d.start_ns, first_ns_)) / 1e9,
                          double(d.start_ns) / 1e9, U(d.first_frame), U(d.last_frame), U(in.first_sub), U(in.last_sub), target,
                          o_.warning * target, o_.severe * target, o_.stutter * expected_ms,
                          in.target_changed ? "; the target changed during it" : ""));
        const double steps = double(d.d[Steps] + d.d[SkippedSteps]);
        const std::string speed = steps > 0 ? Fmt("game speed %.1f%% (stepper: %llu steps run, %llu skipped)",
                                                  100.0 * double(d.d[Steps]) / steps, U(d.d[Steps]), U(d.d[SkippedSteps]))
                                            : Fmt("game speed %.1f%% from frames (no stepper data)",
                                                  d.expected_frames > 0 ? 100.0 * double(d.frames) / d.expected_frames : 0.0);
        std::string recovery;
        if (in.live_stall)
            recovery = Fmt("no guest frame for %.1f s when %s", Ms(in.live_stall_ns) / 1e3,
                           incomplete ? "the game closed" : "last checked");
        else if (in.recovered_ns)
            recovery = Fmt("recovered at %.1f s", double(in.recovered_ns - first_ns_) / 1e9);
        else
            recovery = "not recovered when the game closed";
        out.push_back(Fmt("%s result: %.2f s degraded, %s; min %.1f FPS (250 ms), min %.1f FPS (1 s), average %.1f FPS, "
                          "worst frame %.1f ms at guest frame %llu; %llu slow frames; %llu frames of %.0f expected, %llu "
                          "missed; %s; %llu frames >= %.2fx, %llu over 100 ms, %llu over 250 ms",
                          id.c_str(), d.Seconds(), recovery.c_str(), Clamp(in.min_fps250), Clamp(in.min_fps1), d.Fps(),
                          Ms(std::max(d.worst_ns, in.live_stall_ns)), U(d.worst_frame), U(in.slow.frames), U(d.frames),
                          d.expected_frames, U(d.Missed()), speed.c_str(), U(d.stutters), o_.stutter, U(d.over_major),
                          U(d.over_stall)));
        out.push_back(id + " before " + RowText(in.before));
        std::string slow;
        for (const SlowFrame& w : in.worst) slow += (slow.empty() ? "" : "; ") + SlowFrameText(w);
        if (!slow.empty()) out.push_back(id + " slowest frames: " + slow);
        if (!stutter_only) {
            for (const Span& r : in.rows) {
                if (!r.frames) continue;
                out.push_back(Fmt("%s during +%.1f s: ", id.c_str(), double(r.start_ns - d.start_ns) / 1e9) + RowText(r));
            }
            if (in.rows_merged)
                out.push_back(Fmt("%s rows: merged to %llu s each to keep the whole incident", id.c_str(), U(MergedSeconds())));
        }
        out.push_back(id + " after " + (in.after.frames ? RowText(in.after) : std::string("none: ") +
                                                                                (incomplete ? "the game closed first" : "-")));
        out.push_back(id + " cost a frame, before -> slow frames (ms): " + a.costs);
        out.push_back(id + " GPU execution: " + GpuExecutionText(d));
        if (extras_)
            for (const std::string& line : extras_()) out.push_back(id + " " + line);
        out.push_back(id + " during it: " + EventsText(d) + Fmt("; VRAM images %.0f MiB", double(d.vram) / 1048576));
        if (in.live_stall) out.push_back(id + " gap: " + OngoingText(in.live_since_ns + in.live_stall_ns));
        out.push_back(id + " likely cause: " + a.cause);
        out.push_back(Fmt("%s notes: %llu overlapping events merged; status %s", id.c_str(), U(in.merged),
                          incomplete ? "INCOMPLETE (the game closed before the 5 s after)" : "complete"));
        out.push_back("PERFORMANCE INCIDENT END " + id);
        return out;
    }

    std::string TotalsText() const {
        return Fmt("%llu (%llu severe, %llu warnings, %llu stutters; %llu stalls, %llu frame gaps), %.1f s affected, worst "
                   "frame %.1f ms, lowest 1 s rate %.1f FPS; %llu written in full, %llu as one line, %llu aggregated; "
                   "%llu expected pauses; %llu frame samples lost",
                   U(totals_.incidents), U(totals_.severe), U(totals_.warnings), U(totals_.stutters), U(totals_.stalls),
                   U(totals_.gaps), totals_.affected_s, Ms(totals_.worst_ns), totals_.min_fps1, U(totals_.full),
                   U(totals_.compact), U(totals_.aggregated), U(totals_.transitions), U(lost_frames_));
    }

    struct Aggregate {
        std::uint64_t count = 0, since_ns = 0, last_ns = 0, worst_ns = 0, worst_at_ns = 0;
        double affected_s = 0, min_fps = 0;
        std::map<std::string, std::uint64_t> labels, causes;
    } aggregate_;

    void WriteAggregate() {
        std::string labels, causes;
        for (const auto& [k, v] : aggregate_.labels) labels += Fmt("%s%llu %s", labels.empty() ? "" : ", ", U(v), k.c_str());
        for (const auto& [k, v] : aggregate_.causes) causes += Fmt("%s%s x%llu", causes.empty() ? "" : ", ", k.c_str(), U(v));
        Write(Fmt("PERFORMANCE INCIDENTS AGGREGATED %.1f-%.1f s: %llu incidents (%s), %.1f s affected, worst frame %.1f ms "
                  "at %.1f s, lowest 1 s rate %.1f FPS; causes: %s",
                  double(aggregate_.since_ns - first_ns_) / 1e9, double(aggregate_.last_ns - first_ns_) / 1e9,
                  U(aggregate_.count), labels.c_str(), aggregate_.affected_s, Ms(aggregate_.worst_ns),
                  double(aggregate_.worst_at_ns - first_ns_) / 1e9, aggregate_.min_fps, causes.c_str()));
        aggregate_ = {};
    }

    void Emit(bool incomplete) {
        Incident& in = incident_;
        const Span& d = in.during;
        const Span& slow = in.slow.frames ? in.slow : d;
        const Attribution a = Attribute(in.before, slow, 1e3 / (in.target > 1 ? in.target : 59.94));
        const std::string label = Label(in);
        totals_.severe += in.severity == Severe;
        totals_.warnings += in.severity == Warning;
        totals_.stutters += in.severity == Stutter;
        totals_.stalls += in.stall;
        totals_.gaps += in.gap;
        totals_.affected_s += d.Seconds();
        const std::uint64_t worst = std::max(d.worst_ns, in.live_stall_ns);
        totals_.worst_ns = std::max(totals_.worst_ns, worst);
        if (in.min_fps1 < 1e8 && (totals_.min_fps1 == 0 || in.min_fps1 < totals_.min_fps1)) totals_.min_fps1 = in.min_fps1;
        std::size_t& full_of_kind = in.severity == Severe ? full_severe_ : in.severity == Warning ? full_warnings_ : full_stutters_;
        const std::size_t limit = in.severity == Severe ? o_.full_severe : in.severity == Warning ? o_.full_warnings
                                                                                                 : o_.full_stutters;
        if (full_of_kind < limit) {
            ++full_of_kind;
            ++totals_.full;
            for (const std::string& line : Lines(incomplete, a)) Write(line);
        } else if (totals_.compact < o_.compact_lines) {
            // Past the full blocks of its kind: one line that still has the time, size and measured cause.
            ++totals_.compact;
            Write(Fmt("PERFORMANCE INCIDENT P%llu (one line, %zu of this kind in full already): %s at %.1f s, %.2f s, "
                      "min %.1f FPS (1 s), worst frame %.1f ms at frame %llu, %llu slow frames, target %.2f; cause: %s%s",
                      U(in.id), full_of_kind, label.c_str(), double(d.start_ns - std::min(d.start_ns, first_ns_)) / 1e9,
                      d.Seconds(), Clamp(in.min_fps1), Ms(worst), U(d.worst_frame), U(in.slow.frames), in.target,
                      a.cause.substr(0, 200).c_str(), incomplete ? "; INCOMPLETE" : ""));
        } else {
            ++totals_.aggregated;
            Aggregate& g = aggregate_;
            if (!g.count) g.since_ns = d.start_ns;
            ++g.count;
            g.last_ns = d.end_ns;
            g.affected_s += d.Seconds();
            if (worst > g.worst_ns) {
                g.worst_ns = worst;
                g.worst_at_ns = d.start_ns;
            }
            if (in.min_fps1 < 1e8 && (g.min_fps == 0 || in.min_fps1 < g.min_fps)) g.min_fps = in.min_fps1;
            ++g.labels[label];
            ++g.causes[a.short_cause];
        }
        state_ = State::Idle;
        incident_ = {};
        healthy_since_ns_ = 0;
        open_incident_.store(0, std::memory_order_relaxed);
    }

    void Write(std::string line) {
        written_bytes_ += line.size() + 1;
        pending_.push_back(std::move(line));
    }

    Options o_;
    Sink sink_;
    Probe probe_;
    std::function<std::vector<std::string>()> extras_;
    std::atomic<std::uint64_t> open_incident_{0};
    std::array<Sample, RingFrames> ring_{};
    std::atomic<std::uint64_t> head_{0}, tail_{0}, overrun_{0};

    // Monitor thread only.
    std::array<Frame, HistoryFrames> history_{};
    std::size_t next_ = 0, count_ = 0;
    Sample last_{};
    bool have_last_ = false;
    std::uint64_t first_ns_ = 0, window_from_ns_ = 0, healthy_since_ns_ = 0, recovered_ns_ = 0, lost_frames_ = 0,
                  written_bytes_ = 0, summary_ns_ = 0, summarized_ = 0;
    std::size_t full_stutters_ = 0, full_warnings_ = 0, full_severe_ = 0;
    State state_ = State::Idle;
    Incident incident_;
    std::deque<std::string> pending_;
    struct Totals {
        std::uint64_t incidents = 0, severe = 0, warnings = 0, stutters = 0, stalls = 0, gaps = 0, full = 0, compact = 0,
                      aggregated = 0, transitions = 0, worst_ns = 0;
        double affected_s = 0, min_fps1 = 0;
    } totals_;
};

// The monitor's thread: a poll every 50 ms, so a stall is seen while it lasts; it also writes the other diagnostics
// lines (`also`), so no latency-sensitive thread writes to the log for them.
class Runner {
public:
    explicit Runner(Monitor& m) : monitor_(m) {}
    ~Runner() { Stop(); }

    void SetAlso(std::function<void()> also) { also_ = std::move(also); }

    void Start() {
        std::lock_guard lock{mutex_};
        if (thread_.joinable()) return;
        stop_ = false;
        thread_ = std::thread([this] {
            std::unique_lock lock{mutex_};
            while (!stop_) {
                wake_.wait_for(lock, std::chrono::milliseconds(50));
                if (stop_) break;
                lock.unlock();
                monitor_.Poll(NowNs());
                if (also_) also_();
                lock.lock();
            }
        });
    }

    // Game close: what is open and the run's totals are written before this returns.
    void Stop() {
        {
            std::lock_guard lock{mutex_};
            if (!thread_.joinable()) return;
            stop_ = true;
        }
        wake_.notify_all();
        thread_.join();
        if (also_) also_();
        monitor_.Finish(NowNs());
    }

    static std::uint64_t NowNs() {
        return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count());
    }

private:
    Monitor& monitor_;
    std::function<void()> also_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
    bool stop_ = false;
};

inline Monitor monitor;
inline Runner runner{monitor};

} // namespace AlnPerf
