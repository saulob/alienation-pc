// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <string>
#include "common/types.h"

namespace VideoCore {

enum class GcCandidate { Free, WriteBackThenFree, Pinned };

struct GcLimits {
    u64 pressure;
    u64 critical;
    u64 stop_below = 0; ///< a pass stops once usage is below this (the collection trigger), 0: only the budget
    u64 aggressive = 0; ///< 0: aggressive starts at critical; otherwise max(critical, aggressive)
};

inline constexpr s64 GcDefaultPressure = 1_GB + 512_MB;
inline constexpr s64 GcDefaultCritical = 3_GB;
inline constexpr s64 GcTargetThreshold = 8_GB;

struct GcMemoryThresholds {
    u64 trigger;
    u64 pressure;
    u64 critical;
    u64 pressure_ceiling; ///< upstream's 1 GiB spacing below the budget
};

/// Upstream shadPS4's thresholds for the driver's usage of a device-local budget.
constexpr GcMemoryThresholds ComputeGcThresholds(s64 device_local_memory) {
    const s64 min_spacing_expected = device_local_memory - s64(1_GB);
    const s64 min_spacing_critical = device_local_memory - s64(512_MB);
    const s64 mem_threshold = std::min<s64>(device_local_memory, GcTargetThreshold);
    const s64 min_vacancy_expected = (6 * mem_threshold) / 10;
    const s64 min_vacancy_critical = (2 * mem_threshold) / 10;
    return {
        .trigger = u64(std::max<s64>((device_local_memory - mem_threshold) / 2, 0)),
        .pressure = u64(std::max(std::min(device_local_memory - min_vacancy_expected, min_spacing_expected),
                                 GcDefaultPressure)),
        .critical = u64(std::max(std::min(device_local_memory - min_vacancy_critical, min_spacing_critical),
                                 GcDefaultCritical)),
        .pressure_ceiling = u64(std::max<s64>(min_spacing_expected, 0)),
    };
}

/// The pressure mark for a driver usage that includes `fixed_usage` bytes no eviction can free
/// (buffers backing guest memory, the swapchain). Upstream's mark leaves room for little else: on a
/// 6 GB card those bytes alone reach it, and every pass then evicts whatever has aged. The mark moves
/// up by them, never past the spacing below the budget or the critical mark.
constexpr u64 GcPressureWithFixedUsage(const GcMemoryThresholds& thresholds, u64 fixed_usage) {
    const u64 raised = thresholds.pressure + std::min(fixed_usage, ~u64{0} - thresholds.pressure);
    const u64 capped = std::min({raised, thresholds.pressure_ceiling, thresholds.critical});
    return std::max(thresholds.pressure, capped);
}

/// The marks under the driver's current budget (0: unknown), which other processes and the
/// compositor shrink after startup: a critical mark above it is never reached before the driver
/// refuses allocations. Never raises a mark.
constexpr GcLimits GcLimitsWithinBudget(GcLimits limits, u64 budget) {
    if (budget == 0) {
        return limits;
    }
    const u64 near_budget = budget - budget / 10;
    limits.critical = std::min(limits.critical, near_budget);
    limits.pressure = std::min({limits.pressure, budget - budget / 4, limits.critical});
    limits.aggressive = near_budget;
    return limits;
}

struct GcPassMarks {
    GcLimits limits;
    u64 trigger;
};

/// The marks of a discrete GPU's pass. With a reported budget they follow it both ways: it already
/// excludes what other processes use, so the startup budget's 1/8 system reserve (a stand-in for a
/// missing VK_EXT_memory_budget) is not taken again, and marks computed while another process held
/// video memory do not outlive it. Without one the startup marks stay.
constexpr GcPassMarks DiscreteGcMarks(const GcMemoryThresholds& startup, u64 budget_now, u64 usage,
                                      u64 device_image_bytes) {
    const GcMemoryThresholds t = budget_now != 0 ? ComputeGcThresholds(s64(budget_now)) : startup;
    const u64 fixed_usage = usage > device_image_bytes ? usage - device_image_bytes : 0;
    const GcLimits limits{GcPressureWithFixedUsage(t, fixed_usage), t.critical, t.trigger};
    return {GcLimitsWithinBudget(limits, budget_now), t.trigger};
}

/// A collection right after an allocation found device memory full: every unpinned image old
/// enough for a critical pass is a candidate.
constexpr GcLimits GcRecoveryLimits() {
    return {0, 0, 0, 0};
}

constexpr u64 GcEffectiveUsage(u64 reported_usage, u64 pending_release_bytes) {
    return reported_usage > pending_release_bytes ? reported_usage - pending_release_bytes : 0;
}

/// Below-pressure collection floor so <=8 GiB GPUs (where upstream trigger is 0) do not evict
/// textures while well below the pressure mark.
constexpr u64 GcIdleFloor(u64 trigger, u64 pressure) {
    return std::max(trigger, pressure - pressure / 4);
}

/// What the next use of an evicted image rebuilds it from.
enum class EvictedContent : u8 {
    GuestMemory,    ///< never GPU-written: the same bytes are uploaded again
    GpuBuffers,     ///< GPU-written, then rewritten through buffers that the rebuild reads
    CpuOverwritten, ///< GPU-written, then written by the CPU: guest memory is newer where it wrote
    GpuOnlyDropped, ///< GPU-written, only a neighbour's page changed: guest memory is stale
    WrittenBack,    ///< linear GPU-written image copied to guest memory first
};
inline constexpr size_t NumEvictedContents = 5;

struct GcImageState {
    bool gpu_modified;
    bool cpu_dirty;       ///< CpuDirty
    bool maybe_cpu_dirty; ///< MaybeCpuDirty
    bool gpu_dirty;
    bool tiled;
};

struct GcVerdict {
    GcCandidate candidate;
    EvictedContent content;
};

/// Only a clean GPU-written image is downloadable, and tiled ones cannot be written back yet.
constexpr GcVerdict ClassifyForEviction(const GcImageState& image) {
    if (!image.gpu_modified) {
        return {GcCandidate::Free, EvictedContent::GuestMemory};
    }
    if (image.gpu_dirty) {
        return {GcCandidate::Free, EvictedContent::GpuBuffers};
    }
    if (image.cpu_dirty) {
        return {GcCandidate::Free, EvictedContent::CpuOverwritten};
    }
    if (image.maybe_cpu_dirty) {
        return {GcCandidate::Free, EvictedContent::GpuOnlyDropped};
    }
    return image.tiled ? GcVerdict{GcCandidate::Pinned, EvictedContent::GpuOnlyDropped}
                       : GcVerdict{GcCandidate::WriteBackThenFree, EvictedContent::WrittenBack};
}

struct EvictedImage {
    u64 address;
    u64 size;
    u32 format;
};

/// The last evicted images, to count those created again for the same memory and format.
class EvictionHistory {
public:
    static constexpr size_t Capacity = 256;

    void Evicted(const EvictedImage& image) {
        entries[next] = image;
        next = (next + 1) % Capacity;
        count = std::min(count + 1, Capacity);
    }

    bool Recreated(const EvictedImage& image) {
        for (size_t i = 0; i < count; ++i) {
            EvictedImage& entry = entries[i];
            if (entry.address == image.address && entry.size == image.size &&
                entry.format == image.format) {
                entry = {};
                return true;
            }
        }
        return false;
    }

private:
    std::array<EvictedImage, Capacity> entries{};
    size_t next = 0;
    size_t count = 0;
};

/// The session's evictions by content and the last images created again after an eviction.
class GcSessionLog {
public:
    static constexpr size_t RecentRecreated = 4;

    void Evicted(EvictedContent content) {
        ++evicted[static_cast<size_t>(content)];
    }

    void Recreated(const EvictedImage& image) {
        ++recreated;
        recent[next] = image;
        next = (next + 1) % RecentRecreated;
        count = std::min(count + 1, RecentRecreated);
    }

    std::array<u64, NumEvictedContents> evicted{};
    u64 recreated = 0;
    std::array<EvictedImage, RecentRecreated> recent{};
    size_t next = 0, count = 0;
};

struct GcMemorySnapshot {
    u64 heap_bytes = 0;   ///< physical size of the heaps the usage counts
    u64 budget_bytes = 0; ///< 0: the driver reports none
    u64 usage_bytes = 0;
    u64 device_image_bytes = 0;
    u64 cache_images = 0, cache_image_bytes = 0;
    u64 awaiting_release_bytes = 0;
    u64 backing_device_local_bytes = 0, backing_system_bytes = 0;
    GcPassMarks marks{};
};

/// One line for a performance incident: driver figures, then this process's own allocations, then the
/// cache policy. "by difference" values are estimates; everything else is measured.
template <typename FormatName>
std::string GcMemoryText(const GcMemorySnapshot& s, const GcSessionLog& log, FormatName&& format_name) {
    const auto mib = [](u64 bytes) { return static_cast<unsigned long long>(bytes >> 20); };
    const auto n = [](u64 value) { return static_cast<unsigned long long>(value); };
    const u64 other_images =
        s.device_image_bytes > s.cache_image_bytes ? s.device_image_bytes - s.cache_image_bytes : 0;
    const u64 not_images = s.usage_bytes > s.device_image_bytes ? s.usage_bytes - s.device_image_bytes : 0;
    const GcLimits& l = s.marks.limits;
    const char* state = s.budget_bytes == 0          ? "usage unknown"
                        : s.usage_bytes >= l.critical ? "over the critical mark"
                        : s.usage_bytes >= l.pressure ? "pressured"
                                                      : "below pressure";
    char text[720];
    std::string line;
    if (s.budget_bytes != 0) {
        std::snprintf(text, sizeof(text), "heaps %llu MiB; driver budget %llu MiB, usage %llu MiB; ", mib(s.heap_bytes),
                      mib(s.budget_bytes), mib(s.usage_bytes));
    } else {
        std::snprintf(text, sizeof(text), "heaps %llu MiB; driver budget and usage not reported; ", mib(s.heap_bytes));
    }
    line = text;
    std::snprintf(text, sizeof(text),
                  "device images %llu MiB (texture cache %llu images %llu MiB, other images %llu MiB by difference); "
                  "buffers and other driver memory %llu MiB by difference (sparse backing %llu MiB device-local, %llu "
                  "MiB system memory); awaiting release %llu MiB; texture GC marks trigger %llu, pressure %llu, "
                  "critical %llu MiB, %s; session: evicted guest %llu, GPU buffers %llu, CPU overwritten %llu, GPU-only "
                  "dropped %llu, written back %llu; %llu re-created",
                  mib(s.device_image_bytes), n(s.cache_images), mib(s.cache_image_bytes),
                  mib(other_images), mib(not_images), mib(s.backing_device_local_bytes), mib(s.backing_system_bytes),
                  mib(s.awaiting_release_bytes), mib(s.marks.trigger), mib(l.pressure), mib(l.critical), state,
                  n(log.evicted[size_t(EvictedContent::GuestMemory)]), n(log.evicted[size_t(EvictedContent::GpuBuffers)]),
                  n(log.evicted[size_t(EvictedContent::CpuOverwritten)]),
                  n(log.evicted[size_t(EvictedContent::GpuOnlyDropped)]),
                  n(log.evicted[size_t(EvictedContent::WrittenBack)]), n(log.recreated));
    line += text;
    for (size_t i = 0; i < log.count; ++i) {
        const EvictedImage& image =
            log.recent[(log.next + GcSessionLog::RecentRecreated - 1 - i) % GcSessionLog::RecentRecreated];
        const std::string format = format_name(image.format);
        std::snprintf(text, sizeof(text), "%s%#llx %llu KiB %s", i == 0 ? " (last: " : ", ", n(image.address),
                      n(image.size >> 10), format.c_str());
        line += text;
    }
    if (log.count != 0) {
        line += ")";
    }
    return line;
}

struct GcDroppedImage {
    u64 address;
    u32 width, height, format;
    bool render_target, storage, depth, tiled;
};

struct GcCacheSize {
    u64 device_image_bytes, images, image_bytes, awaiting_release_bytes;
    u64 budget_bytes = 0; ///< the driver's budget now, 0 when unknown
    u64 backing_device_local_bytes = 0;
    u64 backing_system_bytes = 0;
};

/// Texture cache pressure, summarized at most once a period: a bug report keeps only the last
/// 64 KiB of the log, and the startup lines must survive in it.
class GcReport {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds Period{60};

    void Pass(u64 usage, size_t evicted, size_t written_back) {
        usage_min = passes ? std::min(usage_min, usage) : usage;
        usage_max = std::max(usage_max, usage);
        ++passes;
        evictions += evicted;
        write_backs += written_back;
        largest_pass = std::max<u64>(largest_pass, evicted);
    }

    void Evicted(EvictedContent content) {
        ++by_content[static_cast<size_t>(content)];
    }

    void Dropped(const GcDroppedImage& image) {
        last_dropped = image;
        has_dropped = true;
    }

    void Recreated(u64 bytes) {
        ++recreated;
        recreated_bytes += bytes;
    }

    void Expanded(u64 bytes) {
        ++expansions;
        expanded_bytes += bytes;
    }

    void Recovery() {
        ++recoveries;
    }

    /// The first pressured pass reports at once, later ones when a period has passed.
    bool Due(Clock::time_point now) const {
        return passes != 0 && (!reported || now - last_report >= Period);
    }

    /// The summary since the last one; starts the next period. `format_name(format)` names the
    /// last dropped image's format.
    template <typename FormatName>
    std::string Take(Clock::time_point now, const GcLimits& limits, const GcCacheSize& cache,
                     FormatName&& format_name) {
        const auto content = [this](EvictedContent c) { return N(by_content[size_t(c)]); };
        char text[640];
        int size = std::snprintf(
            text, sizeof(text),
            "Texture cache: pressure %llu-%llu of %llu MiB (critical %llu), device images %llu MiB, "
            "cache %llu images %llu MiB (%llu MiB awaiting release); %llu evicted in %llu passes "
            "(most %llu), %llu written back; evicted content: guest %llu, GPU buffers %llu, CPU "
            "overwritten %llu, GPU-only dropped %llu; %llu re-created (%llu MiB), %llu expansions "
            "(%llu MiB)",
            MiB(usage_min), MiB(usage_max), MiB(limits.pressure), MiB(limits.critical),
            MiB(cache.device_image_bytes), N(cache.images), MiB(cache.image_bytes),
            MiB(cache.awaiting_release_bytes), N(evictions), N(passes), N(largest_pass),
            N(write_backs), content(EvictedContent::GuestMemory),
            content(EvictedContent::GpuBuffers), content(EvictedContent::CpuOverwritten),
            content(EvictedContent::GpuOnlyDropped), N(recreated), MiB(recreated_bytes),
            N(expansions), MiB(expanded_bytes));
        std::string line(text, std::clamp(size, 0, int(sizeof(text)) - 1));
        if (cache.budget_bytes != 0) {
            std::snprintf(text, sizeof(text), "; budget now %llu MiB", MiB(cache.budget_bytes));
            line += text;
        }
        if (cache.backing_device_local_bytes != 0 || cache.backing_system_bytes != 0) {
            std::snprintf(text, sizeof(text), "; sparse backing %llu MiB (%llu MiB system)",
                          MiB(cache.backing_device_local_bytes + cache.backing_system_bytes),
                          MiB(cache.backing_system_bytes));
            line += text;
        }
        if (recoveries != 0) {
            std::snprintf(text, sizeof(text), "; %llu memory recovery passes", N(recoveries));
            line += text;
        }
        if (has_dropped) {
            const GcDroppedImage& image = last_dropped;
            const std::string format = format_name(image.format);
            std::snprintf(text, sizeof(text), "; last GPU-only dropped %#llx %ux%u %s%s%s%s%s",
                          N(image.address), image.width, image.height, format.c_str(),
                          image.render_target ? " target" : "", image.storage ? " storage" : "",
                          image.depth ? " depth" : "", image.tiled ? " tiled" : " linear");
            line += text;
        }
        *this = GcReport{};
        reported = true;
        last_report = now;
        return line;
    }

private:
    static unsigned long long N(u64 value) {
        return value;
    }
    static unsigned long long MiB(u64 bytes) {
        return bytes >> 20;
    }

    u64 passes = 0, evictions = 0, write_backs = 0, largest_pass = 0;
    u64 usage_min = 0, usage_max = 0;
    std::array<u64, NumEvictedContents> by_content{};
    u64 recreated = 0, recreated_bytes = 0, expansions = 0, expanded_bytes = 0, recoveries = 0;
    GcDroppedImage last_dropped{};
    bool has_dropped = false;
    bool reported = false;
    Clock::time_point last_report{};
};

struct GcRun {
    bool pressured;
    bool aggressive;
    size_t evicted;
    bool exhausted_budget = false;
};

/// The GC ticks an image must stay unused before it can be evicted: the more pressure, the younger.
constexpr u64 GcMinimumAge(bool pressured, bool aggressive) {
    return aggressive ? 16 : pressured ? 80 : 160;
}

inline constexpr u64 GcMinimumIntervalTicks = 120;
inline constexpr u64 GcPressuredIntervalTicks = 16;
inline constexpr u64 GcIdleBackoffTicks = 30;
inline constexpr u64 GcUsageJumpBytes = 32_MB;

inline bool GcDue(bool recovery, bool pressured, u64 tick, u64 last_pass_tick) {
    return recovery || pressured || tick - last_pass_tick >= GcMinimumIntervalTicks;
}

class GcSchedule {
public:
    bool Due(bool recovery, u64 usage, const GcLimits& limits, u64 tick) const {
        if (recovery) {
            return true;
        }
        const u64 elapsed = tick - last_pass_tick_;
        if (usage < limits.pressure) {
            if (limits.stop_below != 0 && usage < limits.stop_below) {
                return false;
            }
            return elapsed >= GcMinimumIntervalTicks;
        }
        if (!has_run_ || last_pass_exhausted_) {
            return true;
        }
        if (usage >= last_pass_usage_ && usage - last_pass_usage_ >= GcUsageJumpBytes) {
            return true;
        }
        const u64 interval =
            last_pass_evicted_ == 0 ? GcIdleBackoffTicks : GcPressuredIntervalTicks;
        return elapsed >= interval;
    }

    void RecordPass(u64 tick, u64 usage_after, const GcRun& run) {
        has_run_ = true;
        last_pass_tick_ = tick;
        last_pass_usage_ = usage_after;
        last_pass_evicted_ = run.evicted;
        last_pass_exhausted_ = run.exhausted_budget;
    }

private:
    u64 last_pass_tick_ = 0;
    u64 last_pass_usage_ = 0;
    size_t last_pass_evicted_ = 0;
    bool has_run_ = false;
    bool last_pass_exhausted_ = false;
};

/// One collection over `lru`, oldest first. `usage()` is read again after every eviction,
/// `classify(id)` says what evicting the entry takes and `evict(id, write_back)` frees it. Only
/// evictions spend a pass's budget, so pinned entries cannot hide younger ones behind them.
template <typename Lru, typename Usage, typename Classify, typename Evict>
GcRun CollectUnused(Lru& lru, u64 gc_tick, const GcLimits& limits, Usage&& usage, Classify&& classify,
                    Evict&& evict) {
    GcRun run{};
    const u64 aggressive_mark =
        limits.aggressive ? std::max(limits.critical, limits.aggressive) : limits.critical;
    u64 min_age = 0;
    size_t budget = 0;
    bool stopped_below = false;
    const auto configure = [&](bool allow_aggressive) {
        const u64 current = usage();
        run.pressured = current >= limits.pressure;
        run.aggressive = allow_aggressive && current >= aggressive_mark;
        min_age = std::min(GcMinimumAge(run.pressured, run.aggressive), gc_tick);
        budget = run.aggressive || current >= limits.critical ? 40 : run.pressured ? 20 : 10;
    };
    const auto clean_up = [&](auto id) {
        if (budget == 0) {
            return true;
        }
        const GcCandidate candidate = classify(id);
        if (candidate == GcCandidate::Pinned ||
            (candidate == GcCandidate::WriteBackThenFree && !run.pressured)) {
            return false;
        }
        --budget;
        evict(id, candidate == GcCandidate::WriteBackThenFree);
        ++run.evicted;
        const u64 current = usage();
        if (limits.stop_below && current < limits.stop_below) {
            stopped_below = true;
            budget = 0;
            return true;
        }
        if (current < aggressive_mark) {
            if (run.aggressive) {
                budget >>= 2;
                run.aggressive = false;
                return false;
            }
            if (run.pressured && current < limits.pressure) {
                budget >>= 1;
                run.pressured = false;
            }
        }
        return false;
    };

    configure(false);
    lru.ForEachItemBelow(gc_tick - min_age, clean_up);
    if (usage() >= aggressive_mark) {
        configure(true);
        lru.ForEachItemBelow(gc_tick - min_age, clean_up);
    }
    run.exhausted_budget = !stopped_below && budget == 0;
    return run;
}

} // namespace VideoCore
