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

#include "common/lru_cache.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_gc.h"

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
}

} // namespace

int main() {
    AgesShrinkWithPressure();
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
    EvictionVerdictsKeepTheCacheRule();
    EvictionHistoryFindsRecreatedImages();
    PressureSummaryFitsTheBugReportLog();
    PressureSummaryLineIsExact();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
