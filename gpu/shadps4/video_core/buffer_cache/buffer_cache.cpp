// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <chrono>
#include <array>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <magic_enum/magic_enum.hpp>
#include "aln_copy_pool.h"
#include "aln_diag_copy.h"
#include "aln_log_repeat.h"
#include "aln_toggles.h"
#include "aln_visual_diag.h"
#include "aln_write_through_stats.h"
#include "common/alignment.h"
#include "common/device_lost.h"
#include "common/gpu_trace.h"
#include "core/memory.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/buffer_cache/backing_memory.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/buffer_cache/guest_write_through.h"
#include "video_core/buffer_cache/memory_tracker.h"
#include "video_core/buffer_cache/texel_image_copies.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"

#include <vk_mem_alloc.h>

namespace VideoCore {

static constexpr size_t GDS_BUFFER_SIZE = 64_KB;
static constexpr size_t NULL_INDEX_BUFFER_SIZE = 16;
static constexpr size_t STREAM_BUFFER_SIZE = 128_MB;

static constexpr auto ARENA_USAGE =
    vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst |
    vk::BufferUsageFlagBits::eUniformBuffer | vk::BufferUsageFlagBits::eStorageBuffer |
    vk::BufferUsageFlagBits::eIndexBuffer | vk::BufferUsageFlagBits::eVertexBuffer |
    vk::BufferUsageFlagBits::eIndirectBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress;

std::optional<u32> FindMemoryType(const vk::PhysicalDeviceMemoryProperties& properties,
                                  vk::MemoryPropertyFlags wanted, u32 memory_type_bits) {
    for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
        if (((memory_type_bits >> i) & 1) == 0) {
            continue;
        }
        const auto flags = properties.memoryTypes[i].propertyFlags;
        if ((flags & wanted) == wanted) {
            return i;
        }
    }
    return std::nullopt;
}

BufferCache::BufferCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                         Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                         TextureCache& texture_cache_, PageManager& tracker)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_},
      staging_pool{runtime_.GetStagingPool()}, liverpool{liverpool_},
      memory{Core::Memory::Instance()}, texture_cache{texture_cache_},
      memory_tracker{std::make_unique<MemoryTracker>(tracker)},
      stream_buffer{instance, scheduler, MemoryType::Stream, STREAM_BUFFER_SIZE},
      gds_buffer{instance, 0, GDS_BUFFER_SIZE, MemoryType::Stream, "GDS Buffer"},
      memory_semaphore{instance, Common::GpuTrace::Timeline::SparseBind} {
    const auto arena_mode =
        ArenaLayout::SelectArenaModeFromEnvironment(instance.IsSparseBufferSupported());
    sparse_arenas = !ArenaLayout::IsFullyResident(arena_mode);
    const u64 max_buffer_size = instance.GetMaxBufferSize();
    const u64 max_allocation_size = instance.MaxMemoryAllocationSize();
    arena_page_bits = ArenaLayout::PageBits(sparse_arenas, max_buffer_size, max_allocation_size);
    arena_page_size = u64{1} << arena_page_bits;
    num_arena_pages = ArenaLayout::NumPages(arena_page_bits);
    if (!sparse_arenas) {
        ASSERT_MSG(ArenaLayout::ResidentPageFits(arena_page_bits, max_buffer_size,
                                                 max_allocation_size),
                   "Vulkan buffer cache: sparse buffers unavailable and the driver allows only "
                   "{} MiB buffers and {} MiB allocations, below the {} MiB fully resident arena",
                   max_buffer_size >> 20, max_allocation_size >> 20, arena_page_size >> 20);
        std::printf("%s\n",
                    ArenaLayout::FullyResidentStartupLine(arena_mode, arena_page_size >> 20).c_str());
    } else if (arena_page_bits != MAX_ARENA_PAGE_BITS) {
        LOG_INFO(Render_Vulkan, "Buffer arenas of {} MiB (driver buffer limit {} MiB)",
                 arena_page_size >> 20, max_buffer_size >> 20);
    }
    const vk::BufferCreateInfo probe_ci = {
        .flags = sparse_arenas ? vk::BufferCreateFlagBits::eSparseBinding |
                                     vk::BufferCreateFlagBits::eSparseResidency
                               : vk::BufferCreateFlags{},
        .size = arena_page_size,
        .usage = ARENA_USAGE,
        .sharingMode = vk::SharingMode::eExclusive,
    };
    const vk::DeviceBufferMemoryRequirements req_info = {
        .pCreateInfo = &probe_ci,
    };
    const auto device = instance.GetDevice();
    const auto reqs = device.getBufferMemoryRequirements(req_info).memoryRequirements;
    const u64 arena_block_size = ArenaLayout::BlockSize(sparse_arenas, reqs.alignment);
    ASSERT_MSG(std::popcount(arena_block_size) == 1 && arena_block_size <= arena_page_size,
               "Arena block size {} is not a power of 2 within a {} MiB arena page",
               arena_block_size, arena_page_size >> 20);
    block_size = static_cast<u32>(arena_block_size);
    block_shift = std::bit_width(block_size) - 1;
    blocks_per_arena_page = arena_page_size / block_size;
    blocks_per_arena_page_shift = arena_page_bits - block_shift;
    if (sparse_arenas) {
        arena_map.Configure(num_arena_pages, blocks_per_arena_page_shift);
        arena_memory_type_index =
            FindMemoryType(instance.GetMemoryProperties(),
                           vk::MemoryPropertyFlagBits::eDeviceLocal, reqs.memoryTypeBits)
                .value();
        backing_memory_types = BackingMemoryTypes(
            instance.GetMemoryProperties(), reqs.memoryTypeBits, arena_memory_type_index);
        const bool system_fallback = std::ranges::any_of(backing_memory_types, [&](u32 type) {
            return !IsDeviceLocalType(instance.GetMemoryProperties(), type);
        });
        std::printf("GPU: sparse buffer arena backing in memory types %s; system memory fallback %s\n",
                    DescribeMemoryTypes(backing_memory_types, instance.GetMemoryProperties()).c_str(),
                    system_fallback ? "available" : "not accepted by the driver");
    } else {
        resident_owners.assign(num_arena_pages, nullptr);
    }

    const u64 bda_pagetable_size =
        (blocks_per_arena_page * num_arena_pages) * sizeof(vk::DeviceAddress);
    fault_manager = std::make_unique<FaultManager>(instance, scheduler, *this, block_shift,
                                                   blocks_per_arena_page * num_arena_pages);
    bda_pagetable_buffer = std::make_unique<Buffer>(
        instance, 0, bda_pagetable_size, MemoryType::DeviceLocal, "BDA Page Table Buffer");
    runtime.FillBuffer(bda_pagetable_buffer.get(), 0u, bda_pagetable_size, 0u);
    null_index_buffer = std::make_unique<Buffer>(instance, 0, NULL_INDEX_BUFFER_SIZE,
                                                 MemoryType::DeviceLocal, "Null Index Buffer");
    runtime.FillBuffer(null_index_buffer.get(), 0u, NULL_INDEX_BUFFER_SIZE, 0u);
}

BufferCache::~BufferCache() = default;

void BufferCache::InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks, BufferReadback cause) {
    const bool landed =
        memory_tracker->InvalidateRegion(device_addr, size, [this, device_addr, size, assume_locks, cause] {
            ReadMemory(device_addr, size, cause, assume_locks);
        });
    if (landed && cause == BufferReadback::WriteFault) {
        AlnWriteThroughStats::counters.avoided_waits.fetch_add(1, std::memory_order_relaxed);
        readback_ahead.NoteUse(device_addr);
    }
}

// aln: games fill their per-frame buffers (constants, skinning output) sequentially, and a
// protection fault per 4 KiB page is expensive. A fault unprotects the aligned window around it
// instead; pages marked CPU-modified without being written only cost an upload when bound.
// Item: context = BufferCache, source = guest address, destination = host pointer, size,
// extra = the Buffer whose mapping holds the destination (flushed after the copy).
void BufferCache::RunGuestCopy(const AlnCopyPool::Item& item) {
    auto* cache = static_cast<BufferCache*>(item.context);
    auto* dst = reinterpret_cast<u8*>(item.destination);
    cache->memory->CopySparseMemory(item.source, dst, item.size);
    auto* buffer = reinterpret_cast<Buffer*>(item.extra);
    buffer->Flush(dst - buffer->mapped_data.data(), item.size);
}

// Small guest copies run on the recording thread (it spins for work: no wakeup, and it is
// idle most of the time); PoolSmallCopies (toggle 524288) batches them for the copy threads.
void BufferCache::SmallGuestCopy(const AlnCopyPool::Item& item) {
    // Only the recording thread may Record() or use its copy batch. A draw preparation worker
    // obtaining a buffer copies at once, before the buffer is returned: recording from a worker
    // while the GPU thread handed its chunk to the recorder writes into a null chunk, and a
    // worker's thread-local copy batch could stay unflushed.
    if (!scheduler.OwnsRecording() && scheduler.IsRecordingDeferred()) {
        item.run(item);
        return;
    }
    NotePendingRead(item.source, item.size);
    if (scheduler.IsRecordingDeferred() && !AlnToggle::Disabled(AlnToggle::PoolSmallCopies)) {
        scheduler.RecordHostCopy([item] { item.run(item); });
        return;
    }
    AlnCopyPool::QueueCopy(item);
}

void BufferCache::NotePendingRead(VAddr device_addr, u64 size) {
    pending_guest_reads.Add(scheduler.HostCopyEpoch(), device_addr, size);
}

void BufferCache::WaitPendingReads(VAddr device_addr, u64 size) {
    if (pending_guest_reads.Overlap(scheduler.HostCopyEpoch(), device_addr, size)) {
        scheduler.WaitHostCopies();
    }
}

void BufferCache::ExtendWriteFault(VAddr device_addr) {
    static constexpr u64 window = 256 * 1024;
    if (window <= TRACKER_BYTES_PER_PAGE || AlnToggle::Disabled(AlnToggle::FaultWindow)) {
        return;
    }
    memory_tracker->ExtendWriteFault(Common::AlignDown(device_addr, window), window);
}

void BufferCache::ReadMemory(VAddr device_addr, u64 size, BufferReadback cause, bool assume_locks) {
    const bool is_write = cause != BufferReadback::CpuRead;
    const auto flush_request = [this, device_addr, size, is_write, cause] {
        auto& stats = AlnWriteThroughStats::counters;
        stats.downloads.fetch_add(1, std::memory_order_relaxed);
        if (!is_write) {
            stats.read_downloads.fetch_add(1, std::memory_order_relaxed);
        } else if (cause == BufferReadback::WriteFault) {
            stats.write_fault_downloads.fetch_add(1, std::memory_order_relaxed);
        } else {
            stats.invalidate_downloads.fetch_add(1, std::memory_order_relaxed);
        }
        const AlnWriteThroughStats::ScopedNs timer{stats.download_ns};
        stats.window_bytes.fetch_add(GuestWriteThrough::FaultRefreshWindow(device_addr, size).size,
                                     std::memory_order_relaxed);
        const auto held = guest_writes.Hold();
        ApplyGuestWrites();
        if (DownloadAhead(device_addr, size)) {
            if (is_write) {
                memory_tracker->MarkRegionAsCpuModified(device_addr, size);
            }
            return;
        }
        // GPU-modified ranges come as many small scattered islands,
        // so the download is widened to a window around the request
        constexpr u64 WindowSize = 512_KB;
        if (!sparse_arenas) {
            const VAddr window_start = Common::AlignDown(device_addr, WindowSize);
            DownloadOwnedRange(window_start,
                               std::max<VAddr>(window_start + WindowSize, device_addr + size));
            if (is_write) {
                memory_tracker->MarkRegionAsCpuModified(device_addr, size);
            }
            return;
        }
        const u32 first_block = device_addr >> block_shift;
        const u32 last_block = (device_addr + size - 1) >> block_shift;
        const auto* arena = GetArena(first_block, last_block);

        const VAddr arena_end = arena->cpu_addr + arena->size_bytes;
        const VAddr window_start =
            std::max<VAddr>(Common::AlignDown(device_addr, WindowSize), arena->cpu_addr);
        const VAddr window_end = std::min<VAddr>(
            std::max<VAddr>(window_start + WindowSize, device_addr + size), arena_end);
        const DownloadRun run{arena, window_start, window_end - window_start};
        DownloadRuns({&run, 1});
        if (is_write) {
            memory_tracker->MarkRegionAsCpuModified(device_addr, size);
        }
    };
    if (assume_locks) {
        flush_request();
    } else {
        liverpool->SendCommand<true>(std::move(flush_request));
    }
}

BufferCache::DiagnosticReadbackCompletion BufferCache::DiagnosticReadback(
    std::vector<DiagnosticReadbackRequest>& requests, std::shared_ptr<DiagnosticResults> results) {
    struct Pending {
        std::size_t index;
        u32 size;
        Vulkan::StagingBufferRef staging;
    };
    std::vector<Pending> pending;
    for (std::size_t i = 0; i < requests.size() && results && i < results->size(); ++i) {
        DiagnosticReadbackRequest& request = requests[i];
        if (request.size == 0 || request.size > (*results)[i].size()) {
            request.status = DiagnosticReadbackStatus::Unavailable;
            continue;
        }
        const bool tracked = IsRegionGpuModified(request.address, request.size);
        if (!tracked && !request.gpu_written) {
            request.status = DiagnosticReadbackStatus::NotGpuWritten;
            continue;
        }
        const auto [buffer, offset] =
            ObtainBufferForDiagnostics(request.address, request.size);
        if (!buffer) {
            request.status = DiagnosticReadbackStatus::InvalidMapping;
            continue;
        }
        const auto staging = staging_pool.Request(request.size, VideoCore::MemoryType::HostCached, 16, true);
        const vk::BufferCopy copy{
            .srcOffset = offset,
            .dstOffset = staging.offset,
            .size = request.size,
        };
        runtime.CopyBuffer(buffer, staging.buffer, std::span{&copy, 1});
        request.status = DiagnosticReadbackStatus::Sampled;
        pending.push_back({i, request.size, staging});
    }
    if (pending.empty() || !results) {
        return {};
    }
    return [this, pending = std::move(pending), results = std::move(results)] {
        for (const Pending& item : pending) {
            if (item.index < results->size() && item.staging.mapped != nullptr) {
                item.staging.Invalidate();
                AlnDiag::CopyBytes(item.staging.mapped, item.size, (*results)[item.index]);
            }
            staging_pool.FreeDeferred(item.staging);
        }
    };
}

std::pair<const Buffer*, u64> BufferCache::ObtainBufferForDiagnostics(VAddr device_addr, u32 size) {
    if (size == 0 || !memory->IsValidGpuMapping(device_addr, size) ||
        (!IsRegionGpuModified(device_addr, size) && !IsRegionCpuModified(device_addr, size))) {
        return {nullptr, 0};
    }
    const u64 first_block = device_addr >> block_shift;
    const u64 last_block = (u64(device_addr) + size - 1) >> block_shift;
    const auto* arena = FindArena(first_block, last_block);
    const u64 offset = arena ? arena->Offset(device_addr) : 0;
    if (!arena || arena->Handle() == VK_NULL_HANDLE ||
        (sparse_arenas && !RangeResident(first_block, last_block)) ||
        offset + size > arena->SizeBytes()) {
        return {nullptr, 0};
    }
    return {arena, offset};
}

void BufferCache::MirrorDispatchArgs() {
    const auto held = guest_writes.Hold();
    ApplyGuestWrites();
    constexpr u32 ArgsBytes = DispatchArgsMirror::ArgsBytes;
    boost::container::small_vector<std::pair<const Buffer*, vk::BufferCopy>, 64> sources;
    const auto batch = dispatch_args.EndSubmission([&](VAddr args) {
        if (!IsRegionGpuModified(args, 1) || !IsRegionGpuModified(args + ArgsBytes - 1, 1)) {
            return false;
        }
        const auto [arena, offset] = ObtainBufferForDiagnostics(args, ArgsBytes);
        if (!arena) {
            return false;
        }
        sources.push_back({arena, {offset, sources.size() * DispatchArgsMirror::Stride, ArgsBytes}});
        return true;
    });
    if (!batch) {
        return;
    }
    const auto staging =
        staging_pool.Request(batch->size() * DispatchArgsMirror::Stride, MemoryType::HostCached, 16, true);
    boost::container::small_vector<vk::BufferCopy, 64> copies;
    for (size_t i = 0; i < sources.size(); ++i) {
        copies.push_back(sources[i].second);
        copies.back().dstOffset += staging.offset;
        if (i + 1 == sources.size() || sources[i + 1].first != sources[i].first) {
            runtime.CopyBuffer(sources[i].first, staging.buffer, copies);
            copies.clear();
        }
    }
    AlnVisualDiag::Add(AlnVisualDiag::Count::DispatchArgsCopies, batch->size());
    AlnVisualDiag::Raise(AlnVisualDiag::peaks.args_known, dispatch_args.Known());
    scheduler.DeferPriorityOperation([this, batch, staging, frame = AlnVisualDiag::GuestFrame()] {
        staging.Invalidate();
        AlnVisualDiag::ArgsReturn returned;
        dispatch_args.Complete(batch, [&](size_t index, VAddr args) {
            const u8* copy = staging.mapped + index * DispatchArgsMirror::Stride;
            memory->TryWriteBacking(reinterpret_cast<void*>(args), copy, ArgsBytes);
            returned.Note(copy);
        });
        returned.Report(batch->size(), AlnVisualDiag::GuestFrame() - frame);
        staging_pool.FreeDeferred(staging);
    });
}

bool BufferCache::WriteGuestThrough(VAddr device_addr, std::span<const u8> bytes) {
    bool written = false;
    liverpool->SendCommand<true>([&] {
        const auto held = guest_writes.Hold();
        ApplyGuestWrites();
        dispatch_args.Cancel(device_addr, bytes.size());
        written = GuestWriteThrough::Apply(
            device_addr, bytes,
            [this](VAddr addr, u64 size) { return memory_tracker->MarkGuestWrite(addr, size); },
            [this](VAddr addr, std::span<const u8> data) {
                return memory->TryWriteBacking(reinterpret_cast<void*>(addr), data.data(),
                                               data.size());
            },
            [this](VAddr addr, u64 size) {
                UploadGuestRange(addr, static_cast<u32>(size));
                readback_ahead.NoteGpuWrite(addr, size);
            });
    });
    return written;
}

// The same arena steps as ObtainBuffer, uploading exactly [device_addr, device_addr + size).
void BufferCache::UploadGuestRange(VAddr device_addr, u32 size) {
    const u64 first_block = device_addr >> block_shift;
    const u64 last_block = (device_addr + size - 1) >> block_shift;
    const auto* arena = GetArena(first_block, last_block);
    u64 generation = arena_generation;
    EnsureResident(arena, first_block, last_block);
    std::array copies{vk::BufferCopy{0, device_addr, size}};
    if (const Buffer* staging = UploadCopies(arena, copies, size)) {
        runtime.CopyBuffer(staging, arena, copies);
    }
    while (generation != arena_generation) {
        generation = arena_generation;
        arena = FollowMigration(arena, device_addr, size, first_block, last_block);
    }
}

bool BufferCache::OverwriteGpuPages(VAddr device_addr, std::span<const u8> bytes) {
    bool written = false;
    liverpool->SendCommand<true>([&] {
        const auto held = guest_writes.Hold();
        ApplyGuestWrites();
        const auto is_gpu_modified = [this](VAddr addr, u64 size) {
            return memory_tracker->IsRegionGpuModified(addr, size);
        };
        // The source was captured on the guest thread; only the destination is checked again.
        if (!GuestWriteThrough::IsFullOverwrite(device_addr, nullptr, bytes.size(), TRACKER_BYTES_PER_PAGE,
                                                is_gpu_modified)) {
            return;
        }
        dispatch_args.Cancel(device_addr, bytes.size());
        if (!memory->TryWriteBacking(reinterpret_cast<void*>(device_addr), bytes.data(), bytes.size())) {
            return;
        }
        const auto covered =
            GuestWriteThrough::CoveredPages(device_addr, bytes.size(), TRACKER_BYTES_PER_PAGE);
        gpu_modified_ranges.Subtract(covered.addr, covered.size);
        readback_ahead.Drop(covered.addr, covered.size);
        memory_tracker->UnmarkRegionAsGpuModified(covered.addr, covered.size);
        memory_tracker->MarkRegionAsCpuModified(device_addr, bytes.size());
        written = true;
    });
    return written;
}

struct BufferCache::DownloadOps {
    BufferCache& cache;
    u64 bytes = 0;

    void ForEachGpuRange(VAddr addr, u64 size, auto&& add) {
        cache.memory_tracker->ForEachDownloadRange<false>(addr, size, [&](u64 page, u64 page_bytes) {
            cache.dispatch_args.Cancel(page, page_bytes);
            cache.gpu_modified_ranges.ForEachInRange(page, page_bytes, add);
            cache.gpu_modified_ranges.Subtract(page, page_bytes);
            cache.readback_ahead.Drop(page, page_bytes);
        });
    }
    Vulkan::StagingBufferRef Request(u64 size) {
        bytes = size;
        return cache.staging_pool.Request(size, VideoCore::MemoryType::HostCached);
    }
    void Copy(const Buffer& arena, const Vulkan::StagingBufferRef& staging,
              std::span<const DownloadBatch::Copy> copies) {
        boost::container::small_vector<vk::BufferCopy, 4> vk_copies;
        for (const auto& copy : copies) {
            vk_copies.push_back({copy.src_offset, staging.offset + copy.dst_offset, copy.size});
        }
        cache.runtime.CopyBuffer(&arena, staging.buffer, vk_copies);
    }
    void Wait(const Vulkan::StagingBufferRef& staging) {
        auto& stats = AlnWriteThroughStats::counters;
        stats.download_waits.fetch_add(1, std::memory_order_relaxed);
        stats.download_bytes.fetch_add(bytes, std::memory_order_relaxed);
        const auto start = std::chrono::steady_clock::now();
        cache.scheduler.Finish();
        const u64 waited = u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count());
        if (waited >= 50'000) {
            stats.blocked_waits.fetch_add(1, std::memory_order_relaxed);
        }
        AlnWriteThroughStats::AddWait(stats, waited);
        staging.buffer->Invalidate(staging.offset, bytes);
    }
    void WriteBack(VAddr addr, const Vulkan::StagingBufferRef& staging, u64 offset, u64 size) {
        cache.memory->TryWriteBacking(std::bit_cast<u8*>(addr), staging.mapped + offset, size);
    }
    void Unmark(VAddr addr, u64 size) {
        cache.memory_tracker->UnmarkRegionAsGpuModified(addr, size);
    }
};

void BufferCache::DownloadRuns(std::span<const DownloadRun> runs) {
    DownloadOps ops{*this};
    if (DownloadBatch::Download<Buffer>(runs, ops).runs > 1) {
        AlnWriteThroughStats::counters.batched_waits.fetch_add(1, std::memory_order_relaxed);
    }
}

// GPU-modified data only lives in pages that already have an arena. Every run is recorded before the one wait: nothing
// between the lookups can migrate an arena, and a later migration's copy and retirement come after these copies.
void BufferCache::DownloadOwnedRange(VAddr start, VAddr end) {
    boost::container::small_vector<DownloadRun, 2> runs;
    for (;;) {
        const auto run =
            ArenaLayout::NextOwnedRun<Buffer>(resident_owners, arena_page_bits, start, end);
        if (!run.arena) {
            break;
        }
        runs.push_back({run.arena, run.start, run.end - run.start});
        start = run.end;
    }
    DownloadRuns(runs);
}

struct BufferCache::ReadbackOps {
    BufferCache& cache;

    void ForEachGpuRange(VAddr start, VAddr end, auto&& f) const {
        cache.gpu_modified_ranges.ForEachInRange(start, end - start, f);
    }
    bool HasGpuRange(VAddr addr, u64 size) const {
        return cache.gpu_modified_ranges.Intersects(addr, size);
    }
    Vulkan::StagingBufferRef Request(u64 size) {
        return cache.staging_pool.Request(size, MemoryType::HostCached, 16, true);
    }
    bool Record(VAddr window, const Vulkan::StagingBufferRef& staging, auto copies) {
        const Buffer* arena = cache.WindowArena(window);
        if (!arena) {
            return false;
        }
        boost::container::small_vector<vk::BufferCopy, 16> vk_copies;
        for (const auto& copy : copies) {
            vk_copies.push_back({arena->Offset(copy.start), staging.offset + copy.staging_offset, copy.size});
        }
        cache.runtime.CopyBuffer(arena, staging.buffer, vk_copies);
        return true;
    }
    u64 Tick() const {
        return cache.scheduler.CurrentTick();
    }
    void Invalidate(const Vulkan::StagingBufferRef& staging) {
        staging.Invalidate();
    }
    // No queued upload still reads these bytes: a page is not uploaded while it holds GPU data, and the submission
    // that made this copy waited for the uploads before it.
    void WriteBack(VAddr addr, const Vulkan::StagingBufferRef& staging, u64 offset, u64 size) {
        cache.dispatch_args.Cancel(addr, size);
        cache.memory->TryWriteBacking(std::bit_cast<u8*>(addr), staging.mapped + offset, size);
        cache.gpu_modified_ranges.Subtract(addr, size);
    }
    void Clean(VAddr addr, u64 size) {
        cache.dispatch_args.Cancel(addr, size);
        cache.memory_tracker->MarkRegionAsLanded(addr, size);
    }
    void Release(const Vulkan::StagingBufferRef& staging) {
        cache.staging_pool.FreeDeferred(staging);
    }
};

const Buffer* BufferCache::WindowArena(VAddr window) {
    constexpr u64 WindowBytes = decltype(readback_ahead)::WindowBytes;
    if (sparse_arenas) {
        return GetArena(window >> block_shift, (window + WindowBytes - 1) >> block_shift);
    }
    const auto run = ArenaLayout::NextOwnedRun<Buffer>(resident_owners, arena_page_bits, window, window + WindowBytes);
    return run.arena && run.start == window && run.end == window + WindowBytes ? run.arena : nullptr;
}

/// Brings guest memory the GPU data of the request's pages, waiting only for the submissions that wrote it. What has no
/// copy yet gets one together with every window that guest writes keep hitting. False: the caller downloads by itself.
bool BufferCache::DownloadAhead(VAddr device_addr, u64 size) {
    constexpr u64 WindowBytes = decltype(readback_ahead)::WindowBytes;
    const auto window = GuestWriteThrough::FaultRefreshWindow(device_addr, size);
    if (AlnToggle::Disabled(AlnToggle::ReadbackAhead) || window.size > 2 * WindowBytes) {
        return false;
    }
    for (VAddr at = window.addr; at < window.addr + window.size; at += WindowBytes) {
        if (!readback_ahead.MakeHot(at)) {
            return false;
        }
    }
    auto& stats = AlnWriteThroughStats::counters;
    ReadbackOps ops{*this};
    const VAddr start = Common::AlignDown(device_addr, TRACKER_BYTES_PER_PAGE);
    const VAddr end = Common::AlignUp(device_addr + size, TRACKER_BYTES_PER_PAGE);
    auto tick = readback_ahead.RequiredTick(start, end, ops);
    const bool shared = tick && *tick != 0;
    if (!tick) {
        readback_ahead.Capture(ops, window.addr);
        tick = readback_ahead.RequiredTick(start, end, ops);
        if (!tick) {
            stats.ahead_fallbacks.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
    }
    if (!scheduler.IsFree(*tick)) {
        stats.shared_waits.fetch_add(shared, std::memory_order_relaxed);
        WaitForReadback(*tick);
    }
    LandReadbacks();
    memory_tracker->UnmarkRegionAsGpuModified(device_addr, size);
    return true;
}

void BufferCache::WaitForReadback(u64 tick) {
    auto& stats = AlnWriteThroughStats::counters;
    stats.download_waits.fetch_add(1, std::memory_order_relaxed);
    const auto start = std::chrono::steady_clock::now();
    scheduler.Wait(tick);
    const u64 waited = u64(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
    if (waited >= 50'000) {
        stats.blocked_waits.fetch_add(1, std::memory_order_relaxed);
    }
    AlnWriteThroughStats::AddWait(stats, waited);
}

void BufferCache::CaptureReadbacks() {
    if (!readback_ahead.HasDirty() || AlnToggle::Disabled(AlnToggle::ReadbackAhead)) {
        return;
    }
    const auto held = guest_writes.Hold();
    ApplyGuestWrites();
    readback_ahead.Capture(ReadbackOps{*this});
    PublishReadbackStats();
}

void BufferCache::PollReadbacks() {
    // Refreshing the GPU's tick is a driver call.
    if (!readback_ahead.InFlight() ||
        (!scheduler.GetWorkSemaphore()->IsFree(readback_ahead.OldestTick()) &&
         ((++readback_polls & 31) != 0 || !scheduler.IsFree(readback_ahead.OldestTick())))) {
        return;
    }
    LandReadbacks();
}

void BufferCache::LandReadbacks() {
    const auto held = guest_writes.Hold();
    ApplyGuestWrites();
    readback_ahead.Land(scheduler.GetWorkSemaphore()->KnownGpuTick(), ReadbackOps{*this});
    PublishReadbackStats();
}

void BufferCache::EndReadbackSubmission() {
    PollReadbacks();
    CaptureReadbacks();
    readback_ahead.EndSubmission();
}

void BufferCache::PublishReadbackStats() const {
    const auto& now = readback_ahead.GetStats();
    auto& stats = AlnWriteThroughStats::counters;
    stats.captures.store(now.captures, std::memory_order_relaxed);
    stats.captured_bytes.store(now.captured_bytes, std::memory_order_relaxed);
    stats.landed_bytes.store(now.landed_bytes, std::memory_order_relaxed);
    stats.superseded_bytes.store(now.superseded_bytes, std::memory_order_relaxed);
    stats.captures_refused.store(now.refused, std::memory_order_relaxed);
    stats.live_ranges.store(readback_ahead.LivePieces(), std::memory_order_relaxed);
}

bool BufferCache::CanDeferGuestWrite(VAddr device_addr, u64 size) const {
    return size != 0 && size <= DeferredGuestWrites::MaxBytes &&
           !AlnToggle::Disabled(AlnToggle::ReadbackAhead | AlnToggle::DeferredGuestWrites) &&
           readback_ahead.IsHot(device_addr) && readback_ahead.IsHot(device_addr + size - 1);
}

bool BufferCache::DeferGuestWrite(VAddr device_addr, std::span<const u8> bytes) {
    const bool kept = guest_writes.Write(
        device_addr, bytes,
        [this](VAddr addr, std::span<const u8> data) {
            dispatch_args.Cancel(addr, data.size());
            return memory->TryWriteBacking(reinterpret_cast<void*>(addr), data.data(), data.size());
        },
        [this](VAddr addr, u64 size) { return memory_tracker->MarkGuestWrite(addr, size); });
    if (kept) {
        readback_ahead.NoteUse(device_addr);
    }
    return kept;
}

// With the lock of guest_writes. Guest and GPU agree on the bytes afterwards, so they are no longer the GPU's.
void BufferCache::ApplyGuestWrites() {
    if (!guest_writes.Pending()) {
        return;
    }
    guest_writes.Apply([this](VAddr addr, std::span<const u8> bytes) {
        UploadBytes(addr, bytes);
        gpu_modified_ranges.Subtract(addr, bytes.size());
        readback_ahead.Drop(addr, bytes.size());
        readback_ahead.ForEachPageWithoutGpuData(addr, addr + bytes.size(), ReadbackOps{*this});
    });
}

void BufferCache::UploadBytes(VAddr device_addr, std::span<const u8> bytes) {
    const u32 size = static_cast<u32>(bytes.size());
    const u64 first_block = device_addr >> block_shift;
    const u64 last_block = (device_addr + size - 1) >> block_shift;
    const auto* arena = GetArena(first_block, last_block);
    u64 generation = arena_generation;
    EnsureResident(arena, first_block, last_block);
    const auto staging = staging_pool.Request(size, MemoryType::HostUncached);
    std::memcpy(staging.mapped, bytes.data(), size);
    staging.Flush();
    const vk::BufferCopy copy{staging.offset, arena->Offset(device_addr), size};
    runtime.CopyBuffer(staging.buffer, arena, {&copy, 1});
    while (generation != arena_generation) {
        generation = arena_generation;
        arena = FollowMigration(arena, device_addr, size, first_block, last_block);
    }
}

std::pair<const Buffer*, u64> BufferCache::ObtainBuffer(VAddr device_addr, u32 size,
                                                        bool is_written, bool is_texel_buffer) {
    texture_cache.ResolveReadbacks(device_addr, size, true, ReadbackSource::BufferObtain);
    // For read-only buffers use device local stream buffer to reduce renderpass breaks.
    if (!is_written && size <= STREAM_THRESHOLD && !IsRegionGpuModified(device_addr, size)) {
        // aln: the guest data is copied on a copy thread, started now; submission and
        // guest-visible fences wait for it (Scheduler::WaitHostCopies).
        if (!stream_buffer.mapped_data.empty() &&
            !AlnToggle::Disabled(AlnToggle::DeferredStreamCopies)) {
            if (const auto offset = stream_buffer.Reserve(size, instance.UniformMinAlignment())) {
                SmallGuestCopy({
                    .run = &RunGuestCopy,
                    .context = this,
                    .source = device_addr,
                    .destination = reinterpret_cast<u64>(stream_buffer.mapped_data.data() + *offset),
                    .size = size,
                    .extra = reinterpret_cast<u64>(static_cast<Buffer*>(&stream_buffer)),
                });
                return {&stream_buffer, *offset};
            }
        }
        const auto [data, offset] = stream_buffer.Map(size, instance.UniformMinAlignment());
        memory->CopySparseMemory(device_addr, data, size);
        stream_buffer.Commit();
        return {&stream_buffer, offset};
    }
    if (guest_writes.Pending()) {
        const auto held = guest_writes.Hold();
        ApplyGuestWrites();
    }
    const u64 first_block = device_addr >> block_shift;
    const u64 last_block = (device_addr + size - 1) >> block_shift;
    const auto* arena = GetArena(first_block, last_block);
    u64 generation = arena_generation;
    EnsureResident(arena, first_block, last_block);
    const bool image_written =
        SynchronizeMemory(arena, device_addr, size, is_written, is_texel_buffer);
    while (generation != arena_generation) {
        generation = arena_generation;
        arena = FollowMigration(arena, device_addr, size, first_block, last_block);
        // The image write can reach past the requested range, which FollowMigration does not
        // move; written again after that copy, it lands in the current arena on top of it.
        if (image_written) {
            SynchronizeMemoryFromImage(arena, device_addr, size);
        }
    }
    if (is_written) {
        gpu_modified_ranges.Add(device_addr, size);
        dispatch_args.NoteWrite(device_addr, size);
        readback_ahead.NoteGpuWrite(device_addr, size);
    }
    return {arena, arena->Offset(device_addr)};
}

std::pair<const Buffer*, u64> BufferCache::ObtainBufferForImage(VAddr device_addr, u32 size) {
    texture_cache.ResolveReadbacks(device_addr, size, true, ReadbackSource::BufferForImage);
    if (IsRegionGpuModified(device_addr, size)) {
        return ObtainBuffer(device_addr, size, false);
    }
    const auto staging = staging_pool.Request(size, VideoCore::MemoryType::HostUncached,
                                              instance.StorageMinAlignment());
    // Small tables are rewritten every frame. Copying them on the copy threads lets the guest write the source while
    // the copy runs, so the upload can mix two frames; a copy this small is cheap on the calling thread.
    if (size <= SMALL_IMAGE_SNAPSHOT && !AlnToggle::Disabled(AlnToggle::SmallImageSnapshot)) {
        memory->CopySparseMemory(device_addr, staging.mapped, staging.size);
        staging.Flush();
        return {staging.buffer, staging.offset};
    }
    if (!AlnToggle::Disabled(AlnToggle::DeferredUploads)) {
        // aln: texture data is copied on the copy threads (streaming: 100+ MB per frame);
        // the upload reads the staging only after submission, which waits for the copies.
        constexpr u64 Chunk = 1_MB;
        for (u64 offset = 0; offset < staging.size; offset += Chunk) {
            const AlnCopyPool::Item item{
                .run = &RunGuestCopy,
                .context = this,
                .source = device_addr + offset,
                .destination = reinterpret_cast<u64>(staging.mapped + offset),
                .size = std::min(Chunk, staging.size - offset),
                .extra = reinterpret_cast<u64>(staging.buffer),
            };
            if (staging.size < Chunk) {
                SmallGuestCopy(item);
            } else {
                NotePendingRead(item.source, item.size);
                AlnCopyPool::Async([item] { item.run(item); });
            }
        }
        return {staging.buffer, staging.offset};
    }
    memory->CopySparseMemory(device_addr, staging.mapped, staging.size);
    staging.Flush();
    return {staging.buffer, staging.offset};
}

bool BufferCache::IsRegionCpuModified(VAddr addr, size_t size) {
    return memory_tracker->IsRegionCpuModified(addr, size);
}

bool BufferCache::IsRegionGpuModified(VAddr addr, size_t size) {
    return memory_tracker->IsRegionGpuModified(addr, size);
}

void BufferCache::ProcessFaultBuffer() {
    fault_manager->ProcessFaultBuffer();
}

void BufferCache::SynchronizeDmaBuffers() {
    if (guest_writes.Pending()) {
        const auto held = guest_writes.Hold();
        ApplyGuestWrites();
    }
    for (const auto& range : resident_ranges) {
        const VAddr device_addr = range.start << block_shift;
        const u64 size = (range.end - range.start) << block_shift;
        SynchronizeMemory(GetArena(range.start, range.end - 1), device_addr, size, false, false);
    }
}

const Buffer* BufferCache::FindArena(u64 first_block, u64 last_block) const {
    if (!sparse_arenas) {
        const auto run = ArenaLayout::NextOwnedRun<Buffer>(resident_owners, blocks_per_arena_page_shift,
                                                           first_block, last_block + 1);
        return run.arena;
    }
    const u64 page = arena_map.PageFor(first_block, last_block);
    return arena_map.At(page);
}

bool BufferCache::RangeResident(u64 first_block, u64 last_block) {
    bool missing = false;
    resident_ranges.ForEachGap(first_block, last_block + 1, [&](u64, u64) { missing = true; });
    return !missing;
}

const Buffer* BufferCache::GetArena(u64 first_block, u64 last_block) {    if (!sparse_arenas) {
        return GetResidentArena(first_block, last_block);
    }
    const u64 page = arena_map.PageFor(first_block, last_block);
    if (const Buffer* arena = arena_map.At(page)) {
        return arena;
    }
    const u64 base_block = arena_map.FirstBlock(page);
    const u64 end_block = arena_map.EndBlock(page);
    const Buffer* arena = &arenas.emplace_back(instance, base_block << block_shift,
                                               (end_block - base_block) << block_shift,
                                               MemoryType::Sparse);
    arena_map.Set(page, arena);

    u64 aliased_ranges = 0;
    resident_ranges.ForEachInRange(base_block, end_block, [&](const Backing& backing) {
        const u64 start = std::max(base_block, backing.start);
        const u64 end = std::min(end_block, backing.end);
        BindsForArena(arena)->binds.push_back(vk::SparseMemoryBind{
            .resourceOffset = (start - base_block) << block_shift,
            .size = (end - start) << block_shift,
            .memory = backing.memory,
            .memoryOffset = (backing.offset + start - backing.start) << block_shift,
        });
        ++aliased_ranges;
    });
    Common::GpuTrace::Record(Common::GpuTrace::Event::ArenaCreated, arena->cpu_addr,
                             arena->size_bytes, aliased_ranges);
    return arena;
}

const Buffer* BufferCache::GetResidentArena(u64 first_block, u64 last_block) {
    struct Ops {
        BufferCache& cache;
        const Buffer* source = nullptr;
        boost::container::small_vector<vk::BufferCopy, 16> copies;
        boost::container::small_vector<Interval, 16> published;
        bool created = false;

        Buffer* Create(VAddr cpu_addr, u64 size) {
            const u64 limit = ArenaLayout::ResidentArenaLimit(
                cache.instance.GetMaxBufferSize(), cache.instance.MaxMemoryAllocationSize());
            ASSERT_MSG(size <= limit,
                       "Fully resident buffer arena of {} MiB at {:#x} exceeds the driver limit "
                       "of {} MiB",
                       size >> 20, cpu_addr, limit >> 20);
            created = true;
            return &cache.arenas.emplace_back(cache.instance, cpu_addr, size,
                                              MemoryType::DeviceLocal);
        }
        void Copy(const Buffer& from, const Buffer& to, u64 start, u64 end) {
            if (&from != source) {
                FlushCopies(to);
                source = &from;
                // Shaders also write arenas through the BDA page table, unseen by the tracker.
                cache.runtime.AccessBuffer(source, 0, source->SizeBytes(),
                                           vk::PipelineStageFlagBits2::eAllCommands,
                                           vk::AccessFlagBits2::eMemoryWrite);
            }
            const VAddr addr = start << cache.block_shift;
            const u64 size = (end - start) << cache.block_shift;
            if (!copies.empty() && copies.back().srcOffset + copies.back().size == from.Offset(addr)) {
                copies.back().size += size;
                return;
            }
            copies.push_back({from.Offset(addr), to.Offset(addr), size});
        }
        void FlushCopies(const Buffer& to) {
            if (!copies.empty()) {
                cache.runtime.CopyBuffer(source, &to, copies);
                copies.clear();
            }
        }
        void Publish(const Buffer&, u64 start, u64 end) {
            published.push_back({start, end});
        }
        void Retire(Buffer& arena) {
            cache.retired_arenas.push_back(&arena);
        }
    } ops{*this};

    const size_t retired = retired_arenas.size();
    const Buffer* arena = ArenaLayout::ResidentArenaFor<Buffer>(
        resident_owners, resident_ranges, arena_page_bits, block_shift, first_block, last_block,
        ops);
    if (ops.created) {
        ops.FlushCopies(*arena);
        if (!ops.published.empty()) {
            PublishArenaBda(arena, {ops.published.data(), ops.published.size()});
            runtime.FlushBarriers();
        }
        Common::GpuTrace::Record(Common::GpuTrace::Event::ArenaCreated, arena->cpu_addr,
                                 arena->size_bytes, ops.published.size());
    }
    if (retired_arenas.size() != retired) {
        ++arena_generation;
    }
    return arena;
}

// A migration while the caller waited replaced `stale` after the caller got it; what the caller
// wrote into it since is copied over.
const Buffer* BufferCache::FollowMigration(const Buffer* stale, VAddr device_addr, u32 size,
                                           u64 first_block, u64 last_block) {
    const Buffer* current = GetArena(first_block, last_block);
    if (current == stale) {
        return current;
    }
    EnsureResident(current, first_block, last_block);
    const vk::BufferCopy copy{stale->Offset(device_addr), current->Offset(device_addr), size};
    runtime.CopyBuffer(stale, current, {&copy, 1});
    const Interval blocks{first_block, last_block + 1};
    PublishArenaBda(current, {&blocks, 1});
    runtime.FlushBarriers();
    return current;
}

void BufferCache::EnsureResident(const Buffer* arena, u64 first_block, u64 last_block) {
    u32 resident_blocks{};
    IntervalList bind_ranges;
    resident_ranges.ForEachGap(first_block, last_block + 1, [&](u64 start, u64 end) {
        resident_blocks += end - start;
        bind_ranges.Add({start, end});
    });

    if (bind_ranges.Empty()) {
        return;
    }
    AlnStats::Timer timer{AlnStats::t_resident};

    if (!sparse_arenas) {
        for (const auto& range : bind_ranges) {
            resident_ranges.Add(Backing{{range.start, range.end}, {}, 0});
        }
        PublishArenaBda(arena, {bind_ranges.begin(), bind_ranges.end()});
        return;
    }

    const BackingPlan plan = PlaceArenaBacking(u64(resident_blocks) << block_shift);
    if (plan.result != vk::Result::eSuccess) {
        ReportBackingFailure(plan, u64(resident_blocks) << block_shift, bind_ranges.Size());
    }
    ASSERT_MSG(plan.result == vk::Result::eSuccess,
               "Failed to allocate {} KiB of sparse buffer arena backing ({} attempts): vk::Result={}",
               (u64(resident_blocks) << block_shift) >> 10, plan.num_attempts,
               vk::to_string(plan.result));

    ForEachPiecePart(bind_ranges, plan.pieces, block_shift,
                     [&](u64 start, u64 end, vk::DeviceMemory memory, u64 memory_offset) {
                         resident_ranges.Add(Backing{{start, end}, memory, memory_offset >> block_shift});
                         // Every arena covering the range must see it, not only the one that asked.
                         arena_map.ForEachCovering(start, end, [&](const Buffer* covering, u64 first, u64 last) {
                             BindsForArena(covering)->binds.push_back(vk::SparseMemoryBind{
                                 .resourceOffset = (first << block_shift) - covering->cpu_addr,
                                 .size = (last - first) << block_shift,
                                 .memory = memory,
                                 .memoryOffset = memory_offset + ((first - start) << block_shift),
                             });
                         });
                     });

    boost::container::small_vector<vk::BufferCopy, 8> copies;
    const auto staging =
        staging_pool.Request(resident_blocks * sizeof(vk::DeviceAddress), MemoryType::HostUncached);

    auto* bda_addrs = reinterpret_cast<vk::DeviceAddress*>(staging.mapped);
    u64 offset = staging.offset;
    for (const auto& range : bind_ranges) {
        const u64 range_offset = (range.start << block_shift) - arena->cpu_addr;
        const u64 range_size = (range.end - range.start) << block_shift;

        for (u64 block = 0; block < range_size; block += block_size) {
            *(bda_addrs++) = arena->BufferDeviceAddress() + range_offset + block;
        }
        const u64 copy_size = (range.end - range.start) * sizeof(vk::DeviceAddress);
        copies.emplace_back(offset, range.start * sizeof(vk::DeviceAddress), copy_size);
        offset += copy_size;
    }

    staging.Flush();
    runtime.CopyBuffer(staging.buffer, bda_pagetable_buffer.get(), copies);
}

BackingPlan BufferCache::PlaceArenaBacking(u64 size) {
    const auto device = instance.GetDevice();
    const auto& properties = instance.GetMemoryProperties();
    const vk::MemoryAllocateFlagsInfo alloc_flags = {
        .flags = vk::MemoryAllocateFlagBits::eDeviceAddress,
    };
    const auto allocate = [&](u32 type, u64 bytes, vk::DeviceMemory& memory) {
        const vk::MemoryAllocateInfo alloc_info = {
            .pNext = &alloc_flags,
            .allocationSize = bytes,
            .memoryTypeIndex = type,
        };
        const auto [result, handle] = device.allocateMemory(alloc_info);
        memory = handle;
        return result;
    };
    const auto release = [&](vk::DeviceMemory memory) { device.freeMemory(memory); };
    const BackingPlan plan = PlaceBacking(backing_memory_types, size, block_size, allocate,
                                          [this] { return ReclaimForBacking(); }, release);
    if (plan.result != vk::Result::eSuccess) {
        return plan;
    }

    bool outside_preferred = false;
    for (const BackingPiece& piece : plan.pieces) {
        auto& total = IsDeviceLocalType(properties, piece.type) ? backing_device_local_bytes
                                                                : backing_system_bytes;
        total.fetch_add(piece.size, std::memory_order_relaxed);
        outside_preferred |= piece.type != arena_memory_type_index;
    }
    if (!plan.NeededRecovery()) {
        return plan;
    }
    Common::GpuTrace::Record(Common::GpuTrace::Event::AllocationFallback, size,
                             outside_preferred ? plan.pieces.back().type : arena_memory_type_index,
                             u64(Common::GpuTrace::Fallback::SparseBackingRecovered),
                             plan.pieces.size() | u64(plan.reclaimed) << 32);
    static std::atomic<u64> backing_recoveries{0};
    if (const u64 n = AlnLogRepeat::Next(backing_recoveries); AlnLogRepeat::ShouldLog(n)) {
        LOG_WARNING(Render_Vulkan,
                    "Buffer arena backing of {} KiB placed in {} piece(s){}{}: device memory is "
                    "full; {} (event {})",
                    size >> 10, plan.pieces.size(),
                    plan.reclaimed ? " after waiting for the GPU to release memory" : "",
                    outside_preferred ? ", partly outside the preferred device-local type" : "",
                    DescribeBackingAttempts(plan, properties), n);
    }
    return plan;
}

// Only memory the GPU is done with is released; at most once per submission, since it waits.
bool BufferCache::ReclaimForBacking() {
    texture_cache.RequestMemoryRecovery();
    if (last_backing_reclaim_tick == scheduler.CurrentTick()) {
        return false;
    }
    scheduler.Finish();
    scheduler.PopPendingOperations();
    last_backing_reclaim_tick = scheduler.CurrentTick();
    return true;
}

void BufferCache::ReportBackingFailure(const BackingPlan& plan, u64 size, size_t ranges) const {
    const auto& properties = instance.GetMemoryProperties();
    LOG_CRITICAL(Render_Vulkan,
                 "GPU memory: vkAllocateMemory for sparse buffer arena backing failed in "
                 "BufferCache::EnsureResident: {} KiB for {} range(s), {}",
                 size >> 10, ranges, vk::to_string(plan.result));
    LOG_CRITICAL(Render_Vulkan, "GPU memory: memory types the arena accepts: {}",
                 DescribeMemoryTypes(backing_memory_types, properties));
    LOG_CRITICAL(Render_Vulkan, "GPU memory: {} attempts: {}", plan.num_attempts,
                 DescribeBackingAttempts(plan, properties));
    LOG_CRITICAL(Render_Vulkan,
                 "GPU memory: recovery: {}; split down to {} KiB pieces: {}",
                 plan.reclaimed ? "waited for the GPU and released completed resources"
                                : "no GPU wait (already done this submission)",
                 plan.smallest_piece >> 10, plan.smallest_piece ? "no piece fit" : "not split");
    const TextureCacheMemory images = texture_cache.MemoryUsage();
    LOG_CRITICAL(Render_Vulkan,
                 "GPU memory: sparse backing {} MiB device-local, {} MiB system; device images {} "
                 "MiB, {} MiB awaiting release; draw tick {} submitted, {} completed",
                 backing_device_local_bytes.load() >> 20, backing_system_bytes.load() >> 20,
                 images.device_image_bytes >> 20, images.awaiting_release_bytes >> 20,
                 scheduler.CurrentTick() - 1, scheduler.GetWorkSemaphore()->KnownGpuTick());
    instance.LogMemoryHeaps();
}

bool BufferCache::SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size,
                                    bool is_written, bool is_texel_buffer) {
    boost::container::small_vector<vk::BufferCopy, 4> copies;
    size_t total_size_bytes{};
    const Buffer* src_buffer{};
    memory_tracker->ForEachUploadRange(
        device_addr, size, is_written,
        [&](u64 addr, u64 size) {
            copies.emplace_back(total_size_bytes, addr, size);
            total_size_bytes += size;
        },
        [&] { src_buffer = UploadCopies(arena, copies, total_size_bytes); });

    if (src_buffer) {
        runtime.CopyBuffer(src_buffer, arena, copies);
    }
    if (is_texel_buffer && !is_written) {
        return SynchronizeMemoryFromImage(arena, device_addr, size);
    }
    return false;
}

const Buffer* BufferCache::UploadCopies(const Buffer* arena, std::span<vk::BufferCopy> copies,
                                        size_t total_size_bytes) {
    if (copies.empty()) {
        return nullptr;
    }
    // Resolve before launching host copies: a copy-thread fault could deadlock submission.
    for (const auto& copy : copies) {
        texture_cache.ResolveReadbacks(copy.dstOffset, copy.size, true, ReadbackSource::BufferUpload);
    }
    AlnStats::buffer_upload_bytes.fetch_add(total_size_bytes, std::memory_order_relaxed);
    const auto staging = staging_pool.Request(total_size_bytes, MemoryType::HostUncached);
    // aln: the guest memory is copied into staging on the copy threads, started now in
    // groups of about 1 MiB; submission and guest-visible fences wait for them
    // (Scheduler::WaitHostCopies).
    if (!AlnToggle::Disabled(AlnToggle::DeferredUploads) && total_size_bytes < 1_MB) {
        // Small uploads join the calling thread's batch.
        for (auto& copy : copies) {
            SmallGuestCopy({
                .run = &RunGuestCopy,
                .context = this,
                .source = copy.dstOffset,
                .destination = reinterpret_cast<u64>(staging.mapped + copy.srcOffset),
                .size = copy.size,
                .extra = reinterpret_cast<u64>(staging.buffer),
            });
            copy.srcOffset += staging.offset;
            copy.dstOffset -= arena->cpu_addr;
        }
        return staging.buffer;
    }
    if (!AlnToggle::Disabled(AlnToggle::DeferredUploads)) {
        struct HostCopy {
            VAddr source;
            u8* destination;
            u64 size;
        };
        using Group = boost::container::small_vector<HostCopy, 8>;
        auto group = std::make_shared<Group>();
        u64 group_bytes = 0;
        const auto launch = [&] {
            AlnCopyPool::Async([group, memory = memory, staging] {
                for (const auto& copy : *group) {
                    memory->CopySparseMemory(copy.source, copy.destination, copy.size);
                }
                staging.Flush();
            });
        };
        for (auto& copy : copies) {
            NotePendingRead(copy.dstOffset, copy.size);
            group->push_back({copy.dstOffset, staging.mapped + copy.srcOffset, copy.size});
            group_bytes += copy.size;
            copy.srcOffset += staging.offset;
            copy.dstOffset -= arena->cpu_addr;
            if (group_bytes >= 1_MB) {
                launch();
                group = std::make_shared<Group>();
                group_bytes = 0;
            }
        }
        if (!group->empty()) {
            launch();
        }
        return staging.buffer;
    }
    const auto copy = [&](std::size_t i) {
        memory->CopySparseMemory(copies[i].dstOffset, staging.mapped + copies[i].srcOffset,
                                 copies[i].size);
    };
    if (total_size_bytes >= 2_MB && copies.size() > 1) {
        AlnCopyPool::ParallelFor(copies.size(), copy);
    } else {
        for (std::size_t i = 0; i < copies.size(); ++i) {
            copy(i);
        }
    }
    for (auto& copy : copies) {
        copy.srcOffset += staging.offset;
        copy.dstOffset -= arena->cpu_addr;
    }
    staging.Flush();
    return staging.buffer;
}

bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size) {
    if (auto type = texture_cache.IsMeta(device_addr)) {
        readback_ahead.NoteGpuWrite(device_addr, size);
        if (*type == TextureCache::MetaType::HTile) {
            static constexpr u32 ZmaskUncompressed = 0xf;
            runtime.FillBuffer(arena, arena->Offset(device_addr), size, ZmaskUncompressed);
            return true;
        } else if (*type == TextureCache::MetaType::CMask) {
            // aln: color images are always fully expanded on the host, so every 4-bit CMask
            // tile code reads as 0xF (uncompressed: the color in memory is valid). A game reading
            // CMask through buffers would otherwise treat stale tiles as fast-cleared.
            runtime.FillBuffer(arena, arena->Offset(device_addr), size, 0xFFFFFFFFu);
            return true;
        } else {
            // Once per type: a game can read metadata through buffers every frame.
            static std::atomic<u32> warned{0};
            const u32 bit = 1u << static_cast<u32>(*type);
            if (!(warned.fetch_or(bit) & bit)) {
                LOG_WARNING(Render_Vulkan, "Unhandled metadata type {} (reported once)",
                            magic_enum::enum_name(*type));
            }
        }
    }
    // aln: most texel buffers alias no image; remember misses until images change.
    const u64 generation = texture_cache.RegistryGeneration();
    auto& miss = image_miss_cache[((device_addr >> 6) ^ size * 0x9E3779B1u) % image_miss_cache.size()];
    if (miss.address == device_addr && miss.size == size && miss.generation == generation &&
        !AlnToggle::Disabled(AlnToggle::TextureBindingMemo)) {
        return false;
    }
    const ImageId image_id = texture_cache.FindImageFromRange(device_addr, size);
    if (!image_id) {
        miss = {device_addr, size, generation};
        return false;
    }
    // aln: the lookups above only read what the texture binding helper leaves alone; the
    // copy below changes image state, so the helper finishes first.
    runtime.BeforeImageAccess();
    Image& image = texture_cache.GetImage(image_id);
    ASSERT_MSG(device_addr == image.info.guest_address,
               "Texel buffer aliases image subresources {:x} : {:x}", device_addr,
               image.info.guest_address);
    const u64 arena_offset = arena->Offset(device_addr);
    auto buffer_copies =
        TexelImageCopiesFor(image.info, image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                            arena_offset, arena->size_bytes);
    if (buffer_copies.empty()) {
        return false;
    }
    auto& tile_manager = texture_cache.GetTileManager();
    tile_manager.TileImage(image, buffer_copies, arena, arena_offset);
    readback_ahead.NoteGpuWrite(device_addr, std::max<u64>(size, image.info.guest_size));
    return true;
}

void BufferCache::PublishArenaBda(const Buffer* arena, std::span<const Interval> ranges) {
    u64 num_blocks = 0;
    for (const auto& range : ranges) {
        num_blocks += range.end - range.start;
    }
    if (num_blocks == 0) {
        return;
    }
    boost::container::small_vector<vk::BufferCopy, 8> copies;
    const auto staging =
        staging_pool.Request(num_blocks * sizeof(vk::DeviceAddress), MemoryType::HostUncached);
    auto* bda_addrs = reinterpret_cast<vk::DeviceAddress*>(staging.mapped);
    const vk::DeviceAddress arena_address = arena->BufferDeviceAddress();
    u64 offset = staging.offset;
    for (const auto& range : ranges) {
        for (u64 block = range.start; block < range.end; ++block) {
            *(bda_addrs++) = ArenaLayout::BlockDeviceAddress(arena_address, arena->cpu_addr, block,
                                                             block_shift);
        }
        const u64 copy_size = (range.end - range.start) * sizeof(vk::DeviceAddress);
        copies.emplace_back(offset, range.start * sizeof(vk::DeviceAddress), copy_size);
        offset += copy_size;
    }
    staging.Flush();
    runtime.CopyBuffer(staging.buffer, bda_pagetable_buffer.get(), copies);
}

void BufferCache::RefreshBinding(const Buffer*& buffer, u64& offset) const {
    std::tie(buffer, offset) = ArenaLayout::CurrentBinding<Buffer>(
        resident_owners, retired_arenas, arena_page_bits, buffer, offset);
}

void BufferCache::RefreshBinding(vk::Buffer& handle, vk::DeviceSize& offset) const {
    if (!handle) {
        return;
    }
    for (const Buffer* arena : retired_arenas) {
        if (arena->Handle() == handle) {
            const Buffer* current = arena;
            u64 current_offset = offset;
            RefreshBinding(current, current_offset);
            handle = current->Handle();
            offset = current_offset;
            return;
        }
    }
}

void BufferCache::RetireMigratedArenas() {
    if (retired_arenas.empty()) {
        return;
    }
    // The deque entries stay: their addresses are never reused by a new arena.
    scheduler.DeferOperation([retired = std::move(retired_arenas)] {
        for (Buffer* arena : retired) {
            arena->buffer.Destroy();
        }
    });
    retired_arenas.clear();
}

void BufferCache::SubmitPendingArenaBinds(Vulkan::SubmitInfo& info) {
    if (pending_binds.empty()) {
        return;
    }

    std::vector<vk::SparseBufferMemoryBindInfo> buffer_binds;
    buffer_binds.reserve(pending_binds.size());

    for (const auto& binds : pending_binds) {
        buffer_binds.emplace_back(vk::SparseBufferMemoryBindInfo{
            .buffer = binds.arena->Handle(),
            .bindCount = static_cast<u32>(binds.binds.size()),
            .pBinds = binds.binds.data(),
        });
    }

    const u64 signal_tick = memory_semaphore.NextTick();
    const auto signal_sema = memory_semaphore.Handle();

    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .signalSemaphoreValueCount = 1u,
        .pSignalSemaphoreValues = &signal_tick,
    };

    const vk::BindSparseInfo sparse_info = {
        .pNext = &timeline_si,
        .bufferBindCount = static_cast<u32>(buffer_binds.size()),
        .pBufferBinds = buffer_binds.data(),
        .signalSemaphoreCount = 1u,
        .pSignalSemaphores = &signal_sema,
    };

    info.AddWait(signal_sema, signal_tick);
    const s32 submit_result = Common::DeviceLost::CallWhileHealthy(
        Common::DeviceLost::Global(), Common::DeviceLost::Operation::QueueBindSparse, "sparse",
        signal_tick, Common::GpuTrace::Timeline::SparseBind, [&] {
            const vk::Result result = instance.GetGraphicsQueue().bindSparse(sparse_info);
            Common::GpuTrace::Record(Common::GpuTrace::Event::SparseBind, signal_tick,
                                     buffer_binds.size(), u32(result));
            Common::GpuTrace::SetSubmittedTick(Common::GpuTrace::Timeline::SparseBind, signal_tick);
            return result;
        });
    if (submit_result != Common::DeviceLost::Success) {
        Common::GpuTrace::VulkanFailure("sparse", submit_result, signal_tick,
                                        Common::GpuTrace::Timeline::SparseBind);
    }
    ASSERT_MSG(submit_result == Common::DeviceLost::Success, "Sparse bind failed: {}",
               vk::to_string(vk::Result(submit_result)));

    pending_binds.clear();
}

} // namespace VideoCore
