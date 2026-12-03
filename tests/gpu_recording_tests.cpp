// Deferred Vulkan command recording tests: chunk order, command lifetime and owned captures, replay-side dynamic
// rendering pairing and the recording owner handoff. No Vulkan device: the commands record nothing.
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

#include "video_core/renderer_vulkan/vk_bound_state.h"
#include "video_core/renderer_vulkan/vk_recording_state.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

// Normally the loader's: this test links the video core without it.
extern "C" {
std::uint64_t runtime_disabled_optimizations = 0;
}

namespace {

using Vulkan::BoundState;
using Vulkan::DynamicState;
using Vulkan::RecordChunk;
using Vulkan::RecordingOwner;
using Vulkan::RenderingScope;

int g_checks = 0;
int g_failures = 0;
std::vector<int> executed;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ++g_failures;                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
        }                                                                                                      \
    } while (0)

void CommandsRunInRecordedOrder() {
    auto chunk = std::make_unique<RecordChunk>();
    std::vector<int> order;
    for (int i = 0; i < 100; ++i) {
        CHECK(chunk->Push([&order, i](vk::CommandBuffer) { order.push_back(i); },
                          std::source_location::current()));
    }
    chunk->Execute(vk::CommandBuffer{});
    bool ordered = order.size() == 100;
    for (int i = 0; ordered && i < 100; ++i) {
        ordered = order[i] == i;
    }
    CHECK(ordered);
    CHECK(chunk->Empty());
    CHECK(chunk->Size() == 0);
}

void CapturesLiveUntilTheCommandRuns() {
    auto chunk = std::make_unique<RecordChunk>();
    std::weak_ptr<int> watch;
    int seen = 0;
    {
        auto owned = std::make_shared<int>(42);
        watch = owned;
        CHECK(chunk->Push([owned, &seen](vk::CommandBuffer) { seen = *owned; },
                          std::source_location::current()));
    }
    CHECK(!watch.expired());
    chunk->Execute(vk::CommandBuffer{});
    CHECK(seen == 42);
    CHECK(watch.expired());
}

void DataSharesTheChunkWithItsCommand() {
    auto chunk = std::make_unique<RecordChunk>();
    auto* data = static_cast<u32*>(chunk->Allocate(64 * sizeof(u32), alignof(u32)));
    CHECK(data != nullptr);
    for (u32 i = 0; i < 64; ++i) {
        data[i] = i * 3;
    }
    u32 sum = 0;
    CHECK(chunk->Push(
        [data, &sum](vk::CommandBuffer) {
            for (u32 i = 0; i < 64; ++i) {
                sum += data[i];
            }
        },
        std::source_location::current()));
    chunk->Execute(vk::CommandBuffer{});
    CHECK(sum == 3 * (63 * 64 / 2));
}

void FullChunkRefusesAndKeepsItsCommands() {
    auto chunk = std::make_unique<RecordChunk>();
    int runs = 0;
    CHECK(chunk->Allocate(RecordChunk::Capacity - 64, 8) != nullptr);
    struct Big {
        char bytes[256];
    };
    const Big big{};
    CHECK(!chunk->Push([big, &runs](vk::CommandBuffer) { runs += big.bytes[0] + 1; },
                       std::source_location::current()));
    chunk->Execute(vk::CommandBuffer{});
    CHECK(runs == 0);
    CHECK(chunk->Push([&runs](vk::CommandBuffer) { ++runs; }, std::source_location::current()));
    chunk->Execute(vk::CommandBuffer{});
    CHECK(runs == 1);
}

void RenderingScopePairing() {
    RenderingScope scope;
    CHECK(!scope.End());
    CHECK(!scope.Begin());
    CHECK(scope.IsOpen());
    CHECK(scope.Begin());
    CHECK(scope.End());
    CHECK(!scope.IsOpen());
    CHECK(!scope.End());
    CHECK(!scope.Begin());
    scope.Reset();
    CHECK(!scope.IsOpen());
    CHECK(!scope.End());
}

void RecordingOwnerHandoff() {
    RecordingOwner owner;
    CHECK(owner.Owner() == 0);
    CHECK(owner.Allows(10));
    CHECK(owner.Owner() == 10);
    CHECK(owner.Allows(10));
    CHECK(!owner.Allows(20));
    owner.Claim(20);
    CHECK(owner.Allows(20));
    CHECK(!owner.Allows(10));
    CHECK(owner.Owner() == 20);
}

// Stage A and stage B alternate as the only producer, handing over through an atomic position like the draw
// pipe's published/consumed counters. Every command must replay once, in order, and the owner must never
// refuse the thread whose turn it is.
void TwoProducersHandOffInTurns() {
    constexpr int Rounds = 2000;
    constexpr int PerTurn = 7;
    RecordingOwner owner;
    auto chunk = std::make_unique<RecordChunk>();
    std::atomic<int> turn{0};
    std::atomic<int> refused{0};
    int next = 0;
    const auto produce = [&](u32 tid, int who) {
        for (int round = 0; round < Rounds; ++round) {
            while (turn.load(std::memory_order_acquire) != who + 2 * round) {
                std::this_thread::yield();
            }
            owner.Claim(tid);
            for (int i = 0; i < PerTurn; ++i) {
                if (!owner.Allows(tid)) {
                    refused.fetch_add(1);
                }
                const int value = next++;
                if (!chunk->Push([&order = executed, value](vk::CommandBuffer) { order.push_back(value); },
                                 std::source_location::current())) {
                    chunk->Execute(vk::CommandBuffer{});
                    CHECK(chunk->Push([&order = executed, value](vk::CommandBuffer) { order.push_back(value); },
                                      std::source_location::current()));
                }
            }
            turn.fetch_add(1, std::memory_order_release);
        }
    };
    std::thread a{produce, 1u, 0};
    std::thread b{produce, 2u, 1};
    a.join();
    b.join();
    chunk->Execute(vk::CommandBuffer{});
    CHECK(refused.load() == 0);
    CHECK(executed.size() == size_t(2 * Rounds * PerTurn));
    bool ordered = true;
    for (size_t i = 0; ordered && i < executed.size(); ++i) {
        ordered = executed[i] == int(i);
    }
    CHECK(ordered);
    CHECK(owner.Changes() >= u64(2 * Rounds - 1));
}

// A thread that does not hold the turn is refused: this is what turns a cross-thread record into a failure.
void ForeignThreadIsRefusedWhileOwnerRecords() {
    RecordingOwner owner;
    owner.Claim(1);
    std::atomic<bool> refused{false};
    std::thread other{[&] { refused = !owner.Allows(2); }};
    other.join();
    CHECK(refused.load());
    CHECK(owner.Owner() == 1);
    CHECK(owner.Allows(1));
}

template <typename Handle>
Handle FakeHandle(u64 value) {
    return Handle{reinterpret_cast<typename Handle::NativeType>(static_cast<uintptr_t>(value))};
}

void BoundStateDeduplicatesAndInvalidates() {
    BoundState state;
    const auto gfx1 = FakeHandle<vk::Pipeline>(0x1001);
    const auto gfx2 = FakeHandle<vk::Pipeline>(0x1002);
    const auto sq = FakeHandle<vk::Pipeline>(0x1003);
    const auto cs1 = FakeHandle<vk::Pipeline>(0x2001);
    const auto cs2 = FakeHandle<vk::Pipeline>(0x2002);

    CHECK(state.BindGraphicsPipeline(gfx1));
    CHECK(!state.BindGraphicsPipeline(gfx1));
    CHECK(state.BindGraphicsPipeline(gfx2));
    state.NoteGraphicsPipeline(sq);
    CHECK(state.BindGraphicsPipeline(gfx2));
    CHECK(!state.BindGraphicsPipeline(gfx2));

    CHECK(state.BindComputePipeline(cs1));
    CHECK(!state.BindComputePipeline(cs1));
    CHECK(state.BindComputePipeline(cs2));
    state.InvalidateCompute();
    CHECK(state.BindComputePipeline(cs2));
    CHECK(!state.BindGraphicsPipeline(gfx2));

    const std::array bindings1{
        vk::VertexInputBindingDescription2EXT{.binding = 0, .stride = 32, .inputRate = vk::VertexInputRate::eVertex, .divisor = 1},
        vk::VertexInputBindingDescription2EXT{.binding = 1, .stride = 16, .inputRate = vk::VertexInputRate::eInstance, .divisor = 1},
    };
    auto bindings2 = bindings1;
    bindings2[0].stride = 48;
    const std::array attrs1{
        vk::VertexInputAttributeDescription2EXT{.location = 0, .binding = 0, .format = vk::Format::eR32G32B32Sfloat, .offset = 0},
        vk::VertexInputAttributeDescription2EXT{.location = 1, .binding = 1, .format = vk::Format::eR32G32Sfloat, .offset = 0},
    };
    CHECK(state.SetVertexInput(bindings1, attrs1));
    CHECK(!state.SetVertexInput(bindings1, attrs1));
    CHECK(state.SetVertexInput(bindings2, attrs1));
    CHECK(!state.SetVertexInput(bindings2, attrs1));

    const std::array bufs1{FakeHandle<vk::Buffer>(0x3001), FakeHandle<vk::Buffer>(0x3002)};
    const std::array offs1{vk::DeviceSize{0}, vk::DeviceSize{4096}};
    const std::array offs2{vk::DeviceSize{64}, vk::DeviceSize{4096}};
    const std::array sizes1{vk::DeviceSize{1024}, vk::DeviceSize{2048}};
    const std::array strides1{vk::DeviceSize{32}, vk::DeviceSize{16}};
    CHECK(state.SetVertexBuffers(bufs1, offs1));
    CHECK(!state.SetVertexBuffers(bufs1, offs1));
    CHECK(state.SetVertexBuffers(bufs1, offs2));
    CHECK(state.SetVertexBuffers2(bufs1, offs2, sizes1, strides1));
    CHECK(!state.SetVertexBuffers2(bufs1, offs2, sizes1, strides1));

    const auto idx1 = FakeHandle<vk::Buffer>(0x4001);
    CHECK(state.SetIndexBuffer(idx1, 0, 512, vk::IndexType::eUint16, true));
    CHECK(!state.SetIndexBuffer(idx1, 0, 512, vk::IndexType::eUint16, true));
    CHECK(state.SetIndexBuffer(idx1, 0, 1024, vk::IndexType::eUint16, true));
    CHECK(state.SetIndexBuffer(idx1, 0, 1024, vk::IndexType::eUint16, false));
    CHECK(!state.SetIndexBuffer(idx1, 0, 2048, vk::IndexType::eUint16, false));

    const auto layout1 = FakeHandle<vk::PipelineLayout>(0x5001);
    const auto layout2 = FakeHandle<vk::PipelineLayout>(0x5002);
    std::array<u32, 32> push1{};
    push1[0] = 0x12345678u;
    auto push2 = push1;
    push2[5] = 0x99u;
    CHECK(state.SetPushConstants(layout1, vk::ShaderStageFlagBits::eAllGraphics, push1.data(), sizeof(push1)));
    CHECK(!state.SetPushConstants(layout1, vk::ShaderStageFlagBits::eAllGraphics, push1.data(), sizeof(push1)));
    CHECK(state.SetPushConstants(layout1, vk::ShaderStageFlagBits::eAllGraphics, push2.data(), sizeof(push2)));
    CHECK(state.SetPushConstants(layout2, vk::ShaderStageFlagBits::eAllGraphics, push2.data(), sizeof(push2)));
    state.InvalidatePushConstants();
    CHECK(state.SetPushConstants(layout2, vk::ShaderStageFlagBits::eAllGraphics, push2.data(), sizeof(push2)));

    state.Invalidate();
    CHECK(state.BindGraphicsPipeline(gfx2));
    CHECK(state.BindComputePipeline(cs2));
    CHECK(state.SetVertexInput(bindings2, attrs1));
    CHECK(state.SetVertexBuffers(bufs1, offs2));
    CHECK(state.SetIndexBuffer(idx1, 0, 1024, vk::IndexType::eUint16, false));
    CHECK(state.SetPushConstants(layout2, vk::ShaderStageFlagBits::eAllGraphics, push2.data(), sizeof(push2)));
}

void DynamicStateCommitWithSkipsCleanStateAndClearsFeedbackLoop() {
    DynamicState ds{};
    ds.Invalidate();
    u32 emitted = 0;
    ds.CommitWith(false, false, false, [&](auto&&) { ++emitted; });
    CHECK(emitted > 0);
    CHECK(!ds.AnyDirty());

    u32 second_emitted = 0;
    ds.CommitWith(false, false, false, [&](auto&&) { ++second_emitted; });
    CHECK(second_emitted == 0);
}

void HeavySceneRecordingBenchmark() {
    struct Metrics {
        u64 recorded_commands = 0;
        u64 chunk_bytes = 0;
        u64 chunk_flushes = 0;
        u64 bind_pipeline_calls = 0;
        u64 vertex_input_calls = 0;
        u64 vertex_buffer_calls = 0;
        u64 index_buffer_calls = 0;
        u64 push_constant_calls = 0;
        double ns_per_draw = 0.0;
    };

    const auto run_workload = [](u32 draws_per_frame, bool deduplicate) -> Metrics {
        constexpr u32 Frames = 40;
        auto chunk = std::make_unique<RecordChunk>();
        Metrics m{};
        const auto origin = std::source_location::current();
        const auto push_cmd = [&](auto&& fn) {
            if (!chunk->Push(fn, origin)) {
                m.chunk_bytes += chunk->Size();
                ++m.chunk_flushes;
                chunk->Execute(vk::CommandBuffer{});
                CHECK(chunk->Push(fn, origin));
            }
            ++m.recorded_commands;
        };
        const auto alloc_bytes = [&](size_t bytes, size_t align) {
            void* p = chunk->Allocate(bytes, align);
            if (!p) {
                m.chunk_bytes += chunk->Size();
                ++m.chunk_flushes;
                chunk->Execute(vk::CommandBuffer{});
                p = chunk->Allocate(bytes, align);
                CHECK(p != nullptr);
            }
            return p;
        };

        std::array<vk::VertexInputBindingDescription2EXT, 4> bindings{};
        std::array<vk::VertexInputAttributeDescription2EXT, 4> attrs{};
        for (u32 i = 0; i < 4; ++i) {
            bindings[i] = {.binding = i, .stride = 32, .inputRate = vk::VertexInputRate::eVertex, .divisor = 1};
            attrs[i] = {.location = i, .binding = i, .format = vk::Format::eR32G32B32Sfloat, .offset = 0};
        }
        std::array<vk::Buffer, 4> vbufs{};
        std::array<vk::DeviceSize, 4> voffs{};
        std::array<u32, 32> push_data{};

        const auto start = std::chrono::steady_clock::now();
        for (u32 frame = 0; frame < Frames; ++frame) {
            BoundState bound;
            DynamicState ds{};
            ds.Invalidate();
            for (u32 d = 0; d < draws_per_frame; ++d) {
                // Representative heavy scene: batches of 8-12 draws share pipeline/vertex-input/index,
                // vertex buffers change every 4 draws, push constants every 2 draws, dynamic state every 16.
                const u32 material = d / 10;
                const u32 mesh = d / 4;
                const auto pipeline = FakeHandle<vk::Pipeline>(0x1000 + (material % 16));
                const auto layout = FakeHandle<vk::PipelineLayout>(0x2000 + (material % 8));
                const auto ibuf = FakeHandle<vk::Buffer>(0x3000 + (material % 16));
                bindings[0].stride = 32 + (material % 4) * 16;
                for (u32 i = 0; i < 4; ++i) {
                    vbufs[i] = FakeHandle<vk::Buffer>(0x4000 + ((mesh + i) % 32));
                    voffs[i] = (mesh % 8) * 256;
                }
                push_data[0] = d / 2;

                if (!deduplicate || bound.SetVertexInput(bindings, attrs)) {
                    ++m.vertex_input_calls;
                    auto* b = alloc_bytes(sizeof(bindings), alignof(vk::VertexInputBindingDescription2EXT));
                    auto* a = alloc_bytes(sizeof(attrs), alignof(vk::VertexInputAttributeDescription2EXT));
                    std::memcpy(b, bindings.data(), sizeof(bindings));
                    std::memcpy(a, attrs.data(), sizeof(attrs));
                    push_cmd([b, a](vk::CommandBuffer) { (void)b; (void)a; });
                }
                if (!deduplicate || bound.SetVertexBuffers(vbufs, voffs)) {
                    ++m.vertex_buffer_calls;
                    auto* b = alloc_bytes(sizeof(vbufs), alignof(vk::Buffer));
                    auto* o = alloc_bytes(sizeof(voffs), alignof(vk::DeviceSize));
                    std::memcpy(b, vbufs.data(), sizeof(vbufs));
                    std::memcpy(o, voffs.data(), sizeof(voffs));
                    push_cmd([b, o](vk::CommandBuffer) { (void)b; (void)o; });
                }
                if (!deduplicate || bound.SetIndexBuffer(ibuf, 0, 4096, vk::IndexType::eUint16, true)) {
                    ++m.index_buffer_calls;
                    push_cmd([ibuf](vk::CommandBuffer) { (void)ibuf; });
                }
                if (!deduplicate ||
                    bound.SetPushConstants(layout, vk::ShaderStageFlagBits::eAllGraphics, push_data.data(),
                                           sizeof(push_data))) {
                    ++m.push_constant_calls;
                    push_cmd([layout, push_data](vk::CommandBuffer) { (void)layout; (void)push_data; });
                }

                ds.SetDepthWriteEnabled((d / 16) % 2 == 0);
                ds.SetCullMode((d / 32) % 2 == 0 ? vk::CullModeFlagBits::eBack : vk::CullModeFlagBits::eNone);
                ds.CommitWith(false, false, false, [&](auto&&) {
                    push_cmd([](vk::CommandBuffer) {});
                });

                const bool bind_pl = !deduplicate || bound.BindGraphicsPipeline(pipeline);
                if (bind_pl) {
                    ++m.bind_pipeline_calls;
                }
                push_cmd([pipeline, bind_pl, d](vk::CommandBuffer) {
                    (void)pipeline;
                    (void)bind_pl;
                    (void)d;
                });
            }
            m.chunk_bytes += chunk->Size();
            chunk->Execute(vk::CommandBuffer{});
        }
        const auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now() - start)
                                    .count();
        m.ns_per_draw = double(elapsed_ns) / double(u64(Frames) * draws_per_frame);
        return m;
    };

    for (const u32 draws : {1500u, 2500u, 5000u}) {
        const Metrics before = run_workload(draws, false);
        const Metrics after = run_workload(draws, true);
        std::printf("  ALN-ZD2B4D %u draws/frame: before %.1f ns/draw (%llu cmds, %llu KiB, %llu binds/pl); "
                    "after %.1f ns/draw (%llu cmds, %llu KiB, %llu binds/pl)\n",
                    draws, before.ns_per_draw, (unsigned long long)before.recorded_commands,
                    (unsigned long long)(before.chunk_bytes >> 10),
                    (unsigned long long)before.bind_pipeline_calls, after.ns_per_draw,
                    (unsigned long long)after.recorded_commands,
                    (unsigned long long)(after.chunk_bytes >> 10),
                    (unsigned long long)after.bind_pipeline_calls);
        CHECK(after.recorded_commands * 2 < before.recorded_commands);
        CHECK(after.chunk_bytes * 2 < before.chunk_bytes);
        CHECK(after.bind_pipeline_calls * 5 < before.bind_pipeline_calls);
        CHECK(after.vertex_input_calls * 5 < before.vertex_input_calls);
        CHECK(after.vertex_buffer_calls * 3 < before.vertex_buffer_calls);
        CHECK(after.index_buffer_calls * 5 < before.index_buffer_calls);
        CHECK(after.push_constant_calls < before.push_constant_calls);
    }
}

vk::ImageView View(uintptr_t handle) {
    return vk::ImageView{reinterpret_cast<VkImageView>(handle)};
}

// GPU-E6B831: an attachment written in one rendering instance and used again by a later one gets
// one attachment-stage barrier; unrelated instances and read-only reuse of fresh views get none.
void AttachmentReusedByALaterInstanceIsSynchronized() {
    using Vulkan::AttachmentReuse;
    using Vulkan::AttachmentUse;
    AttachmentReuse reuse;
    const AttachmentUse scene[] = {{View(1), true}, {View(2), true}};
    const AttachmentUse bloom[] = {{View(3), true}};
    const AttachmentUse scene_again[] = {{View(1), true}, {View(4), true}};
    const AttachmentUse depth_read_only[] = {{View(5), false}};

    CHECK(!reuse.BeginInstance(scene));
    CHECK(!reuse.BeginInstance(bloom));
    CHECK(reuse.BeginInstance(scene_again)); // view 1 written by the first instance
    CHECK(!reuse.BeginInstance(bloom));      // the barrier covered the earlier bloom write
    CHECK(reuse.BeginInstance(bloom));       // but not the one after it
    CHECK(!reuse.BeginInstance(depth_read_only));
    CHECK(!reuse.BeginInstance(depth_read_only)); // read-only use writes nothing to order

    const AttachmentUse depth_write[] = {{View(6), true}};
    const AttachmentUse depth_test_only[] = {{View(6), false}};
    CHECK(!reuse.BeginInstance(depth_write));
    CHECK(reuse.BeginInstance(depth_test_only)); // read after write still needs the barrier

    const AttachmentUse no_depth[] = {{View(7), true}, {vk::ImageView{}, true}};
    CHECK(!reuse.BeginInstance(no_depth));
    CHECK(!reuse.BeginInstance(std::span<const AttachmentUse>{no_depth}.last(1)));

    constexpr auto stages = AttachmentReuse::Stages;
    CHECK(AttachmentReuse::Barrier.srcStageMask == stages && AttachmentReuse::Barrier.dstStageMask == stages);
    CHECK(!(AttachmentReuse::Barrier.dstStageMask & vk::PipelineStageFlagBits2::eAllCommands));
}

void AttachmentReuseOverflowStaysConservative() {
    using Vulkan::AttachmentUse;
    Vulkan::AttachmentReuse reuse;
    for (uintptr_t i = 1; i <= 33; ++i) { // 32 tracked views, the 33rd overflows
        const AttachmentUse use[] = {{View(i), true}};
        CHECK(!reuse.BeginInstance(use));
    }
    const AttachmentUse fresh[] = {{View(100), true}};
    CHECK(reuse.BeginInstance(fresh)); // untracked writes exist: synchronize
    CHECK(!reuse.BeginInstance(std::span<const AttachmentUse>{fresh}.first(0)));
    const AttachmentUse tracked_before_overflow[] = {{View(1), true}};
    CHECK(!reuse.BeginInstance(tracked_before_overflow)); // the barrier covered it
    CHECK(!reuse.BeginInstance(std::span<const AttachmentUse>{}));
}

} // namespace

int main() {
    AttachmentReusedByALaterInstanceIsSynchronized();
    AttachmentReuseOverflowStaysConservative();
    CommandsRunInRecordedOrder();
    CapturesLiveUntilTheCommandRuns();
    DataSharesTheChunkWithItsCommand();
    FullChunkRefusesAndKeepsItsCommands();
    RenderingScopePairing();
    RecordingOwnerHandoff();
    TwoProducersHandOffInTurns();
    ForeignThreadIsRefusedWhileOwnerRecords();
    BoundStateDeduplicatesAndInvalidates();
    DynamicStateCommitWithSkipsCleanStateAndClearsFeedbackLoop();
    HeavySceneRecordingBenchmark();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
