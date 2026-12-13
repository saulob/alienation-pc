// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "aln_gpu_time.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Semaphore;

/// aln: GPU timestamps of the draw scheduler's submissions (AlnGpuTime). Results are read only for ticks the timeline
/// semaphore already reported complete, so nothing here waits for the GPU.
class GpuTimeQueries {
public:
    /// Null when the graphics queue has no timestamps.
    static std::unique_ptr<GpuTimeQueries> Create(const Instance& instance);

    /// Right after the command buffer began, outside any render pass.
    void Begin(vk::CommandBuffer cmdbuf);
    /// Right before the command buffer ends, outside any render pass; `tick` is what its submission signals.
    void End(vk::CommandBuffer cmdbuf, u64 tick);
    /// After a submission: takes the results of every completed one.
    void Collect(const Semaphore& semaphore);
    /// The query a segment of `label` writes, when this submission samples categories.
    std::optional<u32> Reserve(AlnGpuTime::Label label);
    [[nodiscard]] bool Sampling() const noexcept {
        return sampling.load(std::memory_order_relaxed);
    }
    void EndFrame(u64 open_incident);

    [[nodiscard]] vk::QueryPool Pool() const noexcept {
        return *pool;
    }

private:
    static constexpr u32 NumBlocks = 128;
    static constexpr u32 BlockQueries = 256;

    struct Block {
        u64 tick = 0;
        u32 used = 0;
        bool pending = false;
        bool detailed = false;
        std::vector<AlnGpuTime::Label> labels;
    };

    GpuTimeQueries(vk::Device device, vk::UniqueQueryPool pool, AlnGpuTime::Clock clock);
    void Read(Block& block, u32 index);

    vk::Device device;
    vk::UniqueQueryPool pool;
    AlnGpuTime::Clock clock;
    AlnGpuTime::Extender extender;
    AlnGpuTime::BusyUnion busy;
    AlnGpuTime::DetailPolicy policy;
    std::mutex mutex;
    std::vector<Block> blocks{NumBlocks};
    std::deque<u32> pending;
    std::optional<u32> open;
    u32 next = 0;
    bool post_process = false;
    bool next_detailed = false;
    bool frame_detailed = false;
    std::atomic<bool> sampling{false};
    std::vector<u64> stamps;
};

} // namespace Vulkan
