// The classes the copied functions of buffer_cache.cpp and vk_rasterizer.cpp belong to, once for each namespace
// issue13_mutants.cmake writes. Only what needs a device is replaced: residency without memory binds, no images.
class BufferCache {
public:
    static constexpr u64 STREAM_THRESHOLD = 16_KB;

    explicit BufferCache(Issue13::World& world)
        : instance{world.instance}, scheduler{world.scheduler}, runtime{world.runtime},
          staging_pool{world.staging_pool}, liverpool{&world.liverpool}, memory{&world.memory},
          texture_cache{world.texture_cache}, memory_tracker{std::make_unique<MemoryTracker>(world.page_manager)},
          stream_buffer{world.instance, 4_MB}, sparse_arenas{world.options.sparse} {
        arena_page_bits = sparse_arenas ? ArenaLayout::MAX_SPARSE_PAGE_BITS : Issue13::World::ResidentPageBits;
        num_arena_pages = ArenaLayout::NumPages(arena_page_bits);
        block_shift = std::bit_width(ArenaLayout::BlockSize(sparse_arenas, 4_KB)) - 1;
        blocks_per_arena_page_shift = arena_page_bits - block_shift;
        if (sparse_arenas) {
            arena_map.Configure(num_arena_pages, blocks_per_arena_page_shift);
        } else {
            resident_owners.assign(num_arena_pages, nullptr);
        }
    }

    const Buffer* GetGdsBuffer() const {
        return nullptr;
    }
    u64 ArenaGeneration() const {
        return arena_generation;
    }
    void NoteDispatchArgs(VAddr args) {
        dispatch_args.NoteDispatch(args);
    }

    void InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks = false,
                          BufferReadback cause = BufferReadback::Invalidate);
    void ExtendWriteFault(VAddr device_addr);
    void ReadMemory(VAddr device_addr, u64 size, BufferReadback cause, bool assume_locks = false);
    bool WriteGuestThrough(VAddr device_addr, std::span<const u8> bytes);
    std::pair<const Buffer*, u64> ObtainBufferForDiagnostics(VAddr device_addr, u32 size);
    bool OverwriteGpuPages(VAddr device_addr, std::span<const u8> bytes);
    bool CanDeferGuestWrite(VAddr device_addr, u64 size) const;
    bool DeferGuestWrite(VAddr device_addr, std::span<const u8> bytes);
    void CaptureReadbacks();
    void PollReadbacks();
    void EndReadbackSubmission();
    void WaitPendingReads(VAddr device_addr, u64 size);
    void MirrorDispatchArgs();
    std::pair<const Buffer*, u64> ObtainBuffer(VAddr device_addr, u32 size, bool is_written,
                                               bool is_texel_buffer = false);
    bool IsRegionCpuModified(VAddr addr, size_t size);
    bool IsRegionGpuModified(VAddr addr, size_t size);
    void SynchronizeDmaBuffers();
    void RefreshBinding(const Buffer*& buffer, u64& offset) const;
    void RetireMigratedArenas();

    Issue13::Renderer::Held Holding() const {
        std::size_t gpu_ranges = 0;
        gpu_modified_ranges.ForEach([&](VAddr, VAddr) { ++gpu_ranges; });
        return {gpu_ranges, readback_ahead.LivePieces(), readback_ahead.BatchesInFlight()};
    }

private:
    struct ArenaBinds {
        const Buffer* arena;
        std::vector<vk::SparseMemoryBind> binds;
    };
    ArenaBinds* BindsForArena(const Buffer* arena) {
        return &pending_binds.emplace_back(ArenaBinds{arena, {}});
    }

    const Buffer* GetArena(u64 first_block, u64 last_block);
    const Buffer* FindArena(u64 first_block, u64 last_block) const;
    bool RangeResident(u64 first_block, u64 last_block);
    const Buffer* GetResidentArena(u64 first_block, u64 last_block);
    const Buffer* FollowMigration(const Buffer* stale, VAddr device_addr, u32 size, u64 first_block, u64 last_block);
    void EnsureResident(const Buffer* arena, u64 first_block, u64 last_block) {
        IntervalList bind_ranges;
        resident_ranges.ForEachGap(first_block, last_block + 1,
                                   [&](u64 start, u64 end) { bind_ranges.Add({start, end}); });
        for (const auto& range : bind_ranges) {
            resident_ranges.Add(Backing{{range.start, range.end}, {}, sparse_arenas ? range.start : 0});
        }
        PublishArenaBda(arena, {bind_ranges.begin(), bind_ranges.end()});
    }
    void PublishArenaBda(const Buffer*, std::span<const Interval>) {}

    using DownloadRun = DownloadBatch::Run<Buffer>;
    struct DownloadOps;
    struct ReadbackOps;
    void DownloadOwnedRange(VAddr start, VAddr end);
    void DownloadRuns(std::span<const DownloadRun> runs);
    bool DownloadAhead(VAddr device_addr, u64 size);
    void WaitForReadback(u64 tick);
    void LandReadbacks();
    void PublishReadbackStats() const;
    const Buffer* WindowArena(VAddr window);
    void ApplyGuestWrites();
    void UploadBytes(VAddr device_addr, std::span<const u8> bytes);
    bool SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size, bool is_written, bool is_texel_buffer);
    void UploadGuestRange(VAddr device_addr, u32 size);
    static void RunGuestCopy(const AlnCopyPool::Item& item);
    void SmallGuestCopy(const AlnCopyPool::Item& item);
    void NotePendingRead(VAddr device_addr, u64 size);
    const Buffer* UploadCopies(const Buffer* arena, std::span<vk::BufferCopy> copies, size_t total_size_bytes);
    bool SynchronizeMemoryFromImage(const Buffer*, VAddr, u32) {
        return false;
    }

    struct Backing : public Interval {
        vk::DeviceMemory memory;
        u64 offset;
        constexpr bool CanMergeWith(const Backing& other) const noexcept {
            return memory == other.memory && offset + (end - start) == other.offset;
        }
        constexpr Backing SubRange(u64 a, u64 b) const noexcept {
            return {{a, b}, memory, offset + (a - start)};
        }
    };

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    Vulkan::Runtime& runtime;
    Vulkan::StagingBufferPool& staging_pool;
    AmdGpu::Liverpool* liverpool;
    Core::MemoryManager* memory;
    TextureCache& texture_cache;
    std::unique_ptr<MemoryTracker> memory_tracker;
    StreamBuffer stream_buffer;
    RangeSet gpu_modified_ranges;
    PendingGuestReads pending_guest_reads;
    DispatchArgsMirror dispatch_args;
    ReadbackAhead<Vulkan::StagingBufferRef> readback_ahead;
    DeferredGuestWrites guest_writes;
    u32 readback_polls{};
    ArenaMap<const Buffer*> arena_map;
    u64 arena_page_bits{};
    u64 num_arena_pages{};
    std::deque<Buffer> arenas;
    std::vector<ArenaBinds> pending_binds;
    bool sparse_arenas;
    std::vector<Buffer*> resident_owners;
    std::vector<Buffer*> retired_arenas;
    u64 arena_generation{};
    IntervalList<Backing> resident_ranges;
    u32 block_shift{};
    u32 blocks_per_arena_page_shift{};
};

class Rasterizer {
public:
    explicit Rasterizer(Issue13::World& world)
        : buffer_cache{world}, scheduler{world.scheduler}, runtime{world.runtime}, texture_cache{world.texture_cache},
          memory{&world.memory} {}

    void EndRecordedCommand();
    void FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds);
    void CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds);
    bool InvalidateMemory(VAddr addr, u64 size, bool assume_locks = false);
    bool GuestBulkWrite(VAddr dst, const void* src, int value, u64 size, bool write_through);
    bool OnWriteFault(VAddr addr, bool assume_locks = false);
    bool ReadMemory(VAddr addr, u64 size, bool assume_locks = false);
    bool IsMapped(VAddr addr, u64 size);
    void MapMemory(VAddr addr, u64 size);
    void UnmapMemory(VAddr addr, u64 size);

    BufferCache buffer_cache;
    Issue13::EarlySubmit early_submit;

private:
    bool InvalidateGuestRange(VAddr addr, u64 size, bool assume_locks, BufferReadback cause);
    bool OverwriteGpuPages(VAddr dst, const void* src, int value, u64 size);
    bool DeferGuestWrite(VAddr dst, const void* src, int value, u64 size);
    void DrainDrawPipe() {}
    bool IsGpuSideThread() const {
        return Issue13::World::IsGpuThread();
    }

    Vulkan::Scheduler& scheduler;
    Vulkan::Runtime& runtime;
    TextureCache& texture_cache;
    Core::MemoryManager* memory;
    RangeSet mapped_ranges;
    std::shared_mutex mapped_ranges_mutex;
};

class Renderer final : public Issue13::Renderer {
public:
    explicit Renderer(Issue13::World& world) : rasterizer{world} {}

    bool OnWriteFault(VAddr address) override {
        return rasterizer.OnWriteFault(address, Issue13::World::IsGpuThread());
    }
    bool ReadMemory(VAddr address, u64 size) override {
        return rasterizer.ReadMemory(address, size, Issue13::World::IsGpuThread());
    }
    bool GuestBulkWrite(VAddr to, const void* from, int value, u64 size) override {
        return rasterizer.GuestBulkWrite(to, from, value, size, false);
    }
    bool WriteNewBuffer(VAddr to, const void* from, u64 size) override {
        return rasterizer.GuestBulkWrite(to, from, 0, size, true);
    }
    std::pair<const Buffer*, u64> Obtain(VAddr address, u32 size, bool written) override {
        return rasterizer.buffer_cache.ObtainBuffer(address, size, written);
    }
    void FillBuffer(VAddr address, u32 size, u32 value) override {
        rasterizer.FillBuffer(address, size, value, false);
    }
    void CopyBuffer(VAddr to, VAddr from, u32 size) override {
        rasterizer.CopyBuffer(to, from, size, false, false);
    }
    void SynchronizeDmaBuffers() override {
        rasterizer.buffer_cache.SynchronizeDmaBuffers();
    }
    void NoteDispatchArgs(VAddr address) override {
        rasterizer.buffer_cache.NoteDispatchArgs(address);
    }
    void EndCommand(bool submit_early) override {
        rasterizer.early_submit.now = submit_early;
        rasterizer.EndRecordedCommand();
    }
    // The order of Rasterizer::OnSubmit, which the readback suite compares with the source.
    void EndSubmission() override {
        rasterizer.buffer_cache.MirrorDispatchArgs();
        rasterizer.buffer_cache.EndReadbackSubmission();
        rasterizer.buffer_cache.RetireMigratedArenas();
    }
    void Map(VAddr address, u64 size) override {
        rasterizer.MapMemory(address, size);
    }
    void Unmap(VAddr address, u64 size) override {
        rasterizer.UnmapMemory(address, size);
    }
    bool IsMapped(VAddr address, u64 size) override {
        return rasterizer.IsMapped(address, size);
    }
    bool IsGpuModified(VAddr address, u64 size) override {
        return rasterizer.buffer_cache.IsRegionGpuModified(address, size);
    }
    Held Holding() const override {
        return rasterizer.buffer_cache.Holding();
    }

private:
    Rasterizer rasterizer;
};

inline std::unique_ptr<Issue13::Renderer> Make(Issue13::World& world) {
    return std::make_unique<Renderer>(world);
}
