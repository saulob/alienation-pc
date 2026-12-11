// SPDX-License-Identifier: GPL-2.0-or-later
// GPU execution time, always on and never waited for: every draw-scheduler submission is bracketed by two GPU
// timestamps that are read only after its timeline tick has signalled. While a performance incident is open, one frame
// in Every also stamps each render pass, compute dispatch and post-processing pass, at points that are already outside
// a render pass, bounded per incident and per session. Free of Vulkan, tested headless.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace AlnGpuTime {

enum class Category : std::uint8_t { Other, RenderPass, Compute, GdsCompute, PostProcess };
inline constexpr std::size_t NumCategories = 5;

struct Label {
    Category category = Category::Other;
    std::uint64_t shader = 0; ///< compute shader hash, 0 for the other categories
};

struct Counters {
    std::atomic<std::uint64_t> busy_ns{0}, timed{0}, untimed{0}, detail_frames{0}, detail_busy_ns{0};
    std::array<std::atomic<std::uint64_t>, NumCategories> category_ns{};
};
inline Counters counters;

/// Busy time of submissions taken in submission order: a submission that starts before the previous one ended is
/// counted only past that end, so the sum never exceeds the wall time the GPU spent.
class BusyUnion {
public:
    std::uint64_t Add(std::uint64_t begin, std::uint64_t end) {
        if (end <= begin) {
            return 0;
        }
        const std::uint64_t from = std::max(begin, last_end_);
        last_end_ = std::max(last_end_, end);
        return end > from ? end - from : 0;
    }

private:
    std::uint64_t last_end_ = 0;
};

/// Raw timestamps to nanoseconds, with the queue's valid bits: a counter that wrapped between two stamps still gives
/// their distance.
struct Clock {
    double ns_per_tick = 1.0;
    std::uint64_t mask = ~std::uint64_t{0};

    [[nodiscard]] std::uint64_t Ns(std::uint64_t from, std::uint64_t to) const {
        return std::uint64_t(double((to - from) & mask) * ns_per_tick);
    }
};

/// Raw stamps on one 64-bit line across counter wraps (36 valid bits wrap within an hour on some GPUs). A stamp up to
/// half the range before the previous one is earlier, not wrapped: a submission may start before the last one ended.
class Extender {
public:
    explicit Extender(std::uint64_t mask) : mask_(mask) {}

    std::uint64_t Extend(std::uint64_t raw) {
        raw &= mask_;
        if (!started_) {
            started_ = true;
            last_raw_ = raw;
            last_ = std::uint64_t{1} << 62;
            return last_;
        }
        const std::uint64_t ahead = (raw - last_raw_) & mask_;
        last_ = ahead <= (mask_ >> 1) ? last_ + ahead : last_ - ((last_raw_ - raw) & mask_);
        last_raw_ = raw;
        return last_;
    }

private:
    std::uint64_t mask_, last_raw_ = 0, last_ = 0;
    bool started_ = false;
};

/// Stamp i opens a segment of labels[i] that ends at stamp i + 1; the last stamp only closes.
template <typename Charge>
void ChargeSegments(std::span<const std::uint64_t> stamps, std::span<const Label> labels, const Clock& clock,
                    Charge&& charge) {
    for (std::size_t i = 0; i + 1 < stamps.size() && i < labels.size(); ++i) {
        charge(labels[i], clock.Ns(stamps[i], stamps[i + 1]));
    }
}

/// Which frames stamp categories: one in Every while an incident is open, at most FramesPerIncident each and
/// FramesPerSession in all. The stamps drain the GPU pipeline where they sit, so they are never always on.
class DetailPolicy {
public:
    static constexpr std::uint32_t Every = 8;
    static constexpr std::uint32_t FramesPerIncident = 48;
    static constexpr std::uint32_t FramesPerSession = 960;

    /// At a frame boundary: whether the next frame stamps categories. `open_incident` is 0 when none is open.
    bool NextFrame(std::uint64_t open_incident) {
        if (open_incident == 0) {
            return false;
        }
        if (open_incident != incident_) {
            incident_ = open_incident;
            in_incident_ = 0;
            since_ = 0;
            new_incident_ = true;
        }
        if (session_ >= FramesPerSession || in_incident_ >= FramesPerIncident || ++since_ < Every) {
            return false;
        }
        since_ = 0;
        ++in_incident_;
        ++session_;
        return true;
    }

    /// True once for the first sampled frame of each incident: the shader table restarts there.
    bool TakeNewIncident() {
        return std::exchange(new_incident_, false);
    }

    [[nodiscard]] std::uint32_t SessionFrames() const { return session_; }

private:
    std::uint64_t incident_ = 0;
    std::uint32_t in_incident_ = 0, since_ = 0, session_ = 0;
    bool new_incident_ = false;
};

/// GPU time of compute shaders on sampled frames, a bounded table.
class ShaderTimes {
public:
    static constexpr std::size_t Slots = 64;

    struct Entry {
        std::uint64_t shader = 0, ns = 0, segments = 0;
        bool gds = false;
    };

    void Add(std::uint64_t shader, bool gds, std::uint64_t ns) {
        for (std::size_t probe = 0; probe < Slots; ++probe) {
            Entry& e = entries_[(shader * 0x9E3779B97F4A7C15ull + probe) % Slots];
            if (e.segments == 0) {
                e = {shader, 0, 0, gds};
            }
            if (e.shader == shader && e.gds == gds) {
                e.ns += ns;
                ++e.segments;
                return;
            }
        }
        dropped_ns_ += ns;
    }

    [[nodiscard]] std::vector<Entry> Top(std::size_t count) const {
        std::vector<Entry> used;
        for (const Entry& e : entries_) {
            if (e.segments) used.push_back(e);
        }
        std::sort(used.begin(), used.end(), [](const Entry& a, const Entry& b) { return a.ns > b.ns; });
        if (used.size() > count) used.resize(count);
        return used;
    }

    [[nodiscard]] std::uint64_t DroppedNs() const { return dropped_ns_; }

    void Reset() {
        entries_ = {};
        dropped_ns_ = 0;
    }

private:
    std::array<Entry, Slots> entries_{};
    std::uint64_t dropped_ns_ = 0;
};

/// The shader table and the GPU memory line, written by the submitting and GC threads and read by the monitor's.
struct Shared {
    std::mutex mutex;
    ShaderTimes shaders;
    std::uint64_t shader_frames = 0;
    std::string memory;
};
inline Shared shared;

/// One detailed submission's segments into the counters and the shader table.
inline void ChargeDetailed(std::span<const std::uint64_t> stamps, std::span<const Label> labels, const Clock& clock,
                           Counters& c, ShaderTimes& shaders) {
    ChargeSegments(stamps, labels, clock, [&](const Label& label, std::uint64_t ns) {
        c.category_ns[std::size_t(label.category)].fetch_add(ns, std::memory_order_relaxed);
        if (label.shader != 0) {
            shaders.Add(label.shader, label.category == Category::GdsCompute, ns);
        }
    });
}

inline std::string TopShadersText(const ShaderTimes& shaders, std::uint64_t frames, std::size_t count) {
    if (frames == 0) {
        return "none sampled";
    }
    std::string out;
    char item[96];
    for (const ShaderTimes::Entry& e : shaders.Top(count)) {
        std::snprintf(item, sizeof(item), "%scs %016llx%s %.2f ms a sampled frame (%.1f dispatches)",
                      out.empty() ? "" : ", ", static_cast<unsigned long long>(e.shader), e.gds ? " GDS" : "",
                      double(e.ns) / 1e6 / double(frames), double(e.segments) / double(frames));
        out += item;
    }
    return out.empty() ? "no compute dispatch sampled" : out;
}

} // namespace AlnGpuTime
