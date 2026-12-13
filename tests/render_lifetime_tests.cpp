// Renderer resource lifetime under graphics load: the texture cache's eviction pass and LRU list, sampler lifetime,
// the image allocation fallback and the swapchain acquire rule. Production code with stand-in images: no Vulkan device.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/ucontext.h>
#endif

#include "aln_log_repeat.h"
#include "common/lru_cache.h"
#include "common/slot_vector.h"
#include "core/signals.h"
#include "shader_recompiler/ir/passes/srt.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/texture_cache/aliasing.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_gc.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/image_reuse.h"
#include "video_core/texture_cache/recheck_range.h"

#include <vk_mem_alloc.h>

// Normally the loader's: this test links the video core without it.
extern "C" {
std::uint64_t runtime_disabled_optimizations = 0;
}

namespace {

using namespace VideoCore;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ++g_failures;                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
        }                                                                                                      \
    } while (0)

using Lru = Common::LeastRecentlyUsedCache<u32, u64>;

struct StandInImage {
    u64 bytes;
    bool pinned;
    bool alive;
    size_t lru_id;
};

// Images as the texture cache keeps them: an LRU entry each, usage the sum of the live ones.
struct ImageCache {
    Lru lru;
    std::vector<StandInImage> images;
    u64 usage = 0;

    u32 Add(u64 bytes, bool pinned, u64 tick) {
        const u32 id = static_cast<u32>(images.size());
        images.push_back({bytes, pinned, true, lru.Insert(id, tick)});
        usage += bytes;
        return id;
    }

    GcRun Collect(u64 gc_tick, const GcLimits& limits) {
        return CollectUnused(
            lru, gc_tick, limits, [this] { return usage; },
            [this](u32 id) { return images[id].pinned ? GcCandidate::Pinned : GcCandidate::Free; },
            [this](u32 id, bool) {
                StandInImage& image = images[id];
                image.alive = false;
                usage -= image.bytes;
                lru.Free(image.lru_id);
            });
    }

    size_t Live(bool pinned) const {
        size_t count = 0;
        for (const StandInImage& image : images) {
            count += image.alive && image.pinned == pinned;
        }
        return count;
    }
};

void AgesShrinkWithPressure() {
    CHECK(GcMinimumAge(false, false) > GcMinimumAge(true, false));
    CHECK(GcMinimumAge(true, false) > GcMinimumAge(true, true));
}

// The cache held ~1.4 GiB of an 11 GiB budget and still collected ten images every ~1 s: non-pressured passes wait.
void NonPressuredPassesWaitBetweenCollections() {
    CHECK(!GcDue(false, false, 0, 0));
    CHECK(!GcDue(false, false, GcMinimumIntervalTicks - 1, 0));
    CHECK(GcDue(false, false, GcMinimumIntervalTicks, 0));
    CHECK(GcDue(false, true, 1, 0));
    CHECK(GcDue(true, false, 1, 0));
    CHECK(GcDue(false, false, 1000, 500));
}

void PassStopsBelowTheTrigger() {
    ImageCache cache;
    for (int i = 0; i < 20; ++i) {
        cache.Add(100, false, 0);
    }
    const GcRun run = cache.Collect(1000, {.pressure = 10000, .critical = 20000, .stop_below = 1500});
    CHECK(run.evicted == 6 && cache.usage == 1400);
}

// ALN-XXJJ7R: over the critical mark, images unused for 50 ticks were never evicted (the aggressive pass
// waited for 160).
void CriticalPressureEvictsRecentImages() {
    ImageCache cache;
    for (int i = 0; i < 20; ++i) {
        cache.Add(100, false, 50);
    }
    const GcRun run = cache.Collect(100, {.pressure = 1000, .critical = 1500});
    CHECK(run.evicted > 0);
    CHECK(cache.usage < 2000);
}

// ALN-XXJJ7R: render targets the GPU wrote and the cache cannot download stay at the head of the LRU list.
// Each one used to spend the pass's budget, so behind ten of them nothing was ever evicted again and the
// evictable images grew without bound. A render target costs more at a higher resolution.
void PinnedImagesDoNotStopEviction() {
    ImageCache cache;
    const GcLimits limits{.pressure = 20000, .critical = 24000};
    constexpr u64 trigger = 16000;
    constexpr u64 ticks = 4000;
    size_t worst = 0;
    for (u64 tick = 1; tick <= ticks; ++tick) {
        cache.Add(15, true, tick);
        for (int i = 0; i < 3; ++i) {
            cache.Add(30, false, tick);
        }
        if (cache.usage >= trigger) {
            cache.Collect(tick, limits);
        }
        if (tick > ticks / 2) {
            worst = std::max(worst, cache.Live(false));
        }
    }
    std::printf("  stress: %llu ticks, %zu images created, %zu evictable live at most in the second half, "
                "%zu pinned live\n",
                (unsigned long long)ticks, cache.images.size(), worst, cache.Live(true));
    CHECK(worst <= 3 * (GcMinimumAge(false, false) + 8));
    CHECK(cache.Live(true) == ticks);
    CHECK(cache.lru.Size() == cache.Live(true) + cache.Live(false));
}

// ALN-MKL8FP: the report's thresholds (trigger 0, pressure 2608 MiB, critical 5216 MiB) with 1.9 GiB of
// non-image usage keep every pass pressured and never critical. Forty render targets of an earlier area sit
// at the head of the LRU list, more than a pressured pass's budget, while streamed textures keep arriving.
// Every pressured pass that has an idle evictable image behind them must evict, and the cache must shrink.
void PressuredPassesReachPastPinnedPrefix() {
    constexpr u64 MiB = 1ull << 20;
    constexpr u64 base = 1910 * MiB;
    const GcLimits limits{.pressure = 2608 * MiB - base, .critical = 5216 * MiB - base};
    constexpr u64 ticks = 6000;
    ImageCache cache;
    std::vector<u64> used_until;
    std::mt19937_64 random{0x4D4B4C38};
    const auto add = [&](u64 bytes, bool pinned, u64 tick, u64 use_for) {
        cache.Add(bytes, pinned, tick);
        used_until.push_back(tick + use_for);
    };
    for (int i = 0; i < 40; ++i) {
        add(4 * MiB, true, 0, 0);
    }
    for (int i = 0; i < 979; ++i) {
        add(MiB, false, 1, 50 + random() % 400);
    }
    const u64 initial_usage = cache.usage;
    size_t stalled_passes = 0, critical_passes = 0, evictions = 0, late_peak = 0;
    for (u64 tick = 2; tick <= ticks; ++tick) {
        if (tick % 4 == 0) {
            add(MiB + (random() % 512) * 1024, false, tick, 30 + random() % 600);
        }
        if (tick % 250 == 0) {
            add(4 * MiB, true, tick, 0);
        }
        for (u32 id = 0; id < cache.images.size(); ++id) {
            const StandInImage& image = cache.images[id];
            if (image.alive && !image.pinned && used_until[id] >= tick && (random() & 7) == 0) {
                cache.lru.Touch(image.lru_id, tick);
            }
        }
        const bool pressured = cache.usage >= limits.pressure;
        critical_passes += cache.usage >= limits.critical;
        bool idle_evictable = false;
        cache.lru.ForEachItemBelow(tick - GcMinimumAge(true, false), [&](u32 id) {
            idle_evictable = !cache.images[id].pinned;
            return idle_evictable;
        });
        const GcRun run = cache.Collect(tick, limits);
        evictions += run.evicted;
        stalled_passes += pressured && idle_evictable && run.evicted == 0;
        if (tick > ticks / 2) {
            late_peak = std::max(late_peak, cache.Live(false));
        }
    }
    std::printf("  ALN-MKL8FP: %zu evictions, %zu stalled pressured passes, %zu evictable live at most in the second "
                "half, %zu pinned live, %llu MiB cached at the end (%llu at the start)\n",
                evictions, stalled_passes, late_peak, cache.Live(true), (unsigned long long)(cache.usage / MiB),
                (unsigned long long)(initial_usage / MiB));
    CHECK(critical_passes == 0);
    CHECK(stalled_passes == 0);
    CHECK(cache.usage < limits.pressure);
    CHECK(late_peak < 979);
    CHECK(cache.Live(true) == 40 + ticks / 250);
}

// Issue #9 (RTX 3060 Laptop, 6 GB, 3360x1440): about 2 GiB of non-image driver usage keeps every pass
// pressured from the start and the first mission's streaming pushes images past the critical mark
// (3507 MiB of driver usage). Forty ultrawide render targets head the LRU list. The cache must keep the
// images under what the 6 GB card's budget leaves (about 5 GiB in all), with critical passes evicting.
void LowVramUltrawideStaysUnderTheDeviceBudget() {
    constexpr u64 MiB = 1ull << 20;
    constexpr u64 base = 2013 * MiB;
    constexpr u64 device_budget = 5009 * MiB;
    const GcLimits limits{.pressure = 0, .critical = 3507 * MiB - base};
    constexpr u64 render_target = 3360ull * 1440 * 4;
    constexpr u64 ticks = 6000;
    ImageCache cache;
    std::vector<u64> used_until;
    std::mt19937_64 random{0x9};
    const auto add = [&](u64 bytes, bool pinned, u64 tick, u64 use_for) {
        cache.Add(bytes, pinned, tick);
        used_until.push_back(tick + use_for);
    };
    for (int i = 0; i < 40; ++i) {
        add(render_target, true, 0, 0);
    }
    for (int i = 0; i < 700; ++i) {
        add(MiB + (random() % 3) * MiB, false, 1, 50 + random() % 400);
    }
    u64 peak = 0;
    size_t critical_passes = 0, critical_evictions = 0, stalled_passes = 0;
    for (u64 tick = 2; tick <= ticks; ++tick) {
        add(2 * MiB + (random() % 2048) * 1024, false, tick, 30 + random() % 600);
        if (tick % 400 == 0) {
            add(render_target, true, tick, 0);
        }
        for (u32 id = 0; id < cache.images.size(); ++id) {
            const StandInImage& image = cache.images[id];
            if (image.alive && !image.pinned && used_until[id] >= tick && (random() & 7) == 0) {
                cache.lru.Touch(image.lru_id, tick);
            }
        }
        bool idle_evictable = false;
        cache.lru.ForEachItemBelow(tick - GcMinimumAge(true, false), [&](u32 id) {
            idle_evictable = !cache.images[id].pinned;
            return idle_evictable;
        });
        const bool critical = cache.usage >= limits.critical;
        const GcRun run = cache.Collect(tick, limits);
        critical_passes += critical;
        critical_evictions += critical ? run.evicted : 0;
        stalled_passes += idle_evictable && run.evicted == 0;
        peak = std::max(peak, cache.usage);
    }
    std::printf("  Issue #9: peak images %llu MiB (%llu MiB with the rest, budget %llu), %zu critical passes "
                "evicting %zu, %zu stalled passes, %zu pinned\n",
                (unsigned long long)(peak / MiB), (unsigned long long)((peak + base) / MiB),
                (unsigned long long)(device_budget / MiB), critical_passes, critical_evictions, stalled_passes,
                cache.Live(true));
    CHECK(peak + base < device_budget);
    CHECK(critical_passes > 0 && critical_evictions >= critical_passes);
    CHECK(stalled_passes == 0);
    CHECK(cache.Live(true) == 40 + ticks / 400);
}

void FreedEntriesStayFreed() {
    Lru lru;
    const size_t a = lru.Insert(1, 1);
    const size_t b = lru.Insert(2, 2);
    lru.Free(a);
    lru.Touch(a, 10);
    lru.Free(a);
    CHECK(lru.Size() == 1);
    const size_t c = lru.Insert(3, 3);
    const size_t d = lru.Insert(4, 4);
    CHECK(c == a);
    CHECK(d != a && d != b);
    std::vector<u32> seen;
    lru.ForEachItemBelow(100, [&](u32 obj) { seen.push_back(obj); });
    CHECK((seen == std::vector<u32>{2, 3, 4}));
}

void ScanStopsWhenAsked() {
    Lru lru;
    for (u32 i = 0; i < 10; ++i) {
        lru.Insert(i, i);
    }
    int calls = 0;
    lru.ForEachItemBelow(100, [&](u32) { return ++calls == 3; });
    CHECK(calls == 3);
}

// ALN-XXJJ7R: the GPU thread touches images while a guest thread unmaps (frees) others.
void ConcurrentTouchAndFreeKeepTheListWhole() {
    Lru lru;
    constexpr u32 count = 256;
    std::vector<size_t> ids(count);
    for (u32 i = 0; i < count; ++i) {
        ids[i] = lru.Insert(i, 0);
    }
    std::atomic<bool> stop{false};
    std::thread toucher([&] {
        std::mt19937 random{7};
        u64 tick = 1;
        while (!stop.load(std::memory_order_relaxed)) {
            lru.Touch(ids[random() % count], tick++);
        }
    });
    std::mt19937 random{11};
    for (int round = 0; round < 200000; ++round) {
        const u32 slot = random() % count;
        lru.Free(ids[slot]);
        ids[slot] = lru.Insert(slot, 0);
    }
    stop = true;
    toucher.join();

    std::set<u32> seen;
    size_t walked = 0;
    lru.ForEachItemBelow(UINT64_MAX >> 1, [&](u32 obj) {
        ++walked;
        seen.insert(obj);
    });
    CHECK(walked == count);
    CHECK(seen.size() == count);
    CHECK(lru.Size() == count);
}

struct Attempt {
    bool within_budget;
    VmaMemoryUsage usage;
};

std::vector<Attempt> AllocateWith(int successful_attempt) {
    std::vector<Attempt> attempts;
    const vk::ImageCreateInfo info{.extent = {2560, 1440, 1}};
    const VkResult result = AllocateImageWithFallback(info, [&](const VmaAllocationCreateInfo& alloc) {
        attempts.push_back({(alloc.flags & VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT) != 0, alloc.usage});
        return int(attempts.size()) == successful_attempt ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
    });
    CHECK((result == VK_SUCCESS) == (successful_attempt <= 3));
    return attempts;
}

// ALN-XXJJ7R: the presenter's frame images ended the game on the first budget refusal.
void FrameImagesFallBackLikeOtherImages() {
    const auto first = AllocateWith(1);
    CHECK(first.size() == 1 && first[0].within_budget && first[0].usage == VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE);
    const auto over_budget = AllocateWith(2);
    CHECK(over_budget.size() == 2 && !over_budget[1].within_budget &&
          over_budget[1].usage == VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE);
    const auto system = AllocateWith(3);
    CHECK(system.size() == 3 && system[2].usage == VMA_MEMORY_USAGE_AUTO_PREFER_HOST);
    CHECK(AllocateWith(4).size() == 3);
}

// ALN-XXJJ7R: a suboptimal acquire hands out an image and signals its semaphore; recreating the swapchain
// before presenting it destroyed a semaphore with a pending signal and reused it on the next acquire.
void SuboptimalImagesArePresented() {
    CHECK(Vulkan::AcquireHandsOutImage(vk::Result::eSuccess));
    CHECK(Vulkan::AcquireHandsOutImage(vk::Result::eSuboptimalKHR));
    CHECK(!Vulkan::AcquireHandsOutImage(vk::Result::eErrorOutOfDateKHR));
    CHECK(!Vulkan::AcquireHandsOutImage(vk::Result::eErrorSurfaceLostKHR));
    CHECK(!Vulkan::AcquireHandsOutImage(vk::Result::eErrorDeviceLost));
    CHECK(!Vulkan::AcquireHandsOutImage(vk::Result::eTimeout));
}

// Samplers as the texture cache keeps them: each draw that binds one stamps it with the draw tick being recorded;
// the collector may only destroy one whose last draw the GPU has finished.
// `landed` is the tick the draw was really recorded into: a submit between the stamp and the descriptor write moves
// it past `last_use`. With `retire`, an evicted sampler is destroyed once the GPU reaches the tick open at eviction
// (TextureCache's DeferOperation); without it, at eviction.
struct SamplerCache {
    Lru lru;
    std::vector<u64> last_use;
    std::vector<u64> landed;
    std::vector<size_t> lru_ids;
    std::vector<bool> alive;
    std::vector<std::pair<u32, u64>> retired;
    bool retire = false;
    u64 open_tick = 0;
    u64 live = 0;
    u64 gpu_done = 0;
    size_t destroyed = 0;
    size_t destroyed_in_flight = 0;

    u32 Create(u64 draw_tick, u64 gc_tick) {
        const u32 id = static_cast<u32>(last_use.size());
        last_use.push_back(draw_tick);
        landed.push_back(draw_tick);
        lru_ids.push_back(lru.Insert(id, gc_tick));
        alive.push_back(true);
        ++live;
        return id;
    }

    void Use(u32 id, u64 draw_tick, u64 gc_tick) {
        last_use[id] = draw_tick;
        landed[id] = draw_tick;
        lru.Touch(lru_ids[id], gc_tick);
    }

    void Destroy(u32 id) {
        ++destroyed;
        destroyed_in_flight += landed[id] > gpu_done;
    }

    void Collect(u64 gc_tick, const GcLimits& limits) {
        CollectUnused(
            lru, gc_tick, limits, [this] { return live; },
            [this](u32 id) { return gpu_done >= last_use[id] ? GcCandidate::Free : GcCandidate::Pinned; },
            [this](u32 id, bool) {
                alive[id] = false;
                lru.Free(lru_ids[id]);
                --live;
                if (retire) {
                    retired.emplace_back(id, open_tick);
                } else {
                    Destroy(id);
                }
            });
    }

    void PopRetired() {
        std::erase_if(retired, [this](const std::pair<u32, u64>& entry) {
            if (gpu_done < entry.second) {
                return false;
            }
            Destroy(entry.first);
            return true;
        });
    }
};

// ALN-GKAQG9: samplers used to be destroyed on LRU age alone, while a recorded draw could still use them.
void SamplersOutliveTheirDraws() {
    SamplerCache cache;
    const GcLimits limits{.pressure = 5, .critical = 8};
    const u32 in_flight = cache.Create(100, 0);
    for (int i = 0; i < 9; ++i) {
        cache.Create(50, 0);
    }
    cache.gpu_done = 99;
    cache.Collect(1000, limits);
    CHECK(cache.alive[in_flight]);
    CHECK(cache.destroyed_in_flight == 0);
    cache.gpu_done = 100;
    cache.Collect(2000, limits);
    CHECK(!cache.alive[in_flight]);
}

void SamplerStressStaysBoundedAndSafe() {
    SamplerCache cache;
    const GcLimits limits{.pressure = 3500, .critical = 3750};
    constexpr u64 trigger = 3000;
    std::mt19937 random{3};
    std::vector<u32> hot;
    for (int i = 0; i < 64; ++i) {
        hot.push_back(cache.Create(1, 0));
    }
    u64 worst = 0;
    for (u64 gc_tick = 1; gc_tick <= 6000; ++gc_tick) {
        const u64 draw_tick = gc_tick * 3;
        for (u32 id : hot) {
            cache.Use(id, draw_tick, gc_tick);
        }
        for (int i = 0; i < 8; ++i) {
            cache.Create(draw_tick - random() % 3, gc_tick);
        }
        cache.gpu_done = draw_tick - 4;
        if (cache.live >= trigger) {
            cache.Collect(gc_tick, limits);
        }
        worst = std::max(worst, cache.live);
    }
    std::printf("  samplers: %zu created, %llu live at most, %zu destroyed while in use\n", cache.last_use.size(),
                (unsigned long long)worst, cache.destroyed_in_flight);
    CHECK(cache.destroyed_in_flight == 0);
    CHECK(worst < 4000);
    for (u32 id : hot) {
        CHECK(cache.alive[id]);
    }
}

// GetSampler stamps tick 10; resolving the vertex buffers submits tick 10 before the descriptors are written, so the
// draw runs in tick 11. Destroying at eviction once tick 10 is done frees a sampler tick 11 still reads.
void SamplerRetirementCoversDrawsAfterASubmit() {
    for (const bool retire : {false, true}) {
        SamplerCache cache;
        cache.retire = retire;
        const GcLimits limits{.pressure = 5, .critical = 8};
        const u32 late = cache.Create(10, 0);
        cache.landed[late] = 11;
        for (int i = 0; i < 9; ++i) {
            cache.Create(5, 0);
        }
        cache.open_tick = 12;
        cache.gpu_done = 10;
        cache.Collect(1000, limits);
        cache.PopRetired();
        CHECK(!cache.alive[late]);
        CHECK(cache.destroyed_in_flight == (retire ? 0u : 1u));
        cache.gpu_done = 11;
        cache.PopRetired();
        CHECK(cache.destroyed_in_flight == (retire ? 0u : 1u));
        CHECK(retire == !cache.retired.empty());
        cache.gpu_done = 12;
        cache.PopRetired();
        CHECK(cache.retired.empty());
        CHECK(cache.destroyed == cache.last_use.size() - cache.live);
    }
}

// Every evicted sampler is destroyed once and only after its retirement tick, also under a lagging GPU; nothing
// retired is destroyed early or twice, and a GPU that stops progressing (a lost device) destroys nothing more.
void SamplerRetirementStressAndStall() {
    SamplerCache cache;
    cache.retire = true;
    const GcLimits limits{.pressure = 3500, .critical = 3750};
    std::mt19937 random{11};
    std::set<u32> destroyed_ids;
    u64 tick = 3;
    for (u64 gc_tick = 1; gc_tick <= 4000; ++gc_tick) {
        for (int i = 0; i < 8; ++i) {
            const u32 id = cache.Create(tick, gc_tick);
            cache.landed[id] = tick + random() % 2;
        }
        tick += 2;
        cache.open_tick = tick;
        cache.gpu_done = tick - 6;
        if (cache.live >= 3000) {
            cache.Collect(gc_tick, limits);
        }
        cache.PopRetired();
    }
    CHECK(cache.destroyed_in_flight == 0);
    CHECK(cache.destroyed > 0);
    const size_t before_stall = cache.destroyed;
    const size_t pending = cache.retired.size();
    CHECK(pending > 0);
    for (int i = 0; i < 50; ++i) {
        cache.PopRetired();
    }
    CHECK(cache.destroyed == before_stall && cache.retired.size() == pending);
    cache.gpu_done = tick;
    cache.PopRetired();
    CHECK(cache.retired.empty());
    CHECK(cache.destroyed == cache.last_use.size() - cache.live);
    CHECK(cache.destroyed_in_flight == 0);
}

std::string ReadSource(const char* relative) {
    std::ifstream file{std::string{ALN_SOURCE_DIR "/"} + relative, std::ios::binary};
    std::stringstream text;
    text << file.rdbuf();
    std::string result = text.str();
    std::erase(result, '\r');
    return result;
}

// The production collector hands the evicted sampler to the scheduler's deferred operations, never destroys it in
// place, and still pins a sampler whose stamped tick is unfinished.
void SamplerEvictionRetiresThroughTheScheduler() {
    const std::string cache = ReadSource("gpu/shadps4/video_core/texture_cache/texture_cache.cpp");
    const size_t begin = cache.find("void TextureCache::GarbageCollectSamplers() {");
    const size_t end = cache.find("\n}\n", begin);
    CHECK(begin != std::string::npos && end != std::string::npos);
    const std::string body = cache.substr(begin, end - begin);
    const size_t deferred = body.find("scheduler.DeferOperation([retired = std::move(it.value())] {});");
    const size_t erased = body.find("samplers.erase(it);");
    CHECK(deferred != std::string::npos && erased != std::string::npos && deferred < erased);
    CHECK(body.find("samplers.erase(hash)") == std::string::npos);
    CHECK(body.find("scheduler.IsFree(samplers.at(hash).last_use_tick)") != std::string::npos);
    CHECK(cache.find("it.value().last_use_tick = scheduler.CurrentTick();") != std::string::npos);
}

// Image allocation: only a full device memory moves to the next attempt; no attempt adds a memory requirement.
void ImageFallbackKeepsItsRequirements() {
    const vk::ImageCreateInfo info{.extent = {1920, 1080, 1}};
    for (const VkResult final_result : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_FORMAT_NOT_SUPPORTED, VK_SUCCESS}) {
        int calls = 0;
        const VkResult result = AllocateImageWithFallback(info, [&](const VmaAllocationCreateInfo&) {
            ++calls;
            return final_result;
        });
        CHECK(result == final_result && calls == 1);
    }
    std::vector<VmaAllocationCreateInfo> attempts;
    const VkResult exhausted = AllocateImageWithFallback(info, [&](const VmaAllocationCreateInfo& alloc) {
        attempts.push_back(alloc);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    });
    CHECK(exhausted == VK_ERROR_OUT_OF_DEVICE_MEMORY && attempts.size() == 3);
    for (const auto& alloc : attempts) {
        CHECK(alloc.requiredFlags == 0 && alloc.memoryTypeBits == 0 && alloc.pool == VK_NULL_HANDLE);
    }
}

// Buffer allocation (two instances, Linux low VRAM): a budget refusal is retried once over the budget with every
// other flag, usage and preference kept; a second refusal, a host memory failure or any other error is final.
void BufferFallbackRetriesOnlyBudgetRefusals() {
    constexpr VmaAllocationCreateFlags budget = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
    constexpr VmaAllocationCreateFlags kept =
        VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
        VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    struct Run {
        VkResult result;
        std::vector<VmaAllocationCreateInfo> attempts;
        VmaAllocationCreateInfo last;
    };
    const auto run = [](VmaAllocationCreateFlags flags, std::vector<VkResult> results) {
        Run out{};
        out.last = VmaAllocationCreateInfo{.flags = flags,
                                           .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
                                           .preferredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT};
        out.result = AllocateBufferWithFallback(out.last, [&](const VmaAllocationCreateInfo& alloc) {
            out.attempts.push_back(alloc);
            return results[std::min(out.attempts.size(), results.size()) - 1];
        });
        return out;
    };

    const Run normal = run(budget | kept, {VK_SUCCESS});
    CHECK(normal.result == VK_SUCCESS && normal.attempts.size() == 1 && (normal.last.flags & budget));

    const Run over = run(budget | kept, {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_SUCCESS});
    CHECK(over.result == VK_SUCCESS && over.attempts.size() == 2);
    CHECK(!(over.attempts[1].flags & budget) && (over.attempts[1].flags & kept) == kept);
    CHECK(over.attempts[1].usage == VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE);
    CHECK(over.attempts[1].preferredFlags == VK_MEMORY_PROPERTY_HOST_COHERENT_BIT &&
          over.attempts[1].requiredFlags == 0);
    CHECK(!(over.last.flags & budget));

    const Run full = run(budget, {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_SUCCESS});
    CHECK(full.result == VK_ERROR_OUT_OF_DEVICE_MEMORY && full.attempts.size() == 2);

    for (const VkResult other : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_FEATURE_NOT_PRESENT}) {
        const Run failed = run(budget, {other, VK_SUCCESS});
        CHECK(failed.result == other && failed.attempts.size() == 1 && (failed.last.flags & budget));
    }

    const Run unbudgeted = run(0, {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_SUCCESS});
    CHECK(unbudgeted.result == VK_ERROR_OUT_OF_DEVICE_MEMORY && unbudgeted.attempts.size() == 1);
}

// ALN-7E2Z9T: the eviction decisions are unchanged (only a clean GPU-written image is downloadable, tiled ones stay),
// and each evicted image says what its next use rebuilds it from.
void EvictionVerdictsKeepTheCacheRule() {
    constexpr ImageFlagBits bits[] = {ImageFlagBits::GpuModified, ImageFlagBits::CpuDirty,
                                      ImageFlagBits::MaybeCpuDirty, ImageFlagBits::GpuDirty};
    for (u32 mask = 0; mask < 32; ++mask) {
        ImageFlagBits flags = ImageFlagBits::Registered;
        for (u32 bit = 0; bit < 4; ++bit) {
            if (mask & (1u << bit)) flags |= bits[bit];
        }
        const bool tiled = mask & 16;
        const GcVerdict verdict = ClassifyForEviction(EvictionState(flags, tiled));
        const bool gpu_written = True(flags & ImageFlagBits::GpuModified);
        const bool clean = False(flags & ImageFlagBits::Dirty);
        const GcCandidate expected = !(gpu_written && clean) ? GcCandidate::Free
                                     : tiled                 ? GcCandidate::Pinned
                                                             : GcCandidate::WriteBackThenFree;
        CHECK(verdict.candidate == expected);
        const EvictedContent content =
            !gpu_written                                  ? EvictedContent::GuestMemory
            : True(flags & ImageFlagBits::GpuDirty)       ? EvictedContent::GpuBuffers
            : True(flags & ImageFlagBits::CpuDirty)       ? EvictedContent::CpuOverwritten
            : True(flags & ImageFlagBits::MaybeCpuDirty)  ? EvictedContent::GpuOnlyDropped
            : tiled                                       ? EvictedContent::GpuOnlyDropped
                                                          : EvictedContent::WrittenBack;
        CHECK(verdict.content == content);
    }

    // A tiled render target the GPU drew stays under critical pressure; the same target after a neighbour's
    // CPU write on its page goes, and is counted as dropped GPU content.
    struct Entry {
        ImageFlagBits flags;
        bool tiled;
        bool alive = true;
        size_t lru_id = 0;
    };
    std::vector<Entry> entries = {
        {ImageFlagBits::GpuModified, true},
        {ImageFlagBits::GpuModified | ImageFlagBits::MaybeCpuDirty, true},
        {ImageFlagBits::Empty, true},
        {ImageFlagBits::GpuModified | ImageFlagBits::GpuDirty, true},
        {ImageFlagBits::GpuModified, false},
    };
    Lru lru;
    for (u32 id = 0; id < entries.size(); ++id) entries[id].lru_id = lru.Insert(id, 0);
    u64 usage = 1000;
    std::array<u64, NumEvictedContents> evicted{};
    std::vector<bool> written_back(entries.size());
    const auto verdict = [&](u32 id) { return ClassifyForEviction(EvictionState(entries[id].flags, entries[id].tiled)); };
    CollectUnused(
        lru, 100, {.pressure = 10, .critical = 20}, [&] { return usage; }, [&](u32 id) { return verdict(id).candidate; },
        [&](u32 id, bool write_back) {
            ++evicted[size_t(verdict(id).content)];
            written_back[id] = write_back;
            entries[id].alive = false;
            lru.Free(entries[id].lru_id);
        });
    CHECK(entries[0].alive);
    CHECK(!entries[1].alive && !entries[2].alive && !entries[3].alive && !entries[4].alive);
    CHECK(written_back[4] && !written_back[1] && !written_back[2] && !written_back[3]);
    CHECK(evicted[size_t(EvictedContent::GpuOnlyDropped)] == 1);
    CHECK(evicted[size_t(EvictedContent::GuestMemory)] == 1);
    CHECK(evicted[size_t(EvictedContent::GpuBuffers)] == 1);
    CHECK(evicted[size_t(EvictedContent::WrittenBack)] == 1);
}

// ALN-7E2Z9T: images created again for the same memory, size and format among the last 256 evicted.
void EvictionHistoryFindsRecreatedImages() {
    EvictionHistory history;
    const EvictedImage snow{0x10000000, 4 << 20, 37};
    history.Evicted(snow);
    history.Evicted({0x20000000, 1 << 20, 37});
    CHECK(!history.Recreated({snow.address, snow.size, 97}));
    CHECK(!history.Recreated({snow.address, snow.size / 2, 37}));
    CHECK(!history.Recreated({0x30000000, snow.size, 37}));
    CHECK(history.Recreated(snow));
    CHECK(!history.Recreated(snow));
    history.Evicted(snow);
    for (u64 i = 0; i < EvictionHistory::Capacity; ++i) history.Evicted({0x40000000 + (i << 20), 1 << 20, 37});
    CHECK(!history.Recreated(snow));
    CHECK(history.Recreated({0x40000000 + ((EvictionHistory::Capacity - 1) << 20), 1 << 20, 37}));
}

// ALN-7E2Z9T: the report's 1035 s of pressure (5128 evictions, at most 357 at once) leaves most of the 64 KiB log
// tail a bug report keeps for the startup lines, and every eviction is still counted.
void PressureSummaryFitsTheBugReportLog() {
    constexpr u64 MiB = 1ull << 20;
    const GcLimits limits{.pressure = 2633 * MiB, .critical = 5267 * MiB};
    const GcCacheSize cache{.device_image_bytes = 900 * MiB, .images = 812, .image_bytes = 1500 * MiB,
                            .awaiting_release_bytes = 0};
    const auto format_name = [](u32 format) { return "Format" + std::to_string(format); };
    GcReport report;
    GcReport::Clock::time_point now{};
    CHECK(!report.Due(now));

    constexpr u64 seconds = 207 * 5, passes_per_second = 120;
    constexpr u64 passes = seconds * passes_per_second;
    std::mt19937_64 random{0x7E2D9};
    u64 evicted_total = 0, scattered = 0, largest = 0, usage_min = ~0ull, lines = 0, bytes = 0;
    u64 line_evictions = 0, first_line_pass = ~0ull;
    std::string last_line;
    for (u64 pass = 0; pass < passes; ++pass) {
        now += std::chrono::microseconds(1000000 / passes_per_second);
        const u64 usage = (2681 + random() % (3040 - 2681 + 1)) * MiB;
        u64 evicted = 0;
        if (pass == passes / 2) {
            evicted = 357;
        } else if (random() % 30 == 0) {
            evicted = std::min<u64>(random() % 6, 5128 - 357 - scattered);
            scattered += evicted;
        }
        evicted_total += evicted;
        largest = std::max(largest, evicted);
        usage_min = std::min(usage_min, usage);
        report.Pass(usage, evicted, 0);
        for (u64 i = 0; i < evicted; ++i) report.Evicted(EvictedContent::GuestMemory);
        if (report.Due(now)) {
            if (first_line_pass == ~0ull) first_line_pass = pass;
            last_line = report.Take(now, limits, cache, format_name);
            ++lines;
            bytes += last_line.size() + 1;
            unsigned long long count = 0;
            if (const auto at = last_line.find("); "); at != std::string::npos &&
                std::sscanf(last_line.c_str() + at + 3, "%llu evicted", &count) == 1) {
                line_evictions += count;
            }
            CHECK(last_line.size() + 1 < 2048);
        }
    }
    std::printf("  ALN-7E2Z9T: %llu s of pressure, %llu evictions: %llu lines, %llu bytes (%.1f%% of the 64 KiB tail)\n",
                (unsigned long long)seconds, (unsigned long long)evicted_total, (unsigned long long)lines,
                (unsigned long long)bytes, bytes * 100.0 / (64 * 1024));
    CHECK(first_line_pass == 0);
    CHECK(lines <= seconds / 60 + 2);
    CHECK(bytes * 6 < 64 * 1024);
    CHECK(largest == 357);
    CHECK(last_line.find("of 2633 MiB (critical 5267)") != std::string::npos);

    // Whatever the last line left is in the next one: no eviction is lost between lines.
    now += GcReport::Period;
    report.Pass(usage_min, 0, 0);
    if (report.Due(now)) {
        const std::string tail = report.Take(now, limits, cache, format_name);
        unsigned long long count = 0;
        if (const auto at = tail.find("); "); at != std::string::npos &&
            std::sscanf(tail.c_str() + at + 3, "%llu evicted", &count) == 1) {
            line_evictions += count;
        }
    }
    CHECK(line_evictions == evicted_total);
    CHECK(evicted_total == 5128);
}

// ALN-7E2Z9T: a summary line names exactly what it counted, starts again after it, and prints nothing without
// pressure.
void PressureSummaryLineIsExact() {
    constexpr u64 MiB = 1ull << 20;
    const GcLimits limits{.pressure = 2633 * MiB, .critical = 5267 * MiB};
    const GcCacheSize cache{.device_image_bytes = 901 * MiB, .images = 640, .image_bytes = 1210 * MiB,
                            .awaiting_release_bytes = 3 * MiB};
    const auto format_name = [](u32 format) { return format == 97 ? std::string("R16G16B16A16Sfloat") : std::string("?"); };
    GcReport report;
    GcReport::Clock::time_point now{};
    report.Pass(2681 * MiB, 3, 0);
    report.Pass(3040 * MiB, 357, 1);
    for (int i = 0; i < 300; ++i) report.Evicted(EvictedContent::GuestMemory);
    for (int i = 0; i < 50; ++i) report.Evicted(EvictedContent::GpuBuffers);
    for (int i = 0; i < 7; ++i) report.Evicted(EvictedContent::CpuOverwritten);
    report.Evicted(EvictedContent::GpuOnlyDropped);
    report.Evicted(EvictedContent::GpuOnlyDropped);
    report.Evicted(EvictedContent::WrittenBack);
    report.Dropped({0x2001000, 64, 32, 97, true, false, false, true});
    report.Recreated(4 * MiB);
    report.Recreated(2 * MiB);
    report.Expanded(16 * MiB);
    CHECK(report.Due(now));
    const std::string line = report.Take(now, limits, cache, format_name);
    std::printf("  %s\n", line.c_str());
    CHECK(line ==
          "Texture cache: pressure 2681-3040 of 2633 MiB (critical 5267), device images 901 MiB, cache 640 images "
          "1210 MiB (3 MiB awaiting release); 360 evicted in 2 passes (most 357), 1 written back; evicted content: "
          "guest 300, GPU buffers 50, CPU overwritten 7, GPU-only dropped 2; 2 re-created (6 MiB), 1 expansions "
          "(16 MiB); last GPU-only dropped 0x2001000 64x32 R16G16B16A16Sfloat target tiled");
    CHECK(!report.Due(now + GcReport::Period * 10));
    report.Pass(2700 * MiB, 0, 0);
    CHECK(!report.Due(now + GcReport::Period - std::chrono::seconds(1)));
    CHECK(report.Due(now + GcReport::Period));
    const std::string next = report.Take(now + GcReport::Period, limits, cache, format_name);
    CHECK(next.find("pressure 2700-2700") != std::string::npos);
    CHECK(next.find("0 evicted in 1 passes") != std::string::npos);
    CHECK(next.find("dropped 0;") != std::string::npos);
    CHECK(next.find("last GPU-only dropped") == std::string::npos);

    GcReport extreme;
    extreme.Pass(~0ull, ~size_t{0}, ~size_t{0});
    extreme.Dropped({~0ull, ~0u, ~0u, 0, true, true, true, false});
    const std::string longest = extreme.Take(now, {~0ull, ~0ull}, {~0ull, ~0ull, ~0ull, ~0ull},
                                             [](u32) { return std::string(200, 'F'); });
    CHECK(longest.size() + 1 < 2048);

    const GcCacheSize with_budget{.device_image_bytes = 901 * MiB, .images = 640, .image_bytes = 1210 * MiB,
                                  .awaiting_release_bytes = 3 * MiB, .budget_bytes = 4389 * MiB};
    report.Pass(2700 * MiB, 1, 0);
    const std::string budgeted = report.Take(now, limits, with_budget, format_name);
    CHECK(budgeted.find("0 expansions (0 MiB); budget now 4389 MiB") != std::string::npos);
}

constexpr u64 kMiB = 1ull << 20;

// The heap budgets of the two Issue #14 machines (RTX 3060 Laptop, 6 GB): the device budget D is the startup
// budget less min(B/8, 1 GiB), as Instance computes it for a discrete GPU.
constexpr s64 DiscreteGcBudget(u64 heap_budget) {
    return s64(heap_budget - std::min<u64>(heap_budget / 8, 1ull << 30));
}

// ALN-ISSUE14: the production thresholds per device budget. Below 8 GiB pressure and critical are 40 % and 80 % of
// D (both logs: 1536/3072 and 1829/3658 MiB), above it they keep 4.8 and 1.6 GiB vacant, and pressure never passes
// critical or the 1 GiB spacing below the budget.
void GcThresholdsPerDeviceBudget() {
    const GcMemoryThresholds linux_log = ComputeGcThresholds(3840 * s64(kMiB));
    CHECK(linux_log.pressure / kMiB == 1536 && linux_log.critical / kMiB == 3072 && linux_log.trigger == 0);
    const GcMemoryThresholds windows_log = ComputeGcThresholds(DiscreteGcBudget(5226 * kMiB));
    CHECK(windows_log.pressure / kMiB == 1829 && windows_log.critical / kMiB == 3658);
    CHECK(DiscreteGcBudget(4389 * kMiB) / s64(kMiB) == 3840);

    for (const u64 gib : {2ull, 4ull, 6ull, 8ull, 12ull}) {
        const s64 d = DiscreteGcBudget(gib << 30);
        const GcMemoryThresholds t = ComputeGcThresholds(d);
        std::printf("  ALN-ISSUE14: %llu GiB heap -> D %lld MiB: trigger %llu, pressure %llu, critical %llu, "
                    "ceiling %llu MiB\n",
                    (unsigned long long)gib, (long long)(d / s64(kMiB)), (unsigned long long)(t.trigger / kMiB),
                    (unsigned long long)(t.pressure / kMiB), (unsigned long long)(t.critical / kMiB),
                    (unsigned long long)(t.pressure_ceiling / kMiB));
        CHECK(t.pressure <= t.critical);
        CHECK(t.pressure >= u64(GcDefaultPressure) && t.critical >= u64(GcDefaultCritical));
        if (d < GcTargetThreshold) {
            CHECK(t.trigger == 0);
        } else {
            CHECK(t.trigger == u64((d - GcTargetThreshold) / 2));
            CHECK(t.pressure == u64(d) - 48 * (8ull << 30) / 80);
        }
    }
    for (s64 d = 1 << 30; d <= (s64(24) << 30); d += 37 * s64(kMiB)) {
        const GcMemoryThresholds t = ComputeGcThresholds(d);
        CHECK(t.pressure <= t.critical);
        CHECK(t.pressure_ceiling == u64(d) - (1ull << 30));
    }
}

// ALN-ISSUE14: the logs' driver usage holds 1625 (Windows) and 1753 MiB (Linux) besides device images. On Linux that
// alone is over the 1536 MiB pressure mark: an empty cache would still be pressured, so every pass evicted whatever
// had aged. The mark moves up by what eviction cannot free, within the spacing and the critical mark.
void PressureMarkAccountsForFixedUsage() {
    const GcMemoryThresholds linux_log = ComputeGcThresholds(3840 * s64(kMiB));
    CHECK(1753 * kMiB >= linux_log.pressure);
    const u64 linux_mark = GcPressureWithFixedUsage(linux_log, 1753 * kMiB);
    CHECK(linux_mark == 2816 * kMiB);
    CHECK(linux_mark > 1753 * kMiB && linux_mark < linux_log.critical);

    const GcMemoryThresholds windows_log = ComputeGcThresholds(DiscreteGcBudget(5226 * kMiB));
    const u64 windows_mark = GcPressureWithFixedUsage(windows_log, 1625 * kMiB);
    CHECK(windows_mark == windows_log.pressure + 1625 * kMiB);
    CHECK(windows_mark < windows_log.pressure_ceiling && windows_mark < windows_log.critical);

    for (const u64 gib : {2ull, 4ull, 6ull, 8ull, 12ull}) {
        const GcMemoryThresholds t = ComputeGcThresholds(DiscreteGcBudget(gib << 30));
        CHECK(GcPressureWithFixedUsage(t, 0) == t.pressure);
        u64 previous = t.pressure;
        for (u64 fixed = 0; fixed <= (16ull << 30); fixed += 97 * kMiB) {
            const u64 mark = GcPressureWithFixedUsage(t, fixed);
            CHECK(mark >= previous);
            CHECK(mark >= t.pressure && mark <= t.critical);
            CHECK(mark <= std::max(t.pressure, t.pressure_ceiling));
            previous = mark;
        }
        CHECK(GcPressureWithFixedUsage(t, ~0ull) == std::max(t.pressure, std::min(t.pressure_ceiling, t.critical)));
    }
}

struct ChurnRun {
    size_t evictions = 0, recreated = 0, pressured_passes = 0, critical_passes = 0, over_budget_passes = 0;
    u64 peak_total = 0;
};

// A cache beside `fixed` bytes of buffers: `reused` images each used again every 90-150 GC ticks (between the
// pressured and the idle minimum age), plus streamed images used for 30-600 ticks. An evicted reused image is
// created again at its next use. `raise` applies GcPressureWithFixedUsage as GarbageCollectImages does.
ChurnRun RunCacheBesideFixedUsage(const GcMemoryThresholds& t, u64 fixed, bool raise, size_t reused,
                                  u64 stream_every, u64 ticks, u64 seed, u64 live_budget = 0,
                                  bool clamp = true) {
    ImageCache cache;
    std::mt19937_64 random{seed};
    struct Reuse {
        u32 id;
        u64 bytes, period, next;
    };
    std::vector<Reuse> working_set;
    std::vector<u64> used_until;
    // Past the start, where the minimum age is clamped to the tick.
    constexpr u64 start = 2 * GcMinimumAge(false, false);
    for (size_t i = 0; i < reused; ++i) {
        const u64 bytes = 2 * kMiB + (random() % 4) * kMiB;
        working_set.push_back({cache.Add(bytes, false, start), bytes, 90 + random() % 61, start + 1 + random() % 90});
        used_until.push_back(0);
    }
    ChurnRun run;
    for (u64 tick = start + 1; tick <= start + ticks; ++tick) {
        for (Reuse& image : working_set) {
            if (tick < image.next) {
                continue;
            }
            image.next = tick + image.period;
            if (!cache.images[image.id].alive) {
                image.id = cache.Add(image.bytes, false, tick);
                used_until.push_back(0);
                ++run.recreated;
            } else {
                cache.lru.Touch(cache.images[image.id].lru_id, tick);
            }
        }
        if (stream_every != 0 && tick % stream_every == 0) {
            cache.Add(kMiB + (random() % 2048) * 1024, false, tick);
            used_until.push_back(tick + 30 + random() % 570);
        }
        for (u32 id = 0; id < cache.images.size(); ++id) {
            if (cache.images[id].alive && used_until[id] >= tick && (random() & 7) == 0) {
                cache.lru.Touch(cache.images[id].lru_id, tick);
            }
        }
        const u64 total = fixed + cache.usage;
        const u64 pressure = raise ? GcPressureWithFixedUsage(t, total - cache.usage) : t.pressure;
        const GcLimits limits = GcLimitsWithinBudget({pressure, t.critical}, clamp ? live_budget : 0);
        run.pressured_passes += total >= limits.pressure;
        run.critical_passes += total >= limits.critical;
        const auto offset = [&](u64 mark) { return mark > fixed ? mark - fixed : 0; };
        run.evictions += cache.Collect(tick, {offset(limits.pressure), offset(limits.critical)}).evicted;
        run.peak_total = std::max(run.peak_total, fixed + cache.usage);
        run.over_budget_passes += live_budget != 0 && fixed + cache.usage > live_budget;
    }
    return run;
}

// ALN-ISSUE14: the Windows log's machine (1625 MiB fixed, about 1.2 GiB of images, 1.9 GiB under its startup budget).
// Upstream's mark kept every pass pressured, so the images used every 90-150 ticks were evicted and created again
// each cycle; with the fixed usage accounted for none is.
void FixedUsageNoLongerChurnsTheWorkingSet() {
    const u64 heap_budget = 5226 * kMiB;
    const GcMemoryThresholds t = ComputeGcThresholds(DiscreteGcBudget(heap_budget));
    const ChurnRun before = RunCacheBesideFixedUsage(t, 1625 * kMiB, false, 300, 0, 6000, 0x14);
    const ChurnRun after = RunCacheBesideFixedUsage(t, 1625 * kMiB, true, 300, 0, 6000, 0x14);
    std::printf("  ALN-ISSUE14 working set: upstream mark %zu evictions, %zu re-created, %zu/6000 pressured; "
                "fixed usage counted %zu evictions, %zu re-created, %zu pressured; peak %llu MiB of %llu\n",
                before.evictions, before.recreated, before.pressured_passes, after.evictions, after.recreated,
                after.pressured_passes, (unsigned long long)(after.peak_total / kMiB),
                (unsigned long long)(heap_budget / kMiB));
    CHECK(before.pressured_passes == 6000);
    CHECK(before.recreated > 1000);
    CHECK(after.recreated == 0 && after.evictions == 0 && after.pressured_passes == 0);
    CHECK(after.peak_total < t.critical);
}

// ALN-ISSUE14: the Linux log's machine (D 3840 MiB, 1753 MiB fixed) with streaming. The raised mark stops at the
// spacing below the budget, critical is unchanged, and the cache keeps the total under the startup budget as before.
void RaisedMarkKeepsTheBudgetUnderStreaming() {
    const u64 heap_budget = 4389 * kMiB;
    const GcMemoryThresholds t = ComputeGcThresholds(DiscreteGcBudget(heap_budget));
    const ChurnRun before = RunCacheBesideFixedUsage(t, 1753 * kMiB, false, 300, 1, 6000, 0x9);
    const ChurnRun after = RunCacheBesideFixedUsage(t, 1753 * kMiB, true, 300, 1, 6000, 0x9);
    std::printf("  ALN-ISSUE14 streaming: upstream mark peak %llu MiB, %zu re-created; fixed usage counted peak "
                "%llu MiB, %zu re-created, %zu critical passes; budget %llu MiB, critical %llu\n",
                (unsigned long long)(before.peak_total / kMiB), before.recreated,
                (unsigned long long)(after.peak_total / kMiB), after.recreated, after.critical_passes,
                (unsigned long long)(heap_budget / kMiB), (unsigned long long)(t.critical / kMiB));
    CHECK(after.peak_total < heap_budget);
    CHECK(after.peak_total < t.critical + 64 * kMiB);
    CHECK(after.recreated <= before.recreated);
    CHECK(after.evictions > 0);

    // Fixed usage at the spacing: the mark is the spacing, so the cache is pressured as soon as it holds anything.
    const ChurnRun tight = RunCacheBesideFixedUsage(t, t.pressure_ceiling, true, 100, 2, 3000, 0x2);
    CHECK(tight.pressured_passes == 3000);
    CHECK(tight.evictions > 0);
}

// A fault as the loader's handler passes it on: the context of a read at `rip`.
struct FaultContext {
#ifdef _WIN32
    CONTEXT context{};
    EXCEPTION_RECORD record{};
    EXCEPTION_POINTERS pointers{&record, &context};
    explicit FaultContext(const void* rip) {
        context.Rip = reinterpret_cast<DWORD64>(rip);
    }
    void* Get() {
        return &pointers;
    }
#else
    ucontext_t context{};
    explicit FaultContext(const void* rip) {
        context.uc_mcontext.gregs[REG_RIP] = reinterpret_cast<greg_t>(rip);
    }
    void* Get() {
        return &context;
    }
#endif
};

// ALN-ISSUE14: a warm shader cache restores SRT walkers with RegisterWalkerCode before any is compiled. Only a
// compiled walker registered the fault handler and started its range, so a read fault in a restored walker reached
// the fatal handler where a cold run's identical walker was patched to read zero.
void RestoredSrtWalkersAreFaultHandled() {
    const u8 walker[] = {0x48, 0x8B, 0x7F, 0x10, 0x45, 0x8B, 0x57, 0x08, 0xC3}; // mov rdi,[rdi+16]; mov r10d,[rdi+8]
    const auto restored = reinterpret_cast<u8*>(Shader::RegisterWalkerCode(walker, sizeof(walker)));
    auto* signals = Core::Signals::Instance();
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION code{};
    CHECK(VirtualQuery(restored, &code, sizeof(code)) && code.Protect == PAGE_EXECUTE_READ);
#endif

    FaultContext first{restored};
    CHECK(signals->DispatchAccessViolation(first.Get(), reinterpret_cast<void*>(0x10)));
    CHECK(restored[0] == 0x48 && restored[1] == 0x31 && restored[2] == 0xFF && restored[3] == 0x90);
    FaultContext second{restored + 4};
    CHECK(signals->DispatchAccessViolation(second.Get(), reinterpret_cast<void*>(0x8)));
    CHECK(restored[4] == 0x45 && restored[5] == 0x31 && restored[6] == 0xD2 && restored[7] == 0x90);
    CHECK(restored[8] == 0xC3);
#ifdef _WIN32
    CHECK(VirtualQuery(restored, &code, sizeof(code)) && code.Protect == PAGE_EXECUTE_READ);
#endif

    const u8 outside[] = {0x48, 0x8B, 0x7F, 0x10};
    FaultContext elsewhere{outside};
    CHECK(!signals->DispatchAccessViolation(elsewhere.Get(), reinterpret_cast<void*>(0x10)));

    const auto later = reinterpret_cast<u8*>(Shader::RegisterWalkerCode(walker, sizeof(walker)));
    CHECK(later > restored);
    FaultContext third{later};
    CHECK(signals->DispatchAccessViolation(third.Get(), reinterpret_cast<void*>(0x10)));
}

} // namespace

// Memory-pressure warnings: the first 16 in full, then every 512th with its count; each fallback site that can repeat for
// every allocation goes through it, and the GPU trace record and the fatal line stay unthrottled.
void MemoryFallbackWarningsAreBounded() {
    std::atomic<std::uint64_t> counter{0};
    size_t logged = 0;
    for (int i = 0; i < 10000; ++i) {
        const std::uint64_t n = AlnLogRepeat::Next(counter);
        CHECK(n == std::uint64_t(i));
        logged += AlnLogRepeat::ShouldLog(n);
    }
    CHECK(AlnLogRepeat::ShouldLog(0) && AlnLogRepeat::ShouldLog(15) && !AlnLogRepeat::ShouldLog(16));
    CHECK(AlnLogRepeat::ShouldLog(512) && !AlnLogRepeat::ShouldLog(513) && AlnLogRepeat::ShouldLog(1024));
    CHECK(logged == 16 + 19);
    const std::string image = ReadSource("gpu/shadps4/video_core/texture_cache/image.cpp");
    const std::string buffer = ReadSource("gpu/shadps4/video_core/buffer_cache/buffer.cpp");
    const std::string cache = ReadSource("gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp");
    for (const char* site : {"AlnLogRepeat::Next(over_budget)", "AlnLogRepeat::Next(in_system)", "AlnLogRepeat::Next(placed)"}) {
        CHECK(image.find(site) != std::string::npos);
    }
    CHECK(buffer.find("AlnLogRepeat::Next(over_budget)") != std::string::npos);
    CHECK(cache.find("AlnLogRepeat::Next(backing_recoveries)") != std::string::npos);
    CHECK(image.find("Fallback::ImageOverBudget") != std::string::npos &&
          image.find("could not be allocated after the over-budget and system-memory") != std::string::npos);
    CHECK(buffer.find("Fallback::BufferOverBudget") != std::string::npos &&
          buffer.find("failed even over budget; the game cannot continue") != std::string::npos);
}

// ALN-LFSFCL/ALN-GJD59K: the marks follow the driver's current budget. Both logs started from a 4389 MiB budget
// (D 3840, critical 3072) but reported "budget now 2800/2712 MiB": the critical mark sat above what the driver allowed.
void GcLimitsFollowTheLiveBudget() {
    const GcMemoryThresholds t = ComputeGcThresholds(3840 * s64(kMiB));
    const GcLimits startup{t.pressure, t.critical};
    const GcLimits unknown = GcLimitsWithinBudget(startup, 0);
    CHECK(unknown.pressure == startup.pressure && unknown.critical == startup.critical);
    const GcLimits roomy = GcLimitsWithinBudget(startup, 8192 * kMiB);
    CHECK(roomy.pressure == startup.pressure && roomy.critical == startup.critical);

    const GcLimits report = GcLimitsWithinBudget(startup, 2800 * kMiB);
    CHECK(report.critical == 2800 * kMiB - 280 * kMiB && report.pressure == startup.pressure);
    const GcLimits raised =
        GcLimitsWithinBudget({GcPressureWithFixedUsage(t, 1753 * kMiB), t.critical}, 2712 * kMiB);
    CHECK(raised.pressure == 2712 * kMiB - 678 * kMiB && raised.critical == 2712 * kMiB - 2712 * kMiB / 10);

    for (u64 budget = 64 * kMiB; budget <= (24ull << 30); budget += 61 * kMiB) {
        for (const GcLimits limits : {startup, GcLimits{4ull << 30, 6ull << 30}, GcLimits{0, 0}}) {
            const GcLimits clamped = GcLimitsWithinBudget(limits, budget);
            CHECK(clamped.pressure <= limits.pressure && clamped.critical <= limits.critical);
            CHECK(clamped.pressure <= clamped.critical && clamped.critical < budget);
        }
    }
}

// The reports' machine: 1753 MiB the GC cannot free, streaming, and a budget that dropped to 2800 MiB after startup.
// With the startup marks the cache sits over the live budget, where the driver refused; with the marks under it the
// total only passes it briefly while a burst outruns a pass, and the peak stays well below the startup marks'.
void LiveBudgetBelowCriticalKeepsUsageUnderIt() {
    const GcMemoryThresholds t = ComputeGcThresholds(DiscreteGcBudget(4389 * kMiB));
    const u64 live = 2800 * kMiB;
    const ChurnRun startup_marks = RunCacheBesideFixedUsage(t, 1753 * kMiB, true, 300, 1, 6000, 0x1f5, live, false);
    const ChurnRun live_marks = RunCacheBesideFixedUsage(t, 1753 * kMiB, true, 300, 1, 6000, 0x1f5, live);
    std::printf("  ALN-LFSFCL: startup marks peak %llu MiB, %zu passes over the %llu MiB budget; live budget marks "
                "peak %llu MiB, %zu passes over it, %zu re-created\n",
                (unsigned long long)(startup_marks.peak_total / kMiB), startup_marks.over_budget_passes,
                (unsigned long long)(live / kMiB), (unsigned long long)(live_marks.peak_total / kMiB),
                live_marks.over_budget_passes, live_marks.recreated);
    CHECK(startup_marks.peak_total > live && startup_marks.over_budget_passes > 1000);
    CHECK(live_marks.over_budget_passes * 100 < startup_marks.over_budget_passes);
    CHECK(live_marks.peak_total < startup_marks.peak_total && live_marks.peak_total < live + 64 * kMiB);
}

// ALN-8JRN3K (RTX 3060 Laptop, CachyOS, 3440x1440): the summary line's "pressure ... of 2722 MiB (critical 3072)" is
// the startup marks of a ~4282 MiB driver budget less its 1/8 reserve, under a live budget of 4267 MiB; usage 3520 MiB,
// device images 2041 MiB. The live marks drop that second reserve and follow the budget both ways.
constexpr u64 Report8jStartupBudget = 4282 * kMiB, Report8jBudget = 4267 * kMiB, Report8jUsage = 3520 * kMiB,
              Report8jImages = 2041 * kMiB;

void DiscreteMarksFollowTheLiveBudget() {
    const GcMemoryThresholds startup = ComputeGcThresholds(DiscreteGcBudget(Report8jStartupBudget));
    const u64 fixed = Report8jUsage - Report8jImages;
    const GcLimits old = GcLimitsWithinBudget({GcPressureWithFixedUsage(startup, fixed), startup.critical},
                                              Report8jBudget);
    CHECK(old.pressure / kMiB == 2722 && old.critical / kMiB == 3072);
    CHECK(Report8jUsage > old.critical);

    const GcPassMarks live = DiscreteGcMarks(startup, Report8jBudget, Report8jUsage, Report8jImages);
    std::printf("  ALN-8JRN3K: startup marks %llu/%llu MiB, live marks %llu/%llu MiB (trigger %llu) of a %llu MiB "
                "budget\n",
                (unsigned long long)(old.pressure / kMiB), (unsigned long long)(old.critical / kMiB),
                (unsigned long long)(live.limits.pressure / kMiB), (unsigned long long)(live.limits.critical / kMiB),
                (unsigned long long)(live.trigger / kMiB), (unsigned long long)(Report8jBudget / kMiB));
    const GcMemoryThresholds t = ComputeGcThresholds(s64(Report8jBudget));
    const GcLimits composed = GcLimitsWithinBudget({GcPressureWithFixedUsage(t, fixed), t.critical, t.trigger},
                                                   Report8jBudget);
    CHECK(live.limits.pressure == composed.pressure && live.limits.critical == composed.critical &&
          live.limits.aggressive == composed.aggressive && live.trigger == t.trigger);
    CHECK(live.limits.pressure / kMiB == 3185 && live.limits.critical / kMiB == 3413);
    CHECK(live.limits.critical <= Report8jBudget - Report8jBudget / 10);
    CHECK(live.limits.pressure <= Report8jBudget - Report8jBudget / 4);

    // No budget reported: the startup marks, raised and unclamped exactly as before.
    const GcPassMarks unknown = DiscreteGcMarks(startup, 0, Report8jUsage, Report8jImages);
    CHECK(unknown.limits.pressure == GcPressureWithFixedUsage(startup, fixed) &&
          unknown.limits.critical == startup.critical && unknown.limits.aggressive == 0);

    // Started while another process held video memory (budget 2800 MiB): the startup marks stay pressured at 1536 MiB
    // for the whole run after the budget came back; the live ones return to the marks of a fresh start.
    const GcMemoryThresholds low = ComputeGcThresholds(DiscreteGcBudget(2800 * kMiB));
    const GcLimits stuck = GcLimitsWithinBudget({GcPressureWithFixedUsage(low, fixed), low.critical}, Report8jBudget);
    CHECK(stuck.pressure / kMiB == 1536);
    const GcPassMarks back = DiscreteGcMarks(low, Report8jBudget, Report8jUsage, Report8jImages);
    CHECK(back.limits.pressure == live.limits.pressure && back.limits.critical == live.limits.critical);

    // A budget that shrinks during play still pulls the marks under it.
    const GcPassMarks shrunk = DiscreteGcMarks(startup, 2800 * kMiB, Report8jUsage, Report8jImages);
    CHECK(shrunk.limits.critical <= 2520 * kMiB && shrunk.limits.pressure <= 2100 * kMiB);
}

// Low-, mid- and high-memory budgets: the live marks never pass the clamps under the budget and rise over the startup
// marks by at most the reserve they no longer take twice.
void DiscreteMarksPerBudget() {
    for (const u64 mib : {2048ull, 3072ull, 4096ull, 4267ull, 5226ull, 6144ull, 8192ull, 12288ull, 16384ull, 24576ull}) {
        const u64 budget = mib * kMiB;
        const GcMemoryThresholds startup = ComputeGcThresholds(DiscreteGcBudget(budget));
        for (const u64 fixed : {u64{0}, 900 * kMiB, 1800 * kMiB}) {
            const u64 images = 600 * kMiB;
            const GcPassMarks live = DiscreteGcMarks(startup, budget, fixed + images, images);
            const GcLimits old =
                GcLimitsWithinBudget({GcPressureWithFixedUsage(startup, fixed), startup.critical}, budget);
            CHECK(live.limits.pressure <= live.limits.critical && live.limits.critical < budget);
            CHECK(live.limits.critical <= budget - budget / 10 && live.limits.pressure <= budget - budget / 4);
            CHECK(live.limits.pressure >= old.pressure && live.limits.critical >= old.critical);
            const u64 reserve = std::min<u64>(budget / 8, 1ull << 30);
            CHECK(live.limits.critical - old.critical <= reserve && live.limits.pressure - old.pressure <= reserve);
        }
    }
}

struct ReportCacheRun {
    size_t evictions = 0, recreated = 0, recreated_last_quarter = 0, critical_passes = 0, over_budget_passes = 0,
           live_targets = 0;
    u64 peak_total = 0;
};

// A synthetic cache beside the report's 1479 MiB of buffers and 305 MiB of other images: ten 3440x1440 RGBA16F render
// targets the GC may never evict, 200 textures reused every 90-150 GC ticks and streamed ones, about 1.3 GiB in all,
// between the startup and the live pressure marks (the report's own working set is not known). `budget_at(tick)` is
// the driver's budget; `live_marks` selects DiscreteGcMarks, otherwise the startup marks clamped to it as before.
template <typename BudgetAt>
ReportCacheRun RunReportCache(bool live_marks, u64 startup_budget, BudgetAt&& budget_at, u64 ticks, u64 seed) {
    constexpr u64 buffers = 1479 * kMiB, other_images = 305 * kMiB;
    constexpr u64 target_bytes = 3440ull * 1440 * 8;
    const GcMemoryThresholds startup = ComputeGcThresholds(DiscreteGcBudget(startup_budget));
    ImageCache cache;
    std::mt19937_64 random{seed};
    constexpr u64 start = 2 * GcMinimumAge(false, false);
    for (int i = 0; i < 10; ++i) {
        cache.Add(target_bytes, true, start);
    }
    struct Reuse {
        u32 id;
        u64 bytes, period, next;
    };
    std::vector<Reuse> working_set;
    std::vector<u64> used_until(cache.images.size(), ~0ull);
    for (int i = 0; i < 200; ++i) {
        const u64 bytes = 2 * kMiB + (random() % 4) * kMiB;
        working_set.push_back({cache.Add(bytes, false, start), bytes, 90 + random() % 61, start + 1 + random() % 90});
        used_until.push_back(0);
    }
    ReportCacheRun run;
    for (u64 tick = start + 1; tick <= start + ticks; ++tick) {
        for (Reuse& image : working_set) {
            if (tick < image.next) {
                continue;
            }
            image.next = tick + image.period;
            if (!cache.images[image.id].alive) {
                image.id = cache.Add(image.bytes, false, tick);
                used_until.push_back(0);
                ++run.recreated;
                run.recreated_last_quarter += tick > start + ticks - ticks / 4;
            } else {
                cache.lru.Touch(cache.images[image.id].lru_id, tick);
            }
        }
        if (tick % 4 == 0) {
            cache.Add(kMiB + (random() % 2048) * 1024, false, tick);
            used_until.push_back(tick + 30 + random() % 570);
        }
        for (u32 id = 0; id < cache.images.size(); ++id) {
            if (cache.images[id].alive && used_until[id] >= tick && (cache.images[id].pinned || (random() & 7) == 0)) {
                cache.lru.Touch(cache.images[id].lru_id, tick);
            }
        }
        const u64 budget = budget_at(tick);
        const u64 total = buffers + other_images + cache.usage;
        const GcLimits limits =
            live_marks ? DiscreteGcMarks(startup, budget, total, other_images + cache.usage).limits
                       : GcLimitsWithinBudget({GcPressureWithFixedUsage(startup, buffers), startup.critical}, budget);
        run.critical_passes += total >= limits.critical;
        const auto offset = [&](u64 mark) { return mark > buffers + other_images ? mark - buffers - other_images : 0; };
        const GcLimits cache_limits{offset(limits.pressure), offset(limits.critical), 0,
                                    limits.aggressive ? offset(limits.aggressive) : 0};
        run.evictions += cache.Collect(tick, cache_limits).evicted;
        const u64 after = buffers + other_images + cache.usage;
        run.peak_total = std::max(run.peak_total, after);
        run.over_budget_passes += after > budget;
    }
    run.live_targets = cache.Live(true);
    return run;
}

// A working set that fits under the live marks but not the startup ones: with the startup marks every pass is
// pressured and the reused textures are evicted and created again each cycle (the log: 890 of 1049 evictions
// re-created); with the live marks they stay, the render targets are never touched and the total stays under the
// driver's budget.
void ReportWorkingSetStaysResident() {
    const auto steady = [](u64) { return Report8jBudget; };
    const ReportCacheRun old = RunReportCache(false, Report8jStartupBudget, steady, 6000, 0x8e);
    const ReportCacheRun live = RunReportCache(true, Report8jStartupBudget, steady, 6000, 0x8e);
    std::printf("  ALN-8JRN3K working set: startup marks %zu evictions, %zu re-created, %zu/6000 over critical, peak "
                "%llu MiB; live marks %zu evictions, %zu re-created, %zu over critical, peak %llu MiB of %llu\n",
                old.evictions, old.recreated, old.critical_passes, (unsigned long long)(old.peak_total / kMiB),
                live.evictions, live.recreated, live.critical_passes, (unsigned long long)(live.peak_total / kMiB),
                (unsigned long long)(Report8jBudget / kMiB));
    CHECK(old.recreated > 1000);
    CHECK(live.recreated * 10 < old.recreated);
    CHECK(live.over_budget_passes == 0 && live.peak_total < Report8jBudget - Report8jBudget / 10 + 64 * kMiB);
    CHECK(old.live_targets == 10 && live.live_targets == 10);
}

// Another process takes 1.5 GiB of video memory for a while, then frees it: the live marks follow it down (the total
// goes under the smaller budget) and back up (the re-creation rate returns to the steady state's), so a temporary
// shortage leaves no lasting eviction pressure. Started during such a shortage, the startup marks never recover.
void TemporaryShortageRecovers() {
    const u64 shortage = Report8jBudget - 1536 * kMiB;
    const auto dip = [shortage](u64 tick) { return tick >= 2500 && tick < 4500 ? shortage : Report8jBudget; };
    const ReportCacheRun first = RunReportCache(true, Report8jStartupBudget, dip, 2100, 0x51);
    const ReportCacheRun whole = RunReportCache(true, Report8jStartupBudget, dip, 8000, 0x51);
    const ReportCacheRun steady = RunReportCache(true, Report8jStartupBudget, [](u64) { return Report8jBudget; }, 8000,
                                                 0x51);
    std::printf("  ALN-8JRN3K shortage: %zu re-created over 8000 ticks with a 2000-tick dip (%zu without), %zu passes "
                "over the budget\n",
                whole.recreated, steady.recreated, whole.over_budget_passes);
    CHECK(first.over_budget_passes == 0);
    CHECK(whole.over_budget_passes < 200);
    CHECK(whole.live_targets == 10);
    CHECK(whole.recreated > steady.recreated);
    CHECK(whole.recreated_last_quarter <= steady.recreated_last_quarter + 10);

    const auto later = [](u64) { return Report8jBudget; };
    const ReportCacheRun started_low_old = RunReportCache(false, 2800 * kMiB, later, 6000, 0x52);
    const ReportCacheRun started_low_live = RunReportCache(true, 2800 * kMiB, later, 6000, 0x52);
    std::printf("  ALN-8JRN3K started at 2800 MiB: startup marks %zu re-created, live marks %zu\n",
                started_low_old.recreated, started_low_live.recreated);
    CHECK(started_low_live.recreated * 10 < started_low_old.recreated);
}

// What a performance incident quotes: measured driver and allocation figures, the estimates named as differences, the
// live marks and their state, evictions by content and the last images created again.
void MemorySnapshotLine() {
    GcSessionLog log;
    log.Evicted(EvictedContent::GuestMemory);
    log.Evicted(EvictedContent::GuestMemory);
    log.Evicted(EvictedContent::GpuOnlyDropped);
    for (u64 i = 0; i < 6; ++i) {
        log.Recreated({0x1000000 + i * 0x100000, 4 * kMiB, 7});
    }
    const GcPassMarks marks = DiscreteGcMarks(ComputeGcThresholds(DiscreteGcBudget(Report8jStartupBudget)),
                                              Report8jBudget, Report8jUsage, Report8jImages);
    const GcMemorySnapshot snapshot{.heap_bytes = 6144 * kMiB,
                                    .budget_bytes = Report8jBudget,
                                    .usage_bytes = Report8jUsage,
                                    .device_image_bytes = Report8jImages,
                                    .cache_images = 2400,
                                    .cache_image_bytes = 1736 * kMiB,
                                    .awaiting_release_bytes = 12 * kMiB,
                                    .backing_device_local_bytes = 419 * kMiB,
                                    .backing_system_bytes = 0,
                                    .marks = marks};
    const std::string line = GcMemoryText(snapshot, log, [](u32 format) { return "fmt" + std::to_string(format); });
    std::printf("  ALN-8JRN3K memory line (%zu bytes): %s\n", line.size(), line.c_str());
    CHECK(line.find("heaps 6144 MiB; driver budget 4267 MiB, usage 3520 MiB") == 0);
    CHECK(line.find("texture cache 2400 images 1736 MiB, other images 305 MiB by difference") != std::string::npos);
    CHECK(line.find("buffers and other driver memory 1479 MiB by difference (sparse backing 419 MiB device-local, 0 MiB "
                    "system memory)") != std::string::npos);
    CHECK(line.find("pressure 3185, critical 3413 MiB, over the critical mark") != std::string::npos);
    CHECK(line.find("evicted guest 2, GPU buffers 0, CPU overwritten 0, GPU-only dropped 1, written back 0; 6 "
                    "re-created (last: 0x1500000 4096 KiB fmt7, 0x1400000") != std::string::npos);
    CHECK(line.find("0x1100000") == std::string::npos && line.size() < 900);
    const std::string unreported = GcMemoryText(GcMemorySnapshot{.heap_bytes = 2048 * kMiB}, GcSessionLog{},
                                                [](u32) { return std::string{}; });
    CHECK(unreported.find("driver budget and usage not reported") != std::string::npos &&
          unreported.find("usage unknown") != std::string::npos && unreported.find("(last:") == std::string::npos);
}

// A recovery pass after device memory was found full evicts every unpinned image a critical pass could, at once.
void RecoveryPassEvictsEverythingOldEnough() {
    ImageCache cache;
    for (int i = 0; i < 30; ++i) {
        cache.Add(10 * kMiB, i % 3 == 0, 10);
    }
    for (int i = 0; i < 5; ++i) {
        cache.Add(10 * kMiB, false, 95);
    }
    const GcRun normal = cache.Collect(100, {1ull << 40, 1ull << 40});
    CHECK(normal.evicted == 0);
    const GcRun recovery = cache.Collect(100, GcRecoveryLimits());
    CHECK(recovery.pressured && recovery.aggressive && recovery.evicted == 20);
    CHECK(cache.Live(true) == 10 && cache.Live(false) == 5);
}

void PressureSummaryNamesBackingAndRecoveries() {
    GcReport report;
    report.Pass(2600 * kMiB, 3, 0);
    report.Recovery();
    const GcCacheSize cache{.device_image_bytes = 700 * kMiB, .images = 10, .image_bytes = 700 * kMiB,
                            .awaiting_release_bytes = 0, .budget_bytes = 2800 * kMiB,
                            .backing_device_local_bytes = 1500 * kMiB, .backing_system_bytes = 64 * kMiB};
    const std::string line = report.Take(GcReport::Clock::now(), {2100 * kMiB, 2520 * kMiB}, cache,
                                         [](u32) { return std::string{}; });
    CHECK(line.find("; budget now 2800 MiB; sparse backing 1564 MiB (64 MiB system); 1 memory recovery passes") !=
          std::string::npos);
    GcReport quiet;
    quiet.Pass(100 * kMiB, 0, 0);
    const std::string plain = quiet.Take(GcReport::Clock::now(), {1, 2}, GcCacheSize{}, [](u32) { return std::string{}; });
    CHECK(plain.find("sparse backing") == std::string::npos && plain.find("recovery") == std::string::npos);
}

// The production collector reads usage and budget in one query, clamps discrete GPUs' marks to it, and a requested
// recovery runs even under the trigger; the buffer cache only requests it.
void CollectorUsesTheLiveBudget() {
    const std::string cache = ReadSource("gpu/shadps4/video_core/texture_cache/texture_cache.cpp");
    const auto at = cache.find("void TextureCache::GarbageCollectImages()");
    CHECK(at != std::string::npos);
    const std::string gc = cache.substr(at, cache.find("void TextureCache::GarbageCollectSamplers()") - at);
    CHECK(gc.find("instance.GetDeviceMemoryState()") != std::string::npos);
    CHECK(gc.find("GetDeviceMemoryBudgetNow") == std::string::npos);
    CHECK(gc.find("memory_recovery_requested.exchange(false") < gc.find("if (total_used_memory < trigger_gc_memory && !recovery)"));
    // ALN-8JRN3K: discrete GPUs take DiscreteGcMarks (fixed-usage raise, then the live-budget clamp) from the same
    // query; integrated GPUs keep their own budget percentages.
    const auto discrete = gc.find("if (reports_usage && !instance.IsIntegrated()) {");
    CHECK(discrete != std::string::npos && gc.find("instance.IsIntegrated() && budget_now != 0") < discrete);
    CHECK(gc.find("DiscreteGcMarks(startup_gc_thresholds, budget_now, total_used_memory,") > discrete);
    CHECK(gc.find("GcPressureWithFixedUsage(") == std::string::npos && gc.find("GcLimitsWithinBudget(") == std::string::npos);
    CHECK(gc.find("PublishMemorySnapshot(budget_now, limits);") > gc.find("DiscreteGcMarks("));
    CHECK(gc.find("PublishMemorySnapshot(budget_now, limits);") < gc.find("memory_recovery_requested.exchange(false"));
    CHECK(gc.find("limits = GcRecoveryLimits();") > gc.find("DiscreteGcMarks("));
    CHECK(gc.find("limits = GcRecoveryLimits();") < gc.find("CollectUnused("));
    CHECK(gc.find("GcEffectiveUsage(") < gc.find("gc_schedule.Due("));
    CHECK(gc.find("gc_schedule.Due(") < gc.find("CollectUnused("));
    CHECK(gc.find("gc_schedule.RecordPass(") > gc.find("CollectUnused("));
    CHECK(gc.find("image.HostBytes()") != std::string::npos);
    const std::string header = ReadSource("gpu/shadps4/video_core/texture_cache/texture_cache.h");
    const auto request = header.find("void RequestMemoryRecovery() noexcept {");
    CHECK(request != std::string::npos);
    const std::string body = header.substr(request, header.find('}', request) - request);
    CHECK(body.find("memory_recovery_requested.store(true") != std::string::npos);
    CHECK(body.find("Collect") == std::string::npos && body.find("lock") == std::string::npos);
}

struct FuxvlgMetrics {
    size_t gc_passes = 0;
    size_t evictions = 0;
    size_t recreated = 0;
    size_t write_backs = 0;
    size_t pinned_live = 0;
    u64 peak_usage = 0;
};

// Replays ALN-FUXVLG (4164-4184 MiB budget, 2606 MiB pressure, 3072 MiB critical) with sustained
// pressure above critical, deferred destruction (3-tick GPU retirement), pinned tiled render targets,
// linear GPU-written images, a hot reused working set and optional streaming textures.
FuxvlgMetrics SimulateFuxvlgSession(bool improved, u64 fixed_bytes, size_t pinned_count,
                                    size_t reused_count, size_t linear_gpu_count, u64 stream_every,
                                    u64 ticks, u64 budget_bytes, u64 shrink_tick = 0,
                                    u64 shrunk_budget = 0, u64 recover_tick = 0, u64 seed = 0xF05E) {
    constexpr u64 MiB = 1ull << 20;
    constexpr u64 gpu_retire_delay = 3;
    const GcMemoryThresholds startup = ComputeGcThresholds(3630 * s64(MiB));
    CHECK(startup.pressure_ceiling == 2606 * MiB && startup.critical == 3072 * MiB);

    struct SimImage {
        u64 bytes;
        GcCandidate candidate;
        bool alive;
        size_t lru_id;
    };
    struct PendingRelease {
        u64 retire_tick;
        u64 bytes;
    };
    struct ReusedEntry {
        u32 id;
        u64 bytes, period, next;
        GcCandidate candidate;
    };

    Lru lru;
    std::vector<SimImage> images;
    std::vector<PendingRelease> pending;
    std::vector<ReusedEntry> working_set;
    std::vector<u64> used_until;
    u64 live_image_bytes = 0;
    u64 pending_bytes = 0;
    std::mt19937_64 rng{seed};

    const auto add_image = [&](u64 bytes, GcCandidate candidate, u64 tick, u64 use_for) {
        const u32 id = static_cast<u32>(images.size());
        images.push_back({bytes, candidate, true, lru.Insert(id, tick)});
        used_until.push_back(use_for ? tick + use_for : 0);
        live_image_bytes += bytes;
        return id;
    };

    constexpr u64 start = 200;
    for (size_t i = 0; i < pinned_count; ++i) {
        add_image(8 * MiB, GcCandidate::Pinned, start, 0);
    }
    for (size_t i = 0; i < reused_count; ++i) {
        const u64 bytes = 2 * MiB + (rng() % 3) * MiB;
        const u64 period = 20 + (rng() % 55);
        const u32 id = add_image(bytes, GcCandidate::Free, start, 0);
        working_set.push_back({id, bytes, period, start + 1 + (rng() % period), GcCandidate::Free});
    }
    for (size_t i = 0; i < linear_gpu_count; ++i) {
        const u64 bytes = 4 * MiB;
        const u64 period = 25 + (rng() % 45);
        const u32 id = add_image(bytes, GcCandidate::WriteBackThenFree, start, 0);
        working_set.push_back(
            {id, bytes, period, start + 1 + (rng() % period), GcCandidate::WriteBackThenFree});
    }

    FuxvlgMetrics out{};
    GcSchedule schedule;
    u64 last_legacy_tick = 0;

    for (u64 tick = start + 1; tick <= start + ticks; ++tick) {
        std::erase_if(pending, [&](const PendingRelease& p) {
            if (tick < p.retire_tick) {
                return false;
            }
            pending_bytes -= p.bytes;
            return true;
        });

        for (ReusedEntry& entry : working_set) {
            if (tick < entry.next) {
                continue;
            }
            entry.next = tick + entry.period;
            if (!images[entry.id].alive) {
                entry.id = add_image(entry.bytes, entry.candidate, tick, 0);
                ++out.recreated;
            } else {
                lru.Touch(images[entry.id].lru_id, tick);
            }
        }
        if (stream_every != 0 && tick % stream_every == 0) {
            add_image(2 * MiB, GcCandidate::Free, tick, 40 + (rng() % 120));
        }
        for (u32 id = 0; id < images.size(); ++id) {
            if (images[id].alive && used_until[id] >= tick && (rng() & 7) == 0) {
                lru.Touch(images[id].lru_id, tick);
            }
        }

        u64 live_budget = budget_bytes;
        if (shrink_tick != 0 && tick >= start + shrink_tick &&
            (recover_tick == 0 || tick < start + recover_tick)) {
            live_budget = shrunk_budget;
        }

        const u64 reported_usage = fixed_bytes + live_image_bytes + pending_bytes;
        out.peak_usage = std::max(out.peak_usage, reported_usage);

        const u64 image_bytes_total = live_image_bytes + pending_bytes;
        const u64 fixed_now = reported_usage > image_bytes_total ? reported_usage - image_bytes_total : 0;
        GcLimits limits{startup.pressure, startup.critical, startup.trigger};
        limits.pressure = GcPressureWithFixedUsage(startup, fixed_now);
        if (improved) {
            limits = GcLimitsWithinBudget(limits, live_budget);
            const u64 effective = GcEffectiveUsage(reported_usage, pending_bytes);
            if (!schedule.Due(false, effective, limits, tick)) {
                continue;
            }
            ++out.gc_passes;
            u64 pass_usage = effective;
            const GcRun run = CollectUnused(
                lru, tick, limits, [&pass_usage] { return pass_usage; },
                [&](u32 id) { return images[id].candidate; },
                [&](u32 id, bool write_back) {
                    SimImage& img = images[id];
                    img.alive = false;
                    lru.Free(img.lru_id);
                    live_image_bytes -= img.bytes;
                    pending_bytes += img.bytes;
                    pending.push_back({tick + gpu_retire_delay, img.bytes});
                    pass_usage = pass_usage > img.bytes ? pass_usage - img.bytes : 0;
                    out.write_backs += write_back;
                });
            schedule.RecordPass(tick, pass_usage, run);
            out.evictions += run.evicted;
        } else {
            // Legacy 0.2.2 behavior before ALN-FUXVLG: raw pressure check in GcDue, no pending_release
            // subtraction, aggressive starts at startup critical (3072 MiB) regardless of 4170 MiB budget.
            if (!GcDue(false, reported_usage >= startup.pressure, tick, last_legacy_tick)) {
                continue;
            }
            last_legacy_tick = tick;
            ++out.gc_passes;
            limits.critical = std::min(limits.critical, live_budget - live_budget / 10);
            limits.pressure = std::min({limits.pressure, live_budget - live_budget / 4, limits.critical});
            limits.aggressive = 0;
            u64 pass_usage = reported_usage;
            const GcRun run = CollectUnused(
                lru, tick, limits, [&pass_usage] { return pass_usage; },
                [&](u32 id) { return images[id].candidate; },
                [&](u32 id, bool write_back) {
                    SimImage& img = images[id];
                    img.alive = false;
                    lru.Free(img.lru_id);
                    live_image_bytes -= img.bytes;
                    pending_bytes += img.bytes;
                    pending.push_back({tick + gpu_retire_delay, img.bytes});
                    pass_usage = pass_usage > img.bytes ? pass_usage - img.bytes : 0;
                    out.write_backs += write_back;
                });
            out.evictions += run.evicted;
        }
    }
    for (const SimImage& img : images) {
        out.pinned_live += img.alive && img.candidate == GcCandidate::Pinned;
    }
    return out;
}

void SustainedCriticalPressurePreventsThrashing() {
    constexpr u64 MiB = 1ull << 20;
    constexpr u64 budget = 4174 * MiB;
    constexpr u64 fixed = 2650 * MiB;
    constexpr size_t pinned = 32;      // 256 MiB pinned render targets
    constexpr size_t reused = 100;     // ~300 MiB hot working set -> ~3206 MiB > 3072 MiB critical
    constexpr size_t linear_gpu = 8;   // 32 MiB linear GPU-written images
    constexpr u64 ticks = 3600;        // 60 s at 60 FPS

    const FuxvlgMetrics before =
        SimulateFuxvlgSession(false, fixed, pinned, reused, linear_gpu, 0, ticks, budget);
    const FuxvlgMetrics after =
        SimulateFuxvlgSession(true, fixed, pinned, reused, linear_gpu, 0, ticks, budget);

    std::printf("  ALN-FUXVLG sustained critical: before %zu passes, %zu evictions, %zu recreated, "
                "%zu sync write-backs; after %zu passes, %zu evictions, %zu recreated, %zu sync "
                "write-backs (peak %llu MiB of %llu)\n",
                before.gc_passes, before.evictions, before.recreated, before.write_backs,
                after.gc_passes, after.evictions, after.recreated, after.write_backs,
                (unsigned long long)(after.peak_usage / MiB), (unsigned long long)(budget / MiB));

    CHECK(before.gc_passes == ticks);
    CHECK(before.evictions > 500 && before.recreated > 500 && before.write_backs > 0);
    CHECK(after.gc_passes * 20 < before.gc_passes);
    CHECK(after.evictions == 0 && after.recreated == 0 && after.write_backs == 0);
    CHECK(after.pinned_live == pinned);
    CHECK(after.peak_usage < budget);
}

void PendingReleaseAndBudgetChangesStayBounded() {
    constexpr u64 MiB = 1ull << 20;
    constexpr u64 budget = 4174 * MiB;

    // Pending deferred destruction is subtracted from reported driver usage so GC does not double-evict.
    CHECK(GcEffectiveUsage(3800 * MiB, 100 * MiB) == 3700 * MiB);
    CHECK(GcEffectiveUsage(100 * MiB, 200 * MiB) == 0);

    // GcSchedule enforces idle backoff, pressured cooldown, usage-jump wakeup, exhausted-budget
    // continuation and immediate recovery bypass.
    const GcLimits limits{2606 * MiB, 3072 * MiB, 0, 3756 * MiB};
    GcSchedule schedule;
    CHECK(schedule.Due(false, 3200 * MiB, limits, 1));
    schedule.RecordPass(1, 3200 * MiB, {true, false, 0, false});
    CHECK(!schedule.Due(false, 3200 * MiB, limits, 2));
    CHECK(!schedule.Due(false, 3200 * MiB, limits, 1 + GcIdleBackoffTicks - 1));
    CHECK(schedule.Due(false, 3200 * MiB, limits, 1 + GcIdleBackoffTicks));
    CHECK(schedule.Due(false, 3200 * MiB + GcUsageJumpBytes, limits, 2));
    CHECK(schedule.Due(true, 3200 * MiB, GcRecoveryLimits(), 2));
    schedule.RecordPass(10, 3150 * MiB, {true, false, 5, false});
    CHECK(!schedule.Due(false, 3150 * MiB, limits, 10 + GcPressuredIntervalTicks - 1));
    CHECK(schedule.Due(false, 3150 * MiB, limits, 10 + GcPressuredIntervalTicks));
    schedule.RecordPass(20, 3100 * MiB, {true, false, 40, true});
    CHECK(schedule.Due(false, 3100 * MiB, limits, 21));

    // Streaming under sustained critical pressure stays bounded under the 4 GiB budget and adapts
    // when the live Vulkan budget shrinks to 3400 MiB and later recovers.
    const FuxvlgMetrics streaming =
        SimulateFuxvlgSession(true, 2600 * MiB, 24, 60, 4, 2, 3600, budget, 1200, 3400 * MiB, 2400);
    std::printf("  ALN-FUXVLG streaming + budget shift: %zu passes, %zu evictions, %zu recreated, "
                "peak %llu MiB of %llu, %zu pinned\n",
                streaming.gc_passes, streaming.evictions, streaming.recreated,
                (unsigned long long)(streaming.peak_usage / MiB),
                (unsigned long long)(budget / MiB), streaming.pinned_live);
    CHECK(streaming.evictions > 1000);
    CHECK(streaming.peak_usage < budget);
    CHECK(streaming.pinned_live == 24);
}

// ALN-ZD2B4D: 7280 MiB budget with ~3250 MiB total usage (4900-5100 MiB pressure, 5192 MiB critical).
// On <=8 GiB budgets ComputeGcThresholds yields trigger == 0, so without GcIdleFloor non-pressured passes
// still ran every 120 ticks and evicted/recreated hundreds of working-set images well below pressure.
void BelowPressureFloorPreventsChurnOnEightGibBudget() {
    constexpr u64 MiB = 1ull << 20;
    constexpr u64 budget = 7280 * MiB;
    constexpr u64 fixed = 2250 * MiB;
    const GcMemoryThresholds startup = ComputeGcThresholds(DiscreteGcBudget(budget));
    CHECK(startup.trigger == 0);

    const auto run = [&](bool use_floor, u64 stream_every) {
        Lru lru;
        struct Img {
            u64 bytes;
            bool alive;
            size_t lru_id;
        };
        struct Reused {
            u32 id;
            u64 bytes, period, next;
        };
        std::vector<Img> imgs;
        std::vector<Reused> working_set;
        std::mt19937_64 rng{0x7d4b82};
        u64 live_bytes = 0;
        const auto add = [&](u64 bytes, u64 tick) {
            const u32 id = static_cast<u32>(imgs.size());
            imgs.push_back({bytes, true, lru.Insert(id, tick)});
            live_bytes += bytes;
            return id;
        };
        constexpr u64 start = 320;
        // ~1000 MiB working set (~3250 MiB total with fixed), some textures reused every 180-360 ticks
        // (older than the 160-tick non-pressured age, as between combat waves in Red Mercury).
        for (size_t i = 0; i < 250; ++i) {
            const u64 bytes = 4 * MiB;
            const u64 period = 180 + (rng() % 180);
            const u32 id = add(bytes, start);
            working_set.push_back({id, bytes, period, start + 1 + (rng() % period)});
        }
        GcSchedule schedule;
        size_t passes = 0, evictions = 0, recreated = 0;
        u64 peak = 0;
        for (u64 tick = start + 1; tick <= start + 7200; ++tick) {
            for (auto& entry : working_set) {
                if (tick < entry.next) {
                    continue;
                }
                entry.next = tick + entry.period;
                if (!imgs[entry.id].alive) {
                    entry.id = add(entry.bytes, tick);
                    ++recreated;
                } else {
                    lru.Touch(imgs[entry.id].lru_id, tick);
                }
            }
            if (stream_every != 0 && tick % stream_every == 0) {
                add(4 * MiB, tick);
            }
            const u64 total = fixed + live_bytes;
            peak = std::max(peak, total);
            GcLimits limits{startup.pressure, startup.critical, startup.trigger};
            limits.pressure = GcPressureWithFixedUsage(startup, fixed);
            limits = GcLimitsWithinBudget(limits, budget);
            if (use_floor) {
                limits.stop_below = GcIdleFloor(startup.trigger, limits.pressure);
            }
            if (!schedule.Due(false, total, limits, tick)) {
                continue;
            }
            ++passes;
            u64 pass_usage = total;
            const GcRun r = CollectUnused(
                lru, tick, limits, [&pass_usage] { return pass_usage; },
                [](u32) { return GcCandidate::Free; },
                [&](u32 id, bool) {
                    imgs[id].alive = false;
                    lru.Free(imgs[id].lru_id);
                    live_bytes -= imgs[id].bytes;
                    pass_usage = pass_usage > imgs[id].bytes ? pass_usage - imgs[id].bytes : 0;
                });
            schedule.RecordPass(tick, pass_usage, r);
            evictions += r.evicted;
        }
        return std::tuple{passes, evictions, recreated, peak};
    };

    const auto [b_passes, b_evict, b_recreate, b_peak] = run(false, 0);
    const auto [a_passes, a_evict, a_recreate, a_peak] = run(true, 0);
    std::printf("  ALN-ZD2B4D 7280 MiB below-pressure: before %zu passes, %zu evictions, %zu recreated; "
                "after %zu passes, %zu evictions, %zu recreated (peak %llu MiB)\n",
                b_passes, b_evict, b_recreate, a_passes, a_evict, a_recreate,
                (unsigned long long)(a_peak / MiB));
    CHECK(b_evict >= 200 && b_recreate >= 150);
    CHECK(a_passes == 0 && a_evict == 0 && a_recreate == 0);
    CHECK(a_peak == b_peak && a_peak < 3500 * MiB);

    // Streaming textures above the floor are still reclaimed and stay well under the live budget.
    const auto [s_passes, s_evict, s_recreate, s_peak] = run(true, 4);
    std::printf("  ALN-ZD2B4D 7280 MiB streaming: %zu passes, %zu evictions, %zu recreated, peak %llu MiB of %llu\n",
                s_passes, s_evict, s_recreate, (unsigned long long)(s_peak / MiB),
                (unsigned long long)(budget / MiB));
    CHECK(s_evict > 500 && s_peak < budget);
}

using AmdGpu::ImageType;

struct SlotImage {
    explicit SlotImage(u64 uid, ImageType image_type) : image_uid{uid}, type{image_type} {}
    u64 image_uid;
    ImageType type;
};

// ALN-9GRNM5: a 3D view of a 2D image is not a Vulkan view; the 2D view of a volume is.
void ViewTypesFollowVulkansRules() {
    const ImageType all[] = {ImageType::Color1D, ImageType::Color1DArray, ImageType::Color2D,
                             ImageType::Color2DArray, ImageType::Color2DMsaa, ImageType::Color2DMsaaArray,
                             ImageType::Color3D};
    for (const ImageType view : all) {
        CHECK(IsViewTypeCompatible(view, view == ImageType::Color1DArray ? ImageType::Color1D
                                         : view == ImageType::Color2DArray || view == ImageType::Color2DMsaa ||
                                                 view == ImageType::Color2DMsaaArray
                                             ? ImageType::Color2D
                                             : view));
    }
    CHECK(!IsViewTypeCompatible(ImageType::Color3D, ImageType::Color2D));
    CHECK(!IsViewTypeCompatible(ImageType::Color3D, ImageType::Color1D));
    CHECK(!IsViewTypeCompatible(ImageType::Color2D, ImageType::Color1D));
    CHECK(!IsViewTypeCompatible(ImageType::Color1D, ImageType::Color2D));
    CHECK(IsViewTypeCompatible(ImageType::Color2D, ImageType::Color3D));
    CHECK(IsViewTypeCompatible(ImageType::Color2DArray, ImageType::Color3D));
    CHECK(!IsViewTypeCompatible(ImageType::Invalid, ImageType::Color2D));
    CHECK(!IsViewTypeCompatible(ImageType::Cube, ImageType::Color2DArray));
}

// The lookup's old rule: any image of the same bytes served a single texel, whatever its type.
bool LegacyExactTypeMatch(ImageType requested, ImageType cached, const Extent3D& size) {
    return requested == cached || size == Extent3D{1, 1, 1};
}

void SingleTexelDoesNotBorrowAnImageTypeVulkanRejects() {
    const Extent3D texel{1, 1, 1};
    const Extent3D flat{4, 4, 1};
    const Extent3D volume{4, 4, 4};
    CHECK(LegacyExactTypeMatch(ImageType::Color3D, ImageType::Color2D, texel));
    CHECK(!IsExactTypeMatch(ImageType::Color3D, ImageType::Color2D, texel));
    CHECK(!IsExactTypeMatch(ImageType::Color1D, ImageType::Color2D, texel));
    CHECK(!IsExactTypeMatch(ImageType::Color2D, ImageType::Color1D, texel));
    CHECK(IsExactTypeMatch(ImageType::Color2D, ImageType::Color3D, texel));
    CHECK(IsExactTypeMatch(ImageType::Color3D, ImageType::Color3D, texel));
    CHECK(IsExactTypeMatch(ImageType::Color2D, ImageType::Color2D, flat));
    CHECK(!IsExactTypeMatch(ImageType::Color3D, ImageType::Color2D, volume));
    CHECK(!IsExactTypeMatch(ImageType::Color2D, ImageType::Color3D, flat));
}

// A guest address reused by a pool: every request type against every cached type, and a request
// is served by a cached image only when Vulkan has the requested view of it.
void ReusedAddressServesOnlyCompatibleRequests() {
    const ImageType types[] = {ImageType::Color1D, ImageType::Color2D, ImageType::Color3D};
    const Extent3D sizes[] = {{1, 1, 1}, {8, 8, 1}, {8, 8, 8}};
    int served = 0;
    for (const ImageType requested : types) {
        for (const ImageType cached : types) {
            for (const Extent3D& size : sizes) {
                if (IsExactTypeMatch(requested, cached, size)) {
                    ++served;
                    CHECK(requested == cached || IsViewTypeCompatible(requested, cached));
                }
            }
        }
    }
    CHECK(served == 9 + 1);
}

// Slots are handed out last-freed first: a remembered id alone names whatever image lives there.
void RememberedImagesAreNamedBySlotAndUid() {
    Common::SlotVector<SlotImage> slots;
    u64 next_uid = 0;
    const Common::SlotId first = slots.insert(++next_uid, ImageType::Color3D);
    const u64 first_uid = slots[first].image_uid;
    CHECK(IsLiveImage(slots, first, first_uid));
    CHECK(!IsLiveImage(slots, Common::SlotId{}, 0));

    slots.erase(first);
    CHECK(!IsLiveImage(slots, first, first_uid));

    const Common::SlotId second = slots.insert(++next_uid, ImageType::Color2D);
    CHECK(second == first);
    CHECK(!IsLiveImage(slots, first, first_uid));
    CHECK(IsLiveImage(slots, second, slots[second].image_uid));
}

struct LookupEntry {
    Common::SlotId id;
    u64 uid;
};

bool LegacyLookupServes(const Common::SlotVector<SlotImage>& slots, const LookupEntry& entry) {
    return entry.id && slots.is_allocated(entry.id);
}

void FreedAndReusedSlotsNeverServeAStaleLookup() {
    Common::SlotVector<SlotImage> slots;
    u64 next_uid = 0;
    int legacy_wrong = 0;
    int wrong = 0;
    for (int round = 0; round < 2000; ++round) {
        const Common::SlotId volume = slots.insert(++next_uid, ImageType::Color3D);
        const LookupEntry entry{volume, slots[volume].image_uid};
        slots.erase(volume);
        const Common::SlotId flat = slots.insert(++next_uid, ImageType::Color2D);
        CHECK(flat == volume);
        legacy_wrong += LegacyLookupServes(slots, entry) && slots[entry.id].type != ImageType::Color3D;
        wrong += IsLiveImage(slots, entry.id, entry.uid);
        slots.erase(flat);
    }
    CHECK(legacy_wrong == 2000);
    CHECK(wrong == 0);
}

void DestructionKeepsOtherImagesLive() {
    Common::SlotVector<SlotImage> slots;
    u64 next_uid = 0;
    std::vector<LookupEntry> entries;
    for (int i = 0; i < 64; ++i) {
        const Common::SlotId id = slots.insert(++next_uid, i % 2 ? ImageType::Color3D : ImageType::Color2D);
        entries.push_back({id, slots[id].image_uid});
    }
    for (size_t i = 0; i < entries.size(); i += 3) {
        slots.erase(entries[i].id);
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        CHECK(IsLiveImage(slots, entries[i].id, entries[i].uid) == (i % 3 != 0));
    }
    for (size_t i = 0; i < entries.size(); i += 3) {
        slots.insert(++next_uid, ImageType::Color2D);
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        CHECK(IsLiveImage(slots, entries[i].id, entries[i].uid) == (i % 3 != 0));
    }
}

ViewTarget Target(ImageType dimension, u32 levels, u32 layers, u32 depth, bool array_flag,
                  bool view_flag = false) {
    return {.dimension = dimension,
            .levels = levels,
            .layers = layers,
            .depth = depth,
            .create_2d_array_compatible = array_flag,
            .create_2d_view_compatible = view_flag};
}

ViewRequest Request(ImageType type, u32 base_level, u32 levels, u32 base_layer, u32 layers) {
    return {type, base_level, levels, base_layer, layers};
}

constexpr auto ShaderUse = ViewUse::Shader;
constexpr auto TargetUse = ViewUse::Attachment;

void ViewsFollowTheImagesCreationAndTheDevice() {
    const ViewTarget volume = Target(ImageType::Color3D, 4, 1, 16, true, true);
    const ViewTarget array_only = Target(ImageType::Color3D, 4, 1, 16, true, false);
    const ViewTarget bare = Target(ImageType::Color3D, 4, 1, 16, false, false);
    const ViewTarget flat = Target(ImageType::Color2D, 5, 6, 1, false);

    CHECK(ValidateView(Request(ImageType::Color3D, 0, 4, 0, 1), volume, true) == ViewVerdict::Valid);
    CHECK(ValidateView(Request(ImageType::Color3D, 0, 4, 1, 1), volume, true) == ViewVerdict::LayerRange);
    CHECK(ValidateView(Request(ImageType::Color3D, 0, 5, 0, 1), volume, true) == ViewVerdict::LevelRange);
    CHECK(ValidateView(Request(ImageType::Color3D, 0, 1, 0, 1), flat, true) == ViewVerdict::WrongDimension);

    // A shader samples a slice of a volume as a 2D view, which needs the 2D-view create flag and
    // the device features; the slice and level are checked against the volume's depth at that level.
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 1, 15, 1), volume, true, ShaderUse) == ViewVerdict::Valid);
    CHECK(ValidateView(Request(ImageType::Color2D, 2, 1, 3, 1), volume, true, ShaderUse) == ViewVerdict::Valid);
    CHECK(ValidateView(Request(ImageType::Color2D, 2, 1, 4, 1), volume, true, ShaderUse) == ViewVerdict::LayerRange);
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 2, 0, 1), volume, true, ShaderUse) == ViewVerdict::LevelRange);
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 1, 0, 1), volume, false, ShaderUse) ==
          ViewVerdict::MissingDeviceFeature);
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 1, 0, 1), array_only, true, ShaderUse) ==
          ViewVerdict::MissingDeviceFeature);
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 1, 0, 1), bare, true, ShaderUse) ==
          ViewVerdict::MissingCreateFlag);
    CHECK(ValidateView(Request(ImageType::Color2DArray, 0, 1, 0, 4), volume, true, ShaderUse) ==
          ViewVerdict::ArrayViewOfVolume);

    // A render target writes the slices of a volume through a 2D or 2D-array view: it needs only
    // the 2D-array-compatible create flag, one level and slices inside the volume.
    CHECK(ValidateView(Request(ImageType::Color2DArray, 0, 1, 0, 16), array_only, false, TargetUse) ==
          ViewVerdict::Valid);
    CHECK(ValidateView(Request(ImageType::Color2DArray, 1, 1, 2, 6), array_only, false, TargetUse) ==
          ViewVerdict::Valid);
    CHECK(ValidateView(Request(ImageType::Color2DArray, 1, 1, 2, 7), array_only, false, TargetUse) ==
          ViewVerdict::LayerRange);
    CHECK(ValidateView(Request(ImageType::Color2DArray, 0, 2, 0, 4), array_only, false, TargetUse) ==
          ViewVerdict::LevelRange);
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 1, 7, 1), array_only, false, TargetUse) ==
          ViewVerdict::Valid);
    CHECK(ValidateView(Request(ImageType::Color2DArray, 0, 1, 0, 4), bare, false, TargetUse) ==
          ViewVerdict::MissingCreateFlag);
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 1, 0, 1), bare, false, TargetUse) ==
          ViewVerdict::MissingCreateFlag);
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 1, 0, 1),
                       Target(ImageType::Color3D, 4, 1, 16, false, true), false, TargetUse) ==
          ViewVerdict::Valid);

    CHECK(ValidateView(Request(ImageType::Color2D, 4, 1, 0, 1), flat, true) == ViewVerdict::Valid);
    CHECK(ValidateView(Request(ImageType::Color2D, 5, 1, 0, 1), flat, true) == ViewVerdict::LevelRange);
    CHECK(ValidateView(Request(ImageType::Color2DArray, 0, 5, 2, 4), flat, true) == ViewVerdict::Valid);
    CHECK(ValidateView(Request(ImageType::Color2DArray, 0, 5, 3, 4), flat, true) == ViewVerdict::LayerRange);
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 0, 0, 1), flat, true) == ViewVerdict::LevelRange);
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 1, 0, 0), flat, true) == ViewVerdict::LayerRange);
    CHECK(ValidateView(Request(ImageType::Color2DMsaa, 0, 1, 0, 1), flat, true) == ViewVerdict::Valid);
    CHECK(ValidateView(Request(ImageType::Color1D, 0, 1, 0, 1), flat, true) == ViewVerdict::WrongDimension);
    CHECK(ValidateView(Request(ImageType::Color2DArray, 0, 5, 2, 4), flat, false, TargetUse) ==
          ViewVerdict::Valid);
}

// Every combination of view type, image dimension, create flags, device support and use: a view
// is accepted only when all of Vulkan's conditions hold.
void ViewMatrixAcceptsOnlyWhatVulkanAllows() {
    const ImageType types[] = {ImageType::Color1D, ImageType::Color1DArray, ImageType::Color2D,
                               ImageType::Color2DArray, ImageType::Color2DMsaa, ImageType::Color3D};
    const ImageType dimensions[] = {ImageType::Color1D, ImageType::Color2D, ImageType::Color3D};
    int accepted = 0;
    for (const ImageType type : types) {
        for (const ImageType dimension : dimensions) {
            for (const bool array_flag : {false, true}) {
                for (const bool view_flag : {false, true}) {
                    for (const bool feature : {false, true}) {
                        for (const ViewUse use : {ShaderUse, TargetUse}) {
                            const bool volume = dimension == ImageType::Color3D;
                            const ViewTarget image = Target(dimension, 3, volume ? 1 : 2, volume ? 8 : 1,
                                                            array_flag, view_flag);
                            const auto verdict =
                                ValidateView(Request(type, 0, 1, 0, 1), image, feature, use);
                            const bool of_volume = volume && type != ImageType::Color3D;
                            const bool array = IsArrayViewType(type);
                            const bool created =
                                !of_volume || (array ? array_flag : (array_flag || view_flag));
                            const bool bound = !of_volume || use == TargetUse ||
                                               (!array && view_flag && feature);
                            const bool allowed = IsViewTypeCompatible(type, dimension) && created && bound;
                            CHECK((verdict == ViewVerdict::Valid) == allowed);
                            accepted += verdict == ViewVerdict::Valid;
                        }
                    }
                }
            }
        }
    }
    // Of the 16 flag, feature and use combinations: always valid are 1D and 1D-array views of 1D (2 types),
    // 2D, 2D-array and MSAA views of 2D (3) and the 3D view of a volume (1); a 2D or MSAA view of a volume
    // needs a target with either flag (6) or a shader with the view flag and feature (2); a 2D-array view
    // of a volume needs a target with the array flag (4).
    CHECK(accepted == 32 + 48 + 16 + 2 * (6 + 2) + 4);
}

// The dimension-only rule the cache used to apply accepted a 2D view of a volume whatever the image
// was created with and the device enables.
void DimensionOnlyRuleWasNotEnough() {
    const ViewTarget bare = Target(ImageType::Color3D, 1, 1, 4, false);
    CHECK(IsViewTypeCompatible(ImageType::Color2D, ImageType::Color3D));
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 1, 0, 1), bare, true) != ViewVerdict::Valid);
    CHECK(ValidateView(Request(ImageType::Color2D, 0, 1, 0, 1), Target(ImageType::Color3D, 1, 1, 4, true, true),
                       false) != ViewVerdict::Valid);
}

ImageInfo AliasInfo(ImageType type, u32 width, u32 height, u32 depth, u32 layers) {
    ImageInfo info{};
    info.type = type;
    info.guest_address = 0x4000;
    info.guest_size = 0x10000;
    info.pixel_format = vk::Format::eR8G8B8A8Unorm;
    info.size = {width, height, depth};
    info.resources = {1, layers};
    info.num_bits = 32;
    info.pitch = width;
    info.tile_mode = AmdGpu::TileMode::Thin1DThin;
    info.array_mode = AmdGpu::ArrayMode::Array1DTiledThin1;
    return info;
}

bool LegacyAliasNeedsEqualTypes(const ImageInfo& a, const ImageInfo& b) {
    return a.type == b.type;
}

void SliceLayoutsAliasAcrossDimensions() {
    const ImageInfo flat = AliasInfo(ImageType::Color2D, 64, 64, 1, 8);
    const ImageInfo volume = AliasInfo(ImageType::Color3D, 64, 64, 8, 1);
    CHECK(!LegacyAliasNeedsEqualTypes(flat, volume));
    const auto to_volume = GetAliasCopyExtent(flat, volume);
    const auto to_flat = GetAliasCopyExtent(volume, flat);
    CHECK(to_volume && to_flat);
    if (to_volume && to_flat) {
        CHECK(to_volume->width == 64 && to_volume->height == 64 && to_volume->depth == 8);
        CHECK(to_flat->width == 64 && to_flat->height == 64 && to_flat->depth == 8);
        const auto up = MakeAliasCopyRegion(flat, volume, *to_volume);
        CHECK(up.src_layers == 8 && up.dst_layers == 1 && up.extent.depth == 8);
        const auto down = MakeAliasCopyRegion(volume, flat, *to_flat);
        CHECK(down.src_layers == 1 && down.dst_layers == 8 && down.extent.depth == 8);
    }
    const auto same = MakeAliasCopyRegion(flat, AliasInfo(ImageType::Color2D, 64, 64, 1, 4),
                                          {64, 64, 1});
    CHECK(same.src_layers == 4 && same.dst_layers == 4);
    const auto same_volume = GetAliasCopyExtent(volume, AliasInfo(ImageType::Color3D, 64, 64, 8, 1));
    CHECK(same_volume && same_volume->depth == 8);
}

void MemoryLaidOutDifferentlyDoesNotAlias() {
    const ImageInfo flat = AliasInfo(ImageType::Color2D, 64, 64, 1, 8);
    ImageInfo volume = AliasInfo(ImageType::Color3D, 64, 64, 8, 1);
    CHECK(GetAliasCopyExtent(flat, volume));

    ImageInfo other = volume;
    other.guest_size = 0x20000;
    CHECK(!GetAliasCopyExtent(flat, other) && !GetAliasCopyExtent(other, flat));
    other = volume;
    other.size.depth = 7;
    CHECK(!GetAliasCopyExtent(flat, other));
    other = volume;
    other.tile_mode = AmdGpu::TileMode::Thin2DThin;
    CHECK(!GetAliasCopyExtent(flat, other));
    other = volume;
    other.array_mode = AmdGpu::ArrayMode::Array2DTiledThin1;
    CHECK(!GetAliasCopyExtent(flat, other));
    other = volume;
    other.pixel_format = vk::Format::eR16G16Sfloat;
    CHECK(!GetAliasCopyExtent(flat, other));
    other = volume;
    other.resources.levels = 2;
    CHECK(!GetAliasCopyExtent(flat, other));
    other = volume;
    other.size.width = 32;
    CHECK(!GetAliasCopyExtent(flat, other));
    other = volume;
    other.pitch = 128;
    CHECK(!GetAliasCopyExtent(flat, other));
    ImageInfo cube = flat;
    cube.resources.layers = 6;
    CHECK(!GetAliasCopyExtent(cube, volume));
    CHECK(!GetAliasCopyExtent(AliasInfo(ImageType::Color1D, 64, 1, 1, 1), flat));
}

// Allocate, free and request images of both dimensions over one address, as a pool does: a lookup
// only ever picks a live image the request can use, never one from a freed slot.
void RepeatedOverlappingAllocationsOnlyServeUsableImages() {
    Common::SlotVector<SlotImage> slots;
    u64 next_uid = 0;
    std::vector<LookupEntry> live;
    std::mt19937_64 random{9};
    int served = 0;
    for (int round = 0; round < 4000; ++round) {
        const ImageType type = random() & 1 ? ImageType::Color3D : ImageType::Color2D;
        if (live.size() > 12 || (random() % 3 == 0 && !live.empty())) {
            const size_t victim = random() % live.size();
            slots.erase(live[victim].id);
            live.erase(live.begin() + victim);
        } else {
            const Common::SlotId id = slots.insert(++next_uid, type);
            live.push_back({id, slots[id].image_uid});
        }
        const ImageType requested = random() & 1 ? ImageType::Color3D : ImageType::Color2D;
        const Extent3D size{1, 1, 1};
        for (const LookupEntry& entry : live) {
            CHECK(IsLiveImage(slots, entry.id, entry.uid));
            const ImageType cached = slots[entry.id].type;
            if (IsExactTypeMatch(requested, cached, size)) {
                ++served;
                const ViewTarget image = Target(cached, 1, 1, 1, cached == ImageType::Color3D);
                CHECK(ValidateView(Request(requested, 0, 1, 0, 1), image, true, TargetUse) ==
                      ViewVerdict::Valid);
            }
        }
    }
    CHECK(served > 0);
}

// The first IsUpToDate: it ignored the content check of an image the guest rewrites without faults.
bool LegacyIsUpToDate(const Image& image, u64 gc_tick) {
    constexpr u32 Mask = ImageFlagBits::Dirty | ImageFlagBits::Registered | ImageFlagBits::Aliased;
    return (u32(image.flags) & Mask) == ImageFlagBits::Registered && image.track_addr == image.guest_begin &&
           image.track_addr_end == image.guest_end && image.lru_touched_tick == gc_tick;
}

void RewrittenTablesAreVerifiedByEveryBindingPath() {
    ImageInfo info{};
    info.guest_address = 0x11280c8100;
    info.guest_size = 2048;
    Image image{info};
    constexpr u64 tick = 40;
    image.flags = ImageFlagBits::Registered;
    image.track_addr = image.guest_begin;
    image.track_addr_end = image.guest_end;
    image.lru_touched_tick = tick;
    CHECK(IsImageCurrent(image, tick) && LegacyIsUpToDate(image, tick));

    image.cpu_rewritten = true;
    image.rewrite_tick = tick - 1;
    CHECK(LegacyIsUpToDate(image, tick));
    CHECK(!IsImageCurrent(image, tick));
    image.rewrite_tick = tick;
    CHECK(IsImageCurrent(image, tick));
    CHECK(!IsImageCurrent(image, tick + 1));

    image.cpu_rewritten = false;
    for (const ImageFlagBits dirty : {ImageFlagBits::MaybeCpuDirty, ImageFlagBits::CpuDirty, ImageFlagBits::GpuDirty,
                                      ImageFlagBits::Aliased}) {
        image.flags = ImageFlagBits::Registered | dirty;
        CHECK(!IsImageCurrent(image, tick));
    }
    image.flags = ImageFlagBits::Empty;
    CHECK(!IsImageCurrent(image, tick));
    image.flags = ImageFlagBits::Registered;
    image.track_addr_end = image.guest_end - 4096;
    CHECK(!IsImageCurrent(image, tick));
    image.track_addr_end = image.guest_end;
    image.track_addr = 0;
    CHECK(!IsImageCurrent(image, tick));
    image.track_addr = image.guest_begin;
    image.lru_touched_tick = tick - 1;
    CHECK(!IsImageCurrent(image, tick));
}

// The v0.2.2 tables of alienation_305: 2048 bytes at offset 0x100 of a page the guest also writes elsewhere. A write
// next to the image unprotects the page, so the page's snapshot must cover every byte of the image; an image across
// a page boundary keeps its own part of each page.
void SharedPageImagesAreRecheckedWhole() {
    constexpr VAddr page = 0x11280c8000;
    constexpr VAddr next = page + 4096;
    const RecheckRange head = HeadRecheckRange(page + 0x100, page + 0x900, next);
    const RecheckRange tail = TailRecheckRange(page + 0x100, page + 0x900, page);
    CHECK((head == RecheckRange{page + 0x100, page + 0x900}));
    CHECK((tail == RecheckRange{page + 0x100, page + 0x900}));
    CHECK(!head.Empty() && !tail.Empty());

    const RecheckRange across_head = HeadRecheckRange(page + 0xC00, next + 0x400, next);
    const RecheckRange across_tail = TailRecheckRange(page + 0xC00, next + 0x400, next);
    CHECK((across_head == RecheckRange{page + 0xC00, next}));
    CHECK((across_tail == RecheckRange{next, next + 0x400}));

    const RecheckRange page_aligned_end = TailRecheckRange(page + 0x100, next, next);
    CHECK(page_aligned_end.Empty());
}

int main() {
    AgesShrinkWithPressure();
    NonPressuredPassesWaitBetweenCollections();
    PassStopsBelowTheTrigger();
    CriticalPressureEvictsRecentImages();
    PinnedImagesDoNotStopEviction();
    PressuredPassesReachPastPinnedPrefix();
    LowVramUltrawideStaysUnderTheDeviceBudget();
    FreedEntriesStayFreed();
    ScanStopsWhenAsked();
    ConcurrentTouchAndFreeKeepTheListWhole();
    FrameImagesFallBackLikeOtherImages();
    SuboptimalImagesArePresented();
    SamplersOutliveTheirDraws();
    SamplerStressStaysBoundedAndSafe();
    SamplerRetirementCoversDrawsAfterASubmit();
    SamplerRetirementStressAndStall();
    SamplerEvictionRetiresThroughTheScheduler();
    ImageFallbackKeepsItsRequirements();
    BufferFallbackRetriesOnlyBudgetRefusals();
    MemoryFallbackWarningsAreBounded();
    EvictionVerdictsKeepTheCacheRule();
    EvictionHistoryFindsRecreatedImages();
    PressureSummaryFitsTheBugReportLog();
    PressureSummaryLineIsExact();
    GcThresholdsPerDeviceBudget();
    PressureMarkAccountsForFixedUsage();
    FixedUsageNoLongerChurnsTheWorkingSet();
    RaisedMarkKeepsTheBudgetUnderStreaming();
    RestoredSrtWalkersAreFaultHandled();
    GcLimitsFollowTheLiveBudget();
    DiscreteMarksFollowTheLiveBudget();
    DiscreteMarksPerBudget();
    ReportWorkingSetStaysResident();
    TemporaryShortageRecovers();
    MemorySnapshotLine();
    LiveBudgetBelowCriticalKeepsUsageUnderIt();
    RecoveryPassEvictsEverythingOldEnough();
    PressureSummaryNamesBackingAndRecoveries();
    CollectorUsesTheLiveBudget();
    SustainedCriticalPressurePreventsThrashing();
    PendingReleaseAndBudgetChangesStayBounded();
    BelowPressureFloorPreventsChurnOnEightGibBudget();
    ViewTypesFollowVulkansRules();
    SingleTexelDoesNotBorrowAnImageTypeVulkanRejects();
    ReusedAddressServesOnlyCompatibleRequests();
    RememberedImagesAreNamedBySlotAndUid();
    FreedAndReusedSlotsNeverServeAStaleLookup();
    DestructionKeepsOtherImagesLive();
    ViewsFollowTheImagesCreationAndTheDevice();
    ViewMatrixAcceptsOnlyWhatVulkanAllows();
    DimensionOnlyRuleWasNotEnough();
    SliceLayoutsAliasAcrossDimensions();
    MemoryLaidOutDifferentlyDoesNotAlias();
    RepeatedOverlappingAllocationsOnlyServeUsableImages();
    RewrittenTablesAreVerifiedByEveryBindingPath();
    SharedPageImagesAreRecheckedWhole();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
