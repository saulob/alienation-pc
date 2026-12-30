// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "aln_copy_pool.h"

#include <atomic>
#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <vector>
#include <boost/container/small_vector.hpp>

#include "common/interval_set.h"
#include "common/types.h"
#include "video_core/buffer_cache/arena_layout.h"
#include "video_core/buffer_cache/arena_map.h"
#include "video_core/buffer_cache/backing_memory.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/deferred_guest_writes.h"
#include "video_core/buffer_cache/dispatch_args_mirror.h"
#include "video_core/buffer_cache/download_batch.h"
#include "video_core/buffer_cache/fault_manager.h"
#include "video_core/buffer_cache/pending_guest_reads.h"
#include "video_core/buffer_cache/range_set.h"
#include "video_core/buffer_cache/readback_ahead.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"

namespace AmdGpu {
struct Liverpool;
}

namespace Core {
class MemoryManager;
}

namespace Vulkan {
class GraphicsPipeline;
struct SubmitInfo;
class Runtime;
} // namespace Vulkan

namespace VideoCore {

class TextureCache;
class MemoryTracker;
class PageManager;

/// Why guest memory needs the GPU's data back.
enum class BufferReadback : u8 { CpuRead, WriteFault, Invalidate };

class BufferCache {
    static constexpr u64 MAX_ARENA_PAGE_BITS = ArenaLayout::MAX_SPARSE_PAGE_BITS;

public:
    /// Read-only bindings up to this size are copied into a stream buffer (aln: public for
    /// the draw pipeline's constant ring).
    static constexpr u64 STREAM_THRESHOLD = 16_KB;
    /// aln: small CPU-sourced images are copied while the texture cache still holds their pages.
    static constexpr u64 SMALL_IMAGE_SNAPSHOT = 64_KB;

    explicit BufferCache(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                         Vulkan::Runtime& runtime, AmdGpu::Liverpool* liverpool,
                         TextureCache& texture_cache, PageManager& tracker);
    ~BufferCache();

    /// Returns a pointer to GDS device local buffer.
    /// Bound for indexed draws whose index range is empty or unmapped (reads index 0).
    [[nodiscard]] const Buffer* GetNullIndexBuffer() const noexcept {
        return null_index_buffer.get();
    }

    [[nodiscard]] const Buffer* GetGdsBuffer() const noexcept {
        return &gds_buffer;
    }

    /// Retrieves the device local DBA page table buffer.
    [[nodiscard]] Buffer* GetBdaPageTableBuffer() noexcept {
        return bda_pagetable_buffer.get();
    }

    /// Retrieves the fault buffer.
    [[nodiscard]] Buffer* GetFaultBuffer() noexcept {
        return fault_manager->GetFaultBuffer();
    }

    /// Retrieves the stream buffer.
    StreamBuffer& GetStreamBuffer() noexcept {
        return stream_buffer;
    }

    /// Returns minimum granularity of a sparse memory bind.
    u32 GetSparsePageShift() const noexcept {
        return block_shift;
    }

    /// Invalidates any buffer in the logical page range.
    void InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks = false,
                          BufferReadback cause = BufferReadback::Invalidate);

    /// aln: a guest write fault at `device_addr` was handled; unprotect its neighbourhood.
    void ExtendWriteFault(VAddr device_addr);

    /// Flushes any GPU modified buffer in the logical page range back to CPU memory.
    void ReadMemory(VAddr device_addr, u64 size, BufferReadback cause, bool assume_locks = false);

    /// aln: see GuestWriteThrough::Apply; from a guest thread, false when nothing was written.
    bool WriteGuestThrough(VAddr device_addr, std::span<const u8> bytes);

    /// aln: records copies of small GPU-written ranges for Visual Diagnostics. The returned function must run after a
    /// GPU wait; it fills `results` and releases the staging. Never writes guest memory.
    enum class DiagnosticReadbackStatus : u8 {
        Sampled,
        NotGpuWritten,
        InvalidMapping,
        Unavailable,
    };
    struct DiagnosticReadbackRequest {
        VAddr address = 0;
        u32 size = 0;
        bool gpu_written = false;
        DiagnosticReadbackStatus status = DiagnosticReadbackStatus::Unavailable;
    };
    using DiagnosticResults = std::vector<std::array<u8, 20>>;
    using DiagnosticReadbackCompletion = std::function<void()>;
    DiagnosticReadbackCompletion DiagnosticReadback(std::vector<DiagnosticReadbackRequest>& requests,
                                                     std::shared_ptr<DiagnosticResults> results);
    std::pair<const Buffer*, u64> ObtainBufferForDiagnostics(VAddr device_addr, u32 size);

    /// aln: from a guest thread, writes `bytes` when GuestWriteThrough::IsFullOverwrite holds on the GPU thread,
    /// dropping the GPU data they replace instead of downloading it; false when nothing was written.
    bool OverwriteGpuPages(VAddr device_addr, std::span<const u8> bytes);

    /// aln: whether DeferGuestWrite takes a write of this range: only where guest writes keep hitting GPU data.
    [[nodiscard]] bool CanDeferGuestWrite(VAddr device_addr, u64 size) const;

    /// aln: from a guest thread, writes `bytes` without waiting for the GPU; false when nothing was written.
    [[nodiscard]] bool DeferGuestWrite(VAddr device_addr, std::span<const u8> bytes);

    /// aln: before a submission of the recorded work: copies out the GPU data guest writes are expected to need.
    void CaptureReadbacks();

    /// aln: puts the copies of finished submissions in guest memory; cheap when there are none.
    void PollReadbacks();

    /// aln: end of a guest submission.
    void EndReadbackSubmission();

    /// Recording thread, before it writes guest memory itself: waits only when a copy of an
    /// earlier upload has yet to read the range.
    void WaitPendingReads(VAddr device_addr, u64 size);

    /// The arguments of an indirect dispatch being recorded.
    void NoteDispatchArgs(VAddr args) {
        dispatch_args.NoteDispatch(args);
    }

    /// End of a guest submission: guest memory gets the dispatch arguments it wrote once the GPU is done with it.
    void MirrorDispatchArgs();

    /// Finds a buffer for the specified region.
    [[nodiscard]] std::pair<const Buffer*, u64> ObtainBuffer(VAddr device_addr, u32 size,
                                                             bool is_written,
                                                             bool is_texel_buffer = false);

    /// Attempts to obtain a buffer without modifying the cache contents.
    [[nodiscard]] std::pair<const Buffer*, u64> ObtainBufferForImage(VAddr device_addr, u32 size);

    /// Return true when a region is modified from the CPU
    [[nodiscard]] bool IsRegionCpuModified(VAddr addr, size_t size);

    /// Return true when a region is modified from the GPU
    [[nodiscard]] bool IsRegionGpuModified(VAddr addr, size_t size);

    /// Processes the fault buffer.
    void ProcessFaultBuffer();

    /// Synchronizes all buffers needed for DMA.
    void SynchronizeDmaBuffers();

    /// Commits pending sparse buffer memory binds. Must be called before every scheduler submit.
    void SubmitPendingArenaBinds(Vulkan::SubmitInfo& info);

    /// Changes whenever a fully resident arena migration replaces arenas.
    [[nodiscard]] u64 ArenaGeneration() const noexcept {
        return arena_generation;
    }

    /// Redirects a binding resolved before a migration to the arena that now holds its range.
    void RefreshBinding(const Buffer*& buffer, u64& offset) const;
    void RefreshBinding(vk::Buffer& handle, vk::DeviceSize& offset) const;

    /// Frees the arenas replaced by migrations once the GPU is done with them. Called between
    /// command lists, where no caller holds an arena.
    void RetireMigratedArenas();

    struct BackingBytes {
        u64 device_local;
        u64 system;
    };
    /// Sparse arena backing allocated so far; it is never freed.
    [[nodiscard]] BackingBytes ArenaBackingBytes() const noexcept {
        return {backing_device_local_bytes.load(std::memory_order_relaxed),
                backing_system_bytes.load(std::memory_order_relaxed)};
    }

private:
    struct ArenaBinds {
        const Buffer* arena;
        boost::container::small_vector<vk::SparseMemoryBind, 32> binds;
    };

    ArenaBinds* BindsForArena(const Buffer* arena) {
        ASSERT(sparse_arenas);
        auto it = std::ranges::find(pending_binds, arena, &ArenaBinds::arena);
        if (it != pending_binds.end()) {
            return std::addressof(*it);
        }
        return &pending_binds.emplace_back(arena);
    }

    const Buffer* GetArena(u64 first_block, u64 last_block);
    const Buffer* FindArena(u64 first_block, u64 last_block) const;
    bool RangeResident(u64 first_block, u64 last_block);

    const Buffer* GetResidentArena(u64 first_block, u64 last_block);

    const Buffer* FollowMigration(const Buffer* stale, VAddr device_addr, u32 size,
                                  u64 first_block, u64 last_block);

    void EnsureResident(const Buffer* arena, u64 first_block, u64 last_block);

    BackingPlan PlaceArenaBacking(u64 size);
    bool ReclaimForBacking();
    void ReportBackingFailure(const BackingPlan& plan, u64 size, size_t ranges) const;

    void PublishArenaBda(const Buffer* arena, std::span<const Interval> ranges);

    using DownloadRun = DownloadBatch::Run<Buffer>;
    struct DownloadOps;

    void DownloadOwnedRange(VAddr start, VAddr end);

    void DownloadRuns(std::span<const DownloadRun> runs);

    struct ReadbackOps;

    bool DownloadAhead(VAddr device_addr, u64 size);
    void WaitForReadback(u64 tick);
    void LandReadbacks();
    void PublishReadbackStats() const;
    const Buffer* WindowArena(VAddr window);

    void ApplyGuestWrites();
    void UploadBytes(VAddr device_addr, std::span<const u8> bytes);

    bool SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size, bool is_written,
                           bool is_texel_buffer);

    void UploadGuestRange(VAddr device_addr, u32 size);

    /// aln: batched small copies on the copy threads (AlnCopyPool::QueueCopy).
    static void RunGuestCopy(const AlnCopyPool::Item& item);
    void SmallGuestCopy(const AlnCopyPool::Item& item);
    void NotePendingRead(VAddr device_addr, u64 size);

    const Buffer* UploadCopies(const Buffer* arena, std::span<vk::BufferCopy> copies,
                               size_t total_size_bytes);

    bool SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size);

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    // aln: texel buffer ranges known not to alias an image, per image registry generation.
    struct ImageMiss {
        VAddr address = 0;
        u32 size = 0;
        u64 generation = ~0ULL;
    };
    std::array<ImageMiss, 256> image_miss_cache{};
    Vulkan::Runtime& runtime;
    Vulkan::StagingBufferPool& staging_pool;
    AmdGpu::Liverpool* liverpool;
    Core::MemoryManager* memory;
    TextureCache& texture_cache;
    std::unique_ptr<MemoryTracker> memory_tracker;

    StreamBuffer stream_buffer;
    Buffer gds_buffer;
    RangeSet gpu_modified_ranges;
    PendingGuestReads pending_guest_reads; ///< of the thread that records
    DispatchArgsMirror dispatch_args;
    ReadbackAhead<Vulkan::StagingBufferRef> readback_ahead;
    DeferredGuestWrites guest_writes;
    u32 readback_polls{};

    std::unique_ptr<FaultManager> fault_manager;
    std::unique_ptr<Buffer> bda_pagetable_buffer;
    std::unique_ptr<Buffer> null_index_buffer;

    ArenaMap<const Buffer*> arena_map;
    u64 arena_page_bits{MAX_ARENA_PAGE_BITS};
    u64 arena_page_size{u64{1} << MAX_ARENA_PAGE_BITS};
    u64 num_arena_pages{ArenaLayout::NumPages(MAX_ARENA_PAGE_BITS)};
    std::deque<Buffer> arenas; ///< never erased: retired arenas stay as empty entries
    std::vector<ArenaBinds> pending_binds;
    bool sparse_arenas{true};
    std::vector<Buffer*> resident_owners; ///< fully resident arena per page, without sparse arenas
    std::vector<Buffer*> retired_arenas;
    u64 arena_generation{};
    Vulkan::Semaphore memory_semaphore;

    struct Backing : public Interval {
        vk::DeviceMemory memory; ///< null in fully resident arenas: ranges never merge
        u64 offset; // in blocks, like start and end
        constexpr bool CanMergeWith(const Backing& other) const noexcept {
            return memory == other.memory && offset + (end - start) == other.offset;
        }
        constexpr Backing SubRange(u64 a, u64 b) const noexcept {
            return {{a, b}, memory, offset + (a - start)};
        }
    };
    IntervalList<Backing> resident_ranges;

    u32 arena_memory_type_index{};
    std::vector<u32> backing_memory_types;
    std::atomic<u64> backing_device_local_bytes{0};
    std::atomic<u64> backing_system_bytes{0};
    u64 last_backing_reclaim_tick{0};
    u32 block_size{};
    u32 block_shift{};
    u32 blocks_per_arena_page{};
    u32 blocks_per_arena_page_shift{};
};

} // namespace VideoCore
