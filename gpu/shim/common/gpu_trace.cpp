// aln: see gpu_trace.h.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include "aln_win_compat.h"
#include "common/gpu_trace.h"
#include "common/lane_masks.h"
#include "log_line.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace Common::GpuTrace {
namespace {

constexpr u32 Capacity = 512;
constexpr s32 DeviceLostResult = -4; // VK_ERROR_DEVICE_LOST

struct Entry {
    std::atomic<u64> seq{};
    std::atomic<u32> event{};
    std::atomic<u32> thread{};
    std::atomic<u64> time_us{};
    std::atomic<u64> args[4]{};
};

std::array<Entry, Capacity> ring;
std::atomic<u64> next_seq{1};
constexpr u32 NumTimelines = u32(Timeline::Count);
std::array<std::atomic<u64>, NumTimelines> submitted_ticks{};
std::array<std::atomic<u64>, NumTimelines> completed_ticks{};
std::array<std::atomic<u64>, NumTimelines> completed_changed_us{};
std::atomic<u32> subgroup_default{}, subgroup_min{}, subgroup_max{};
std::atomic<bool> subgroup_requires_64{};

u64 NowUs() noexcept {
    return u64(std::chrono::duration_cast<std::chrono::microseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
                   .count());
}

double AgeMs(u64 now_us, u64 then_us) noexcept {
    return now_us > then_us ? double(now_us - then_us) / 1000.0 : 0.0;
}

const char* TimelineName(u64 timeline) noexcept {
    switch (Timeline(timeline)) {
    case Timeline::Draw:
        return "draw";
    case Timeline::Present:
        return "present";
    case Timeline::Flip:
        return "flip";
    case Timeline::SparseBind:
        return "sparse bind";
    default:
        return "unknown";
    }
}
std::atomic<u64> pending_operations{}, queued_record_chunks{};
std::atomic<u32> recording_owner{};
std::atomic<u64> ownership_changes{}, ownership_takeovers{};
std::atomic<u64> last_vs{}, last_gs{}, last_ps{}, last_cs{};
std::atomic<u64> last_dispatch{};
std::atomic<const char*> replay_file{};
std::atomic<u32> replay_line{};
std::atomic<bool> dumped{};
std::atomic<void (*)()> fault_reporter{};
std::atomic<bool> fault_reported{};

char device_identity[256];
char layer_summary[1024];
char dispatch_summary[384];

constexpr u32 ComputePerSet = 256;
constexpr u32 GraphicsPerSet = 64;
constexpr u32 GraphicsPrinted = 16;
constexpr u32 DispatchesPrinted = 32;
constexpr u32 DmaPerSet = 16;
constexpr u32 KeptSets = 32;
constexpr u32 TrackedHeaps = 16;
constexpr u32 UnfinishedPrinted = 4;
constexpr u32 UnfinishedNamed = 8; // the ones between the first and the last list their shaders only this far
constexpr u32 DispatchesNamed = 8;

struct GraphicsUse {
    std::atomic<u64> vs{}, gs{}, ps{};
};

struct ComputeUse {
    std::atomic<u64> cs{};
    std::atomic<u32> revision{};
    std::atomic<u32> lane_masks{};
};

struct DispatchUse {
    std::atomic<u64> cs{}, groups{};
    std::atomic<bool> barrier{};
};

struct AtomicResourceUse {
    std::atomic<u64> kind{}, id{}, guest{}, address{}, allocation{}, offset{}, range{}, extent{},
        info{};
};

// Up to MaxTickResources descriptors of one command, copied once for the first and once for the
// last command of a submission. Only these two commands are kept, so a busy frame costs two
// bounded copies instead of one per draw.
struct ResourceSnapshot {
    std::atomic<u32> count{};
    std::atomic<u64> flags{}; ///< bit 0 barrier, bits 1.. arena generation
    std::array<AtomicResourceUse, MaxTickResources> uses{};
};

// Every distinct compute shader of a submission is kept: a hung dispatch is usually one of them.
struct ShaderSet {
    std::atomic<u64> tick{};
    std::atomic<u32> compute_count{};
    std::atomic<u32> graphics_count{};
    std::atomic<u64> dispatch_count{};
    std::array<ComputeUse, ComputePerSet> compute{};
    std::array<GraphicsUse, GraphicsPerSet> graphics{};
    std::array<DispatchUse, DispatchesPerSet> dispatches{};
    std::atomic<u32> dma_count{};
    std::array<std::atomic<u64>, DmaPerSet> dma{};
    ResourceSnapshot first_resources{};
    ResourceSnapshot last_resources{};
    std::atomic<u64> commands{};
    std::atomic<u32> submit_thread{};
    std::atomic<u32> submit_waits{};
    std::atomic<u64> submit_first_wait{};
    std::atomic<s32> submit_result{};
};

ShaderSet recording_set;
char cache_state[96];
char cache_summary[256];
std::atomic<u64> shaders_translated{}, shaders_restored{};
std::array<ShaderSet, KeptSets> submitted_sets;
// The earliest unfinished set is copied here before its ring slot is reused, so a long stall that
// records more than KeptSets submissions still names the submission that stopped the GPU.
ShaderSet preserved_set;
std::atomic<u64> preserved_tick{};
std::atomic<u32> preserved_version{};
std::atomic<u64> shader_generation{1};
std::array<std::atomic<bool>, TrackedHeaps> heap_over{};
std::array<std::atomic<bool>, TrackedHeaps> heap_reported{};

template <typename T>
void CopyRelaxed(std::atomic<T>& to, const std::atomic<T>& from) noexcept {
    to.store(from.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

void CopyResourceUse(AtomicResourceUse& to, const ResourceUse& from) noexcept {
    to.kind.store(from.kind, std::memory_order_relaxed);
    to.id.store(from.id, std::memory_order_relaxed);
    to.guest.store(from.guest, std::memory_order_relaxed);
    to.address.store(from.address, std::memory_order_relaxed);
    to.allocation.store(from.allocation, std::memory_order_relaxed);
    to.offset.store(from.offset, std::memory_order_relaxed);
    to.range.store(from.range, std::memory_order_relaxed);
    to.extent.store(from.extent, std::memory_order_relaxed);
    to.info.store(from.info, std::memory_order_relaxed);
}

void CopyShaderUses(ShaderSet& to, const ShaderSet& from) noexcept {
    const u32 compute = from.compute_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min(compute, ComputePerSet); ++i) {
        CopyRelaxed(to.compute[i].cs, from.compute[i].cs);
        CopyRelaxed(to.compute[i].revision, from.compute[i].revision);
        CopyRelaxed(to.compute[i].lane_masks, from.compute[i].lane_masks);
    }
    const u64 dispatches = from.dispatch_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min<u64>(dispatches, DispatchesPerSet); ++i) {
        CopyRelaxed(to.dispatches[i].cs, from.dispatches[i].cs);
        CopyRelaxed(to.dispatches[i].groups, from.dispatches[i].groups);
        CopyRelaxed(to.dispatches[i].barrier, from.dispatches[i].barrier);
    }
    to.compute_count.store(compute, std::memory_order_relaxed);
    to.dispatch_count.store(dispatches, std::memory_order_relaxed);
}

ResourceUse ReadResourceUse(const AtomicResourceUse& use) noexcept {
    ResourceUse out;
    out.kind = use.kind.load(std::memory_order_relaxed);
    out.id = use.id.load(std::memory_order_relaxed);
    out.guest = use.guest.load(std::memory_order_relaxed);
    out.address = use.address.load(std::memory_order_relaxed);
    out.allocation = use.allocation.load(std::memory_order_relaxed);
    out.offset = use.offset.load(std::memory_order_relaxed);
    out.range = use.range.load(std::memory_order_relaxed);
    out.extent = use.extent.load(std::memory_order_relaxed);
    out.info = use.info.load(std::memory_order_relaxed);
    return out;
}

void FillResourceSnapshot(ResourceSnapshot& snapshot, const ResourceUse* uses, u32 count,
                          bool barrier, u64 bind_generation) noexcept {
    const u32 kept = std::min(count, MaxTickResources);
    for (u32 i = 0; i < kept; ++i) {
        CopyResourceUse(snapshot.uses[i], uses[i]);
    }
    snapshot.flags.store((barrier ? 1u : 0u) | (bind_generation << 1), std::memory_order_relaxed);
    snapshot.count.store(count, std::memory_order_release);
}

void CopyResourceSnapshot(ResourceSnapshot& to, const ResourceSnapshot& from) noexcept {
    const u32 count = from.count.load(std::memory_order_acquire);
    const u32 kept = std::min(count, MaxTickResources);
    for (u32 i = 0; i < kept; ++i) {
        const ResourceUse use = ReadResourceUse(from.uses[i]);
        CopyResourceUse(to.uses[i], use);
    }
    to.flags.store(from.flags.load(std::memory_order_relaxed), std::memory_order_relaxed);
    to.count.store(count, std::memory_order_release);
}

void ClearResourceSnapshot(ResourceSnapshot& snapshot) noexcept {
    snapshot.count.store(0, std::memory_order_release);
    snapshot.flags.store(0, std::memory_order_relaxed);
}

void CopyShaderSet(ShaderSet& to, const ShaderSet& from) noexcept {
    CopyShaderUses(to, from);
    const u32 graphics = from.graphics_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min(graphics, GraphicsPerSet); ++i) {
        CopyRelaxed(to.graphics[i].vs, from.graphics[i].vs);
        CopyRelaxed(to.graphics[i].gs, from.graphics[i].gs);
        CopyRelaxed(to.graphics[i].ps, from.graphics[i].ps);
    }
    const u32 dma = from.dma_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min(dma, DmaPerSet); ++i) {
        CopyRelaxed(to.dma[i], from.dma[i]);
    }
    to.graphics_count.store(graphics, std::memory_order_relaxed);
    to.dma_count.store(dma, std::memory_order_relaxed);
    CopyResourceSnapshot(to.first_resources, from.first_resources);
    CopyResourceSnapshot(to.last_resources, from.last_resources);
    CopyRelaxed(to.commands, from.commands);
    CopyRelaxed(to.submit_thread, from.submit_thread);
    CopyRelaxed(to.submit_waits, from.submit_waits);
    CopyRelaxed(to.submit_first_wait, from.submit_first_wait);
    CopyRelaxed(to.submit_result, from.submit_result);
    to.tick.store(from.tick.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

void PreserveEarliest(const ShaderSet& set) noexcept {
    const u32 version = preserved_version.load(std::memory_order_relaxed);
    preserved_version.store(version + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    CopyShaderSet(preserved_set, set);
    preserved_tick.store(set.tick.load(std::memory_order_relaxed), std::memory_order_relaxed);
    preserved_version.store(version + 2, std::memory_order_release);
}

bool ReadPreserved(u64& tick) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const u32 before = preserved_version.load(std::memory_order_acquire);
        if (before & 1) {
            continue;
        }
        tick = preserved_tick.load(std::memory_order_relaxed);
        const u32 after = preserved_version.load(std::memory_order_acquire);
        if (before == after) {
            return tick != 0;
        }
    }
    return false;
}

void KeepRecordedShaders(u64 tick) noexcept {
    ShaderSet& set = submitted_sets[tick % KeptSets];
    const u64 old_tick = set.tick.load(std::memory_order_acquire);
    const u64 completed = completed_ticks[u32(Timeline::Draw)].load(std::memory_order_relaxed);
    u64 kept_tick = 0;
    const bool has_kept = ReadPreserved(kept_tick);
    if (old_tick != 0 && old_tick > completed &&
        (!has_kept || kept_tick <= completed || old_tick < kept_tick)) {
        PreserveEarliest(set);
    }
    set.tick.store(0, std::memory_order_relaxed);
    CopyShaderUses(set, recording_set);
    const u32 graphics = recording_set.graphics_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min(graphics, GraphicsPerSet); ++i) {
        CopyRelaxed(set.graphics[i].vs, recording_set.graphics[i].vs);
        CopyRelaxed(set.graphics[i].gs, recording_set.graphics[i].gs);
        CopyRelaxed(set.graphics[i].ps, recording_set.graphics[i].ps);
    }
    const u32 dma = recording_set.dma_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min(dma, DmaPerSet); ++i) {
        CopyRelaxed(set.dma[i], recording_set.dma[i]);
    }
    set.graphics_count.store(graphics, std::memory_order_relaxed);
    set.dma_count.store(dma, std::memory_order_relaxed);
    CopyResourceSnapshot(set.first_resources, recording_set.first_resources);
    CopyResourceSnapshot(set.last_resources, recording_set.last_resources);
    CopyRelaxed(set.commands, recording_set.commands);
    CopyRelaxed(set.submit_thread, recording_set.submit_thread);
    CopyRelaxed(set.submit_waits, recording_set.submit_waits);
    CopyRelaxed(set.submit_first_wait, recording_set.submit_first_wait);
    CopyRelaxed(set.submit_result, recording_set.submit_result);
    set.tick.store(tick, std::memory_order_release);
    recording_set.compute_count.store(0, std::memory_order_relaxed);
    recording_set.graphics_count.store(0, std::memory_order_relaxed);
    recording_set.dispatch_count.store(0, std::memory_order_relaxed);
    recording_set.dma_count.store(0, std::memory_order_relaxed);
    ClearResourceSnapshot(recording_set.first_resources);
    ClearResourceSnapshot(recording_set.last_resources);
    recording_set.commands.store(0, std::memory_order_relaxed);
    recording_set.submit_thread.store(0, std::memory_order_relaxed);
    recording_set.submit_waits.store(0, std::memory_order_relaxed);
    recording_set.submit_first_wait.store(0, std::memory_order_relaxed);
    recording_set.submit_result.store(0, std::memory_order_relaxed);
    shader_generation.fetch_add(1, std::memory_order_relaxed);
}

void PrintGroups(char* out, size_t size, u64 groups) noexcept {
    if (groups & IndirectGroups) {
        if (const u64 address = groups & IndirectAddressMask) {
            std::snprintf(out, size, "indirect@%#llx", (unsigned long long)address);
        } else {
            std::snprintf(out, size, "indirect");
        }
        return;
    }
    std::snprintf(out, size, "%llux%llux%llu", (unsigned long long)(groups & 0x1FFFFF),
                  (unsigned long long)((groups >> 21) & 0x1FFFFF),
                  (unsigned long long)((groups >> 42) & 0x1FFFFF));
}

// In the order they were recorded. Group counts of an indirect dispatch never reach the CPU.
void PrintDispatches(const ShaderSet& set, u32 limit) noexcept {
    const u64 dispatches = set.dispatch_count.load(std::memory_order_relaxed);
    if (dispatches == 0) {
        return;
    }
    const u64 shown = std::min<u64>(dispatches, std::min(limit, DispatchesPerSet));
    const u64 first = dispatches - shown;
    aln_log_linef(stderr, "GPU trace:   dispatches %llu..%llu of %llu (oldest first):",
                  (unsigned long long)first + 1, (unsigned long long)dispatches,
                  (unsigned long long)dispatches);
    u32 indirect = 0, barriers = 0;
    for (u64 i = first; i < dispatches; i += 4) {
        char line[256];
        int used = std::snprintf(line, sizeof(line), "GPU trace:    ");
        for (u64 j = i; j < std::min(i + 4, dispatches); ++j) {
            const DispatchUse& use = set.dispatches[j % DispatchesPerSet];
            const u64 packed = use.groups.load(std::memory_order_relaxed);
            const bool barrier = use.barrier.load(std::memory_order_relaxed);
            char groups[48];
            PrintGroups(groups, sizeof(groups), packed);
            used += std::snprintf(line + used, sizeof(line) - size_t(used), " cs %#010llx %s%s",
                                  (unsigned long long)use.cs.load(std::memory_order_relaxed), groups,
                                  barrier ? " *" : "");
            indirect += (packed & IndirectGroups) ? 1 : 0;
            barriers += barrier ? 1 : 0;
        }
        aln_log_line(stderr, line);
    }
    if (indirect || barriers || first) {
        aln_log_linef(stderr,
                      "GPU trace:   of these %llu: %u indirect (group counts unknown to the CPU), %u after a "
                      "barrier (*); %llu older omitted",
                      (unsigned long long)shown, indirect, barriers, (unsigned long long)first);
    }
}

// Only the shaders some lanes of which got a mask without the other subgroups: a suspect needs no log of its own.
void PrintIncompleteMasks(const ShaderSet& set) noexcept {
    const u32 kept = std::min(set.compute_count.load(std::memory_order_relaxed), ComputePerSet);
    for (u32 i = 0; i < kept; ++i) {
        const auto masks = LaneMasks(set.compute[i].lane_masks.load(std::memory_order_relaxed));
        if (LaneMasksIncomplete(masks)) {
            aln_log_linef(stderr, "GPU trace:   cs %#010llx: 64-lane masks %s",
                          (unsigned long long)set.compute[i].cs.load(std::memory_order_relaxed),
                          LaneMasksText(masks));
        }
    }
}

void PrintShaderSet(const ShaderSet& set, u32 dispatch_limit = DispatchesPrinted) noexcept {
    const u32 compute = set.compute_count.load(std::memory_order_relaxed);
    const u32 compute_kept = std::min(compute, ComputePerSet);
    for (u32 i = 0; i < compute_kept; i += 8) {
        char line[288];
        int used = std::snprintf(line, sizeof(line), "GPU trace:   cs");
        for (u32 j = i; j < std::min(i + 8, compute_kept); ++j) {
            used += std::snprintf(line + used, sizeof(line) - size_t(used), " %#010llx",
                                  (unsigned long long)set.compute[j].cs.load(std::memory_order_relaxed));
            if (const u32 revision = set.compute[j].revision.load(std::memory_order_relaxed)) {
                used += std::snprintf(line + used, sizeof(line) - size_t(used), "_r%u", revision);
            }
        }
        aln_log_line(stderr, line);
    }
    if (compute > compute_kept) {
        aln_log_linef(stderr, "GPU trace:   and %u more compute pipelines", compute - compute_kept);
    }
    PrintIncompleteMasks(set);
    const u32 graphics = set.graphics_count.load(std::memory_order_relaxed);
    const u32 graphics_shown = std::min(graphics, GraphicsPrinted);
    for (u32 i = 0; i < graphics_shown; ++i) {
        const GraphicsUse& use = set.graphics[i];
        aln_log_linef(stderr, "GPU trace:   vs %#010llx gs %#010llx ps %#010llx",
                      (unsigned long long)use.vs.load(std::memory_order_relaxed),
                      (unsigned long long)use.gs.load(std::memory_order_relaxed),
                      (unsigned long long)use.ps.load(std::memory_order_relaxed));
    }
    if (graphics > graphics_shown) {
        aln_log_linef(stderr, "GPU trace:   and %u more graphics pipelines", graphics - graphics_shown);
    }
    const u32 dma = set.dma_count.load(std::memory_order_relaxed);
    if (dma) {
        char line[256];
        int used = std::snprintf(line, sizeof(line), "GPU trace:   raw device-address reads in");
        for (u32 i = 0; i < std::min(dma, DmaPerSet); ++i) {
            used += std::snprintf(line + used, sizeof(line) - size_t(used), " %#010llx",
                                  (unsigned long long)set.dma[i].load(std::memory_order_relaxed));
        }
        if (dma > DmaPerSet) {
            std::snprintf(line + used, sizeof(line) - size_t(used), " and %u more", dma - DmaPerSet);
        }
        aln_log_line(stderr, line);
    }
    PrintDispatches(set, dispatch_limit);
}

u32 PipelineCount(const ShaderSet& set) noexcept {
    return set.compute_count.load(std::memory_order_relaxed) +
           set.graphics_count.load(std::memory_order_relaxed);
}

const char* AccessName(u64 flags) noexcept {
    if (flags & 1) {
        return "write";
    }
    return (flags & 2) ? "storage" : "read";
}

// The earliest unfinished submission keeps every stored graphics hash, not only the first sixteen
// full pipeline rows: the shader that faulted can be one of the hidden ones.
void PrintRemainingGraphics(const ShaderSet& set, u32 first) noexcept {
    const u32 graphics = std::min(set.graphics_count.load(std::memory_order_relaxed), GraphicsPerSet);
    for (u32 i = first; i < graphics; i += 4) {
        char line[256];
        int used = std::snprintf(line, sizeof(line), "GPU trace:   vs");
        for (u32 j = i; j < std::min(i + 4, graphics); ++j) {
            used += std::snprintf(line + used, sizeof(line) - size_t(used), " %#010llx/%#010llx",
                                  (unsigned long long)set.graphics[j].vs.load(std::memory_order_relaxed),
                                  (unsigned long long)set.graphics[j].ps.load(std::memory_order_relaxed));
        }
        aln_log_line(stderr, line);
    }
}

void PrintResources(const ShaderSet& set, const char* which) noexcept {
    const ResourceSnapshot* snapshots[] = {&set.first_resources, &set.last_resources};
    const char* labels[] = {"first", "last"};
    for (u32 s = 0; s < 2; ++s) {
        const ResourceSnapshot& snapshot = *snapshots[s];
        const u32 count = snapshot.count.load(std::memory_order_acquire);
        if (count == 0) {
            continue;
        }
        const u64 flags = snapshot.flags.load(std::memory_order_relaxed);
        aln_log_linef(stderr,
                      "GPU trace:   %s %s: %u resource(s), barrier %u, arena generation %llu",
                      which, labels[s], count, unsigned(flags & 1),
                      (unsigned long long)(flags >> 1));
        const u32 kept = std::min(count, MaxTickResources);
        for (u32 i = 0; i < kept; ++i) {
            const ResourceUse use = ReadResourceUse(snapshot.uses[i]);
            const u32 access = u32(use.info >> 48) & 0xFF;
            if (ResourceKind(use.kind) == ResourceKind::Buffer) {
                aln_log_linef(stderr,
                              "GPU trace:     buf vk %#llx bda %#llx alloc %#llx guest %#llx "
                              "range %#llx+%#llx %s",
                              (unsigned long long)use.id, (unsigned long long)use.address,
                              (unsigned long long)use.allocation, (unsigned long long)use.guest,
                              (unsigned long long)use.offset, (unsigned long long)use.range,
                              AccessName(access));
            } else {
                aln_log_linef(stderr,
                              "GPU trace:     img %#llx guest %#llx %ux%ux%u fmt %u type %u levels "
                              "%u layers %u %s",
                              (unsigned long long)use.id, (unsigned long long)use.guest,
                              unsigned(use.extent & 0x1FFFFF), unsigned((use.extent >> 21) & 0x1FFFFF),
                              unsigned((use.extent >> 42) & 0x1FFFFF), unsigned(use.info & 0xFFFF),
                              unsigned((use.info >> 16) & 0xFF), unsigned((use.info >> 24) & 0xFF),
                              unsigned((use.info >> 32) & 0xFFFF), AccessName(access));
            }
        }
        if (count > kept) {
            aln_log_linef(stderr, "GPU trace:     and %u more resources", count - kept);
        }
    }
}

void PrintUnfinishedShaders(u64 submitted, u64 completed) noexcept {
    std::array<u64, KeptSets + 1> ticks{};
    std::array<const ShaderSet*, KeptSets + 1> sets{};
    u32 found = 0;
    for (const ShaderSet& set : submitted_sets) {
        const u64 tick = set.tick.load(std::memory_order_acquire);
        if (tick > completed && tick <= submitted) {
            ticks[found] = tick;
            sets[found] = &set;
            ++found;
        }
    }
    u64 preserved = 0;
    if (ReadPreserved(preserved) && preserved > completed && preserved <= submitted) {
        bool known = false;
        for (u32 i = 0; i < found && !known; ++i) {
            known = ticks[i] == preserved;
        }
        if (!known && found < ticks.size()) {
            ticks[found] = preserved;
            sets[found] = &preserved_set;
            ++found;
        }
    }
    for (u32 i = 1; i < found; ++i) {
        const u64 tick = ticks[i];
        const ShaderSet* set = sets[i];
        u32 j = i;
        while (j > 0 && ticks[j - 1] > tick) {
            ticks[j] = ticks[j - 1];
            sets[j] = sets[j - 1];
            --j;
        }
        ticks[j] = tick;
        sets[j] = set;
    }
    if (found != 0) {
        const u64 outstanding = submitted > completed ? submitted - completed : 0;
        aln_log_linef(stderr,
                      "GPU trace: %llu draw tick(s) beyond the last observed completion %llu, %u kept; "
                      "the earliest is kept in full",
                      (unsigned long long)outstanding, (unsigned long long)completed, found);
    }
    for (u32 i = 0; i < found; ++i) {
        const ShaderSet& set = *sets[i];
        const u64 tick = ticks[i];
        aln_log_linef(stderr,
                      "GPU trace: tick %llu was not completed; it recorded %u pipelines (%u compute, %u "
                      "graphics), %llu dispatches",
                      (unsigned long long)tick, PipelineCount(set),
                      set.compute_count.load(std::memory_order_relaxed),
                      set.graphics_count.load(std::memory_order_relaxed),
                      (unsigned long long)set.dispatch_count.load(std::memory_order_relaxed));
        const bool detailed = found <= UnfinishedPrinted || i == 0 || i + 1 == found;
        if (detailed) {
            PrintShaderSet(set, i == 0 ? DispatchesPerSet : DispatchesPrinted);
            if (i == 0 && found > 1) {
                PrintRemainingGraphics(set, GraphicsPrinted);
            }
            PrintResources(set, "tick");
            aln_log_linef(stderr,
                          "GPU trace:   submitted by thread %u with %u waits (first %llu), result %d, "
                          "%llu command(s)",
                          set.submit_thread.load(std::memory_order_relaxed),
                          set.submit_waits.load(std::memory_order_relaxed),
                          (unsigned long long)set.submit_first_wait.load(std::memory_order_relaxed),
                          int(set.submit_result.load(std::memory_order_relaxed)),
                          (unsigned long long)set.commands.load(std::memory_order_relaxed));
        } else if (i < UnfinishedNamed) {
            PrintShaderSet(set, DispatchesNamed);
        }
    }
    if (found > UnfinishedPrinted) {
        const u32 unnamed = found > UnfinishedNamed + 1 ? found - UnfinishedNamed - 1 : 0;
        aln_log_linef(stderr, "GPU trace: %u unfinished draw ticks in total, %u without their shaders listed", found,
                      unnamed);
    }
    aln_log_linef(stderr, "GPU trace: %u pipelines recorded since the last submission",
                  PipelineCount(recording_set));
    PrintShaderSet(recording_set);
    PrintResources(recording_set, "recording");
}

u32 ThreadId() noexcept {
    static thread_local const u32 tid = static_cast<u32>(gettid());
    return tid;
}

void PrintThreadNames(u64 first, u64 last) noexcept {
    constexpr u32 MaxThreads = 16;
    u32 seen[MaxThreads];
    u32 count = 0;
    for (u64 seq = first; seq <= last && count < MaxThreads; ++seq) {
        const u32 tid = ring[seq % Capacity].thread.load(std::memory_order_relaxed);
        bool known = tid == 0;
        for (u32 i = 0; i < count && !known; ++i) {
            known = seen[i] == tid;
        }
        if (!known) {
            seen[count++] = tid;
        }
    }
    for (u32 i = 0; i < count; ++i) {
        char name[64];
        ThreadName(seen[i], name, sizeof(name));
        aln_log_linef(stderr, "GPU trace: thread %u is %s", seen[i], name);
    }
}

void CopyBounded(char* dst, size_t size, const char* src) noexcept {
    std::strncpy(dst, src ? src : "", size - 1);
    dst[size - 1] = '\0';
}

void PrintTag(char* out, u64 tag) noexcept {
    std::memcpy(out, &tag, 8);
    out[8] = '\0';
}

const char* CopyKindName(u64 kind) noexcept {
    switch (CopyKind(kind)) {
    case CopyKind::Image:
        return "image copy";
    case CopyKind::Mip:
        return "mip copy";
    case CopyKind::Resolve:
        return "resolve";
    }
    return "unknown copy";
}

// VkImageLayout values 0 to 8.
const char* LayoutName(u64 layout) noexcept {
    constexpr const char* names[] = {
        "Undefined",           "General",          "ColorAttachment",
        "DepthStencil",        "DepthStencilRead", "ShaderRead",
        "TransferSrc",         "TransferDst",      "Preinitialized",
    };
    return layout < std::size(names) ? names[layout] : "another layout";
}

void PrintCopySide(char* out, size_t size, u64 side, u64 extent) noexcept {
    constexpr const char* types[] = {"1D", "2D", "3D"};
    const u64 type = side >> 40 & 0xF;
    std::snprintf(out, size, "%s %s %llu layers from %llu, %llu levels, %llux%llux%llu, format %llu",
                  type < std::size(types) ? types[type] : "?", side >> 44 & 1 ? "depth" : "color",
                  (unsigned long long)(side & 0xFFFF), (unsigned long long)(side >> 16 & 0xFFFF),
                  (unsigned long long)(side >> 32 & 0xFF), (unsigned long long)(extent & 0xFFFF),
                  (unsigned long long)(extent >> 16 & 0xFFFF),
                  (unsigned long long)(extent >> 32 & 0xFFFF), (unsigned long long)(extent >> 48));
}

void PrintEntry(u64 seq, const char* when, Event event, u32 thread, const u64 (&a)[4]) noexcept {
    char tag[9];
    switch (event) {
    case Event::Submit:
        aln_log_linef(stderr,
                      "  #%llu%s tid %u %s submit tick %llu, %llu waits (first %llu), result %lld",
                      (unsigned long long)seq, when, thread, TimelineName(a[3] >> 32), (unsigned long long)a[0],
                      (unsigned long long)a[1], (unsigned long long)a[2], (long long)(s32)a[3]);
        break;
    case Event::SparseBind:
        aln_log_linef(stderr, "  #%llu%s tid %u sparse bind memory tick %llu, %llu buffers, result %lld",
                      (unsigned long long)seq, when, thread, (unsigned long long)a[0],
                      (unsigned long long)a[1], (long long)(s32)a[2]);
        break;
    case Event::BlockingWait:
        aln_log_linef(stderr, "  #%llu%s tid %u blocking wait for %s tick %llu (completed %llu)",
                      (unsigned long long)seq, when, thread, TimelineName(a[2]), (unsigned long long)a[0],
                      (unsigned long long)a[1]);
        break;
    case Event::ShaderCompile:
        PrintTag(tag, a[1]);
        aln_log_linef(stderr, "  #%llu%s tid %u compile %s shader %#018llx, permutation %#llx",
                      (unsigned long long)seq, when, thread, tag, (unsigned long long)a[0],
                      (unsigned long long)a[2]);
        break;
    case Event::PipelineFirstUse: {
        const char* what = "first use of";
        if (a[0] == u64(PipelineKind::Compute)) {
            char groups[48];
            PrintGroups(groups, sizeof(groups), a[2]);
            aln_log_linef(stderr, "  #%llu%s tid %u %s compute pipeline cs %#010llx, groups %s",
                          (unsigned long long)seq, when, thread, what, (unsigned long long)a[1], groups);
        } else {
            aln_log_linef(stderr,
                          "  #%llu%s tid %u %s graphics pipeline vs %#010llx gs %#010llx ps %#010llx",
                          (unsigned long long)seq, when, thread, what, (unsigned long long)a[1],
                          (unsigned long long)a[2], (unsigned long long)a[3]);
        }
        break;
    }
    case Event::ArenaCreated:
        aln_log_linef(stderr,
                      "  #%llu%s tid %u buffer arena at %#llx, %llu bytes, aliasing %llu resident ranges",
                      (unsigned long long)seq, when, thread, (unsigned long long)a[0],
                      (unsigned long long)a[1], (unsigned long long)a[2]);
        break;
    case Event::CopyLayersCoerced: {
        char source[112], destination[112];
        PrintCopySide(source, sizeof(source), a[0], a[2]);
        PrintCopySide(destination, sizeof(destination), a[1], a[3]);
        aln_log_linef(stderr,
                      "  #%llu%s tid %u image copy layers coerced (%s): source %s; destination %s, "
                      "was %s; %llu layers copied",
                      (unsigned long long)seq, when, thread, CopyKindName(a[0] >> 48 & 0xF), source,
                      destination, LayoutName(a[1] >> 52), (unsigned long long)(a[0] >> 52));
        break;
    }
    case Event::GeometryOutputClamp:
        aln_log_linef(stderr,
                      "  #%llu%s tid %u gs %#010llx output vertices %llu -> %llu (%llu components each)",
                      (unsigned long long)seq, when, thread, (unsigned long long)a[0],
                      (unsigned long long)a[1], (unsigned long long)a[2], (unsigned long long)a[3]);
        break;
    case Event::RenderingMismatch:
        aln_log_linef(stderr, "  #%llu%s tid %u unpaired dynamic rendering (kind %llu), corrected",
                      (unsigned long long)seq, when, thread, (unsigned long long)a[0]);
        break;
    case Event::NonUniformSubgroupOp:
        PrintTag(tag, a[1]);
        aln_log_linef(stderr, "  #%llu%s tid %u shader %#018llx: %s %s, %llu threads on %llu-lane subgroups",
                      (unsigned long long)seq, when, thread, (unsigned long long)a[0], tag,
                      LaneMasksText(LaneMasks(a[2])), (unsigned long long)(a[3] & 0xFFFFFFFF),
                      (unsigned long long)(a[3] >> 32));
        break;
    case Event::AllocationFallback:
        if (a[2] == u64(Fallback::BufferOverBudget)) {
            PrintTag(tag, a[1]);
            aln_log_linef(stderr, "  #%llu%s tid %u %s buffer of %llu MiB allocated over the memory budget",
                          (unsigned long long)seq, when, thread, tag, (unsigned long long)(a[0] >> 20));
            break;
        }
        if (a[2] == u64(Fallback::SparseBackingRecovered)) {
            aln_log_linef(stderr,
                          "  #%llu%s tid %u buffer arena backing of %llu KiB placed after device memory "
                          "was full: %llu piece(s), memory type %llu%s",
                          (unsigned long long)seq, when, thread, (unsigned long long)(a[0] >> 10),
                          (unsigned long long)(a[3] & 0xFFFFFFFF), (unsigned long long)a[1],
                          (a[3] >> 32) ? ", after waiting for the GPU" : "");
            break;
        }
        if (a[2] == u64(Fallback::SparseBackingInSystemMemory)) {
            aln_log_linef(stderr, "  #%llu%s tid %u buffer arena backing of %llu KiB in memory type %llu",
                          (unsigned long long)seq, when, thread, (unsigned long long)(a[0] >> 10),
                          (unsigned long long)a[1]);
            break;
        }
        aln_log_linef(stderr, "  #%llu%s tid %u image %llux%llu allocated %s", (unsigned long long)seq,
                      when, thread, (unsigned long long)a[0], (unsigned long long)a[1],
                      a[2] == u64(Fallback::ImageOverBudget) ? "over the memory budget"
                                                            : "in system memory");
        break;
    case Event::HeapBudget:
        aln_log_linef(stderr, "  #%llu%s tid %u heap %llu %s: %llu MiB used of %llu MiB budget",
                      (unsigned long long)seq, when, thread, (unsigned long long)a[0],
                      a[3] ? "went over its budget" : "is back within its budget",
                      (unsigned long long)(a[1] >> 20), (unsigned long long)(a[2] >> 20));
        break;
    case Event::ForeignRecording:
        aln_log_linef(stderr, "  #%llu%s tid %u recorded while thread %llu owns recording, at %s:%llu",
                      (unsigned long long)seq, when, thread, (unsigned long long)a[1],
                      a[2] ? reinterpret_cast<const char*>(a[2]) : "?", (unsigned long long)a[3]);
        break;
    case Event::VulkanFailure:
        PrintTag(tag, a[0]);
        aln_log_linef(stderr, "  #%llu%s tid %u %s at %s, result %lld, %s tick %llu",
                      (unsigned long long)seq, when, thread,
                      s32(a[1]) == DeviceLostResult ? "DEVICE LOST" : "Vulkan failure", tag,
                      (long long)(s32)a[1], TimelineName(a[3]), (unsigned long long)a[2]);
        break;
    }
}

struct Snapshot {
    u64 seq;
    Event event;
    u32 thread;
    u64 time_us;
    u64 args[4];
};

std::array<Snapshot, Capacity> snapshot;

bool IsSummarized(const Snapshot& entry) noexcept {
    return (entry.event == Event::Submit && s32(entry.args[3]) == 0) ||
           entry.event == Event::BlockingWait;
}

u64 EventTimeline(const Snapshot& entry) noexcept {
    return entry.event == Event::Submit ? entry.args[3] >> 32 : entry.args[2];
}

void PrintOlderSummary(u32 older) noexcept {
    struct Group {
        u32 thread;
        Event event;
        u64 timeline, count, first_tick, last_tick;
    };
    constexpr u32 MaxGroups = 16;
    std::array<Group, MaxGroups> groups{};
    u32 used = 0;
    u64 folded = 0;
    for (u32 i = 0; i < older; ++i) {
        const Snapshot& entry = snapshot[i];
        if (!IsSummarized(entry)) {
            continue;
        }
        const u64 timeline = EventTimeline(entry);
        Group* group = nullptr;
        for (u32 g = 0; g < used && !group; ++g) {
            if (groups[g].thread == entry.thread && groups[g].event == entry.event &&
                groups[g].timeline == timeline) {
                group = &groups[g];
            }
        }
        if (!group && used < MaxGroups) {
            group = &groups[used++];
            *group = {entry.thread, entry.event, timeline, 0, entry.args[0], entry.args[0]};
        }
        if (!group) {
            ++folded;
            continue;
        }
        ++group->count;
        group->first_tick = std::min(group->first_tick, entry.args[0]);
        group->last_tick = std::max(group->last_tick, entry.args[0]);
    }
    for (u32 g = 0; g < used; ++g) {
        const Group& group = groups[g];
        aln_log_linef(stderr, "GPU trace:   tid %u %s x%llu, %s ticks %llu..%llu", group.thread,
                      group.event == Event::Submit ? "submit" : "blocking wait",
                      (unsigned long long)group.count, TimelineName(group.timeline),
                      (unsigned long long)group.first_tick, (unsigned long long)group.last_tick);
    }
    if (folded) {
        aln_log_linef(stderr, "GPU trace:   and %llu more submits and waits", (unsigned long long)folded);
    }
}

// A blocking wait ends at its thread's next event: a failure, a return, or none yet at the trace.
void PrintWaitDurations(u32 count, u64 now_us) noexcept {
    double longest_ms = -1.0, failed_ms = 0.0, pending_ms = 0.0;
    const Snapshot* longest = nullptr;
    const Snapshot* failed = nullptr;
    const Snapshot* pending = nullptr;
    u32 waits = 0;
    for (u32 i = 0; i < count; ++i) {
        const Snapshot& wait = snapshot[i];
        if (wait.event != Event::BlockingWait) {
            continue;
        }
        ++waits;
        const Snapshot* end = nullptr;
        for (u32 j = i + 1; j < count && !end; ++j) {
            if (snapshot[j].thread == wait.thread) {
                end = &snapshot[j];
            }
        }
        if (!end) {
            pending = &wait;
            pending_ms = AgeMs(now_us, wait.time_us);
        } else if (end->event == Event::VulkanFailure) {
            failed = &wait;
            failed_ms = AgeMs(end->time_us, wait.time_us);
        } else if (const double ms = AgeMs(end->time_us, wait.time_us); ms > longest_ms) {
            longest_ms = ms;
            longest = &wait;
        }
    }
    if (waits == 0) {
        return;
    }
    char text[384];
    int used = std::snprintf(text, sizeof(text), "GPU trace: %u blocking waits", waits);
    const auto append = [&](const char* what, const Snapshot* wait, double ms) {
        if (wait && used > 0 && size_t(used) < sizeof(text)) {
            used += std::snprintf(text + used, sizeof(text) - size_t(used), "; %s tick %llu %s %.1f ms (tid %u)",
                                  TimelineName(wait->args[2]), (unsigned long long)wait->args[0], what, ms,
                                  wait->thread);
        }
    };
    append("was the longest that returned,", longest, longest_ms);
    append("waited until the Vulkan failure,", failed, failed_ms);
    append("was still waiting when the trace started, for", pending, pending_ms);
    aln_log_line(stderr, text);
}

void PrintEvents(u64 first, u64 last, u64 now_us) noexcept {
    u32 count = 0;
    for (u64 seq = first; seq <= last; ++seq) {
        const Entry& entry = ring[seq % Capacity];
        if (entry.seq.load(std::memory_order_acquire) != seq) {
            continue;
        }
        Snapshot& out = snapshot[count++];
        out.seq = seq;
        out.event = Event(entry.event.load(std::memory_order_relaxed));
        out.thread = entry.thread.load(std::memory_order_relaxed);
        out.time_us = entry.time_us.load(std::memory_order_relaxed);
        for (u32 i = 0; i < 4; ++i) {
            out.args[i] = entry.args[i].load(std::memory_order_relaxed);
        }
    }
    const u32 older = count > FullEvents ? count - FullEvents : 0;
    u32 summarized = 0;
    for (u32 i = 0; i < older; ++i) {
        summarized += IsSummarized(snapshot[i]) ? 1 : 0;
    }
    if (summarized) {
        aln_log_linef(stderr,
                      "GPU trace: events %llu..%llu (oldest first), %u older submits and waits summarized",
                      (unsigned long long)first, (unsigned long long)last, summarized);
        PrintOlderSummary(older);
    } else {
        aln_log_linef(stderr, "GPU trace: events %llu..%llu (oldest first)", (unsigned long long)first,
                      (unsigned long long)last);
    }
    PrintWaitDurations(count, now_us);
    for (u32 i = 0; i < count; ++i) {
        const Snapshot& entry = snapshot[i];
        if (i < older && IsSummarized(entry)) {
            continue;
        }
        char when[32];
        std::snprintf(when, sizeof(when), " -%.1f ms", AgeMs(now_us, entry.time_us));
        PrintEntry(entry.seq, when, entry.event, entry.thread, entry.args);
    }
}

} // namespace

void Record(Event event, u64 a, u64 b, u64 c, u64 d) noexcept {
    const u64 seq = next_seq.fetch_add(1, std::memory_order_relaxed);
    Entry& entry = ring[seq % Capacity];
    entry.seq.store(0, std::memory_order_relaxed);
    entry.event.store(u32(event), std::memory_order_relaxed);
    entry.thread.store(ThreadId(), std::memory_order_relaxed);
    entry.time_us.store(NowUs(), std::memory_order_relaxed);
    entry.args[0].store(a, std::memory_order_relaxed);
    entry.args[1].store(b, std::memory_order_relaxed);
    entry.args[2].store(c, std::memory_order_relaxed);
    entry.args[3].store(d, std::memory_order_relaxed);
    entry.seq.store(seq, std::memory_order_release);
}

u64 ShaderGeneration() noexcept {
    return shader_generation.load(std::memory_order_relaxed);
}

void NoteShaders(PipelineKind kind, u64 first, u64 second, u64 third) noexcept {
    if (kind == PipelineKind::Compute) {
        const u32 index = recording_set.compute_count.fetch_add(1, std::memory_order_relaxed);
        if (index < ComputePerSet) {
            recording_set.compute[index].cs.store(first, std::memory_order_relaxed);
            recording_set.compute[index].revision.store(u32(second), std::memory_order_relaxed);
            recording_set.compute[index].lane_masks.store(u32(third), std::memory_order_relaxed);
        }
        return;
    }
    const u32 index = recording_set.graphics_count.fetch_add(1, std::memory_order_relaxed);
    if (index >= GraphicsPerSet) {
        return;
    }
    GraphicsUse& use = recording_set.graphics[index];
    use.vs.store(first, std::memory_order_relaxed);
    use.gs.store(second, std::memory_order_relaxed);
    use.ps.store(third, std::memory_order_relaxed);
}

void NoteDmaShader(u64 hash) noexcept {
    const u32 index = recording_set.dma_count.fetch_add(1, std::memory_order_relaxed);
    if (index < DmaPerSet) {
        recording_set.dma[index].store(hash, std::memory_order_relaxed);
    }
}

void NoteResources(PipelineKind kind, const ResourceUse* uses, u32 count, bool barrier,
                   u64 bind_generation) noexcept {
    recording_set.commands.fetch_add(1, std::memory_order_relaxed);
    const u64 dispatches = recording_set.dispatch_count.load(std::memory_order_relaxed);
    if (kind == PipelineKind::Compute && barrier && dispatches != 0) {
        recording_set.dispatches[(dispatches - 1) % DispatchesPerSet].barrier.store(
            true, std::memory_order_relaxed);
    }
    FillResourceSnapshot(recording_set.last_resources, uses, count, barrier, bind_generation);
    if (recording_set.first_resources.count.load(std::memory_order_relaxed) == 0 && count != 0) {
        FillResourceSnapshot(recording_set.first_resources, uses, count, barrier, bind_generation);
    }
}

void NoteSubmission(u32 thread, u32 wait_count, u64 first_wait_tick, s32 result) noexcept {
    recording_set.submit_thread.store(thread, std::memory_order_relaxed);
    recording_set.submit_waits.store(wait_count, std::memory_order_relaxed);
    recording_set.submit_first_wait.store(first_wait_tick, std::memory_order_relaxed);
    recording_set.submit_result.store(result, std::memory_order_relaxed);
}

u32 UnfinishedDmaShaders(u64* out, u32 capacity) noexcept {
    const u64 submitted = submitted_ticks[u32(Timeline::Draw)].load(std::memory_order_relaxed);
    const u64 completed = completed_ticks[u32(Timeline::Draw)].load(std::memory_order_relaxed);
    u32 found = 0;
    const auto add = [&](const ShaderSet& set) {
        const u32 count = std::min(set.dma_count.load(std::memory_order_relaxed), DmaPerSet);
        for (u32 i = 0; i < count && found < capacity; ++i) {
            const u64 hash = set.dma[i].load(std::memory_order_relaxed);
            if (std::find(out, out + found, hash) == out + found) {
                out[found++] = hash;
            }
        }
    };
    for (const ShaderSet& set : submitted_sets) {
        const u64 tick = set.tick.load(std::memory_order_acquire);
        if (tick > completed && tick <= submitted) {
            add(set);
        }
    }
    u64 preserved = 0;
    if (ReadPreserved(preserved) && preserved > completed && preserved <= submitted) {
        add(preserved_set);
    }
    add(recording_set);
    return found;
}

void SetCacheState(const char* state) noexcept {
    CopyBounded(cache_state, sizeof(cache_state), state);
}

void SetCacheSummary(const char* summary) noexcept {
    CopyBounded(cache_summary, sizeof(cache_summary), summary);
}

void NoteShaderTranslated() noexcept {
    shaders_translated.fetch_add(1, std::memory_order_relaxed);
}

void NoteShaderRestored() noexcept {
    shaders_restored.fetch_add(1, std::memory_order_relaxed);
}

void CacheLine(char* out, size_t size) noexcept {
    std::snprintf(out, size, "shader cache %s; %llu shaders translated this session, %llu restored from disk%s%s",
                  cache_state[0] ? cache_state : "state unknown",
                  (unsigned long long)shaders_translated.load(std::memory_order_relaxed),
                  (unsigned long long)shaders_restored.load(std::memory_order_relaxed),
                  cache_summary[0] ? "; " : "", cache_summary);
}

bool NoteHeapBudget(u32 heap, u64 used, u64 budget) noexcept {
    if (heap >= TrackedHeaps || budget == 0) {
        return false;
    }
    // Back within budget only below 90%, so a heap hovering at its budget does not flood the ring.
    const bool was_over = heap_over[heap].load(std::memory_order_relaxed);
    const bool over = was_over ? used > budget - budget / 10 : used > budget;
    if (over == was_over) {
        return false;
    }
    heap_over[heap].store(over, std::memory_order_relaxed);
    Record(Event::HeapBudget, heap, used, budget, over);
    return over && !heap_reported[heap].exchange(true, std::memory_order_relaxed);
}

u32 CurrentThreadId() noexcept {
    return ThreadId();
}

void ThreadName(u32 tid, char* out, size_t size) noexcept {
    CopyBounded(out, size, "unnamed");
#ifdef _WIN32
    using GetThreadDescriptionFn = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    static const auto get_description = reinterpret_cast<GetThreadDescriptionFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription")));
    if (!get_description || tid == 0) {
        return;
    }
    HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
    if (!thread) {
        return;
    }
    PWSTR description = nullptr;
    if (SUCCEEDED(get_description(thread, &description)) && description) {
        if (description[0] &&
            WideCharToMultiByte(CP_UTF8, 0, description, -1, out, int(size), nullptr, nullptr) == 0) {
            CopyBounded(out, size, "unnamed");
        }
        LocalFree(description);
    }
    CloseHandle(thread);
#else
    char path[48];
    std::snprintf(path, sizeof(path), "/proc/self/task/%u/comm", tid);
    const int file = ::open(path, O_RDONLY | O_CLOEXEC);
    if (file < 0) {
        return;
    }
    char name[32];
    const ssize_t length = ::read(file, name, sizeof(name));
    ::close(file);
    if (length > 1) {
        name[length - 1] = '\0'; // over the newline
        CopyBounded(out, size, name);
    }
#endif
}

void SetSubmittedTick(Timeline timeline, u64 tick) noexcept {
    if (timeline == Timeline::Draw) {
        KeepRecordedShaders(tick);
    }
    submitted_ticks[u32(timeline)].store(tick, std::memory_order_relaxed);
}

u64 SubmittedTick(Timeline timeline) noexcept {
    return submitted_ticks[u32(timeline)].load(std::memory_order_relaxed);
}

void SetCompletedTick(Timeline timeline, u64 tick) noexcept {
    if (completed_ticks[u32(timeline)].exchange(tick, std::memory_order_relaxed) != tick) {
        completed_changed_us[u32(timeline)].store(NowUs(), std::memory_order_relaxed);
    }
}

void SetPendingWork(u64 operations, u64 record_chunks) noexcept {
    pending_operations.store(operations, std::memory_order_relaxed);
    queued_record_chunks.store(record_chunks, std::memory_order_relaxed);
}

void SetRecordingOwner(u32 owner, u64 changes, u64 takeovers) noexcept {
    recording_owner.store(owner, std::memory_order_relaxed);
    ownership_changes.store(changes, std::memory_order_relaxed);
    ownership_takeovers.store(takeovers, std::memory_order_relaxed);
}

void SetLastGraphics(u64 vs, u64 gs, u64 ps) noexcept {
    last_vs.store(vs, std::memory_order_relaxed);
    last_gs.store(gs, std::memory_order_relaxed);
    last_ps.store(ps, std::memory_order_relaxed);
}

void SetLastDispatch(u64 cs, u64 groups) noexcept {
    last_cs.store(cs, std::memory_order_relaxed);
    last_dispatch.store(groups, std::memory_order_relaxed);
    const u64 index = recording_set.dispatch_count.fetch_add(1, std::memory_order_relaxed);
    DispatchUse& use = recording_set.dispatches[index % DispatchesPerSet];
    use.cs.store(cs, std::memory_order_relaxed);
    use.groups.store(groups, std::memory_order_relaxed);
    use.barrier.store(false, std::memory_order_relaxed);
}

void SetDispatchSummary(const char* summary) noexcept {
    CopyBounded(dispatch_summary, sizeof(dispatch_summary), summary);
}

void SetReplaySite(const char* file, u32 line) noexcept {
    replay_line.store(line, std::memory_order_relaxed);
    replay_file.store(file, std::memory_order_relaxed);
}

const char* TimelineName(Timeline timeline) noexcept {
    return TimelineName(u64(timeline));
}

void SetDeviceIdentity(const char* identity) noexcept {
    CopyBounded(device_identity, sizeof(device_identity), identity);
}

const char* DeviceIdentity() noexcept {
    return device_identity;
}

void SetSubgroups(u32 default_size, u32 min_size, u32 max_size, bool requires_64) noexcept {
    subgroup_default.store(default_size, std::memory_order_relaxed);
    subgroup_min.store(min_size, std::memory_order_relaxed);
    subgroup_max.store(max_size, std::memory_order_relaxed);
    subgroup_requires_64.store(requires_64, std::memory_order_relaxed);
}

void SubgroupSummary(char* out, size_t size) noexcept {
    const u32 lanes = subgroup_default.load(std::memory_order_relaxed);
    const u32 min_size = subgroup_min.load(std::memory_order_relaxed);
    const u32 max_size = subgroup_max.load(std::memory_order_relaxed);
    if (lanes == 0) {
        std::snprintf(out, size, "unknown");
    } else if (subgroup_requires_64.load(std::memory_order_relaxed)) {
        std::snprintf(out, size, "64 lanes required (device %u to %u, default %u)", min_size, max_size,
                      lanes);
    } else if (min_size == max_size) {
        std::snprintf(out, size, "%u lanes, fixed by the device", lanes);
    } else {
        // SPIR-V 1.6 lets the driver pick any width in range; the wave64 lowering assumes the default.
        std::snprintf(out, size,
                      "width chosen by the driver, %u to %u lanes (default %u, shaders lowered for %u)",
                      min_size, max_size, lanes, lanes);
    }
}

void SetLayerSummary(const char* summary) noexcept {
    CopyBounded(layer_summary, sizeof(layer_summary), summary);
}

void SetFaultReporter(void (*reporter)()) noexcept {
    fault_reporter.store(reporter, std::memory_order_release);
}

void VulkanFailure(const char* where, s32 vk_result, u64 tick, Timeline timeline) noexcept {
    Record(Event::VulkanFailure, Tag(where), u64(u32(vk_result)), tick, u64(timeline));
    Dump(vk_result == DeviceLostResult ? "Vulkan device lost" : "Vulkan operation failed");
    if (auto* reporter = fault_reporter.load(std::memory_order_acquire);
        reporter && !fault_reported.exchange(true)) {
        reporter();
    }
}

void Dump(const char* reason) noexcept {
    if (dumped.exchange(true)) {
        return;
    }
    const u64 now_us = NowUs();
    const u64 last = next_seq.load(std::memory_order_acquire) - 1;
    char dims[48];
    PrintGroups(dims, sizeof(dims), last_dispatch.load(std::memory_order_relaxed));
    char detecting[64];
    ThreadName(ThreadId(), detecting, sizeof(detecting));
    aln_log_linef(stderr, "GPU trace: %s, detected on thread %u (%s)", reason, ThreadId(),
                  detecting);
    aln_log_linef(stderr, "GPU trace: device %s", device_identity[0] ? device_identity : "unknown");
    char subgroups[160];
    SubgroupSummary(subgroups, sizeof(subgroups));
    aln_log_linef(stderr, "GPU trace: compute subgroups %s", subgroups);
    char cache[512];
    CacheLine(cache, sizeof(cache));
    aln_log_linef(stderr, "GPU trace: %s", cache);
    aln_log_linef(stderr, "GPU trace: Vulkan layers %s",
                  layer_summary[0] ? layer_summary : "unknown");
    aln_log_linef(stderr, "GPU trace: Vulkan dispatch %s",
                  dispatch_summary[0] ? dispatch_summary : "unknown");
    for (u32 timeline = 0; timeline < NumTimelines; ++timeline) {
        const u64 submitted = submitted_ticks[timeline].load(std::memory_order_relaxed);
        if (submitted == 0 && timeline != u32(Timeline::Draw)) {
            continue;
        }
        const u64 completed = completed_ticks[timeline].load(std::memory_order_relaxed);
        const u64 changed_us = completed_changed_us[timeline].load(std::memory_order_relaxed);
        char progress[64] = "";
        if (submitted > completed && changed_us != 0) {
            std::snprintf(progress, sizeof(progress), ", reached %.1f ms before the trace",
                          AgeMs(now_us, changed_us));
        }
        aln_log_linef(stderr,
                      "GPU trace: %s timeline: last submitted tick %llu, last completed tick %llu%s",
                      TimelineName(timeline), (unsigned long long)submitted,
                      (unsigned long long)completed, progress);
    }
    aln_log_linef(stderr, "GPU trace: at the last submission %llu operations waited for GPU ticks, "
                          "%llu recorded chunks were queued",
                  (unsigned long long)pending_operations.load(std::memory_order_relaxed),
                  (unsigned long long)queued_record_chunks.load(std::memory_order_relaxed));
    aln_log_linef(stderr,
                  "GPU trace: last recorded draw vs %#010llx gs %#010llx ps %#010llx; dispatch cs "
                  "%#010llx groups %s",
                  (unsigned long long)last_vs.load(std::memory_order_relaxed),
                  (unsigned long long)last_gs.load(std::memory_order_relaxed),
                  (unsigned long long)last_ps.load(std::memory_order_relaxed),
                  (unsigned long long)last_cs.load(std::memory_order_relaxed), dims);
    PrintUnfinishedShaders(submitted_ticks[u32(Timeline::Draw)].load(std::memory_order_relaxed),
                           completed_ticks[u32(Timeline::Draw)].load(std::memory_order_relaxed));
    if (const char* file = replay_file.load(std::memory_order_relaxed)) {
        aln_log_linef(stderr, "GPU trace: command buffer replay was inside a command recorded at %s:%u",
                      file, replay_line.load(std::memory_order_relaxed));
    } else {
        aln_log_linef(stderr, "GPU trace: no recorded command was being replayed");
    }
    const u64 first = last >= Capacity ? last - Capacity + 1 : 1;
    {
        char owner[64];
        const u32 owner_tid = recording_owner.load(std::memory_order_relaxed);
        ThreadName(owner_tid, owner, sizeof(owner));
        aln_log_linef(stderr,
                      "GPU trace: recording owner at the last submission thread %u (%s), %llu ownership "
                      "changes, %llu takeovers",
                      owner_tid, owner, (unsigned long long)ownership_changes.load(std::memory_order_relaxed),
                      (unsigned long long)ownership_takeovers.load(std::memory_order_relaxed));
    }
    PrintThreadNames(first, last);
    PrintEvents(first, last, now_us);
    std::fflush(stderr);
}

} // namespace Common::GpuTrace
