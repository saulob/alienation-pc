// A guest, a driver and a GPU for the buffer cache code of issue #13. issue13_mutants.cmake copies the functions of
// buffer_cache.cpp and vk_rasterizer.cpp as they are into namespaces of their own, where the types below stand for Vulkan,
// the scheduler and guest memory. Everything is deterministic: the GPU runs a submission when it is waited for or told to,
// and host copies run as late as the real ones may.
#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>
#include <boost/container/small_vector.hpp>

#include "aln_copy_pool.h"
#include "aln_early_submit.h"
#include "aln_toggles.h"
#include "aln_visual_diag.h"
#include "aln_write_through_stats.h"
#include "common/alignment.h"
#include "common/gpu_trace.h"
#include "common/interval_set.h"
#include "common/types.h"
#include "video_core/buffer_cache/arena_layout.h"
#include "video_core/buffer_cache/arena_map.h"
#include "video_core/buffer_cache/deferred_guest_writes.h"
#include "video_core/buffer_cache/dispatch_args_mirror.h"
#include "video_core/buffer_cache/download_batch.h"
#include "video_core/buffer_cache/guest_write_through.h"
#include "video_core/buffer_cache/memory_tracker.h"
#include "video_core/buffer_cache/pending_guest_reads.h"
#include "video_core/buffer_cache/range_set.h"
#include "video_core/buffer_cache/readback_ahead.h"
#include "video_core/page_manager.h"
#include "video_core/texture_cache/readback_sources.h"

#include "issue26_check.h"

#define VK_NULL_HANDLE nullptr

namespace Issue13 {
class World;
}

namespace Common {
template <typename Mutex>
struct RecursiveSharedLock {
    explicit RecursiveSharedLock(Mutex& mutex) : lock{mutex} {}
    std::shared_lock<Mutex> lock;
};
} // namespace Common

namespace vk {
struct DeviceMemory {
    u64 id = 0;
    bool operator==(const DeviceMemory&) const = default;
};
struct BufferCopy {
    u64 srcOffset = 0;
    u64 dstOffset = 0;
    u64 size = 0;
};
struct SparseMemoryBind {
    u64 resourceOffset = 0;
    u64 size = 0;
    DeviceMemory memory{};
    u64 memoryOffset = 0;
};
enum class PipelineStageFlagBits2 { eAllCommands };
enum class AccessFlagBits2 { eMemoryWrite };
} // namespace vk

namespace Vulkan {
struct Instance {
    Issue13::World& world;
    u64 UniformMinAlignment() const {
        return 64;
    }
    u64 GetMaxBufferSize() const {
        return u64{1} << 33;
    }
    u64 MaxMemoryAllocationSize() const {
        return u64{1} << 33;
    }
};
} // namespace Vulkan

namespace VideoCore {

enum class MemoryType : u8 { DeviceLocal, HostUncached, HostCached, Stream, Sparse };
enum class BufferReadback : u8 { CpuRead, WriteFault, Invalidate };
inline constexpr u32 TexelReadbackBytes = 4;

/// Mapped memory is not coherent: the host's bytes reach the GPU with Flush, the GPU's reach the host with Invalidate.
struct Buffer {
    explicit Buffer(const Vulkan::Instance& instance, VAddr cpu_addr, u64 size_bytes, MemoryType type);
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    VAddr CpuAddr() const {
        return cpu_addr;
    }
    u64 Offset(VAddr address) const {
        return address - cpu_addr;
    }
    size_t SizeBytes() const {
        return size_bytes;
    }
    const void* Handle() const {
        return this;
    }
    void Flush(u64 offset, u64 size);
    void Invalidate(u64 offset, u64 size);
    /// The GPU's bytes, null (and a failure of the world) when they are not this buffer's.
    u8* Bytes(u64 offset, u64 size) const;

    struct Allocation {
        bool alive = true;
        void Destroy() {
            alive = false;
        }
    };

    VAddr cpu_addr;
    size_t size_bytes;
    MemoryType type;
    std::span<u8> mapped_data;
    Allocation buffer;

private:
    Issue13::World& world;
    std::vector<u8> host;
    mutable std::vector<u8> device;
};

struct StreamBuffer : Buffer {
    explicit StreamBuffer(const Vulkan::Instance& instance, u64 size);
    std::optional<u64> Reserve(u64 size, u64 alignment = 0);
    std::pair<u8*, u64> Map(u64 size, u64 alignment = 0);
    void Commit();

private:
    u64 next = 0;
    u64 mapped_offset = 0;
    u64 mapped_size = 0;
};

class TextureCache {
public:
    bool ResolveReadbacks(VAddr, u64, bool, ReadbackSource) {
        return false;
    }
    void InvalidateMemory(VAddr, u64) {}
    void InvalidateMemoryFromGPU(VAddr, u64) {}
    void UnmapMemory(VAddr, u64) {}
    void ClearMeta(VAddr) {}
    void NoteBufferWrite(VAddr, u64) {}
    bool ReadTargetTexel(VAddr, VAddr) {
        return false;
    }
    const void* FindImageFromRange(VAddr, u64) {
        return nullptr;
    }
};

} // namespace VideoCore

namespace Vulkan {

struct StagingBufferRef {
    VideoCore::Buffer* buffer{};
    u64 offset{};
    u64 size{};
    u8* mapped{};
    VideoCore::MemoryType type{};

    explicit operator bool() const noexcept {
        return mapped != nullptr;
    }
    void Flush() const {
        buffer->Flush(offset, size);
    }
    void Invalidate() const {
        buffer->Invalidate(offset, size);
    }
};

/// Hands a block out again as soon as the rules of the real pool allow, with other bytes in it.
class StagingBufferPool {
public:
    explicit StagingBufferPool(Issue13::World& world) : world{world} {}
    StagingBufferRef Request(u64 size, VideoCore::MemoryType type, u64 alignment = 0, bool deferred = false);
    void FreeDeferred(const StagingBufferRef& ref);

    u64 Bytes() const;
    std::size_t Held() const;

    bool refuse_deferred = false;
    std::function<void()> on_request;

private:
    struct Block {
        std::unique_ptr<VideoCore::Buffer> buffer;
        u64 tick = 0;
        bool held = false;
    };
    Issue13::World& world;
    std::deque<Block> blocks;
};

class Semaphore {
public:
    u64 KnownGpuTick() const {
        return known;
    }
    bool IsFree(u64 tick) const {
        return known >= tick;
    }
    std::atomic<u64> known{0};
};

class Scheduler {
public:
    explicit Scheduler(Issue13::World& world) : world{world} {}

    u64 CurrentTick() const {
        return current_tick;
    }
    bool IsFree(u64 tick);
    Semaphore* GetWorkSemaphore() {
        return &semaphore;
    }
    void Flush();
    void Finish();
    void Wait(u64 tick);
    void KickRecording() {}
    bool OwnsRecording() const {
        return true;
    }
    bool IsRecordingDeferred() const {
        return true;
    }
    void RecordHostCopy(std::function<void()> copy);
    u64 HostCopyEpoch() const {
        return epoch;
    }
    void WaitHostCopies();
    void DeferOperation(std::function<void()> operation);
    void DeferPriorityOperation(std::function<void()> operation);

private:
    friend class Issue13::World;
    struct Command {
        std::function<void()> run;
        u32 work;
    };
    struct Submission {
        u64 tick;
        std::vector<Command> commands;
    };
    struct Operation {
        u64 tick;
        std::function<void()> run;
    };
    Issue13::World& world;
    Semaphore semaphore;
    u64 current_tick = 1;
    u64 executed_tick = 0;
    u64 epoch = 1;
    std::vector<Command> current;
    std::deque<Submission> submitted;
    std::vector<std::function<void()>> host_copies;
    std::deque<Operation> operations;
    std::deque<Operation> priority_operations;
};

class Runtime {
public:
    explicit Runtime(Issue13::World& world) : world{world} {}
    void CopyBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst, std::span<const vk::BufferCopy> copies);
    void FillBuffer(const VideoCore::Buffer* buffer, u64 offset, u64 size, u32 value);
    void AccessBuffer(const VideoCore::Buffer*, u64, u64, vk::PipelineStageFlagBits2, vk::AccessFlagBits2) {}
    void FlushBarriers() {}

private:
    Issue13::World& world;
};

} // namespace Vulkan

namespace Core {
class MemoryManager {
public:
    explicit MemoryManager(Issue13::World& world) : world{world} {}
    bool IsValidGpuMapping(VAddr address, u64 size) const;
    u64 ClampRangeSize(VAddr address, u64 size) const;
    void CopySparseMemory(VAddr source, u8* destination, u64 size);
    /// Another view of guest memory, not subject to page protection.
    bool TryWriteBacking(void* address, const void* data, u64 size);

    bool refuse_next = false;
    /// What the GPU command thread does just before the bytes are there.
    std::function<void()> before_write;

private:
    Issue13::World& world;
};
} // namespace Core

namespace AmdGpu {
class Liverpool {
public:
    explicit Liverpool(Issue13::World& world) : world{world} {}
    template <bool wait_done>
    void SendCommand(auto&& function);

private:
    Issue13::World& world;
};
} // namespace AmdGpu

namespace Issue13 {

/// The copy of the renderer under test.
class Renderer {
public:
    struct Held {
        std::size_t gpu_ranges = 0;
        std::size_t pieces = 0;
        std::size_t batches = 0;
    };

    virtual ~Renderer() = default;
    virtual bool OnWriteFault(VAddr address) = 0;
    virtual bool ReadMemory(VAddr address, u64 size) = 0;
    virtual bool GuestBulkWrite(VAddr to, const void* from, int value, u64 size) = 0;
    /// What the game fills a new buffer with (alngpu_write_new_buffer); zeros without `from`.
    virtual bool WriteNewBuffer(VAddr to, const void* from, u64 size) = 0;
    virtual std::pair<const VideoCore::Buffer*, u64> Obtain(VAddr address, u32 size, bool written) = 0;
    virtual void FillBuffer(VAddr address, u32 size, u32 value) = 0;
    virtual void CopyBuffer(VAddr to, VAddr from, u32 size) = 0;
    virtual void SynchronizeDmaBuffers() = 0;
    virtual void NoteDispatchArgs(VAddr address) = 0;
    virtual void EndCommand(bool submit_early) = 0;
    virtual void EndSubmission() = 0;
    virtual void Map(VAddr address, u64 size) = 0;
    virtual void Unmap(VAddr address, u64 size) = 0;
    virtual bool IsMapped(VAddr address, u64 size) = 0;
    virtual bool IsGpuModified(VAddr address, u64 size) = 0;
    virtual Held Holding() const = 0;
};

struct Variant {
    const char* id;
    std::unique_ptr<Renderer> (*make)(World& world);
};
extern const Variant Production;
extern const Variant Mutants[];
extern const u32 MutantCount;

/// The renderer's rule for early submissions, told instead of timed.
struct EarlySubmit {
    bool now = false;
    bool OnCommand(u64, u64, auto&&) {
        return std::exchange(now, false);
    }
    void OnFlushed(u64) {}
};

struct Options {
    bool sparse = true;
    bool ahead = true;    ///< false: a write to a page with GPU data waits for a download, as before issue #13
    bool hot = false;     ///< guest writes needed GPU data in every download window before
    bool threads = false; ///< several guest threads, which never write what the GPU reads
    u64 bytes = 2_MB;
    u32 lag = ManualGpu; ///< submissions the GPU is behind the newest one
    static constexpr u32 ManualGpu = ~u32{0};
};

struct Count {
    u64 guest_writes = 0;
    u64 faults = 0;
    u64 waits = 0;
    u64 blocked = 0;     ///< waits for work the GPU had not done
    u64 waited_work = 0; ///< draws and dispatches the GPU still had to run in them
    u64 submissions = 0;
    u64 round_trips = 0; ///< commands a guest thread waited for
    u64 readbacks = 0;   ///< copies from the GPU
    u64 readback_ranges = 0;
    u64 readback_bytes = 0;
    u64 upload_bytes = 0; ///< from the host to the GPU's buffers
    u64 copies = 0;       ///< copy commands of any kind
    u64 protections = 0;
};

/// What a shader's descriptor covers.
struct Binding {
    u64 at = 0;
    u64 size = 0;
};

class World {
public:
    static constexpr u64 PageBytes = 4_KB;
    static constexpr u64 WindowBytes = 512_KB;
    static constexpr u64 MaxBytes = 64_MB;
    static constexpr u64 ResidentPageBits = 20;

    explicit World(const Variant& variant, const Options& options = {});
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    /// Offsets of the world; its middle is a border between two arenas and between two tracked regions.
    VAddr At(u64 offset) const {
        return base + offset;
    }

    // ---- the guest's CPU
    void Store(u64 at, std::span<const u8> bytes);
    void Bulk(u64 at, std::span<const u8> bytes);
    /// The game's hooked memcpy, memset and store into a new buffer; what the renderer refuses the game writes itself.
    void Fill(u64 at, std::span<const u8> bytes);
    void Clear(u64 at, u64 size);
    void ZeroCounter(u64 at);
    void BulkSet(u64 at, u8 value, u64 size);
    void BulkMove(u64 to, u64 from, u64 size);
    /// A read the game synchronizes: guest memory has the newest bytes afterwards.
    void SyncRead(u64 at, u64 size);
    u32 Peek(u64 at) const;
    /// The memory is given back and mapped again with other contents.
    void Remap(u64 at, u64 size, u8 value);

    // ---- the GPU command thread
    /// A dispatch that writes the bytes; it may bind more than it writes.
    void GpuWrite(u64 at, std::span<const u8> bytes, Binding binding = {});
    void GpuAdd(u64 at, u32 value, Binding binding = {});
    void GpuRead(u64 at, u64 size);
    void DmaFill(u64 at, u32 value, u64 size);
    void DmaCopy(u64 to, u64 from, u64 size);
    /// A dispatch writes the arguments of a later indirect one.
    void GpuWriteArgs(u64 at, const std::array<u32, 3>& args);
    void SubmitEarly();
    void Submit();

    // ---- time
    void RunGpu(u64 submissions = std::numeric_limits<u64>::max());
    void RunPriorityOperations();
    /// The renderer notices what the GPU has done.
    void Poll();

    // ---- what has to hold
    /// Every byte the guest wrote last, or read back, is in guest memory.
    void CheckGuest();
    /// Everything runs to its end, then guest and GPU both see every byte and nothing is left to do.
    void Settle();
    void Expect(bool holds, const std::string& otherwise);
    void Fail(const std::string& text);
    const std::string& Seen() const {
        return failure;
    }

    template <typename Function>
    void OnGpuThread(Function&& function) {
        const std::scoped_lock lock{gpu_thread};
        const bool outer = std::exchange(gpu_side, true);
        function();
        gpu_side = outer;
    }
    static bool IsGpuThread() {
        return gpu_side;
    }

    const Options options;
    Vulkan::Instance instance{*this};
    Vulkan::Scheduler scheduler{*this};
    Vulkan::Runtime runtime{*this};
    Vulkan::StagingBufferPool staging_pool{*this};
    Core::MemoryManager memory{*this};
    AmdGpu::Liverpool liverpool{*this};
    VideoCore::TextureCache texture_cache;
    VideoCore::PageManager page_manager{nullptr};
    std::unique_ptr<Renderer> renderer;

    Count count;
    bool device_lost = false;
    bool closing = false; ///< the renderer goes away with everything still under way
    /// What another guest thread does while the renderer waits for the GPU.
    std::function<void()> while_waiting;

private:
    friend class Vulkan::Scheduler;
    friend class Vulkan::Runtime;
    friend class Vulkan::StagingBufferPool;
    friend class Core::MemoryManager;
    friend struct VideoCore::Buffer;
    friend class VideoCore::PageManager;
    friend class AmdGpu::Liverpool;

    enum class Newest : u8 { Guest, Gpu };

    bool Contains(VAddr address, u64 size) const {
        return address >= base && size <= options.bytes && address - base <= options.bytes - size;
    }
    u8* Guest(u64 at) const {
        return reinterpret_cast<u8*>(base + at);
    }
    void Expected(u64 at, std::span<const u8> bytes, Newest newest);
    void FenceReads(u64 at, u64 size);
    void MakeWritable(u64 at, u64 size);
    void StoreBytes(u64 at, const u8* bytes, u64 size);
    void Command(u32 work, std::function<void()> run);
    void Execute(u64 tick);
    void Compare(const char* who, u64 at, const u8* seen, const u8* expected, u64 size);

    VAddr base = 0;
    std::vector<u8> truth; ///< every event applied to plain bytes, in the order the game made them
    std::vector<Newest> newest;
    std::vector<u8> sparse_memory;
    std::vector<Binding> unsubmitted_reads;
    std::vector<std::atomic<u8>> protection;
    std::mutex protection_mutex;
    std::recursive_mutex gpu_thread;
    std::mutex failure_mutex;
    std::string failure;
    static inline thread_local bool gpu_side = false;
};

/// The bytes of a value, and bytes that tell where they come from.
template <typename Value>
std::array<u8, sizeof(Value)> BytesOf(const Value& value) {
    return std::bit_cast<std::array<u8, sizeof(Value)>>(value);
}
std::vector<u8> Pattern(u64 size, u32 seed);

/// A small generator with the same sequence everywhere.
struct Random {
    u64 state;
    explicit Random(u64 seed) : state{seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull} {}
    u32 Next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return u32(state >> 32);
    }
    u32 Below(u32 bound) {
        return Next() % bound;
    }
};

/// What the game's CPU and GPU do. Whatever it is, every byte has to be right for both of them, and at the end nothing may
/// stay behind in the renderer.
struct Scenario {
    const char* text;
    void (*play)(World& world);
    Options options{.hot = true};
};
/// Guest writes to a page with GPU data in every window: from here on the renderer copies GPU data ahead of them.
void UseWindows(World& world);
/// Tells what went wrong, nothing when all of it holds.
std::string Play(const Variant& variant, const Scenario& scenario, const Options& options);
/// Every mutant plays the scenario its counter-proof names; the production code plays it first.
void CheckMutants(std::span<const Scenario> scenarios, std::span<const CounterProof> proofs);

} // namespace Issue13

template <bool wait_done>
void AmdGpu::Liverpool::SendCommand(auto&& function) {
    static_assert(wait_done);
    world.OnGpuThread([&] {
        ++world.count.round_trips;
        function();
    });
}
