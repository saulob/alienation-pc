// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include "common/assert.h"
#include "aln_fault_mark.h"
#include "aln_frame_limit.h"
#include "aln_frame_pacing.h"
#include "aln_flip_stall.h"
#include "aln_draw_load.h"
#include "aln_frame_report.h"
#include "aln_gpu_time.h"
#include "aln_latency_trace.h"
#include "aln_perf_counters.h"
#include "aln_perf_monitor.h"
#include "aln_runtime_perf.h"
#include "aln_present.h"
#include "aln_settings.h"
#include "aln_stall_probe.h"
#include "aln_toggles.h"
#include "aln_visual_diag.h"
#include "aln_write_through_stats.h"
#include "boot_diagnostic.h"
#include "log_line.h"
#include "startup_phase.h"
#include "stepper_diag.h"
#include "aln_overlay.h"
#include "aln_pacing_stats.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "common/debug.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/videoout/driver.h"
#include "core/libraries/videoout/videoout_error.h"
#include "imgui/renderer/imgui_core.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"

extern std::unique_ptr<VideoCore::PresenterBackend> presenter;
extern std::unique_ptr<AmdGpu::Liverpool> liverpool;

namespace Vulkan {
extern std::atomic<u64> g_aln_compile_ns;
extern std::atomic<u32> g_aln_compiles;
extern std::atomic<u64> g_aln_capture_ns, g_aln_async_ns, g_aln_compile_wait_ns;
extern std::atomic<u64> g_aln_snapshot_ns, g_aln_guest_wait_ns;
extern std::atomic<u32> g_aln_pending_draws;
} // namespace Vulkan

namespace Libraries::VideoOut {

// CPU time of the GPU command thread so far; 0 before it starts.
static u64 GpuThreadCpuNs() {
#ifdef _WIN32
    static HANDLE gpu_thread = nullptr;
    if (!gpu_thread) {
        if (const unsigned long id = AlnStats::gpu_thread_id.load()) {
            gpu_thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
        }
    }
    FILETIME created, exited, kernel, user;
    if (!gpu_thread || !GetThreadTimes(gpu_thread, &created, &exited, &kernel, &user)) {
        return 0;
    }
    const auto ns = [](const FILETIME& t) { return ((u64(t.dwHighDateTime) << 32) | t.dwLowDateTime) * 100; };
    return ns(kernel) + ns(user);
#else
    const int clock = AlnStats::gpu_thread_clock.load();
    timespec ts{};
    if (clock == -1 || clock_gettime(static_cast<clockid_t>(clock), &ts) != 0) {
        return 0;
    }
    return u64(ts.tv_sec) * 1000000000ull + u64(ts.tv_nsec);
#endif
}

// Swap thread.
static void TracePresent(std::chrono::steady_clock::time_point submitted) {
    using Clock = std::chrono::steady_clock;
    static Clock::time_point window_start = Clock::now();
    static double sum_ms, max_ms;
    static u32 flips;
    static u64 last_replaced;
    const auto now = Clock::now();
    const double ms = std::chrono::duration<double, std::milli>(now - submitted).count();
    sum_ms += ms;
    max_ms = std::max(max_ms, ms);
    ++flips;
    const double window = std::chrono::duration<double>(now - window_start).count();
    if (window < 5.0) {
        return;
    }
    const u64 replaced = AlnPacingStats::replaced.load(std::memory_order_relaxed);
    std::printf("Latency trace: present: flip submitted -> presented avg %.1f ms, max %.1f ms, %.1f flips/s; "
                "%llu frames replaced by a newer one\n",
                sum_ms / flips, max_ms, flips / window, static_cast<unsigned long long>(replaced - last_replaced));
    last_replaced = replaced;
    window_start = now;
    sum_ms = max_ms = 0;
    flips = 0;
}

constexpr static bool Is32BppPixelFormat(PixelFormat format) {
    switch (format) {
    case PixelFormat::A8R8G8B8Srgb:
    case PixelFormat::A8B8G8R8Srgb:
    case PixelFormat::A2R10G10B10:
    case PixelFormat::A2R10G10B10Srgb:
    case PixelFormat::A2R10G10B10Bt2020Pq:
        return true;
    default:
        return false;
    }
}

constexpr u32 PixelFormatBpp(PixelFormat pixel_format) {
    switch (pixel_format) {
    case PixelFormat::A16R16G16B16Float:
        return 8;
    default:
        return 4;
    }
}

namespace {
std::atomic<VideoOutDriver*> flip_stall_driver{nullptr};

int FlipStallProbe(int64_t queue, char* line, size_t size) {
    VideoOutDriver* driver = flip_stall_driver.load(std::memory_order_acquire);
    return driver != nullptr && driver->DescribeFlipStall(queue, line, size) ? 1 : 0;
}
} // namespace

VideoOutDriver::VideoOutDriver(u32 width, u32 height) {
    main_port.resolution.full_width = width;
    main_port.resolution.full_height = height;
    main_port.resolution.pane_width = width;
    main_port.resolution.pane_height = height;
    // A 120 Hz+ vblank is reported as a 119.88 Hz display: engines that pace to the display's
    // refresh (Unreal Engine 4 on PS4) then run up to 120 FPS.
    if (EmulatorSettings.GetVblankFrequency() >= 120) {
        main_port.resolution.refresh_rate = SCE_VIDEO_OUT_REFRESH_RATE_119_88HZ;
    }
    swap_thread = std::jthread([&](std::stop_token token) { SwapThread(token); });
    present_thread = std::jthread([&](std::stop_token token) { PresentThread(token); });
    aln_boot_diag_set_gpu_probe(&AlnStallProbe::Probe);
    AlnFaultMark::Install(&runtime_thread_fault_enter, &runtime_thread_fault_leave);
    flip_stall_driver.store(this, std::memory_order_release);
    aln_boot_diag_set_videoout_probe(&FlipStallProbe);
}

void VideoOutDriver::RunPresenter(std::function<void()> work, VideoCore::PresentFrame* flip) {
    std::optional<SwapWork> replaced;
    {
        std::scoped_lock lock{swap_mutex};
        if (flip) {
            replaced = swap_queue.PushFlip({std::move(work), flip});
        } else if (!swap_queue.PushRedraw({std::move(work), nullptr})) {
            return; // a redraw of the last frame is pointless while frames are queued
        }
        AlnPacingStats::NotePresentQueue(swap_queue.Size());
    }
    if (replaced) {
        presenter->RetireFrame(replaced->flip);
        AlnPacingStats::replaced.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    swap_cv.notify_one();
}

void VideoOutDriver::SwapThread(std::stop_token token) {
    Common::SetCurrentThreadName("aln:present");
    while (true) {
        std::function<void()> work;
        {
            std::unique_lock lock{swap_mutex};
            swap_queue.Finished();
            if (!swap_cv.wait(lock, token, [this] { return !swap_queue.Empty(); })) {
                return;
            }
            work = swap_queue.Take().run;
        }
        const AlnFlipStall::Waiting busy{AlnFlipStall::swap_busy_since_ns};
        work();
    }
}

VideoOutDriver::~VideoOutDriver() {
    aln_boot_diag_set_videoout_probe(nullptr);
    flip_stall_driver.store(nullptr, std::memory_order_release);
}

bool VideoOutDriver::DescribeFlipStall(s64 queue, char* line, std::size_t size) {
    AlnFlipStall::DriverState state;
    // try_lock only: the report must never wait behind the threads it describes.
    if (std::unique_lock lock{main_port.port_mutex, std::try_to_lock}; lock) {
        state.flips = main_port.flip_status.count;
        state.pending = main_port.flip_status.flip_pending_num;
        state.gc_queue = main_port.flip_status.gc_queue_num;
    }
    state.requests = AlnFlipSlots::pace.ready.load(std::memory_order_relaxed);
    if (std::unique_lock lock{swap_mutex, std::try_to_lock}; lock) {
        state.swap_queue = static_cast<std::int64_t>(swap_queue.Size());
    }
    state.vblanks = main_port.vblank_status.count;
    state.replaced = AlnPacingStats::replaced.load(std::memory_order_relaxed);
    state.flip_rate = main_port.flip_rate;
    auto& settings = AlnSettings::Get();
    state.frame_rate = settings.frame_rate.load();
    state.display_hz = settings.display_refresh_hz.load();
    state.cadence = repeat_cadence.load(std::memory_order_relaxed);
    state.gamescope = AlnPresent::GamescopeSession();
    AlnFlipStall::Format(state, AlnStats::SteadyNs(), line, size);
    return std::ranges::find(main_port.flip_events, queue) != main_port.flip_events.end();
}

int VideoOutDriver::Open(const ServiceThreadParams* params) {
    if (main_port.is_open) {
        return ORBIS_VIDEO_OUT_ERROR_RESOURCE_BUSY;
    }
    main_port.is_open = true;
    liverpool->SetVoPort(&main_port);
    return 1;
}

void VideoOutDriver::Close(s32 handle) {
    const auto no_flips = flips.Hold();

    // Mark as closed
    main_port.is_open = false;
    main_port.flip_rate = 0;
    main_port.prev_index = -1;

    // Clear port information
    std::memset(main_port.buffer_labels.data(), 0, sizeof(main_port.buffer_labels));
    std::memset(main_port.groups.data(), 0, sizeof(main_port.groups));
    std::memset(&main_port.vblank_status, 0, sizeof(main_port.vblank_status));
    main_port.flip_status = FlipStatus{};

    // Re-initialize buffers
    std::memset(main_port.buffer_slots.data(), 0, sizeof(main_port.buffer_slots));
    for (auto& buffer : main_port.buffer_slots) {
        buffer.group_index = -1;
    }

    // Clear events
    for (auto event : main_port.flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.flip_events.clear();
    for (auto event : main_port.vblank_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.vblank_events.clear();
}

VideoOutPort* VideoOutDriver::GetPort(int handle) {
    if (handle != 1) [[unlikely]] {
        return nullptr;
    }
    return &main_port;
}

int VideoOutDriver::RegisterBuffers(VideoOutPort* port, s32 startIndex, void* const* addresses,
                                    s32 bufferNum, const BufferAttribute* attribute) {
    const s32 group_index = port->FindFreeGroup();
    if (group_index >= MaxDisplayBufferGroups) {
        return ORBIS_VIDEO_OUT_ERROR_NO_EMPTY_SLOT;
    }

    if (startIndex + bufferNum > MaxDisplayBuffers || startIndex > MaxDisplayBuffers ||
        bufferNum > MaxDisplayBuffers) {
        LOG_ERROR(Lib_VideoOut,
                  "Attempted to register too many buffers startIndex = {}, bufferNum = {}",
                  startIndex, bufferNum);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    const s32 end_index = startIndex + bufferNum;
    if (bufferNum > 0 &&
        std::any_of(port->buffer_slots.begin() + startIndex, port->buffer_slots.begin() + end_index,
                    [](auto& buffer) { return buffer.group_index != -1; })) {
        return ORBIS_VIDEO_OUT_ERROR_SLOT_OCCUPIED;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "startIndex = {}, bufferNum = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             startIndex, bufferNum, GetPixelFormatString(attribute->pixel_format),
             attribute->aspect_ratio, static_cast<u32>(attribute->tiling_mode), attribute->width,
             attribute->height, attribute->pitch_in_pixel, attribute->option);

    std::printf("VideoOut: %d display buffers registered, %ux%u (pitch %u)\n", bufferNum, unsigned(attribute->width),
                unsigned(attribute->height), unsigned(attribute->pitch_in_pixel));
    auto& group = port->groups[group_index];
    std::memcpy(&group.attrib, attribute, sizeof(BufferAttribute));
    group.is_occupied = true;

    for (u32 i = 0; i < bufferNum; i++) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(addresses[i]);
        port->buffer_slots[startIndex + i] = VideoOutBuffer{
            .group_index = group_index,
            .address_left = address,
            .address_right = 0,
        };
        Vulkan::FrameCapture::AddDisplayBuffer(address);

        // Reset flip label also when registering buffer
        port->buffer_labels[startIndex + i] = 0;
        port->SignalVoLabel();

        presenter->RegisterDisplayBuffer(group, address);
        LOG_INFO(Lib_VideoOut, "buffers[{}] = {:#x}", i + startIndex, address);
    }

    return group_index;
}

int VideoOutDriver::UnregisterBuffers(VideoOutPort* port, s32 attributeIndex) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    auto& group = port->groups[attributeIndex];
    group.is_occupied = false;

    for (auto& buffer : port->buffer_slots) {
        if (buffer.group_index != attributeIndex) {
            continue;
        }
        buffer.group_index = -1;
    }

    return ORBIS_OK;
}

int VideoOutDriver::ChangeBufferAttribute(VideoOutPort* port, s32 attributeIndex,
                                          const BufferAttribute* attribute) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "attributeIndex = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             attributeIndex, GetPixelFormatString(attribute->pixel_format), attribute->aspect_ratio,
             static_cast<u32>(attribute->tiling_mode), attribute->width, attribute->height,
             attribute->pitch_in_pixel, attribute->option);

    std::unique_lock lock{port->port_mutex};
    std::memcpy(&port->groups[attributeIndex].attrib, attribute, sizeof(BufferAttribute));
    return 0;
}

bool VideoOutDriver::Flip(const Request& req, const AlnFlipSlots::Slot& slot) {
    aln_boot_diag_count(ALN_DIAG_FLIP);
    static const bool first_flip = (aln_checkpoint("VideoOut: first guest flip"), true);
    (void)first_flip;
    AlnFlipStall::flip_taken_ns.store(AlnStats::SteadyNs(), std::memory_order_relaxed);
    if (slot.late.count() > 0) {
        AlnPacingStats::Add(AlnPacingStats::FlipLate, u64(slot.late.count()));
    }
    const bool present = flip_filter.Presents(AlnSettings::Get().frame_rate.load(), slot.vblank);
    AlnOverlay::LogGuestFlip();
    if (!present) {
        presenter->RetireFrame(req.frame);
    } else {
        // Update HDR status before presenting, then present the frame on the swap thread.
        const auto show = [this, frame = req.frame, hdr = req.port->is_hdr, submitted = req.submitted] {
            presenter->SetHDR(hdr);
            presenter->Present(frame);
            aln_boot_diag_count(ALN_DIAG_PRESENT);
            static const bool first_present = (aln_checkpoint("VideoOut: first frame presented"), true);
            (void)first_present;
            if (AlnLatencyTrace::enabled) {
                TracePresent(submitted);
            }
        };
        RunPresenter(show, req.frame);
    }
    Vulkan::FrameCapture::OnFlip(req.index >= 0 ? req.port->buffer_slots[req.index].address_left
                                                : 0);

    // ALN_FRAME_STATS=1: flip rate, frame time spread and stall causes, every 5 seconds.
    static const bool frame_stats = AlnStats::enabled;
    if (frame_stats) {
        using Clock = std::chrono::steady_clock;
        static Clock::time_point window_start = Clock::now(), last = window_start;
        static u32 frames;
        static double worst_ms;
        const auto now = Clock::now();
        const double frame_ms = std::chrono::duration<double, std::milli>(now - last).count();
        worst_ms = std::max(worst_ms, frame_ms);
        static std::vector<double> intervals;
        intervals.push_back(frame_ms);
        last = now;
        // Stall diagnostics: what happened during a long frame.
        static u64 last_gpu_ns, last_images, last_image_bytes, last_buffer_bytes;
        static u64 last_t[6], last_minflt, last_sigf, last_pc, last_pp, last_rc, last_rp;
        const u64 pc = AlnStats::protect_calls.load(), pp = AlnStats::protect_pages.load(),
                  rc = AlnStats::protect_revoke_calls.load(), rp = AlnStats::protect_revoke_pages.load();
        const u64 minflt = AlnStats::gpu_minor_faults.load(), sigf = AlnStats::gpu_signal_faults.load();
        static u64 last_copy_cpu, last_copy_sys, last_copy_flt;
        const u64 copy_cpu = AlnStats::t_copy_cpu.load(), copy_sys = AlnStats::copy_sys_us.load(),
                  copy_flt = AlnStats::copy_minflt.load();
        static u64 last_proc_flt, last_copy_ns, last_copy_bytes, last_rf, last_trf, last_twf;
        const u64 rf = AlnStats::read_faults.load(), trf = AlnStats::t_read_faults.load(),
                  twf = AlnStats::t_write_faults.load();
        // Every frame over 40 ms after the first, at most 10 per 5 s window.
        static bool primed = false;
        static u32 stalls_shown = 0;
        const bool stall = primed && frame_ms > 40.0 && stalls_shown < 10;
        stalls_shown += stall;
        primed = true;
        // Waits and work inside the long frame (window counters are reset every 5 s, so the
        // previous values are reset with them).
        static u64 last_wait[7];
        const u64 wait_now[7] = {AlnStats::t_readback_wait.load(), AlnStats::tick_wait_ns.load(),
                                 AlnStats::sync_recording_ns.load(), AlnStats::host_copies_wait_ns.load(),
                                 u64(Vulkan::g_aln_compile_ns.load()), u64(Vulkan::g_aln_compiles.load()),
                                 AlnStats::t_gc.load()};
        if (stall) {
            std::printf("Stall: %.1f ms frame; waits: readback %.1f ms, GPU ticks %.1f ms, "
                        "recorder %.1f ms, host copies %.1f ms; %llu compiles %.1f ms; GC %.1f ms\n",
                        frame_ms, (wait_now[0] - last_wait[0]) / 1e6, (wait_now[1] - last_wait[1]) / 1e6,
                        (wait_now[2] - last_wait[2]) / 1e6, (wait_now[3] - last_wait[3]) / 1e6,
                        static_cast<unsigned long long>(wait_now[5] - last_wait[5]),
                        (wait_now[4] - last_wait[4]) / 1e6, (wait_now[6] - last_wait[6]) / 1e6);
        }
        std::copy(std::begin(wait_now), std::end(wait_now), std::begin(last_wait));
        if (stall) {
            std::printf("       fault handlers: %llu read faults %.1f ms, write faults %.1f ms\n",
                        static_cast<unsigned long long>(rf - last_rf), (trf - last_trf) / 1e6,
                        (twf - last_twf) / 1e6);
        }
        last_rf = rf;
        last_trf = trf;
        last_twf = twf;
        const u64 copy_ns = AlnStats::t_copy.load(), copy_bytes = AlnStats::copy_bytes.load();
        u64 proc_flt = 0;
#ifndef _WIN32
        if (rusage usage{}; getrusage(RUSAGE_SELF, &usage) == 0) {
            proc_flt = usage.ru_minflt;
        }
#endif
        const u64 t_now[6] = {AlnStats::t_resident.load(), AlnStats::t_protect.load(),
                              AlnStats::t_image_create.load(), AlnStats::t_refresh.load(),
                              AlnStats::t_staging.load(), AlnStats::t_host_wait.load()};
        static u64 last_draws, last_dispatches, last_subs, last_sys, last_user, last_invol, last_vol;
        const u64 draws = AlnStats::draws.load(), dispatches = AlnStats::dispatches.load(),
                  subs = AlnStats::submissions.load(), sys_us = AlnStats::gpu_sys_us.load(),
                  user_us = AlnStats::gpu_user_us.load(), invol = AlnStats::gpu_invol_switches.load(),
                  vol = AlnStats::gpu_vol_switches.load();
        const u64 gpu_ns = GpuThreadCpuNs();
        const u64 images = AlnStats::images_registered.load();
        const u64 image_bytes = AlnStats::image_upload_bytes.load();
        const u64 buffer_bytes = AlnStats::buffer_upload_bytes.load();
        if (stall) {
            std::printf("       GPU thread on CPU %.1f ms; %llu images registered, "
                        "%.1f MB image uploads, %.1f MB buffer uploads\n",
                        (gpu_ns - last_gpu_ns) / 1e6,
                        static_cast<unsigned long long>(images - last_images),
                        (image_bytes - last_image_bytes) / 1e6,
                        (buffer_bytes - last_buffer_bytes) / 1e6);
            std::printf("       %llu draws, %llu dispatches, %llu submissions; GPU thread user %.1f ms, "
                        "kernel %.1f ms, %llu preempted, %llu waits\n",
                        static_cast<unsigned long long>(draws - last_draws),
                        static_cast<unsigned long long>(dispatches - last_dispatches),
                        static_cast<unsigned long long>(subs - last_subs), (user_us - last_user) / 1e3,
                        (sys_us - last_sys) / 1e3, static_cast<unsigned long long>(invol - last_invol),
                        static_cast<unsigned long long>(vol - last_vol));
        }
        if (stall) {
            std::printf("       ms in: resident %.1f, protect %.1f, image create %.1f, "
                        "image refresh %.1f, staging %.1f, waiting for host copies %.1f\n",
                        (t_now[0] - last_t[0]) / 1e6, (t_now[1] - last_t[1]) / 1e6,
                        (t_now[2] - last_t[2]) / 1e6, (t_now[3] - last_t[3]) / 1e6,
                        (t_now[4] - last_t[4]) / 1e6, (t_now[5] - last_t[5]) / 1e6);
            std::printf("       GPU thread page faults %llu (process %llu), protection faults %llu; "
                        "protect calls %llu (%llu pages), of which write-revoking %llu (%llu pages)\n",
                        static_cast<unsigned long long>(minflt - last_minflt),
                        static_cast<unsigned long long>(proc_flt - last_proc_flt),
                        static_cast<unsigned long long>(sigf - last_sigf),
                        static_cast<unsigned long long>(pc - last_pc),
                        static_cast<unsigned long long>(pp - last_pp),
                        static_cast<unsigned long long>(rc - last_rc),
                        static_cast<unsigned long long>(rp - last_rp));
        }
        last_pc = pc;
        last_pp = pp;
        last_rc = rc;
        last_rp = rp;
        last_minflt = minflt;
        if (stall && copy_ns > last_copy_ns) {
            std::printf("       guest copies %.1f MB in %.1f thread-ms, %.1f ms on CPU (kernel %.1f ms, "
                        "%llu page faults in large copies) (%.2f GB/s per thread)\n",
                        (copy_bytes - last_copy_bytes) / 1e6, (copy_ns - last_copy_ns) / 1e6,
                        (copy_cpu - last_copy_cpu) / 1e6, (copy_sys - last_copy_sys) / 1e3,
                        static_cast<unsigned long long>(copy_flt - last_copy_flt),
                        double(copy_bytes - last_copy_bytes) / double(copy_ns - last_copy_ns));
        }
        last_copy_ns = copy_ns;
        last_copy_cpu = copy_cpu;
        last_copy_sys = copy_sys;
        last_copy_flt = copy_flt;
        last_copy_bytes = copy_bytes;
        last_proc_flt = proc_flt;
        last_sigf = sigf;
        std::copy(std::begin(t_now), std::end(t_now), std::begin(last_t));
        last_draws = draws;
        last_dispatches = dispatches;
        last_subs = subs;
        last_sys = sys_us;
        last_user = user_us;
        last_invol = invol;
        last_vol = vol;
        last_gpu_ns = gpu_ns;
        last_images = images;
        last_image_bytes = image_bytes;
        last_buffer_bytes = buffer_bytes;
        ++frames;
        const double window = std::chrono::duration<double>(now - window_start).count();
        if (window >= 5.0) {
            const u32 compiles = Vulkan::g_aln_compiles.exchange(0);
            const u64 compile_ns = Vulkan::g_aln_compile_ns.exchange(0);
            const double capture_ms = Vulkan::g_aln_capture_ns.exchange(0) / 1e6;
            const double async_ms = Vulkan::g_aln_async_ns.exchange(0) / 1e6;
            const double wait_ms = Vulkan::g_aln_compile_wait_ns.exchange(0) / 1e6;
            const double snapshot_ms = Vulkan::g_aln_snapshot_ns.exchange(0) / 1e6;
            const double guest_wait_ms = Vulkan::g_aln_guest_wait_ns.exchange(0) / 1e6;
            const u32 pending_draws = Vulkan::g_aln_pending_draws.exchange(0);
            const u64 direct = Vulkan::Scheduler::direct_recordings.exchange(0);
            const u64 faults = AlnStats::tracker_faults.exchange(0);
            // GPU command thread CPU time per draw: comparable between builds even when the scene
            // (and so the frame rate) differs a little.
            static u64 window_draws = 0, window_gpu_us = 0;
            const u64 all_draws = AlnStats::draws.load();
            const u64 gpu_us = AlnStats::gpu_user_us.load() + AlnStats::gpu_sys_us.load();
            const double us_per_draw = all_draws > window_draws
                                           ? double(gpu_us - window_gpu_us) / (all_draws - window_draws)
                                           : 0.0;
            const double draws_per_frame = frames ? double(all_draws - window_draws) / frames : 0.0;
            window_draws = all_draws;
            window_gpu_us = gpu_us;
            std::printf("Frame stats: %.1f FPS, worst frame %.1f ms (vblank %u Hz); "
                        "%u shader/pipeline compiles, %.1f ms; async: capture %.1f ms, workers "
                        "%.1f ms, sync wait %.1f ms, snapshots %.1f ms, GPU capture wait %.1f ms, "
                        "%u pending draws; %llu recorder syncs; "
                        "%.0f write faults/s; GPU thread %.2f us/draw, "
                        "%.0f draws/frame, idle %.1f%%; blocked: recorder %.1f%%, host copies "
                        "%.1f%% (%.0f/frame), copy threads %.1f%%, GPU ticks %.1f%%; "
                        "reduced-size draws %.0f/frame of %.0f in the scene\n",
                        frames / window, worst_ms, EmulatorSettings.GetVblankFrequency(), compiles,
                        compile_ns / 1e6, capture_ms, async_ms, wait_ms, snapshot_ms, guest_wait_ms,
                        pending_draws,
                        static_cast<unsigned long long>(direct),
                        faults / window, us_per_draw, draws_per_frame,
                        AlnStats::gpu_idle_ns.exchange(0) / (window * 1e7),
                        AlnStats::sync_recording_ns.exchange(0) / (window * 1e7),
                        AlnStats::host_copies_wait_ns.exchange(0) / (window * 1e7),
                        frames ? double(AlnStats::host_copy_waits.exchange(0)) / frames : 0.0,
                        AlnStats::copy_threads_wait_ns.exchange(0) / (window * 1e7),
                        AlnStats::tick_wait_ns.exchange(0) / (window * 1e7),
                        frames ? double(AlnStats::reduced_draws.exchange(0)) / frames : 0.0,
                        frames ? double(AlnStats::scene_draws.exchange(0)) / frames : 0.0);
            presenter->ReportCompilerStats();
            Vulkan::WaitDiagnostics::Report();
            // Frame pacing: spread of the guest flip intervals (judder that the mean hides).
            if (intervals.size() > 2) {
                std::vector<double> sorted = intervals;
                std::sort(sorted.begin(), sorted.end());
                const double median = sorted[sorted.size() / 2];
                double sum = 0, sq = 0;
                u32 spikes = 0;
                for (const double ms : intervals) {
                    sum += ms;
                    sq += ms * ms;
                    spikes += ms > 1.5 * median;
                }
                const double mean = sum / intervals.size();
                std::printf("Frame pacing: median %.2f ms, stddev %.2f ms, p99 %.2f ms, "
                            "%u frames over 1.5x median\n",
                            median, std::sqrt(std::max(0.0, sq / intervals.size() - mean * mean)),
                            sorted[std::min(sorted.size() - 1, sorted.size() * 99 / 100)], spikes);
            }
            intervals.clear();
            window_start = now;
            frames = 0;
            worst_ms = 0;
            stalls_shown = 0;
            std::fill(std::begin(last_wait) + 1, std::begin(last_wait) + 6, 0);
        }
    }

    // Update flip status.
    auto* port = req.port;
    {
        std::unique_lock lock{port->port_mutex};
        auto& flip_status = port->flip_status;
        flip_status.count++;
        flip_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
        flip_status.tsc = Libraries::Kernel::sceKernelReadTsc();
        flip_status.flip_arg = req.flip_arg;
        flip_status.current_buffer = req.index;
        if (req.eop) {
            --flip_status.gc_queue_num;
        }
        --flip_status.flip_pending_num;
    }

    // Trigger flip events for the port.
    for (auto event : port->flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->TriggerEvent(
                static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                Kernel::OrbisKernelEvent::Filter::VideoOut,
                reinterpret_cast<void*>(static_cast<u64>(OrbisVideoOutInternalEventId::Flip) |
                                        (req.flip_arg << 16)));
        }
    }

    // Reset prev flip label
    if (port->prev_index != -1) {
        port->buffer_labels[port->prev_index] = 0;
        port->SignalVoLabel();
    }
    // save to prev buf index
    port->prev_index = req.index;
    return present;
}

void VideoOutDriver::DrawBlankFrame() {
    RunPresenter([this] {
        const auto empty_frame = presenter->PrepareBlankFrame(true);
        presenter->Present(empty_frame, false, false);
    });
}

void VideoOutDriver::DrawLastFrame() {
    RunPresenter([this] {
        const auto frame = presenter->PrepareLastFrame();
        if (frame != nullptr) {
            presenter->Present(frame, true);
        }
    });
}

void VideoOutDriver::RepeatLastFrame() {
    if (late_frame.TakesRepeat()) {
        return;
    }
    RunPresenter([this] {
        const auto frame = presenter->PrepareLastFrame();
        if (frame != nullptr) {
            presenter->Present(frame, true);
        }
    });
}

namespace {
constexpr auto kLimiterSpinWindow = std::chrono::microseconds(500);

// A coarse wait can return about a millisecond late, so it stops short and the rest is yielded.
void WaitUntilSlot(std::chrono::steady_clock::time_point slot) {
    using Clock = std::chrono::steady_clock;
    const auto coarse = slot - Clock::now() - kLimiterSpinWindow;
#ifdef _WIN32
    thread_local const HANDLE timer =
        CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (coarse > Clock::duration::zero()) {
        LARGE_INTEGER due;
        due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(coarse).count() / 100;
        if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer, INFINITE);
        } else {
            std::this_thread::sleep_for(coarse);
        }
    }
#else
    if (coarse > Clock::duration::zero()) {
        std::this_thread::sleep_for(coarse);
    }
#endif
    while (Clock::now() < slot) {
        std::this_thread::yield();
    }
}

// Extra presents on the GPU command thread would hold back the game's own work, so only a presenter that can repeat
// off that thread gets a repeat cadence.
unsigned RepeatCadence(int frame_rate, double display_hz) {
    if (!presenter->CanRepeatFrames()) {
        return 0u;
    }
    return AlnFramePacing::RepeatCadenceHz(frame_rate, display_hz);
}

// Counters the performance monitor reads once a guest frame: relaxed loads of what the minute lines already count.
AlnPerf::Metrics PerfMetrics() {
    const auto load = [](const auto& value) { return std::uint64_t(value.load(std::memory_order_relaxed)); };
    const auto& readbacks = AlnWriteThroughStats::counters;
    const auto& visual = AlnVisualDiag::counters;
    AlnPerf::Metrics m{};
    m[AlnPerf::GpuCpuUs] = load(AlnStats::gpu_user_us) + load(AlnStats::gpu_sys_us);
    m[AlnPerf::GpuCpuCycles] = load(AlnStats::gpu_thread_cycles);
    m[AlnPerf::GpuIdleNs] = load(AlnStats::gpu_idle_ns);
    m[AlnPerf::GpuTickWaitNs] = load(AlnStats::tick_wait_ns);
    m[AlnPerf::RecordingWaitNs] = load(AlnStats::sync_recording_ns);
    m[AlnPerf::HostCopyWaitNs] = load(AlnStats::host_copies_wait_ns);
    m[AlnPerf::PresentWaits] = load(AlnStats::present_frame_waits);
    m[AlnPerf::PresentWaitNs] = load(AlnStats::present_frame_wait_ns);
    m[AlnPerf::Draws] = load(AlnStats::draws);
    m[AlnPerf::Dispatches] = load(AlnStats::dispatches);
    m[AlnPerf::Submissions] = load(visual[std::size_t(AlnVisualDiag::Count::Submissions)]);
    m[AlnPerf::Readbacks] = load(readbacks.downloads);
    m[AlnPerf::ReadbackWaits] = load(readbacks.download_waits);
    m[AlnPerf::ReadbackWaitNs] = load(readbacks.wait_ns);
    m[AlnPerf::ReadbackBytes] = load(readbacks.download_bytes);
    m[AlnPerf::BatchedWaits] = load(readbacks.batched_waits);
    m[AlnPerf::FullOverwrites] = load(readbacks.full_overwrites);
    m[AlnPerf::EarlySubmits] = load(readbacks.early_submits);
    m[AlnPerf::EarlySubmitNs] = load(readbacks.early_submit_ns);
    m[AlnPerf::DrawRecordingBusyNs] = AlnDrawLoad::TicksToNs(load(AlnDrawLoad::draw_recording_busy_ticks));
    m[AlnPerf::DrawRecordingWaitNs] = AlnDrawLoad::TicksToNs(load(AlnDrawLoad::draw_recording_wait_ticks));
    m[AlnPerf::RecorderBusyNs] = load(AlnDrawLoad::recorder_busy_ns);
    m[AlnPerf::ImageUploadBytes] = load(AlnStats::image_upload_bytes);
    m[AlnPerf::BufferUploadBytes] = load(AlnStats::buffer_upload_bytes);
    m[AlnPerf::PipelinesBuilt] = load(AlnStats::pipelines_built);
    m[AlnPerf::IndirectDraws] = load(visual[std::size_t(AlnVisualDiag::Count::IndirectDraws)]);
    m[AlnPerf::IndirectDispatches] = load(visual[std::size_t(AlnVisualDiag::Count::IndirectDispatches)]);
    m[AlnPerf::MissedInvalidations] = load(visual[std::size_t(AlnVisualDiag::Count::MissedInvalidations)]);
    m[AlnPerf::StaleTextures] = load(visual[std::size_t(AlnVisualDiag::Count::StaleNoUpload)]) +
                                load(visual[std::size_t(AlnVisualDiag::Count::ChangedAfterUpload)]);
    m[AlnPerf::Captures] = load(visual[std::size_t(AlnVisualDiag::Count::CapturesRequested)]);
    std::uint64_t steps = 0, skipped = 0, stepper_us = 0;
    stepper_diag_totals(&steps, &skipped, &stepper_us);
    m[AlnPerf::Steps] = steps;
    m[AlnPerf::SkippedSteps] = skipped;
    m[AlnPerf::StepperUs] = stepper_us;
    m[AlnPerf::DeviceImageBytes] = load(VideoCore::device_image_bytes);
    namespace C = AlnPerfCounters;
    const auto timed = [&](const C::Timed& t, AlnPerf::Metric count, AlnPerf::Metric ns) {
        if (count != AlnPerf::MetricCount) m[count] = load(t.count);
        m[ns] = load(t.ns);
    };
    timed(C::acquire, AlnPerf::MetricCount, AlnPerf::AcquireNs);
    timed(C::queue_submit, AlnPerf::MetricCount, AlnPerf::QueueSubmitNs);
    timed(C::present, AlnPerf::MetricCount, AlnPerf::PresentNs);
    timed(C::image_upload, AlnPerf::Uploads, AlnPerf::UploadNs);
    timed(C::translation_blocking, AlnPerf::TranslationsBlocking, AlnPerf::TranslationBlockingNs);
    timed(C::translation_background, AlnPerf::TranslationsBackground, AlnPerf::TranslationBackgroundNs);
    timed(C::pipeline_blocking, AlnPerf::PipelinesBlocking, AlnPerf::PipelineBlockingNs);
    timed(C::pipeline_background, AlnPerf::PipelinesBackground, AlnPerf::PipelineBackgroundNs);
    m[AlnPerf::PipelinesRestored] = load(C::pipeline_restored.count);
    m[AlnPerf::Invalidations] = load(C::invalidations);
    m[AlnPerf::GcPasses] = load(C::gc_passes);
    m[AlnPerf::Evictions] = load(C::evictions);
    m[AlnPerf::Recreations] = load(C::recreations);
    m[AlnPerf::Expansions] = load(C::expansions);
    m[AlnPerf::AllocationFallbacks] = load(C::allocation_fallbacks);
    m[AlnPerf::VideoStarts] = load(C::video_starts);
    runtime_file_perf(&m[AlnPerf::FileReads], &m[AlnPerf::FileReadBytes], &m[AlnPerf::FileReadNs]);
    runtime_savedata_perf(&m[AlnPerf::SaveOps], &m[AlnPerf::SaveNs]);
    const auto& gpu_time = AlnGpuTime::counters;
    m[AlnPerf::GpuBusyNs] = load(gpu_time.busy_ns);
    m[AlnPerf::GpuTimedSubmissions] = load(gpu_time.timed);
    m[AlnPerf::GpuUntimedSubmissions] = load(gpu_time.untimed);
    m[AlnPerf::GpuDetailFrames] = load(gpu_time.detail_frames);
    m[AlnPerf::GpuDetailBusyNs] = load(gpu_time.detail_busy_ns);
    for (std::size_t c = 0; c < AlnGpuTime::NumCategories; ++c) {
        m[AlnPerf::GpuOtherNs + c] = load(gpu_time.category_ns[c]);
    }
    return m;
}

// The incident's context the counters do not carry: GPU memory as the texture GC last saw it, the compute shaders the
// sampled frames spent GPU time on, and the settings that shape the GPU's work.
std::vector<std::string> IncidentExtras() {
    std::vector<std::string> lines;
    {
        auto& shared = AlnGpuTime::shared;
        std::scoped_lock lock{shared.mutex};
        lines.push_back("GPU memory at the last texture GC sample: " +
                        (shared.memory.empty() ? std::string("not sampled yet") : shared.memory));
        lines.push_back("compute shaders by GPU time on the sampled frames: " +
                        AlnGpuTime::TopShadersText(shared.shaders, shared.shader_frames, 6));
    }
    const auto& settings = AlnSettings::Get();
    const auto& wt = AlnWriteThroughStats::counters;
    const auto load = [](const auto& value) { return static_cast<unsigned long long>(value.load(std::memory_order_relaxed)); };
    char mission[96];
    const std::size_t mission_size = runtime_mission_name(mission, sizeof(mission));
    lines.push_back(AlnPerf::Fmt(
        "settings: render %dx%d, output %dx%d, aspect ratio %s, SMAA %s, FSR %s; GPU Write-Through %s (session: %llu "
        "writes through, %.1f MiB, %.1f ms; %llu write faults); Visual Diagnostics %s (its captures wait for the GPU, "
        "counted with the readback and tick waits); mission %s",
        settings.image_width.load(), settings.image_height.load(), settings.window_width.load(),
        settings.window_height.load(), settings.aspect_ratio.c_str(), settings.smaa.load() ? "on" : "off",
        settings.fsr1.load() ? "on" : "off", settings.gpu_write_through.load() ? "ON" : "OFF", load(wt.write_throughs),
        double(load(wt.write_through_bytes)) / 1048576.0, double(load(wt.write_through_ns)) / 1e6,
        load(wt.write_faults), AlnVisualDiag::SessionActive() ? "active" : "inactive",
        mission_size ? std::string(mission, mission_size).c_str() : "not known"));
    lines.push_back(AlnPerf::Fmt(
        "GPU readback-ahead (session): %llu write faults without a wait, %llu waits for a copy under way, %llu guest writes "
        "not waiting, %llu copies, %llu fallbacks, %llu ranges held",
        load(wt.avoided_waits), load(wt.shared_waits), load(wt.deferred_writes), load(wt.captures),
        load(wt.ahead_fallbacks), load(wt.live_ranges)));
    const auto& pace = AlnFlipSlots::pace;
    lines.push_back(AlnPerf::Fmt(
        "guest flips (session): %llu on their vblank, %llu after it, %llu slots missed; now %u slots kept in a row, %u flips "
        "waiting for a slot; %llu frames not shown (the presenter still had an older one)",
        load(pace.on_time), load(pace.late), load(pace.missed), pace.kept.load(std::memory_order_relaxed),
        pace.ready.load(std::memory_order_relaxed), load(AlnPacingStats::replaced)));
    if (char recovery[512]; stepper_recovery_report(recovery, sizeof(recovery))) {
        lines.push_back(std::string("session: ") + recovery);
    }
    return lines;
}

// Present thread: the frame rate, the game's stepper, the GPU data downloads and buffer readbacks, a line each a minute
// while the game runs. ALN_FRAME_STATS replaces the frame rate line and resets the counters it reads.
class FrameRateSummary {
public:
    explicit FrameRateSummary(std::chrono::steady_clock::time_point now) : clock_{now} {
        Restart(now);
        AlnVisualDiag::recorder.SetLog([](const char* line) { aln_log_line(stdout, line); });
        AlnPerf::monitor.SetSink([](const std::string& line) { aln_log_line(stdout, line.c_str()); });
        AlnPerf::monitor.SetProbe([] {
            return AlnPerf::StallProbe{AlnStats::gpu_idle_since_ns.load(std::memory_order_relaxed),
                                       AlnStats::pipeline_builds_running.load(std::memory_order_relaxed), true,
                                       PerfMetrics()};
        });
        AlnPerf::monitor.SetExtras(IncidentExtras);
        AlnPerf::runner.SetAlso([] { AlnVisualDiag::recorder.DrainIfQueued(); });
        AlnPerf::runner.Start();
    }

    static AlnVisualDiag::Waits TimelineWaits() {
        const auto& readbacks = AlnWriteThroughStats::counters;
        return {readbacks.download_waits.load(std::memory_order_relaxed), readbacks.wait_ns.load(std::memory_order_relaxed),
                AlnStats::present_frame_waits.load(std::memory_order_relaxed),
                AlnStats::present_frame_wait_ns.load(std::memory_order_relaxed)};
    }

    void Tick(std::chrono::steady_clock::time_point now) {
        const bool write_through = AlnSettings::Get().gpu_write_through.load();
        for (const auto& line : write_through_report_.Poll(now, write_through)) {
            aln_log_line(stdout, line.c_str());
        }
        for (const auto& line : visual_report_.Poll(now)) {
            aln_log_line(stdout, line.c_str());
        }
        AlnVisualDiag::TickTimeline(now, TimelineWaits());
        auto& final_summary = AlnFrameReport::WindowCloseSummary();
        const auto report = AlnFrameReport::ReportDue(clock_, now, final_summary.Pending());
        if (report == AlnFrameReport::Report::None) {
            return;
        }
        if (report != AlnFrameReport::Report::FinalTooShort) {
            const double seconds = clock_.Seconds(now);
            const bool final = report == AlnFrameReport::Report::Final;
            const StepperWindow steps = stepper_diag_take();
            if (!AlnStats::enabled) {
                PrintFrameRate(seconds, final, steps);
            }
            char stepper[512];
            if (stepper_window_format(&steps, seconds, stepper, sizeof(stepper))) {
                aln_log_line(stdout, stepper);
            }
            if (stepper_recovery_format(&steps, stepper_recovery_enabled(), seconds, stepper, sizeof(stepper))) {
                aln_log_line(stdout, stepper);
            }
            Restart(now);
        }
        if (report != AlnFrameReport::Report::Minute) {
            for (const auto& line : write_through_report_.Final(now, write_through)) {
                aln_log_line(stdout, line.c_str());
            }
            for (const auto& line : visual_report_.Final(now)) {
                aln_log_line(stdout, line.c_str());
            }
            for (const auto& line : AlnVisualDiag::session.Stop(now, true)) {
                aln_log_line(stdout, line.c_str());
            }
            AlnVisualDiag::recorder.Drain();
            AlnPerf::SetContext(AlnPerf::ShuttingDown, true);
            AlnPerf::runner.Stop();
            final_summary.Done();
        }
    }

private:
    void PrintFrameRate(double seconds, bool final, const StepperWindow& steps) {
        const AlnFrameReport::Counters counters = AlnOverlay::FrameCounters();
        const AlnFrameReport::Rates rates = AlnFrameReport::RatesBetween(counters_, counters, seconds);
        if (rates.game_fps > 0.0) {
            if (final) {
                aln_log_line(stdout, AlnFrameReport::FinalHeader(seconds).c_str());
            }
            const auto share = [seconds](u64 from, u64 to) { return to > from ? (to - from) / (seconds * 1e7) : 0.0; };
            const u64 draws = AlnStats::draws.load();
            const u64 flips = counters.guest_flips - counters_.guest_flips;
            const AlnFrameReport::GpuThreadLoad load{
                .cpu = share(cpu_ns_, GpuThreadCpuNs()),
                .idle = share(idle_ns_, AlnStats::gpu_idle_ns.load()),
                .gpu_wait = share(tick_wait_ns_, AlnStats::tick_wait_ns.load()),
                .recorder = share(recorder_ns_, AlnStats::sync_recording_ns.load()),
                .host_copies = share(copies_ns_, AlnStats::host_copies_wait_ns.load()),
                .draws_per_frame = flips ? double(draws - draws_) / double(flips) : 0.0,
            };
            aln_log_line(stdout, AlnFrameReport::SummaryLine(rates, load).c_str());
            aln_log_line(stdout, Vulkan::WaitDiagnostics::SummaryLine(
                                     Vulkan::WaitDiagnostics::Get().Take(),
                                     AlnStats::present_frame_waits.load() - frame_waits_,
                                     AlnStats::present_frame_wait_ns.load() - frame_wait_ns_)
                                     .c_str());
            AlnPacingStats::Window window = AlnPacingStats::TakeWindow();
            const auto& pace = AlnFlipSlots::pace;
            window.on_time = pace.on_time.load() - on_time_;
            window.late = pace.late.load() - late_;
            window.missed = pace.missed.load() - missed_;
            window.replaced = AlnPacingStats::replaced.load() - replaced_;
            window.display_hz = AlnSettings::Get().display_refresh_hz.load();
            aln_log_line(stdout, AlnPacingStats::FrameLine(window).c_str());
            aln_log_line(stdout, AlnPacingStats::PaceLine(window).c_str());
            const std::string limit = AlnFrameLimit::Line({
                .seconds = seconds,
                .new_fps = rates.game_fps,
                .target_fps = steps.step_seconds > 0.0f ? 1.0 / steps.step_seconds : 0.0,
                .present_wait_seconds = double(AlnStats::present_frame_wait_ns.load() - frame_wait_ns_) / 1e9,
                .gpu_wait_share = load.gpu_wait / 100.0,
                .stepper_seconds = steps.update_ms_sum / 1e3,
            });
            if (!limit.empty()) {
                aln_log_line(stdout, limit.c_str());
            }
        }
    }

    void Restart(std::chrono::steady_clock::time_point now) {
        clock_.Restart(now);
        if (!AlnStats::enabled) {
            Vulkan::WaitDiagnostics::Get().Take();
        }
        frame_waits_ = AlnStats::present_frame_waits.load();
        frame_wait_ns_ = AlnStats::present_frame_wait_ns.load();
        counters_ = AlnOverlay::FrameCounters();
        cpu_ns_ = GpuThreadCpuNs();
        idle_ns_ = AlnStats::gpu_idle_ns.load();
        tick_wait_ns_ = AlnStats::tick_wait_ns.load();
        recorder_ns_ = AlnStats::sync_recording_ns.load();
        copies_ns_ = AlnStats::host_copies_wait_ns.load();
        draws_ = AlnStats::draws.load();
        AlnPacingStats::TakeWindow();
        on_time_ = AlnFlipSlots::pace.on_time.load();
        late_ = AlnFlipSlots::pace.late.load();
        missed_ = AlnFlipSlots::pace.missed.load();
        replaced_ = AlnPacingStats::replaced.load();
    }

    AlnFrameReport::SummaryClock clock_;
    AlnWriteThroughStats::Reporter write_through_report_;
    AlnVisualDiag::Reporter visual_report_;
    AlnFrameReport::Counters counters_{};
    u64 cpu_ns_ = 0, idle_ns_ = 0, tick_wait_ns_ = 0, recorder_ns_ = 0, copies_ns_ = 0, draws_ = 0;
    u64 frame_waits_ = 0, frame_wait_ns_ = 0;
    u64 on_time_ = 0, late_ = 0, missed_ = 0, replaced_ = 0;
};
} // namespace

bool VideoOutDriver::SubmitFlip(VideoOutPort* port, s32 index, s64 flip_arg,
                                bool is_eop /*= false*/) {
    {
        std::unique_lock lock{port->port_mutex};
        if (index != -1 && port->flip_status.flip_pending_num > 16) {
            LOG_ERROR(Lib_VideoOut, "Flip queue is full");
            return false;
        }

        if (is_eop) {
            ++port->flip_status.gc_queue_num;
        }
        ++port->flip_status.flip_pending_num; // integral GPU and CPU pending flips counter
        port->flip_status.submit_tsc = Libraries::Kernel::sceKernelReadTsc();
    }
    AlnStats::guest_flip_requests.fetch_add(1, std::memory_order_relaxed);

    if (!is_eop) {
        // Non EOP flips can arrive from any thread so ask GPU thread to perform them
        liverpool->SendCommand([=, this]() { SubmitFlipInternal(port, index, flip_arg, is_eop); });
    } else {
        SubmitFlipInternal(port, index, flip_arg, is_eop);
    }

    return true;
}

void VideoOutDriver::SubmitFlipInternal(VideoOutPort* port, s32 index, s64 flip_arg, bool is_eop) {
    const auto submitted = std::chrono::steady_clock::now();
    const AlnPerf::Metrics metrics = PerfMetrics();
    // EOP flips run on the IRQ handler and regular flips on the GPU command thread: one frame boundary at a time.
    static std::mutex frame_boundary_mutex;
    {
        std::scoped_lock lock{frame_boundary_mutex};
        AlnVisualDiag::history.EndFrame(index == -1);
        AlnVisualDiag::Add(AlnVisualDiag::Count::GuestFrames);
        // The monitor needs non-decreasing times: taken under the lock, not before it.
        const auto boundary = std::chrono::steady_clock::now();
        // The game's own frame rate: a flip every flip_rate + 1 vblanks (30 FPS gameplay at 60 Hz is not a drop).
        AlnPerf::monitor.OnFrame(
            std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(boundary.time_since_epoch()).count()),
            AlnVisualDiag::history.Frame() - 1,
            double(EmulatorSettings.GetVblankFrequency()) / double(port->flip_rate + 1),
            AlnPerf::FrameContext(), metrics);
    }
    VideoCore::PresentFrame* frame;
    if (index == -1) {
        frame = presenter->PrepareBlankFrame(false);
    } else {
        const auto& buffer = port->buffer_slots[index];
        ASSERT_MSG(buffer.group_index >= 0, "Trying to flip an unregistered buffer!");
        const auto& group = port->groups[buffer.group_index];
        frame = presenter->PrepareFrame(group, buffer.address_left);
    }

    flips.Push({
        .frame = frame,
        .port = port,
        .flip_arg = flip_arg,
        .index = index,
        .eop = is_eop,
        .submitted = submitted,
    });
    AlnFlipStall::request_pushed_ns.store(AlnStats::SteadyNs(), std::memory_order_relaxed);
    flips.AtReady(
        std::chrono::steady_clock::now(),
        [this](const Request& request, const AlnFlipSlots::Slot& slot) {
            if (Flip(request, slot)) {
                late_frame.Shown();
            }
            FRAME_END;
        });
}

void VideoOutDriver::PresentThread(std::stop_token token) {
    const std::chrono::nanoseconds vblank_period(1000000000 /
                                                 EmulatorSettings.GetVblankFrequency());

    Common::SetCurrentThreadName("shadPS4:PresentThread");
    Common::SetCurrentThreadRealtime(vblank_period);

    // A stall is not repaid with vblanks back to back: the game would run those frames faster than real time.
    Common::AccurateTimer timer{vblank_period, 2 * vblank_period};
    auto& settings = AlnSettings::Get();
    int frame_rate = settings.frame_rate.load();
    bool vsync = settings.vsync.load();
    double display_hz = settings.display_refresh_hz.load();
    AlnFramePacing::RepeatPlan repeats;
    const auto start_pacing = [&] {
        const unsigned cadence = RepeatCadence(frame_rate, display_hz);
        repeats = AlnFramePacing::RepeatPlan{cadence, EmulatorSettings.GetVblankFrequency()};
        repeat_cadence.store(cadence, std::memory_order_relaxed);
        std::printf("VideoOut: vblank %u Hz, frame rate %s, repeat cadence %s, VSync %s%s, display %.2f Hz\n",
                    EmulatorSettings.GetVblankFrequency(), AlnFramePacing::ModeName(frame_rate).c_str(),
                    cadence ? (std::to_string(cadence) + " FPS").c_str() : "none", vsync ? "on" : "off",
                    AlnPresent::GamescopeSession() ? " (Gamescope paces presents)" : "", display_hz);
    };
    start_pacing();
    FrameRateSummary summary{std::chrono::steady_clock::now()};
    if (AlnLatencyTrace::enabled) {
        std::printf("Latency trace: on (ALN_INPUT_LATENCY_TRACE=1), pad and present lines every 5 s\n");
    }

    auto last_tick = std::chrono::steady_clock::now();
    while (!token.stop_requested()) {
        timer.Start();
        const auto tick_start = std::chrono::steady_clock::now();
        AlnPacingStats::Add(AlnPacingStats::VblankInterval, u64(std::chrono::nanoseconds(tick_start - last_tick).count()));
        last_tick = tick_start;
        if (settings.frame_rate.load() != frame_rate || settings.vsync.load() != vsync ||
            settings.display_refresh_hz.load() != display_hz) {
            frame_rate = settings.frame_rate.load();
            vsync = settings.vsync.load();
            display_hz = settings.display_refresh_hz.load();
            start_pacing();
        }

        if (DebugState.IsGuestThreadsPaused()) {
            flips.CloseSlot();
            DrawLastFrame();
            timer.End();
            continue;
        }

        bool new_frame = false;
        auto& vblank_status = main_port.vblank_status;
        const auto slot = flips.AtVblank(
            vblank_status.count, main_port.flip_rate, tick_start,
            [&](const Request& request, const AlnFlipSlots::Slot& flip_slot) {
                new_frame = true;
                Flip(request, flip_slot);
                FRAME_END;
            });
        if (slot == AlnFlipSlots::FlipQueue<Request>::Result::Empty) {
            // The save list, the Options menu and the text entry stay live while the game draws nothing.
            const auto now = std::chrono::steady_clock::now();
            static auto last_redraw = now;
            if (main_port.is_open && AlnOverlay::CapturesInput() &&
                now - last_redraw >= std::chrono::milliseconds(16)) {
                last_redraw = now;
                DrawLastFrame();
            } else if (timer.GetTotalWait().count() < 0) { // Dont draw too fast
                if (!main_port.is_open) {
                    DrawBlankFrame();
                } else if (ImGui::Core::MustKeepDrawing()) {
                    DrawLastFrame();
                }
            }
        }

        {
            // Needs lock here as can be concurrently read by `sceVideoOutGetVblankStatus`
            std::scoped_lock lock{main_port.vo_mutex};

            // Trigger flip events for the port
            for (auto event : main_port.vblank_events) {
                auto equeue = Kernel::GetEqueue(event);
                if (equeue != nullptr) {
                    equeue->TriggerEvent(
                        static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                        Kernel::OrbisKernelEvent::Filter::VideoOut,
                        reinterpret_cast<void*>(
                            static_cast<u64>(OrbisVideoOutInternalEventId::Vblank) |
                            (vblank_status.count << 16)));
                }
            }

            // Update vblank status
            vblank_status.count++;
            vblank_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
            vblank_status.tsc = Libraries::Kernel::sceKernelReadTsc();
            main_port.vblank_cv.notify_all();
        }
        summary.Tick(tick_start);

        // Frame rate above 60: the guest gets its vblank and flip on time; the slots left before the next vblank show
        // the last frame again.
        repeats.BeginInterval(tick_start, vblank_period, new_frame);
        while (main_port.is_open && !token.stop_requested()) {
            const auto slot = repeats.NextRepeat();
            if (!slot) {
                break;
            }
            if (std::chrono::steady_clock::now() < *slot) {
                WaitUntilSlot(*slot);
            }
            RepeatLastFrame();
            repeats.Repeated(std::chrono::steady_clock::now());
        }

        timer.End();
    }
}

} // namespace Libraries::VideoOut
