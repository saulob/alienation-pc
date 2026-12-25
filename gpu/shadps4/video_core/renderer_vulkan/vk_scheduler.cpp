// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <thread>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#ifndef _WIN32
#include <dlfcn.h>
#endif
#include <functional>

#include "aln_copy_pool.h"
#include "aln_draw_load.h"
#include "aln_flip_stall.h"
#include "aln_pacing_stats.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "aln_toggles.h"
#include "startup_phase.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"
#include "common/assert.h"
#include "common/device_lost.h"
#include "common/gpu_trace.h"
#include "common/debug.h"
#include "common/thread.h"
#include "imgui/renderer/texture_manager.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "aln_threads.h"
#include "aln_perf_counters.h"

namespace Vulkan {

std::mutex Scheduler::submit_mutex;

Scheduler::Scheduler(const Instance& instance, bool threaded_recording,
                     Common::GpuTrace::Timeline timeline)
    : instance{instance}, work_semaphore{instance, timeline},
      command_pool{instance, &work_semaphore} {
    if (threaded_recording) {
        record_chunk = AcquireChunk();
        recorder_thread = std::jthread([this](std::stop_token stop) { RecorderThread(stop); });
        recording_threaded = true;
    }
#if TRACY_GPU_ENABLED
    profiler_scope = reinterpret_cast<tracy::VkCtxScope*>(std::malloc(sizeof(tracy::VkCtxScope)));
#endif
    if (timeline == Common::GpuTrace::Timeline::Draw) {
        gpu_time = GpuTimeQueries::Create(instance);
    }
    AllocateWorkerCommandBuffers();
    priority_pending_ops_thread =
        std::jthread([this](std::stop_token stop) { PriorityPendingOpsThread(stop); });
}

Scheduler::~Scheduler() {
    if (recorder_thread.joinable()) {
        SyncRecording();
        recorder_thread.request_stop();
        recorder_cv.notify_all();
        recorder_thread.join();
    }
#if TRACY_GPU_ENABLED
    std::free(profiler_scope);
#endif
}

void Scheduler::BeginRendering(const RenderState& new_state) {
    if (is_rendering && render_state == new_state) {
        return;
    }
    EndRendering();
    is_rendering = true;
    render_state = new_state;
    SyncReusedAttachments();
    MarkGpuTime({AlnGpuTime::Category::RenderPass});

    std::array<vk::RenderingAttachmentInfo, 8> color_attachments;
    for (u32 i = 0; i < render_state.num_color_attachments; ++i) {
        const auto& cb = render_state.color_attachments[i];
        color_attachments[i] = vk::RenderingAttachmentInfo{
            .imageView = cb.image_view,
            .imageLayout = cb.image_layout,
            .loadOp = cb.is_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearValue{.color = vk::ClearColorValue{.uint32 = cb.clear_value}},
        };
    }

    const auto& db = render_state.depth_stencil_attachment;
    const vk::RenderingAttachmentInfo depth_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.depth_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue =
            vk::ClearValue{.depthStencil = vk::ClearDepthStencilValue{.depth = std::bit_cast<float>(
                                                                          db.clear_value[0])}},
    };
    const vk::RenderingAttachmentInfo stencil_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.stencil_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearValue{.depthStencil =
                                         vk::ClearDepthStencilValue{.stencil = db.clear_value[1]}},
    };

    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .offset = {0, 0},
                .extent = {render_state.width, render_state.height},
            },
        .layerCount = render_state.num_layers,
        .colorAttachmentCount = render_state.num_color_attachments,
        .pColorAttachments = color_attachments.data(),
        .pDepthAttachment = db.has_depth ? &depth_attachment : nullptr,
        .pStencilAttachment = db.has_stencil ? &stencil_attachment : nullptr,
    };

    if (!recording_threaded) {
        ReplayBeginRendering(current_cmdbuf, rendering_info);
        return;
    }
    // The attachment infos live on this stack frame: the recorded closure keeps copies.
    Record([this, info = rendering_info, color_attachments, depth_attachment,
            stencil_attachment](vk::CommandBuffer cmdbuf) mutable {
        info.pColorAttachments = color_attachments.data();
        if (info.pDepthAttachment) {
            info.pDepthAttachment = &depth_attachment;
        }
        if (info.pStencilAttachment) {
            info.pStencilAttachment = &stencil_attachment;
        }
        ReplayBeginRendering(cmdbuf, info);
    });
}

namespace {
enum class RenderingMismatch : u64 { EndWithoutBegin = 1, BeginWhileOpen = 2, OpenAtSubmit = 3 };

void ReportRenderingMismatch(RenderingMismatch kind) {
    static std::atomic<u32> reported{};
    Common::GpuTrace::Record(Common::GpuTrace::Event::RenderingMismatch, u64(kind));
    if (reported.fetch_add(1, std::memory_order_relaxed) < 4) {
        LOG_WARNING(Render_Vulkan, "Unpaired dynamic rendering in the command buffer ({})",
                    kind == RenderingMismatch::EndWithoutBegin  ? "end without begin"
                    : kind == RenderingMismatch::BeginWhileOpen ? "begin while open"
                                                                : "open at submission");
    }
}
} // namespace

// vkCmdBeginRendering inside an open instance and vkCmdEndRendering outside one are invalid;
// the driver may dereference a render state that does not exist.
void Scheduler::ReplayBeginRendering(vk::CommandBuffer cmdbuf, const vk::RenderingInfo& info) {
    if (replay_rendering.Begin()) {
        ReportRenderingMismatch(RenderingMismatch::BeginWhileOpen);
        cmdbuf.endRendering();
    }
    cmdbuf.beginRendering(info);
}

void Scheduler::ReplayEndRendering(vk::CommandBuffer cmdbuf) {
    if (!replay_rendering.End()) {
        ReportRenderingMismatch(RenderingMismatch::EndWithoutBegin);
        return;
    }
    cmdbuf.endRendering();
}

void Scheduler::TakeOverOrFail(u32 tid, std::source_location origin) {
    if (recording_takeover && recording_takeover(recording_takeover_context)) {
        recording_owner.Claim(tid);
        recording_takeovers.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    FailForeignRecording(tid, origin);
}

void Scheduler::FailForeignRecording(u32 tid, std::source_location origin) {
    const u32 owner = recording_owner.Owner();
    Common::GpuTrace::Record(Common::GpuTrace::Event::ForeignRecording, tid, owner,
                             reinterpret_cast<u64>(origin.file_name()), origin.line());
    char name[64], owner_name[64];
    Common::GpuTrace::ThreadName(tid, name, sizeof(name));
    Common::GpuTrace::ThreadName(owner, owner_name, sizeof(owner_name));
    LOG_CRITICAL(Render_Vulkan,
                 "Thread {} ({}) records into the command buffer while thread {} ({}) owns "
                 "recording, at {}:{}",
                 tid, name, owner, owner_name, origin.file_name(), origin.line());
    ASSERT_MSG(false, "Cross-thread Vulkan recording");
    std::abort();
}

void Scheduler::SyncReusedAttachments() {
    std::array<AttachmentUse, 9> uses{};
    const u32 num_color = render_state.num_color_attachments;
    for (u32 i = 0; i < num_color; ++i) {
        uses[i] = {render_state.color_attachments[i].image_view, true};
    }
    const auto& db = render_state.depth_stencil_attachment;
    if (db.has_depth || db.has_stencil) {
        const bool read_only = db.image_layout == vk::ImageLayout::eDepthStencilReadOnlyOptimal ||
                               db.image_layout == vk::ImageLayout::eDepthReadOnlyOptimal ||
                               db.image_layout == vk::ImageLayout::eStencilReadOnlyOptimal;
        uses[num_color] = {db.image_view, !read_only};
    }
    if (!attachment_reuse.BeginInstance(std::span{uses}.first(num_color + 1))) {
        return;
    }
    Record([](vk::CommandBuffer cmdbuf) {
        cmdbuf.pipelineBarrier2(vk::DependencyInfo{
            .memoryBarrierCount = 1,
            .pMemoryBarriers = &AttachmentReuse::Barrier,
        });
    });
}

void Scheduler::EndRendering() {
    if (!is_rendering) {
        return;
    }
    is_rendering = false;
    Record([this](vk::CommandBuffer cmdbuf) { ReplayEndRendering(cmdbuf); });
    MarkGpuTime({AlnGpuTime::Category::Other});
}

void Scheduler::TraceDirectRecording(void* caller) {
    static const bool enabled = [] {
        const char* env = std::getenv("ALN_RECORDER_TRACE");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    static std::mutex mutex;
    static std::unordered_map<void*, u64> callers;
    static u64 calls;
    std::scoped_lock lk{mutex};
    ++callers[caller];
    if (++calls % 2000) {
        return;
    }
    std::vector<std::pair<u64, void*>> top;
    for (const auto& [address, count] : callers) {
        top.emplace_back(count, address);
    }
    std::ranges::sort(top, std::greater{});
    for (size_t i = 0; i < std::min<size_t>(top.size(), 8); ++i) {
#ifdef _WIN32
        struct { const char* dli_fname; void* dli_fbase; } info{nullptr, nullptr};
#else
        Dl_info info{};
        dladdr(top[i].second, &info);
#endif
        std::printf("Recorder sync caller: %llu x %s+0x%lx\n",
                    static_cast<unsigned long long>(top[i].first),
                    info.dli_fname ? info.dli_fname : "?",
                    static_cast<unsigned long>(reinterpret_cast<uintptr_t>(top[i].second) -
                                               reinterpret_cast<uintptr_t>(info.dli_fbase)));
    }
    callers.clear();
}

std::unique_ptr<RecordChunk> Scheduler::AcquireChunk() {
    std::scoped_lock lk{recorder_mutex};
    if (free_chunks.empty()) {
        return std::make_unique<RecordChunk>();
    }
    auto chunk = std::move(free_chunks.back());
    free_chunks.pop_back();
    return chunk;
}

void Scheduler::SignalAfterHostCopies(std::function<void()> signal) {
    if (!IsRecordingDeferred()) {
        WaitHostCopies();
        signal();
        return;
    }
    AlnCopyPool::FlushBatch();
    deferred_signals_issued.fetch_add(1, std::memory_order_relaxed);
    Record([signal = std::move(signal), done = deferred_signals_done](vk::CommandBuffer) mutable {
        AlnCopyPool::AfterCopies([signal = std::move(signal), done = std::move(done)] {
            signal();
            done->fetch_add(1, std::memory_order_release);
        });
    });
    HandOffRecording(true);
}

void Scheduler::WaitDeferredSignals() {
    const u64 issued = deferred_signals_issued.load(std::memory_order_relaxed);
    if (deferred_signals_done->load(std::memory_order_acquire) >= issued ||
        AlnToggle::Disabled(AlnToggle::OrderedGuestWrites)) {
        return;
    }
    AlnStats::WaitTimer timer{AlnStats::host_copies_wait_ns};
    HandOffRecording(true);
    while (deferred_signals_done->load(std::memory_order_acquire) < issued) {
        // Helps the copy threads the signals wait for.
        AlnCopyPool::WaitAsync();
        std::this_thread::yield();
    }
}

void Scheduler::WaitHostCopies() {
    if (host_copies_done.load(std::memory_order_acquire) < host_copies_issued) {
        AlnStats::WaitTimer timer{AlnStats::host_copies_wait_ns};
        AlnStats::host_copy_waits.fetch_add(1, std::memory_order_relaxed);
        HandOffRecording(true);
        while (host_copies_done.load(std::memory_order_acquire) < host_copies_issued) {
            std::this_thread::yield();
        }
    }
    AlnStats::WaitTimer timer{AlnStats::copy_threads_wait_ns};
    AlnCopyPool::WaitAsync();
    ++host_copy_epoch;
}

void Scheduler::KickRecording(bool force, std::source_location origin) {
    if (!recording_threaded) {
        return;
    }
    CheckRecordingThread(origin);
    // Callers kick where nobody holds the raw command buffer: deferral resumes.
    direct_mode = false;
    HandOffRecording(force);
}

void Scheduler::HandOffRecording(bool force, std::source_location origin) {
    if (!recording_threaded) {
        return;
    }
    CheckRecordingThread(origin);
    // Batches of tens of KiB keep the queue handoff cheap relative to the work it carries.
    if (!force && full_chunks.empty() && record_chunk->Size() < 32 * 1024) {
        return;
    }
    if (full_chunks.empty() && record_chunk->Empty()) {
        return;
    }
    // Fault handling records inline on this thread, so the current chunk is never left null.
    std::unique_ptr<RecordChunk> filled;
    if (!record_chunk->Empty()) {
        filled = std::exchange(record_chunk, AcquireChunk());
    }
    bool wake;
    {
        std::scoped_lock lk{recorder_mutex};
        for (auto& chunk : full_chunks) {
            recorder_queue.push_back(std::move(chunk));
        }
        if (filled) {
            recorder_queue.push_back(std::move(filled));
        }
        wake = recorder_sleeping;
        queued_chunks.store(recorder_queue.size(), std::memory_order_release);
    }
    full_chunks.clear();
    // A busy recorder picks the new chunks up by itself: waking it is a syscall per draw.
    if (wake) {
        recorder_cv.notify_one();
    }
}

void Scheduler::SyncRecording() {
    if (!recording_threaded) {
        return;
    }
    HandOffRecording(true);
    AlnStats::WaitTimer timer{AlnStats::sync_recording_ns};
    std::unique_lock lk{recorder_mutex};
    recorder_idle_cv.wait(lk, [this] { return recorder_queue.empty() && !recorder_busy; });
}

void Scheduler::RecorderThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("aln:VkRecorder");
    while (true) {
        // Spin briefly before sleeping: the next chunk usually follows within microseconds,
        // and a sleeping recorder costs the GPU thread a wake-up syscall per kick. With few
        // hardware threads the spin would take time from guest threads.
        static const auto spin_time = std::chrono::microseconds(
            AlnThreads::Available() >= 12 ? 200 : 20);
        const auto spin_until = std::chrono::steady_clock::now() + spin_time;
        for (u32 spins = 1; queued_chunks.load(std::memory_order_acquire) == 0; ++spins) {
            __builtin_ia32_pause();
            // The clock is read every 256 pauses, not per iteration.
            if (!(spins & 255) &&
                (stoken.stop_requested() || std::chrono::steady_clock::now() >= spin_until)) {
                break;
            }
        }
        std::unique_ptr<RecordChunk> chunk;
        {
            std::unique_lock lk{recorder_mutex};
            recorder_sleeping = true;
            recorder_cv.wait(lk, stoken, [this] { return !recorder_queue.empty(); });
            recorder_sleeping = false;
            if (recorder_queue.empty()) {
                return; // stop requested
            }
            chunk = std::move(recorder_queue.front());
            recorder_queue.pop_front();
            queued_chunks.store(recorder_queue.size(), std::memory_order_release);
            recorder_busy = true;
        }
        // current_cmdbuf only changes after SyncRecording(), which waits for this thread.
        const u64 executing = AlnDrawLoad::SteadyNs();
        chunk->Execute(current_cmdbuf);
        AlnDrawLoad::recorder_busy_ns.fetch_add(AlnDrawLoad::SteadyNs() - executing, std::memory_order_relaxed);
        {
            std::scoped_lock lk{recorder_mutex};
            free_chunks.push_back(std::move(chunk));
            recorder_busy = false;
            if (recorder_queue.empty()) {
                recorder_idle_cv.notify_all();
            }
        }
    }
}

void Scheduler::Flush(SubmitInfo& info) {
    // When flushing, we only send data to the driver; no waiting is necessary.
    SubmitExecution(info);
}

void Scheduler::Flush() {
    SubmitInfo info{};
    Flush(info);
}

void Scheduler::Finish(std::source_location caller) {
    // When finishing, we need to wait for the submission to have executed on the device.
    const u64 presubmit_tick = CurrentTick();
    const auto start = std::chrono::steady_clock::now();
    SubmitInfo info{};
    SubmitExecution(info);
    const u64 submit_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count();
    Wait(presubmit_tick, caller, submit_ns);
}

void Scheduler::WaitSubmitted(std::source_location caller) {
    const u64 tick = CurrentTick();
    if (tick > 1) {
        Wait(tick - 1, caller);
    }
}

void Scheduler::Wait(u64 tick, std::source_location caller, u64 submit_ns) {
    const auto start = std::chrono::steady_clock::now();
    if (tick >= work_semaphore.CurrentTick()) {
        // Make sure we are not waiting for the current tick without signalling
        SubmitInfo info{};
        Flush(info);
    }
    const auto submitted = std::chrono::steady_clock::now();
    {
        const AlnFlipStall::TickWait tick_wait;
        work_semaphore.Wait(tick);
    }
    const u64 wait_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - submitted).count();
    AlnStats::tick_wait_ns.fetch_add(wait_ns, std::memory_order_relaxed);
    WaitDiagnostics::Get().Add(caller.file_name(), caller.line(),
        submit_ns + std::chrono::duration_cast<std::chrono::nanoseconds>(submitted - start).count(), wait_ns);
}

void Scheduler::PopPendingOperations() {
    if (num_pending_ops.load(std::memory_order_acquire) == 0) {
        return; // every draw comes here
    }
    std::unique_lock lk(pending_ops_mutex);
    // aln: this runs on every draw and dispatch. Querying the timeline semaphore is an
    // ioctl, so it is skipped when nothing waits and done once per 32 calls (~0.3 ms; reading
    // the clock per draw instead was itself a hot spot).
    if (pending_ops.empty()) {
        return;
    }
    if (!work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        if ((++pending_polls & 31) != 0 && !AlnToggle::Disabled(AlnToggle::PendingPollLimit)) {
            return;
        }
        work_semaphore.Refresh();
    }
    while (!pending_ops.empty() && work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        pending_ops.front().callback();
        pending_ops.pop();
        num_pending_ops.fetch_sub(1, std::memory_order_release);
    }
}

void Scheduler::AllocateWorkerCommandBuffers() {
    const vk::CommandBufferBeginInfo begin_info = {
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    };

    current_cmdbuf = command_pool.Commit();
    replay_rendering.Reset();
    Check<"begin a command buffer">(current_cmdbuf.begin(begin_info));
    if (gpu_time) {
        gpu_time->Begin(current_cmdbuf);
    }

    // Invalidate dynamic and bound state so they are applied to the new command buffer.
    dynamic_state.Invalidate();
    bound_state.Invalidate();

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        static const auto scope_loc =
            GPU_SCOPE_LOCATION("Guest Frame", MarkersPalette::GpuMarkerColor);
        new (profiler_scope) tracy::VkCtxScope{profiler_ctx, &scope_loc, current_cmdbuf, true};
    }
#endif
}

void Scheduler::TraceSubmission(u64 signal_value, const SubmitInfo& info, vk::Result result) {
    const auto trace_timeline = work_semaphore.GetTimeline();
    Common::GpuTrace::Record(Common::GpuTrace::Event::Submit, signal_value, info.num_wait_semas,
                             info.num_wait_semas ? info.wait_ticks[0] : 0,
                             u32(result) | u64(trace_timeline) << 32);
    if (trace_timeline == Common::GpuTrace::Timeline::Draw) {
        Common::GpuTrace::NoteSubmission(
            Common::GpuTrace::CurrentThreadId(), info.num_wait_semas,
            info.num_wait_semas ? info.wait_ticks[0] : 0, s32(result));
    }
    Common::GpuTrace::SetSubmittedTick(trace_timeline, signal_value);
    if (trace_timeline == Common::GpuTrace::Timeline::Draw) {
        Common::GpuTrace::SetPendingWork(num_pending_ops.load(std::memory_order_relaxed),
                                         queued_chunks.load(std::memory_order_relaxed));
        Common::GpuTrace::SetRecordingOwner(recording_owner.Owner(), recording_owner.Changes(),
                                            recording_takeovers.load(std::memory_order_relaxed));
    }
}

void Scheduler::SubmitExecution(SubmitInfo& info) {
    if (Common::DeviceLost::IsLost()) {
        Common::DeviceLost::Global().Observe("vkQueueSubmit");
    }
    std::unique_lock lk{submit_mutex, std::try_to_lock};
    if (!lk) {
        const AlnPacingStats::Scoped contended{AlnPacingStats::QueueLock};
        lk.lock();
    }
    const u64 signal_value = work_semaphore.NextTick();

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        profiler_scope->~VkCtxScope();
        TracyVkCollect(profiler_ctx, current_cmdbuf);
    }
#endif

    if (on_submit) {
        on_submit(info);
    }

    EndRendering();
    if (auto* profiler = GpuProfiler::Get(); profiler && profiler->Records(this)) {
        // Until the next submission's first timestamp: mostly the GPU waiting for it.
        profiler->Mark(0x5B317ull, [] { return std::string{"(between submissions: GPU idle)"}; });
    }
    SyncRecording();
    // Guest memory copies into staging read by this submission (copy threads).
    WaitHostCopies();
    if (replay_rendering.IsOpen()) {
        ReportRenderingMismatch(RenderingMismatch::OpenAtSubmit);
        ReplayEndRendering(current_cmdbuf);
    }
    if (gpu_time) {
        gpu_time->End(current_cmdbuf, signal_value);
    }
    Check<"end a command buffer">(current_cmdbuf.end());

    const vk::Semaphore timeline = work_semaphore.Handle();
    info.AddSignal(timeline, signal_value);

    std::array<vk::PipelineStageFlags, std::tuple_size_v<decltype(info.wait_semas)>>
        wait_stage_masks;
    wait_stage_masks.fill(vk::PipelineStageFlagBits::eAllCommands);

    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .waitSemaphoreValueCount = info.num_wait_semas,
        .pWaitSemaphoreValues = info.wait_ticks.data(),
        .signalSemaphoreValueCount = info.num_signal_semas,
        .pSignalSemaphoreValues = info.signal_ticks.data(),
    };

    const vk::SubmitInfo submit_info = {
        .pNext = &timeline_si,
        .waitSemaphoreCount = info.num_wait_semas,
        .pWaitSemaphores = info.wait_semas.data(),
        .pWaitDstStageMask = wait_stage_masks.data(),
        .commandBufferCount = 1U,
        .pCommandBuffers = &current_cmdbuf,
        .signalSemaphoreCount = info.num_signal_semas,
        .pSignalSemaphores = info.signal_semas.data(),
    };

    ImGui::Core::TextureManager::Submit();
    const auto trace_timeline = work_semaphore.GetTimeline();
    const s32 submit_result = Common::DeviceLost::CallWhileHealthy(
        Common::DeviceLost::Global(), Common::DeviceLost::Operation::QueueSubmit, "submit",
        signal_value, trace_timeline, [&] {
            const AlnPerfCounters::Scoped timing{AlnPerfCounters::queue_submit};
            const vk::Result result = instance.GetGraphicsQueue().submit(submit_info, info.fence);
            TraceSubmission(signal_value, info, result);
            return result;
        });
    if (submit_result != Common::DeviceLost::Success) {
        Common::GpuTrace::VulkanFailure("submit", submit_result, signal_value, trace_timeline);
    }
    ASSERT_MSG(submit_result == Common::DeviceLost::Success, "Queue submit failed: {}",
               vk::to_string(vk::Result(submit_result)));
    static const bool first_submission = (aln_checkpoint("GPU: first Vulkan queue submission"), true);
    (void)first_submission;

    work_semaphore.Refresh();
    if (gpu_time) {
        gpu_time->Collect(work_semaphore);
    }
    AllocateWorkerCommandBuffers();
    direct_mode = false;

    // Apply pending operations
    PopPendingOperations();
}

void Scheduler::PriorityPendingOpsThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS4:GpuSchedPriorityPendingOpsRunner");

    while (!stoken.stop_requested()) {
        PendingOp op;
        {
            std::unique_lock lk(priority_pending_ops_mutex);
            priority_pending_ops_cv.wait(lk, stoken,
                                         [this] { return !priority_pending_ops.empty(); });
            if (stoken.stop_requested()) {
                break;
            }

            op = std::move(priority_pending_ops.front());
            priority_pending_ops.pop();
        }

        work_semaphore.Wait(op.gpu_tick);
        if (stoken.stop_requested()) {
            break;
        }

        op.callback();
    }
}

void DynamicState::Commit(const Instance& instance, const vk::CommandBuffer& cmdbuf) {
    // A null command buffer only updates the dirty flags, exactly as recording would.
    CommitWith(instance.IsDepthBoundsSupported(), instance.IsDynamicColorWriteMaskSupported(),
               instance.IsAttachmentFeedbackLoopLayoutSupported(), [&](auto&& command) {
                   if (cmdbuf) {
                       command(cmdbuf);
                   }
               });
}

} // namespace Vulkan
