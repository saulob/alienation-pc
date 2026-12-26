// aln: always-on bounded record of significant GPU operations, printed when the device is lost
// or a GPU assertion fails. Recording is lock-free and allocation-free.
#pragma once
#include <cstddef>
#include "common/types.h"

namespace Common::GpuTrace {

enum class Event : u32 {
    Submit,
    SparseBind,
    BlockingWait,
    ShaderCompile,
    PipelineFirstUse,
    ArenaCreated,
    CopyLayersCoerced,
    GeometryOutputClamp,
    RenderingMismatch,
    NonUniformSubgroupOp,
    AllocationFallback,
    ForeignRecording,
    VulkanFailure,
    HeapBudget,
};

enum class PipelineKind : u64 { Graphics = 1, Compute = 2 };

// Each timeline semaphore counts its own ticks: a tick is only meaningful with its timeline.
enum class Timeline : u32 { Draw, Present, Flip, SparseBind, Count };

// AllocationFallback third argument.
enum class Fallback : u64 {
    ImageOverBudget = 1,
    ImageInSystemMemory = 2,
    BufferOverBudget = 3,
    SparseBackingInSystemMemory = 4,
    SparseBackingRecovered = 5, ///< b: last piece's memory type; d: pieces | reclaimed << 32
};

void Record(Event event, u64 a = 0, u64 b = 0, u64 c = 0, u64 d = 0) noexcept;

// Shaders recorded into the draw submission being built. A pipeline notes itself once per
// generation; a draw-timeline SetSubmittedTick keeps the set under that tick and starts a new one.
u64 ShaderGeneration() noexcept;
// Compute: `second` is the revision of the shader's cached SPIR-V name, 0 for none, and `third` its LaneMasks.
void NoteShaders(PipelineKind kind, u64 first, u64 second = 0, u64 third = 0) noexcept;
// A shader of the submission being built that reads guest memory through raw device addresses
// (the BDA page table): the only reads robustness does not bound.
void NoteDmaShader(u64 hash) noexcept;
// Distinct raw-address readers of the draw ticks not completed and of the submission being built.
u32 UnfinishedDmaShaders(u64* out, u32 capacity) noexcept;

constexpr u64 Clip(u64 value, u32 bits) noexcept {
    const u64 max = (1ull << bits) - 1;
    return value < max ? value : max;
}

// Bounded resources of one draw or dispatch, noted after its bindings are known. The first and the
// last command of each submission keep their own snapshot: the earliest unfinished submission is
// usually the one that stopped the GPU, not the last one that was recorded.
inline constexpr u32 MaxTickResources = 16;

enum class ResourceKind : u64 { Buffer = 1, Image = 2 };

struct ResourceUse {
    u64 kind{};      // ResourceKind
    u64 id{};        // VkBuffer handle, or the image uid
    u64 guest{};     // guest address of the first byte, 0 when unknown
    u64 address{};   // buffer device address, 0 for images and non-BDA buffers
    u64 allocation{};// buffer allocation size in bytes, 0 when unknown
    u64 offset{};    // descriptor offset, or the image view base layer
    u64 range{};     // descriptor range in bytes, or the image view layer count
    u64 extent{};    // PackResourceExtent for images
    u64 info{};      // PackResourceInfo for images
};

constexpr u64 PackResourceExtent(u32 width, u32 height, u32 depth) noexcept {
    return Clip(width, 21) | Clip(height, 21) << 21 | Clip(depth, 21) << 42;
}

// `format` and `type` are the guest/Vulkan enumerants; a nonzero `flags` bit 0 means written,
// bit 1 storage, bit 2 attachment, bit 3 sampled.
constexpr u64 PackResourceInfo(u32 format, u32 type, u32 levels, u32 layers, u32 flags) noexcept {
    return Clip(format, 16) | Clip(type, 8) << 16 | Clip(levels, 8) << 24 | Clip(layers, 16) << 32 |
           Clip(flags, 8) << 48;
}

void NoteResources(PipelineKind kind, const ResourceUse* uses, u32 count, bool barrier,
                   u64 bind_generation) noexcept;
// Metadata of the draw submission being built: who submitted it, what it waited for, and the
// result of its queue submission. Written before SetSubmittedTick.
void NoteSubmission(u32 thread, u32 wait_count, u64 first_wait_tick, s32 result) noexcept;

// Shader store state for the trace: whether it was reused, and the session's translations and
// restores from disk.
void SetCacheState(const char* state) noexcept;
void SetCacheSummary(const char* summary) noexcept;
void NoteShaderTranslated() noexcept;
void NoteShaderRestored() noexcept;
void CacheLine(char* out, size_t size) noexcept;

// Records a heap crossing its budget in either direction; true the first time that heap goes over.
bool NoteHeapBudget(u32 heap, u64 used, u64 budget) noexcept;

u32 CurrentThreadId() noexcept;
// The thread's description (host threads name themselves), or "unnamed".
void ThreadName(u32 tid, char* out, size_t size) noexcept;

void SetSubmittedTick(Timeline timeline, u64 tick) noexcept;
u64 SubmittedTick(Timeline timeline) noexcept;
void SetCompletedTick(Timeline timeline, u64 tick) noexcept;
void SetPendingWork(u64 pending_operations, u64 queued_record_chunks) noexcept;
// Recording owner thread at the last submission, how often ownership changed, and how many
// changes were takeovers by the GPU command thread with the draw pipeline idle.
void SetRecordingOwner(u32 owner, u64 changes, u64 takeovers) noexcept;
void SetLastGraphics(u64 vs, u64 gs, u64 ps) noexcept;
// Also kept in order with the submission being built, up to its newest DispatchesPerSet.
// `groups` is PackGroups(x, y, z), or PackIndirect(guest address of the arguments).
inline constexpr u32 DispatchesPerSet = 128;
void SetLastDispatch(u64 cs, u64 groups) noexcept;
// Where the command being replayed into the command buffer was recorded; null when idle.
void SetReplaySite(const char* file, u32 line) noexcept;

const char* TimelineName(Timeline timeline) noexcept;

void SetDeviceIdentity(const char* identity) noexcept;
const char* DeviceIdentity() noexcept;
// Compute subgroup width: fixed at 64 when the device can require it, otherwise the driver's choice.
void SetSubgroups(u32 default_size, u32 min_size, u32 max_size, bool requires_64) noexcept;
void SubgroupSummary(char* out, size_t size) noexcept;
void SetLayerSummary(const char* summary) noexcept;
void SetDispatchSummary(const char* summary) noexcept;
// Called once after a fatal Vulkan result, after the trace (driver fault report).
void SetFaultReporter(void (*reporter)()) noexcept;

// Records a fatal VkResult and prints the trace once.
void VulkanFailure(const char* where, s32 vk_result, u64 tick = 0,
                   Timeline timeline = Timeline::Draw) noexcept;
void Dump(const char* reason) noexcept;

// Events printed in full by Dump; older successful submits and blocking waits are summarized.
constexpr u32 FullEvents = 48;

constexpr u64 PackGroups(u32 x, u32 y, u32 z) noexcept {
    return u64(x & 0x1FFFFF) | (u64(y & 0x1FFFFF) << 21) | (u64(z & 0x1FFFFF) << 42);
}

// An indirect dispatch: its group counts live in a GPU buffer, unknown when it is recorded.
constexpr u64 IndirectGroups = 1ull << 63;
constexpr u64 IndirectAddressMask = (1ull << 48) - 1;

constexpr u64 PackIndirect(u64 guest_address) noexcept {
    return IndirectGroups | (guest_address & IndirectAddressMask);
}

// CopyLayersCoerced arguments: a[0] and a[1] are PackCopySide of the source and destination, with
// the copy kind and copied layers in a[0]'s high bits and the destination's prior layout in a[1]'s;
// a[2] and a[3] are PackCopyExtent of the source and destination.
enum class CopyKind : u64 { Image, Mip, Resolve };

constexpr u64 PackCopySide(u32 layers, u32 base, u32 levels, u32 vk_type, bool depth) noexcept {
    return Clip(layers, 16) | Clip(base, 16) << 16 | Clip(levels, 8) << 32 | Clip(vk_type, 4) << 40 |
           u64(depth) << 44;
}

constexpr u64 PackCopyHigh(u64 value) noexcept {
    return Clip(value, 12) << 52;
}

constexpr u64 PackCopyExtent(u32 width, u32 height, u32 depth, u32 format) noexcept {
    return Clip(width, 16) | Clip(height, 16) << 16 | Clip(depth, 16) << 32 | Clip(format, 16) << 48;
}

// First eight bytes of a short name, for stage and site tags in event payloads.
constexpr u64 Tag(const char* text) noexcept {
    u64 value = 0;
    for (u32 i = 0; i < 8 && text[i]; ++i) {
        value |= u64(u8(text[i])) << (i * 8);
    }
    return value;
}

} // namespace Common::GpuTrace
