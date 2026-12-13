// SPDX-License-Identifier: GPL-2.0-or-later
// Always-on load of the draw pipeline, a line a minute, and a sampled shader profile while scenes are heavy. The GPU
// command thread's CPU share alone cannot tell the threads of the pipeline apart: it spins while it waits for the draw
// recording thread, which in turn waits for the Vulkan recording thread. Costs: an atomic add per draw packet, per
// drain and per recorded chunk, and a counter per draw that takes one sample in Every.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace AlnDrawLoad {

/// TSC ticks the draw recording thread spent running packets, ticks the GPU command thread waited for it in a drain,
/// and nanoseconds the Vulkan recording thread spent executing chunks.
inline std::atomic<std::uint64_t> draw_recording_busy_ticks{0}, draw_recording_wait_ticks{0}, recorder_busy_ns{0};

inline std::uint64_t Ticks() {
    return __builtin_ia32_rdtsc();
}

inline std::uint64_t SteadyNs() {
    return std::uint64_t(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// The TSC rate measured against the steady clock since the process started; 0 until a tenth of a second has passed.
class TickClock {
public:
    TickClock() : ticks_(Ticks()), ns_(SteadyNs()) {}
    [[nodiscard]] double NsPerTick() const {
        const double ticks = double(Ticks() - ticks_), ns = double(SteadyNs() - ns_);
        return ticks > 0.0 && ns >= 1e8 ? ns / ticks : 0.0;
    }

private:
    std::uint64_t ticks_, ns_;
};

inline const TickClock tick_clock;

inline std::uint64_t TicksToNs(std::uint64_t ticks) {
    return std::uint64_t(double(ticks) * tick_clock.NsPerTick());
}

enum class Kind : std::uint8_t { Draw, IndirectDraw, Dispatch, GdsDispatch };

// One draw or dispatch in Every, counted by shader. Written by the thread that records (the draw recording thread, or
// the GPU command thread after a drain), read and reset by the GPU command thread after a drain.
class ShaderSampler {
public:
    static constexpr std::uint32_t Every = 8;
    static constexpr std::size_t Slots = 64;
    static constexpr std::size_t Probes = 16;

    struct Entry {
        std::uint64_t first = 0, second = 0, samples = 0, work = 0;
        Kind kind = Kind::Draw;
    };

    [[nodiscard]] bool Due() noexcept {
        return (++seen_ & (Every - 1)) == 0;
    }

    // `work` is what one sample counts: vertices of a draw, the maximum draw count of an indirect draw, work groups.
    void Add(Kind kind, std::uint64_t first, std::uint64_t second, std::uint64_t work) noexcept {
        std::uint64_t hash = (first ^ (second * 0x9E3779B97F4A7C15ull) ^ std::uint64_t(kind)) * 0xFF51AFD7ED558CCDull;
        hash ^= hash >> 32;
        for (std::size_t probe = 0; probe < Probes; ++probe) {
            Entry& e = entries_[(hash + probe) % Slots];
            if (e.samples == 0) {
                e = {first, second, 0, 0, kind};
            }
            if (e.first == first && e.second == second && e.kind == kind) {
                ++e.samples;
                e.work += work;
                ++samples_;
                return;
            }
        }
        ++dropped_;
    }

    [[nodiscard]] std::vector<Entry> Top(std::size_t count) const {
        std::vector<Entry> used;
        for (const Entry& e : entries_) {
            if (e.samples) used.push_back(e);
        }
        std::sort(used.begin(), used.end(), [](const Entry& a, const Entry& b) { return a.samples > b.samples; });
        if (used.size() > count) used.resize(count);
        return used;
    }

    [[nodiscard]] std::uint64_t Samples() const { return samples_; }
    [[nodiscard]] std::uint64_t Dropped() const { return dropped_; }

    void Reset() {
        entries_ = {};
        samples_ = dropped_ = 0;
    }

private:
    std::array<Entry, Slots> entries_{};
    std::uint32_t seen_ = 0;
    std::uint64_t samples_ = 0, dropped_ = 0;
};

// Cumulative counters of a window's start and end.
struct Totals {
    std::uint64_t frames = 0, draws = 0, dispatches = 0, indirect_draws = 0, gds_dispatches = 0, early_submits = 0,
                  early_ns = 0, readbacks = 0, readback_waits = 0, readback_wait_ns = 0, draw_busy_ns = 0,
                  draw_wait_ns = 0, recorder_busy_ns = 0;
};

inline Totals Since(const Totals& now, const Totals& before) {
    const auto d = [](std::uint64_t a, std::uint64_t b) { return a > b ? a - b : std::uint64_t(0); };
    return {d(now.frames, before.frames),
            d(now.draws, before.draws),
            d(now.dispatches, before.dispatches),
            d(now.indirect_draws, before.indirect_draws),
            d(now.gds_dispatches, before.gds_dispatches),
            d(now.early_submits, before.early_submits),
            d(now.early_ns, before.early_ns),
            d(now.readbacks, before.readbacks),
            d(now.readback_waits, before.readback_waits),
            d(now.readback_wait_ns, before.readback_wait_ns),
            d(now.draw_busy_ns, before.draw_busy_ns),
            d(now.draw_wait_ns, before.draw_wait_ns),
            d(now.recorder_busy_ns, before.recorder_busy_ns)};
}

inline unsigned long long U(std::uint64_t v) {
    return static_cast<unsigned long long>(v);
}

inline std::string LoadLine(double seconds, const Totals& w, const std::string& mission) {
    const double frames = double(std::max<std::uint64_t>(w.frames, 1));
    const double wall_ns = std::max(seconds, 1e-3) * 1e9;
    const auto share = [&](std::uint64_t ns) { return 100.0 * double(ns) / wall_ns; };
    char text[900];
    std::snprintf(text, sizeof(text),
                  "Draw pipeline, last %.0f s: %llu frames, %.0f draws a frame (%.1f indirect), %.0f dispatches a frame "
                  "(%.1f with GDS); draw recording thread busy %.0f%%, Vulkan recording thread busy %.0f%%, GPU command "
                  "thread waited for the draw recording thread %.0f%%; early submissions %llu (%.1f ms, %.1f%% of the "
                  "time); readbacks %llu (%llu GPU waits, %.1f ms, %.1f%%); mission %s; the map being open is not "
                  "identified",
                  seconds, U(w.frames), double(w.draws) / frames, double(w.indirect_draws) / frames,
                  double(w.dispatches) / frames, double(w.gds_dispatches) / frames, share(w.draw_busy_ns),
                  share(w.recorder_busy_ns), share(w.draw_wait_ns), U(w.early_submits), double(w.early_ns) / 1e6,
                  share(w.early_ns), U(w.readbacks), U(w.readback_waits), double(w.readback_wait_ns) / 1e6,
                  share(w.readback_wait_ns), mission.empty() ? "not known" : mission.c_str());
    return text;
}

inline std::string ProfileLine(double seconds, const Totals& w, const ShaderSampler& sampler,
                               const std::string& mission) {
    const double samples = double(std::max<std::uint64_t>(sampler.Samples(), 1));
    char head[320];
    std::snprintf(head, sizeof(head),
                  "Heavy scene draw profile, last %.0f s: %.0f draws a frame, one in %u sampled (%llu samples, %llu "
                  "not counted); mission %s; top shaders:",
                  seconds, double(w.draws) / double(std::max<std::uint64_t>(w.frames, 1)),
                  unsigned(ShaderSampler::Every), U(sampler.Samples()), U(sampler.Dropped()),
                  mission.empty() ? "not known" : mission.c_str());
    std::string out = head;
    for (const auto& e : sampler.Top(8)) {
        char item[200];
        const double share = 100.0 * double(e.samples) / samples, average = double(e.work) / double(e.samples);
        switch (e.kind) {
        case Kind::Draw:
            std::snprintf(item, sizeof(item), " draw VS %016llx PS %016llx %.1f%% (%.0f vertices);", U(e.first),
                          U(e.second), share, average);
            break;
        case Kind::IndirectDraw:
            std::snprintf(item, sizeof(item), " indirect draw VS %016llx PS %016llx %.1f%% (up to %.0f draws);",
                          U(e.first), U(e.second), share, average);
            break;
        case Kind::Dispatch:
            std::snprintf(item, sizeof(item), " dispatch CS %016llx %.1f%% (%.0f groups);", U(e.first), share, average);
            break;
        case Kind::GdsDispatch:
            std::snprintf(item, sizeof(item), " GDS dispatch CS %016llx %.1f%% (%.0f groups);", U(e.first), share,
                          average);
            break;
        }
        out += item;
    }
    return out;
}

// A load line every Window of guest frames and, when the scene is heavy, a shader profile of the same window.
class Reporter {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds Window{60};
    static constexpr double HeavyDrawsPerFrame = 2000.0;
    static constexpr std::size_t MaxProfiles = 12;

    // True when OnSubmit has something to do: the caller gathers its arguments only then.
    [[nodiscard]] bool Due(Clock::time_point now) const {
        return !started_ || now - start_ >= Window;
    }

    // The GPU command thread at the end of a guest submission, after the draw pipeline drained.
    std::vector<std::string> OnSubmit(Clock::time_point now, const Totals& totals, ShaderSampler& sampler,
                                      const std::string& mission) {
        if (!started_) {
            started_ = true;
            start_ = now;
            last_ = totals;
            sampler.Reset();
            return {};
        }
        if (now - start_ < Window) {
            return {};
        }
        const double seconds = std::chrono::duration<double>(now - start_).count();
        const Totals w = Since(totals, last_);
        std::vector<std::string> lines;
        if (w.frames != 0) {
            lines.push_back(LoadLine(seconds, w, mission));
            const bool heavy = double(w.draws) >= HeavyDrawsPerFrame * double(w.frames);
            if (heavy && profiles_ < MaxProfiles && sampler.Samples() != 0) {
                ++profiles_;
                lines.push_back(ProfileLine(seconds, w, sampler, mission));
            }
        }
        start_ = now;
        last_ = totals;
        sampler.Reset();
        return lines;
    }

private:
    bool started_ = false;
    Clock::time_point start_{};
    Totals last_{};
    std::size_t profiles_ = 0;
};

} // namespace AlnDrawLoad
