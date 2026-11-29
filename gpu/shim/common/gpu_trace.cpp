// aln: see gpu_trace.h.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include "aln_win_compat.h"
#include "common/gpu_trace.h"
#include "log_line.h"
#ifdef _WIN32
#include <windows.h>
#else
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
constexpr u32 DispatchesPerSet = 32;
constexpr u32 DmaPerSet = 16;
constexpr u32 KeptSets = 4;
constexpr u32 TrackedHeaps = 16;

struct GraphicsUse {
    std::atomic<u64> vs{}, gs{}, ps{};
};

struct DispatchUse {
    std::atomic<u64> cs{}, groups{};
};

// Every distinct compute shader of a submission is kept: a hung dispatch is usually one of them.
struct ShaderSet {
    std::atomic<u64> tick{};
    std::atomic<u32> compute_count{};
    std::atomic<u32> graphics_count{};
    std::atomic<u64> dispatch_count{};
    std::array<std::atomic<u64>, ComputePerSet> compute{};
    std::array<GraphicsUse, GraphicsPerSet> graphics{};
    std::array<DispatchUse, DispatchesPerSet> dispatches{};
    std::atomic<u32> dma_count{};
    std::array<std::atomic<u64>, DmaPerSet> dma{};
};

ShaderSet recording_set;
char cache_state[96];
char cache_summary[256];
std::atomic<u64> shaders_translated{}, shaders_restored{};
std::array<ShaderSet, KeptSets> submitted_sets;
std::atomic<u64> shader_generation{1};
std::array<std::atomic<bool>, TrackedHeaps> heap_over{};
std::array<std::atomic<bool>, TrackedHeaps> heap_reported{};

template <typename T>
void CopyRelaxed(std::atomic<T>& to, const std::atomic<T>& from) noexcept {
    to.store(from.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

void KeepRecordedShaders(u64 tick) noexcept {
    ShaderSet& set = submitted_sets[tick % KeptSets];
    set.tick.store(0, std::memory_order_relaxed);
    const u32 compute = recording_set.compute_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min(compute, ComputePerSet); ++i) {
        CopyRelaxed(set.compute[i], recording_set.compute[i]);
    }
    const u32 graphics = recording_set.graphics_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min(graphics, GraphicsPerSet); ++i) {
        CopyRelaxed(set.graphics[i].vs, recording_set.graphics[i].vs);
        CopyRelaxed(set.graphics[i].gs, recording_set.graphics[i].gs);
        CopyRelaxed(set.graphics[i].ps, recording_set.graphics[i].ps);
    }
    for (u32 i = 0; i < DispatchesPerSet; ++i) {
        CopyRelaxed(set.dispatches[i].cs, recording_set.dispatches[i].cs);
        CopyRelaxed(set.dispatches[i].groups, recording_set.dispatches[i].groups);
    }
    const u32 dma = recording_set.dma_count.load(std::memory_order_relaxed);
    for (u32 i = 0; i < std::min(dma, DmaPerSet); ++i) {
        CopyRelaxed(set.dma[i], recording_set.dma[i]);
    }
    set.compute_count.store(compute, std::memory_order_relaxed);
    set.graphics_count.store(graphics, std::memory_order_relaxed);
    set.dma_count.store(dma, std::memory_order_relaxed);
    CopyRelaxed(set.dispatch_count, recording_set.dispatch_count);
    set.tick.store(tick, std::memory_order_release);
    recording_set.compute_count.store(0, std::memory_order_relaxed);
    recording_set.graphics_count.store(0, std::memory_order_relaxed);
    recording_set.dispatch_count.store(0, std::memory_order_relaxed);
    recording_set.dma_count.store(0, std::memory_order_relaxed);
    shader_generation.fetch_add(1, std::memory_order_relaxed);
}

void PrintGroups(char* out, size_t size, u64 groups) noexcept {
    if (groups & IndirectGroups) {
        std::snprintf(out, size, "indirect");
        return;
    }
    std::snprintf(out, size, "%llux%llux%llu", (unsigned long long)(groups & 0x1FFFFF),
                  (unsigned long long)((groups >> 21) & 0x1FFFFF),
                  (unsigned long long)((groups >> 42) & 0x1FFFFF));
}

void PrintShaderSet(const ShaderSet& set) noexcept {
    const u32 compute = set.compute_count.load(std::memory_order_relaxed);
    const u32 compute_kept = std::min(compute, ComputePerSet);
    for (u32 i = 0; i < compute_kept; i += 8) {
        char line[160];
        int used = std::snprintf(line, sizeof(line), "GPU trace:   cs");
        for (u32 j = i; j < std::min(i + 8, compute_kept); ++j) {
            used += std::snprintf(line + used, sizeof(line) - size_t(used), " %#010llx",
                                  (unsigned long long)set.compute[j].load(std::memory_order_relaxed));
        }
        aln_log_line(stderr, line);
    }
    if (compute > compute_kept) {
        aln_log_linef(stderr, "GPU trace:   and %u more compute pipelines", compute - compute_kept);
    }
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
    const u64 dispatches = set.dispatch_count.load(std::memory_order_relaxed);
    if (dispatches == 0) {
        return;
    }
    const u64 first = dispatches > DispatchesPerSet ? dispatches - DispatchesPerSet : 0;
    aln_log_linef(stderr, "GPU trace:   dispatches %llu..%llu of %llu (oldest first):",
                  (unsigned long long)first + 1, (unsigned long long)dispatches,
                  (unsigned long long)dispatches);
    for (u64 i = first; i < dispatches; i += 4) {
        char line[192];
        int used = std::snprintf(line, sizeof(line), "GPU trace:    ");
        for (u64 j = i; j < std::min(i + 4, dispatches); ++j) {
            const DispatchUse& use = set.dispatches[j % DispatchesPerSet];
            char groups[48];
            PrintGroups(groups, sizeof(groups), use.groups.load(std::memory_order_relaxed));
            used += std::snprintf(line + used, sizeof(line) - size_t(used), " cs %#010llx %s",
                                  (unsigned long long)use.cs.load(std::memory_order_relaxed), groups);
        }
        aln_log_line(stderr, line);
    }
}

u32 PipelineCount(const ShaderSet& set) noexcept {
    return set.compute_count.load(std::memory_order_relaxed) +
           set.graphics_count.load(std::memory_order_relaxed);
}

void PrintUnfinishedShaders(u64 submitted, u64 completed) noexcept {
    std::array<u64, KeptSets> ticks{};
    u32 found = 0;
    for (const ShaderSet& set : submitted_sets) {
        const u64 tick = set.tick.load(std::memory_order_acquire);
        if (tick > completed && tick <= submitted) {
            ticks[found++] = tick;
        }
    }
    std::sort(ticks.begin(), ticks.begin() + found);
    for (u32 i = 0; i < found; ++i) {
        const ShaderSet& set = submitted_sets[ticks[i] % KeptSets];
        aln_log_linef(stderr,
                      "GPU trace: tick %llu was not completed; it recorded %u pipelines (%u compute, %u "
                      "graphics), %llu dispatches",
                      (unsigned long long)ticks[i], PipelineCount(set),
                      set.compute_count.load(std::memory_order_relaxed),
                      set.graphics_count.load(std::memory_order_relaxed),
                      (unsigned long long)set.dispatch_count.load(std::memory_order_relaxed));
        PrintShaderSet(set);
    }
    aln_log_linef(stderr, "GPU trace: %u pipelines recorded since the last submission",
                  PipelineCount(recording_set));
    PrintShaderSet(recording_set);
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
        aln_log_linef(stderr, "  #%llu%s tid %u shader %#018llx: %s in non-uniform control flow",
                      (unsigned long long)seq, when, thread, (unsigned long long)a[0], tag);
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
            recording_set.compute[index].store(first, std::memory_order_relaxed);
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
