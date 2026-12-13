// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdio>

#include "video_core/renderer_vulkan/vk_gpu_time.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

namespace Vulkan {

std::unique_ptr<GpuTimeQueries> GpuTimeQueries::Create(const Instance& instance) {
    const vk::PhysicalDevice physical = instance.GetPhysicalDevice();
    const auto families = physical.getQueueFamilyProperties();
    const u32 family = instance.GetGraphicsQueueFamilyIndex();
    const float period = physical.getProperties().limits.timestampPeriod;
    const u32 bits = family < families.size() ? families[family].timestampValidBits : 0;
    if (bits == 0 || period <= 0.0f) {
        std::printf("GPU time: not measured (the graphics queue has no timestamps)\n");
        return nullptr;
    }
    const vk::QueryPoolCreateInfo info = {
        .queryType = vk::QueryType::eTimestamp,
        .queryCount = NumBlocks * BlockQueries,
    };
    auto [result, pool] = instance.GetDevice().createQueryPoolUnique(info);
    if (result != vk::Result::eSuccess) {
        std::printf("GPU time: not measured (query pool: %s)\n", vk::to_string(result).c_str());
        return nullptr;
    }
    const AlnGpuTime::Clock clock{double(period), bits >= 64 ? ~u64{0} : (u64{1} << bits) - 1};
    std::printf("GPU time: timestamps on every draw submission (%.2f ns a tick, %u valid bits)\n", double(period),
                bits);
    return std::unique_ptr<GpuTimeQueries>(new GpuTimeQueries(instance.GetDevice(), std::move(pool), clock));
}

GpuTimeQueries::GpuTimeQueries(vk::Device device_, vk::UniqueQueryPool pool_, AlnGpuTime::Clock clock_)
    : device{device_}, pool{std::move(pool_)}, clock{clock_}, extender{clock_.mask} {
    for (Block& block : blocks) {
        block.labels.reserve(BlockQueries);
    }
    stamps.reserve(BlockQueries);
}

void GpuTimeQueries::Begin(vk::CommandBuffer cmdbuf) {
    std::scoped_lock lock{mutex};
    open.reset();
    post_process = false;
    Block& block = blocks[next];
    if (block.pending) {
        // Every block is still in flight: this submission goes untimed rather than waiting.
        AlnGpuTime::counters.untimed.fetch_add(1, std::memory_order_relaxed);
        sampling.store(false, std::memory_order_relaxed);
        return;
    }
    const u32 index = next;
    next = (next + 1) % NumBlocks;
    block.used = 1;
    block.detailed = next_detailed;
    block.labels.assign(1, AlnGpuTime::Label{});
    cmdbuf.resetQueryPool(*pool, index * BlockQueries, BlockQueries);
    cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eTopOfPipe, *pool, index * BlockQueries);
    open = index;
    sampling.store(block.detailed, std::memory_order_relaxed);
}

std::optional<u32> GpuTimeQueries::Reserve(AlnGpuTime::Label label) {
    using AlnGpuTime::Category;
    std::scoped_lock lock{mutex};
    if (!open) {
        return std::nullopt;
    }
    Block& block = blocks[*open];
    if (!block.detailed || block.used + 1 >= BlockQueries) {
        return std::nullopt; // the rest of a full block goes to its last label
    }
    if (label.category == Category::PostProcess) {
        post_process = true;
    } else if (post_process && (label.category == Category::RenderPass || label.category == Category::Other)) {
        label.category = Category::PostProcess;
    }
    block.labels.push_back(label);
    return *open * BlockQueries + block.used++;
}

void GpuTimeQueries::End(vk::CommandBuffer cmdbuf, u64 tick) {
    std::scoped_lock lock{mutex};
    sampling.store(false, std::memory_order_relaxed);
    if (!open) {
        return;
    }
    Block& block = blocks[*open];
    cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, *pool, *open * BlockQueries + block.used++);
    block.tick = tick;
    block.pending = true;
    pending.push_back(*open);
    open.reset();
}

void GpuTimeQueries::Collect(const Semaphore& semaphore) {
    std::scoped_lock lock{mutex};
    while (!pending.empty()) {
        const u32 index = pending.front();
        Block& block = blocks[index];
        if (!semaphore.IsFree(block.tick)) {
            return;
        }
        Read(block, index);
        block.pending = false;
        pending.pop_front();
    }
}

void GpuTimeQueries::Read(Block& block, u32 index) {
    auto& counters = AlnGpuTime::counters;
    stamps.resize(block.used);
    // The tick has signalled, so every stamp of the block is available: no wait flag.
    const vk::Result result =
        device.getQueryPoolResults(*pool, index * BlockQueries, block.used, block.used * sizeof(u64), stamps.data(),
                                   sizeof(u64), vk::QueryResultFlagBits::e64);
    if (result != vk::Result::eSuccess) {
        counters.untimed.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const u64 begin = extender.Extend(stamps.front());
    const u64 end = extender.Extend(stamps.back());
    const u64 busy_ticks = busy.Add(begin, end);
    counters.busy_ns.fetch_add(u64(double(busy_ticks) * clock.ns_per_tick), std::memory_order_relaxed);
    counters.timed.fetch_add(1, std::memory_order_relaxed);
    if (!block.detailed) {
        return;
    }
    counters.detail_busy_ns.fetch_add(clock.Ns(stamps.front(), stamps.back()), std::memory_order_relaxed);
    std::scoped_lock shared_lock{AlnGpuTime::shared.mutex};
    AlnGpuTime::ChargeDetailed(stamps, block.labels, clock, counters, AlnGpuTime::shared.shaders);
}

void GpuTimeQueries::EndFrame(u64 open_incident) {
    std::scoped_lock lock{mutex};
    if (frame_detailed) {
        AlnGpuTime::counters.detail_frames.fetch_add(1, std::memory_order_relaxed);
        std::scoped_lock shared_lock{AlnGpuTime::shared.mutex};
        ++AlnGpuTime::shared.shader_frames;
    }
    next_detailed = policy.NextFrame(open_incident);
    if (next_detailed && policy.TakeNewIncident()) {
        std::scoped_lock shared_lock{AlnGpuTime::shared.mutex};
        AlnGpuTime::shared.shaders.Reset();
        AlnGpuTime::shared.shader_frames = 0;
    }
    frame_detailed = next_detailed;
}

} // namespace Vulkan
