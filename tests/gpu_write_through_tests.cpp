// Issue #13 (ALN-ISSUE13): guest memcpy/memmove/memset into pages holding GPU-modified data, written through
// (launcher Graphics, GPU Write-Through) instead of faulting and downloading; ALN-SRRNAQ: writes replacing every page the
// fault would download skip it. A byte model of guest memory, the arena and the page tracker runs the fault path and the
// production helpers side by side and compares every byte. No Vulkan device.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "aln_write_through_stats.h"
#include "video_core/buffer_cache/guest_write_through.h"
#include "video_core/buffer_cache/region_definitions.h"

namespace {

namespace WT = VideoCore::GuestWriteThrough;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                      \
        }                                                                                          \
    } while (0)

constexpr u64 kPage = VideoCore::TRACKER_BYTES_PER_PAGE;
constexpr u64 kWindow = WT::FAULT_DOWNLOAD_WINDOW;

struct Store {
    u64 offset;
    std::vector<u8> bytes;
};

// Guest memory, the GPU's arena copy of it and the tracker's page bits. Model addresses are the host
// addresses of `guest`, aligned like guest memory, so production helpers see real pointers.
class Model {
public:
    Model(u64 size, u32 seed)
        : storage(size + kWindow), bytes(size), arena(size), gpu(size / kPage), cpu(size / kPage) {
        base = (reinterpret_cast<u64>(storage.data()) + kWindow - 1) / kWindow * kWindow;
        std::mt19937 rng{seed};
        for (u64 i = 0; i < size; ++i) {
            Guest()[i] = static_cast<u8>(rng());
        }
        std::memcpy(arena.data(), Guest(), size);
    }
    Model(const Model& other)
        : mapped(other.mapped), storage(other.bytes + kWindow), bytes(other.bytes), arena(other.arena),
          gpu(other.gpu), cpu(other.cpu) {
        base = (reinterpret_cast<u64>(storage.data()) + kWindow - 1) / kWindow * kWindow;
        std::memcpy(Guest(), other.Guest(), bytes);
    }
    Model& operator=(const Model&) = delete;

    u8* Guest() { return reinterpret_cast<u8*>(base); }
    const u8* Guest() const { return reinterpret_cast<const u8*>(base); }
    u64 Addr(u64 offset) const { return base + offset; }
    u64 Size() const { return bytes; }
    const std::vector<u8>& Arena() const { return arena; }
    bool GpuPage(u64 offset) const { return gpu[offset / kPage]; }
    bool CpuPage(u64 offset) const { return cpu[offset / kPage]; }

    bool AnyGpu(u64 addr, u64 size) const {
        if (addr + size <= base || addr >= base + bytes) {
            return false;
        }
        const u64 first = (std::max(addr, base) - base) / kPage;
        const u64 last = (std::min(addr + size, base + bytes) - 1 - base) / kPage;
        for (u64 page = first; page <= last; ++page) {
            if (gpu[page]) {
                return true;
            }
        }
        return false;
    }

    // ObtainBuffer(is_written) for [offset, offset + size) and the shader's stores: CPU-modified pages are
    // uploaded, every page of the binding becomes GPU-modified, the stores land in the arena only.
    void GpuPass(u64 offset, u64 size, const std::vector<Store>& stores) {
        Sync(offset, size);
        ForPages(offset, size, [&](u64 page) { gpu[page] = true; });
        for (const auto& store : stores) {
            std::memcpy(arena.data() + store.offset, store.bytes.data(), store.bytes.size());
        }
    }

    // A binding: CPU-modified pages are uploaded whole.
    void Sync(u64 offset, u64 size) {
        ForPages(offset, size, [&](u64 page) {
            if (cpu[page]) {
                std::memcpy(arena.data() + page * kPage, Guest() + page * kPage, kPage);
                cpu[page] = false;
            }
        });
    }

    // DownloadMemory: GPU-modified pages come back to guest memory.
    void Download(u64 offset, u64 size) {
        ForPages(offset, size, [&](u64 page) {
            if (gpu[page]) {
                std::memcpy(Guest() + page * kPage, arena.data() + page * kPage, kPage);
                gpu[page] = false;
                ++downloads;
            }
        });
    }

    // The original path: each protected page faults when first written; a fault on GPU-modified data
    // downloads the window around it first.
    void FaultPathWrite(u64 dst, const void* src, int value, u64 size) {
        for (u64 at = dst; at < dst + size; at = (at / kPage + 1) * kPage) {
            const u64 page = (at - base) / kPage;
            if (cpu[page]) {
                continue;
            }
            if (gpu[page]) {
                const u64 window = (at - base) / kWindow * kWindow;
                Download(window, std::min(kWindow, bytes - window));
            }
            cpu[page] = true;
        }
        if (src) {
            std::memmove(reinterpret_cast<void*>(dst), src, size);
        } else {
            std::memset(reinterpret_cast<void*>(dst), value, size);
        }
    }

    // The experiment: the production decision and steps over this model.
    WT::Path WriteThrough(u64 dst, const void* src, int value, u64 size, bool gpu_side_thread = false) {
        const auto path = WT::Choose(dst, src, size, gpu_side_thread,
                                     [&](u64 addr, u64 query) { return AnyGpu(addr, query); });
        if (path != WT::Path::WriteThrough || !mapped) {
            FaultPathWrite(dst, src, value, size);
            return path == WT::Path::WriteThrough ? WT::Path::FaultPath : path;
        }
        const auto captured = WT::CaptureBytes(src, value, size);
        const bool written = WT::Apply(
            dst, captured,
            [&](u64 addr, u64 query) {
                auto runs = WT::SplitByPage(addr, query, kPage, [&](u64 page) { return gpu[(page - base) / kPage]; });
                for (const auto& run : runs) {
                    if (!run.gpu_modified) {
                        ForPages(run.addr - base, run.size, [&](u64 page) { cpu[page] = true; });
                    }
                }
                return runs;
            },
            [&](u64 addr, std::span<const u8> data) {
                std::memcpy(reinterpret_cast<void*>(addr), data.data(), data.size());
                return true;
            },
            [&](u64 addr, u64 run) {
                std::memcpy(arena.data() + (addr - base), reinterpret_cast<const void*>(addr), run);
                uploaded += run;
            });
        CHECK(written);
        return WT::Path::WriteThrough;
    }

    // ALN-SRRNAQ: the production decision, then BufferCache::OverwriteGpuPages' steps; the fault path otherwise.
    bool FullOverwrite(u64 dst, const void* src, int value, u64 size) {
        if (!mapped || !WT::IsFullOverwrite(dst, src, size, kPage, [&](u64 addr, u64 query) { return AnyGpu(addr, query); })) {
            FaultPathWrite(dst, src, value, size);
            return false;
        }
        const auto captured = WT::CaptureBytes(src, value, size);
        std::memcpy(reinterpret_cast<void*>(dst), captured.data(), size);
        const auto covered = WT::CoveredPages(dst, size, kPage);
        ForPages(covered.addr - base, covered.size, [&](u64 page) { gpu[page] = false; });
        ForPages(dst - base, size, [&](u64 page) { cpu[page] = true; });
        return true;
    }

    // Guest bytes, arena bytes and both page bits, right now.
    bool SameNow(const Model& other) const {
        return std::memcmp(Guest(), other.Guest(), bytes) == 0 && arena == other.arena && gpu == other.gpu &&
               cpu == other.cpu;
    }

    // What the guest and the GPU end up agreeing on once everything is uploaded and read back.
    std::pair<std::vector<u8>, std::vector<u8>> Settled() const {
        Model copy{*this};
        copy.Sync(0, bytes);
        copy.Download(0, bytes);
        return {std::vector<u8>(copy.Guest(), copy.Guest() + bytes), copy.arena};
    }

    bool mapped = true;
    u64 downloads = 0;
    u64 uploaded = 0;

private:
    template <typename Func>
    void ForPages(u64 offset, u64 size, Func&& func) {
        for (u64 page = offset / kPage; page < (offset + size + kPage - 1) / kPage; ++page) {
            func(page);
        }
    }

    std::vector<u8> storage;
    u64 base = 0;
    u64 bytes = 0;
    std::vector<u8> arena;
    std::vector<bool> gpu, cpu;
};

std::vector<u8> Pattern(u64 size, u8 seed) {
    std::vector<u8> bytes(size);
    for (u64 i = 0; i < size; ++i) {
        bytes[i] = static_cast<u8>(seed + i * 7);
    }
    return bytes;
}

bool Same(const Model& a, const Model& b) {
    return a.Settled() == b.Settled();
}

// Two models from the same seed: `reference` takes the fault path, `through` the experiment.
struct Pair {
    Model reference;
    Model through;
    explicit Pair(u64 size = 2 * kWindow, u32 seed = 13) : reference(size, seed), through(reference) {}
    void GpuPass(u64 offset, u64 size, const std::vector<Store>& stores) {
        reference.GpuPass(offset, size, stores);
        through.GpuPass(offset, size, stores);
    }
    WT::Path Memset(u64 offset, int value, u64 size) {
        reference.FaultPathWrite(reference.Addr(offset), nullptr, value, size);
        return through.WriteThrough(through.Addr(offset), nullptr, value, size);
    }
    WT::Path Memcpy(u64 offset, const std::vector<u8>& src) {
        reference.FaultPathWrite(reference.Addr(offset), src.data(), 0, src.size());
        return through.WriteThrough(through.Addr(offset), src.data(), 0, src.size());
    }
    // A copy inside guest memory (memmove semantics), source given as an offset.
    WT::Path Memmove(u64 offset, u64 src_offset, u64 size) {
        reference.FaultPathWrite(reference.Addr(offset), reference.Guest() + src_offset, 0, size);
        return through.WriteThrough(through.Addr(offset), through.Guest() + src_offset, 0, size);
    }
};

void TestEligibility() {
    CHECK(!WT::Eligible(0x1000, 0));
    CHECK(WT::Eligible(0x1000, 1));
    CHECK(WT::Eligible(0x1000, WT::MAX_BYTES));
    CHECK(!WT::Eligible(0x1000, WT::MAX_BYTES + 1));
    CHECK(!WT::Eligible(std::numeric_limits<u64>::max() - 16, 8));
    const auto always = [](u64, u64) { return true; };
    CHECK(WT::Choose(0x1000, nullptr, 0, false, always) == WT::Path::FaultPath);
    CHECK(WT::Choose(0x1000, nullptr, 64, true, always) == WT::Path::FaultPath);
    CHECK(WT::Choose(0x1000, nullptr, 64, false, [](u64, u64) { return false; }) == WT::Path::FaultPath);
    CHECK(WT::Choose(0x1000, nullptr, 64, false, always) == WT::Path::WriteThrough);
}

void TestSplitByPage() {
    const auto gpu_odd = [](u64 page) { return (page / kPage) % 2 == 1; };
    auto runs = WT::SplitByPage(kPage - 8, 16, kPage, gpu_odd);
    CHECK(runs.size() == 2);
    CHECK(runs[0].addr == kPage - 8 && runs[0].size == 8 && !runs[0].gpu_modified);
    CHECK(runs[1].addr == kPage && runs[1].size == 8 && runs[1].gpu_modified);
    runs = WT::SplitByPage(kPage + 100, 3 * kPage, kPage, [](u64) { return true; });
    CHECK(runs.size() == 1 && runs[0].addr == kPage + 100 && runs[0].size == 3 * kPage);
    runs = WT::SplitByPage(10, 1, kPage, gpu_odd);
    CHECK(runs.size() == 1 && runs[0].size == 1);
    u64 covered = 0;
    for (const auto& run : WT::SplitByPage(123, 10 * kPage, kPage, gpu_odd)) {
        CHECK(run.addr == 123 + covered);
        covered += run.size;
    }
    CHECK(covered == 10 * kPage);
}

// 1: the CPU overwrites a whole page the GPU wrote.
void TestFullPageOverwrite() {
    Pair p;
    p.GpuPass(4 * kPage, kPage, {{4 * kPage, Pattern(kPage, 1)}});
    CHECK(p.Memset(4 * kPage, 0x5a, kPage) == WT::Path::WriteThrough);
    CHECK(Same(p.reference, p.through));
    CHECK(p.reference.downloads > 0);
    CHECK(p.through.downloads == 0);
    CHECK(p.through.uploaded == kPage);
}

// 2, 3: one byte and eight bytes into a page the GPU wrote; the rest of the page keeps the GPU's bytes.
void TestSmallWrites() {
    for (const u64 size : {u64{1}, u64{8}}) {
        Pair p;
        const auto gpu = Pattern(kPage, 2);
        p.GpuPass(8 * kPage, kPage, {{8 * kPage, gpu}});
        CHECK(p.Memcpy(8 * kPage + 100, Pattern(size, 9)) == WT::Path::WriteThrough);
        CHECK(p.through.uploaded == size);
        CHECK(std::equal(gpu.begin(), gpu.begin() + 100, p.through.Arena().begin() + 8 * kPage));
        CHECK(std::equal(gpu.begin() + 100 + size, gpu.end(), p.through.Arena().begin() + 8 * kPage + 100 + size));
        CHECK(Same(p.reference, p.through));
    }
}

// 4, 5, 6: the binding covers the page, the shader stores a few bytes; the CPU writes other bytes.
void TestDistinctPartsOfOnePage() {
    Pair p;
    const auto gpu = Pattern(64, 3);
    p.GpuPass(16 * kPage, 4 * kPage, {{16 * kPage + 32, gpu}});
    const auto before = p.through.Arena();
    CHECK(p.Memset(16 * kPage + 2048, 0x11, 512) == WT::Path::WriteThrough);
    for (u64 i = 16 * kPage; i < 20 * kPage; ++i) {
        if (i < 16 * kPage + 2048 || i >= 16 * kPage + 2560) {
            CHECK(p.through.Arena()[i] == before[i]);
        }
    }
    CHECK(std::equal(gpu.begin(), gpu.end(), p.through.Arena().begin() + 16 * kPage + 32));
    CHECK(Same(p.reference, p.through));
}

// 7, 12: the CPU reads the page after a download, whole or of part of the window.
void TestReadAfterDownload() {
    Pair p;
    const auto gpu = Pattern(kPage, 4);
    p.GpuPass(32 * kPage, 2 * kPage, {{32 * kPage, gpu}, {33 * kPage + 10, Pattern(20, 5)}});
    CHECK(p.Memset(32 * kPage + 1000, 0x77, 16) == WT::Path::WriteThrough);
    p.reference.Download(33 * kPage, kPage);
    p.through.Download(33 * kPage, kPage);
    CHECK(std::memcmp(p.reference.Guest() + 33 * kPage, p.through.Guest() + 33 * kPage, kPage) == 0);
    p.reference.Download(32 * kPage, kPage);
    p.through.Download(32 * kPage, kPage);
    CHECK(std::memcmp(p.reference.Guest() + 32 * kPage, p.through.Guest() + 32 * kPage, kPage) == 0);
    CHECK(p.through.Guest()[32 * kPage + 1000] == 0x77);
    CHECK(p.through.Guest()[32 * kPage] == gpu[0]);
    CHECK(Same(p.reference, p.through));
}

// The difference the experiment keeps: the fault path's download also refreshes the rest of its window,
// a write-through does not, so the guest sees the GPU's bytes there only at the next download.
void TestNeighboursAreNotRefreshed() {
    Pair p;
    const auto gpu = Pattern(kPage, 6);
    const u8 stale = p.through.Guest()[40 * kPage];
    p.GpuPass(40 * kPage, kPage, {{40 * kPage, gpu}});
    p.Memset(40 * kPage + 3000, 0, 8);
    CHECK(p.reference.Guest()[40 * kPage] == gpu[0]);
    CHECK(p.through.Guest()[40 * kPage] == stale);
    CHECK(p.through.GpuPage(40 * kPage));
    CHECK(Same(p.reference, p.through));
}

// The cost of not downloading: the fault path's download leaves the window's GPU data in guest memory,
// so a later CPU read there (here a copy from it) sees the GPU's bytes; after a write-through it sees the
// guest's older bytes until a download. No GPU byte is lost, but CPU reads of GPU results are staler.
void TestLaterReadsOfUnrefreshedGpuData() {
    Pair p;
    const auto gpu = Pattern(kPage, 30);
    p.GpuPass(10 * kPage, kPage, {{10 * kPage, Pattern(kPage, 31)}});
    p.GpuPass(11 * kPage, kPage, {{11 * kPage, gpu}});
    CHECK(p.Memset(10 * kPage, 0, 8) == WT::Path::WriteThrough);
    const u64 far = kWindow + 4 * kPage;
    CHECK(p.Memmove(far, 11 * kPage, 64) == WT::Path::FaultPath);
    CHECK(std::equal(gpu.begin(), gpu.begin() + 64, p.reference.Guest() + far));
    CHECK(!std::equal(gpu.begin(), gpu.begin() + 64, p.through.Guest() + far));
    CHECK(!Same(p.reference, p.through));
}

// 8: the same buffer written by the GPU and the CPU, frame after frame.
void TestReusedBuffer() {
    Pair p;
    for (u8 frame = 0; frame < 20; ++frame) {
        p.GpuPass(64 * kPage, 8 * kPage, {{64 * kPage + frame * 100, Pattern(300, frame)}});
        CHECK(p.Memcpy(64 * kPage + 2 * kPage + frame * 50, Pattern(1500, u8(frame + 50))) == WT::Path::WriteThrough);
        p.GpuPass(66 * kPage, kPage, {{66 * kPage + 7, Pattern(9, u8(frame + 90))}});
        CHECK(Same(p.reference, p.through));
    }
    CHECK(p.through.downloads == 0);
}

// 9, 10: unmapped memory keeps the fault path; a remapped range starts without GPU data.
void TestUnmappedAndRemapped() {
    Pair p;
    p.GpuPass(80 * kPage, kPage, {{80 * kPage, Pattern(kPage, 7)}});
    p.through.mapped = false;
    CHECK(p.Memset(80 * kPage + 8, 1, 8) == WT::Path::FaultPath);
    CHECK(Same(p.reference, p.through));
    p.through.mapped = true;

    // UnmapMemory invalidates: GPU data comes back, the pages become CPU-modified.
    p.reference.Download(80 * kPage, kPage);
    p.through.Download(80 * kPage, kPage);
    CHECK(!p.through.GpuPage(80 * kPage));
    CHECK(p.Memset(80 * kPage, 2, 64) == WT::Path::FaultPath);
    CHECK(Same(p.reference, p.through));

    std::vector<int> uploads;
    const bool written = WT::Apply(
        0x1000, std::vector<u8>(16),
        [](u64 addr, u64 size) { return std::vector<WT::Run>{{addr, size, true}}; },
        [](u64, std::span<const u8>) { return false; }, [&](u64, u64) { uploads.push_back(1); });
    CHECK(!written);
    CHECK(uploads.empty());
}

// 11: one copy over a page without GPU data between two pages with it.
void TestCrossingPages() {
    Pair p;
    p.GpuPass(96 * kPage, kPage, {{96 * kPage, Pattern(kPage, 8)}});
    p.GpuPass(98 * kPage, kPage, {{98 * kPage + 4000, Pattern(96, 9)}});
    p.reference.Sync(97 * kPage, kPage);
    p.through.Sync(97 * kPage, kPage);
    CHECK(p.Memcpy(96 * kPage + 4000, Pattern(kPage + 200, 10)) == WT::Path::WriteThrough);
    CHECK(p.through.CpuPage(97 * kPage));
    CHECK(!p.through.CpuPage(96 * kPage) && p.through.GpuPage(96 * kPage));
    CHECK(p.through.uploaded == 96 + 104);
    CHECK(Same(p.reference, p.through));
}

// 13, 14: the GPU thread and copies reading GPU data keep the fault path; GPU passes after a write-through
// and downloads before the next binding agree with the fault path; overlapping memmove.
void TestOrderingAndFallbacks() {
    Pair p;
    p.GpuPass(120 * kPage, 2 * kPage, {{120 * kPage, Pattern(2 * kPage, 11)}});
    CHECK(p.through.WriteThrough(p.through.Addr(120 * kPage), nullptr, 0, 8, true) == WT::Path::FaultPath);
    p.reference.FaultPathWrite(p.reference.Addr(120 * kPage), nullptr, 0, 8);
    CHECK(Same(p.reference, p.through));

    p.GpuPass(124 * kPage, kPage, {{124 * kPage, Pattern(kPage, 12)}});
    p.GpuPass(126 * kPage, kPage, {{126 * kPage, Pattern(kPage, 13)}});
    CHECK(p.Memmove(124 * kPage + 64, 126 * kPage, 256) == WT::Path::SourceKeepsFaultPath);
    CHECK(Same(p.reference, p.through));

    const u64 far = 2 * kWindow - 4 * kPage;
    p.GpuPass(130 * kPage, kPage, {{130 * kPage, Pattern(kPage, 14)}});
    CHECK(p.Memmove(130 * kPage + 16, far, 512) == WT::Path::WriteThrough);
    CHECK(Same(p.reference, p.through));

    p.GpuPass(132 * kPage, kPage, {{132 * kPage, Pattern(kPage, 15)}});
    CHECK(p.Memset(132 * kPage + 100, 0x42, 64) == WT::Path::WriteThrough);
    p.GpuPass(132 * kPage, kPage, {{132 * kPage + 120, Pattern(8, 16)}});
    CHECK(Same(p.reference, p.through));
    p.reference.Download(132 * kPage, kPage);
    p.through.Download(132 * kPage, kPage);
    CHECK(Same(p.reference, p.through));

    // Overlapping memmove: the source reads GPU-modified data, or only a page without it.
    p.GpuPass(142 * kPage, kPage, {{142 * kPage, Pattern(kPage, 17)}});
    CHECK(p.Memmove(141 * kPage + 3000, 141 * kPage + 3500, 2000) == WT::Path::SourceKeepsFaultPath);
    CHECK(Same(p.reference, p.through));
    p.GpuPass(142 * kPage, kPage, {{142 * kPage, Pattern(kPage, 18)}});
    CHECK(p.Memmove(141 * kPage + 3000, 141 * kPage + 1500, 2000) == WT::Path::WriteThrough);
    CHECK(Same(p.reference, p.through));
}

// The comparison catches lost GPU bytes: dropping the GPU state of a partly written page (the Issue #13
// patch) differs from the fault path, while dropping it for a page the CPU overwrites whole does not.
void TestComparisonCatchesDiscardedGpuBytes() {
    for (const bool whole : {false, true}) {
        Model reference{2 * kWindow, 21};
        Model patched{reference};
        const u64 offset = 150 * kPage;
        reference.GpuPass(offset, kPage, {{offset, Pattern(kPage, 22)}});
        patched.GpuPass(offset, kPage, {{offset, Pattern(kPage, 22)}});
        const u64 size = whole ? kPage : 8;
        reference.FaultPathWrite(reference.Addr(offset), nullptr, 0x33, size);
        // The patch: no download, the CPU write wins for the page; its next binding uploads it whole.
        std::memset(patched.Guest() + offset, 0x33, size);
        std::vector<u8> arena = patched.Arena();
        std::memcpy(arena.data() + offset, patched.Guest() + offset, kPage);
        const auto settled = reference.Settled();
        const bool lost = !std::equal(arena.begin() + offset, arena.begin() + offset + kPage,
                                      settled.second.begin() + offset);
        CHECK(lost == !whole);
    }
}

// 16, 17: random GPU passes, bulk writes, bindings and downloads; byte for byte against the fault path.
void TestRandomized() {
    u64 through = 0, kept = 0, reference_downloads = 0, through_downloads = 0;
    for (u32 seed = 1; seed <= 24; ++seed) {
        Pair p{2 * kWindow, seed};
        std::mt19937 rng{seed * 977};
        const auto pick = [&](u64 limit) { return std::uniform_int_distribution<u64>(0, limit - 1)(rng); };
        const u64 size = p.reference.Size();
        for (int op = 0; op < 300; ++op) {
            switch (pick(6)) {
            case 0:
            case 1: {
                const u64 bound = pick(size / kPage) * kPage;
                const u64 bound_size = std::min(size - bound, (1 + pick(16)) * kPage);
                std::vector<Store> stores;
                for (u64 i = pick(4); i > 0; --i) {
                    const u64 at = bound + pick(bound_size);
                    stores.push_back({at, Pattern(std::min<u64>(1 + pick(512), bound + bound_size - at), u8(pick(256)))});
                }
                p.GpuPass(bound, bound_size, stores);
                break;
            }
            case 2: {
                const u64 at = pick(size - 1);
                const u64 n = 1 + pick(std::min<u64>(size - at, 3 * kPage));
                const auto path = p.Memset(at, int(pick(256)), n);
                through += path == WT::Path::WriteThrough;
                break;
            }
            case 3: {
                const u64 at = pick(size - 1);
                const u64 n = 1 + pick(std::min<u64>(size - at, 3 * kPage));
                const u64 src = pick(size - n + 1);
                // Reads of GPU data not downloaded yet: TestLaterReadsOfUnrefreshedGpuData.
                if (p.through.AnyGpu(p.through.Addr(src), n)) {
                    break;
                }
                const auto path = p.Memmove(at, src, n);
                through += path == WT::Path::WriteThrough;
                kept += path == WT::Path::SourceKeepsFaultPath;
                break;
            }
            case 4: {
                const u64 at = pick(size / kPage) * kPage;
                const u64 n = std::min(size - at, (1 + pick(8)) * kPage);
                p.reference.Sync(at, n);
                p.through.Sync(at, n);
                break;
            }
            default: {
                const u64 at = pick(size / kPage) * kPage;
                const u64 n = std::min(size - at, (1 + pick(8)) * kPage);
                p.reference.Download(at, n);
                p.through.Download(at, n);
                break;
            }
            }
            if (op % 10 == 9) {
                CHECK(Same(p.reference, p.through));
            }
        }
        CHECK(Same(p.reference, p.through));
        reference_downloads += p.reference.downloads;
        through_downloads += p.through.downloads;
    }
    std::printf("randomized: %llu write-throughs, %llu kept for a GPU-modified source; downloads %llu fault path, "
                "%llu write-through\n",
                static_cast<unsigned long long>(through), static_cast<unsigned long long>(kept),
                static_cast<unsigned long long>(reference_downloads),
                static_cast<unsigned long long>(through_downloads));
    CHECK(through > 100);
    CHECK(through_downloads < reference_downloads);
}

// ALN-SRRNAQ: the full overwrite decision. It holds only when the fault path's download would bring back nothing but
// GPU data the write replaces.
void TestFullOverwriteDecision() {
    Model m{2 * kWindow, 40};
    const auto any = [&](u64 addr, u64 size) { return m.AnyGpu(addr, size); };
    const auto full = [&](u64 offset, u64 size, const void* src = nullptr) {
        return WT::IsFullOverwrite(m.Addr(offset), src, size, kPage, any);
    };
    m.GpuPass(8 * kPage, kPage, {});
    CHECK(full(8 * kPage, kPage));
    CHECK(full(7 * kPage + 100, 2 * kPage));
    CHECK(!full(8 * kPage, kPage - 1));
    CHECK(!full(8 * kPage + 1, kPage));
    CHECK(!full(8 * kPage + 8, 8));
    CHECK(!full(20 * kPage, 4 * kPage));
    m.GpuPass(9 * kPage, kPage, {});
    CHECK(!full(8 * kPage, kPage));
    CHECK(full(8 * kPage, 2 * kPage));
    CHECK(!full(8 * kPage, 2 * kPage - 1));
    m.GpuPass(100 * kPage, kPage, {});
    CHECK(!full(8 * kPage, 2 * kPage));
    CHECK(full(kWindow + 4 * kPage, kPage) == false);
    m.GpuPass(kWindow + 4 * kPage, kPage, {});
    CHECK(full(kWindow + 4 * kPage, kPage));
    CHECK(!full(kWindow - kPage, 6 * kPage));
    const std::vector<u8> plain(kPage, 1);
    CHECK(full(kWindow + 4 * kPage, kPage, plain.data()));
    CHECK(!full(kWindow + 4 * kPage, kPage, m.Guest() + 100 * kPage));
    CHECK(!WT::IsFullOverwrite(std::numeric_limits<u64>::max() - kPage, nullptr, kPage, kPage, any));
    CHECK(WT::CoveredPages(kPage + 1, 2 * kPage, kPage).addr == 2 * kPage);
    CHECK(WT::CoveredPages(kPage + 1, 2 * kPage, kPage).size == kPage);
    CHECK(WT::CoveredPages(kPage + 1, kPage, kPage).size == 0);
}

// ALN-SRRNAQ: when it holds, guest memory, the arena and both page bits match the fault path at once, not only once
// settled, and nothing was downloaded; when it does not, the fault path runs.
void TestFullOverwriteMatchesFaultPathNow() {
    Pair p;
    p.GpuPass(16 * kPage, 2 * kPage, {{16 * kPage, Pattern(2 * kPage, 41)}});
    p.reference.FaultPathWrite(p.reference.Addr(15 * kPage + 300), nullptr, 0x5c, 3 * kPage);
    CHECK(p.through.FullOverwrite(p.through.Addr(15 * kPage + 300), nullptr, 0x5c, 3 * kPage));
    CHECK(p.reference.SameNow(p.through));
    CHECK(p.reference.downloads == 2 && p.through.downloads == 0);

    const auto data = Pattern(kPage, 42);
    p.GpuPass(40 * kPage, kPage, {{40 * kPage + 7, Pattern(9, 43)}});
    p.reference.FaultPathWrite(p.reference.Addr(40 * kPage), data.data(), 0, kPage);
    CHECK(p.through.FullOverwrite(p.through.Addr(40 * kPage), data.data(), 0, kPage));
    CHECK(p.reference.SameNow(p.through));

    // A partly written GPU page, or other GPU data in the window: the fault path, same bytes.
    p.GpuPass(60 * kPage, 2 * kPage, {{60 * kPage, Pattern(2 * kPage, 44)}});
    p.reference.FaultPathWrite(p.reference.Addr(60 * kPage + 16), nullptr, 1, kPage + 64);
    CHECK(!p.through.FullOverwrite(p.through.Addr(60 * kPage + 16), nullptr, 1, kPage + 64));
    CHECK(p.reference.SameNow(p.through));
    p.GpuPass(70 * kPage, kPage, {});
    p.GpuPass(90 * kPage, kPage, {{90 * kPage, Pattern(kPage, 45)}});
    p.reference.FaultPathWrite(p.reference.Addr(70 * kPage), nullptr, 2, kPage);
    CHECK(!p.through.FullOverwrite(p.through.Addr(70 * kPage), nullptr, 2, kPage));
    CHECK(p.reference.SameNow(p.through));
    CHECK(p.through.Guest()[90 * kPage] == Pattern(kPage, 45)[0]);
    CHECK(Same(p.reference, p.through));
}

// ALN-SRRNAQ: random GPU passes, bindings, downloads and bulk writes (many page-sized); every write is compared with the
// fault path at once.
void TestFullOverwriteRandomized() {
    u64 skipped = 0, faulted = 0;
    for (u32 seed = 1; seed <= 24; ++seed) {
        Pair p{2 * kWindow, seed + 100};
        std::mt19937 rng{seed * 131};
        const auto pick = [&](u64 limit) { return std::uniform_int_distribution<u64>(0, limit - 1)(rng); };
        const u64 size = p.reference.Size();
        u64 last_bound = 0, last_size = 0;
        for (int op = 0; op < 200; ++op) {
            switch (pick(5)) {
            case 0:
            case 1: {
                last_bound = pick(size / kPage) * kPage;
                last_size = std::min(size - last_bound, (1 + pick(3)) * kPage);
                p.GpuPass(last_bound, last_size, {{last_bound, Pattern(std::min<u64>(64, last_size), u8(pick(256)))}});
                break;
            }
            case 2: {
                // Half the writes rewrite the last GPU-written range, with or without bytes around it.
                const bool rewrite = last_size != 0 && pick(2);
                const u64 at = rewrite ? last_bound - std::min<u64>(last_bound, pick(2) ? pick(kPage) : 0)
                                       : pick(size / kPage) * kPage + (pick(2) ? pick(kPage) : 0);
                const u64 n = rewrite ? std::min(size - at, last_bound + last_size - at + (pick(2) ? pick(kPage) : 0))
                                      : std::min(size - at, (1 + pick(3)) * kPage + (pick(2) ? pick(kPage) : 0));
                const int value = int(pick(256));
                p.reference.FaultPathWrite(p.reference.Addr(at), nullptr, value, n);
                (p.through.FullOverwrite(p.through.Addr(at), nullptr, value, n) ? skipped : faulted) += 1;
                CHECK(p.reference.SameNow(p.through));
                break;
            }
            case 3: {
                const u64 at = pick(size / kPage) * kPage;
                const u64 n = std::min(size - at, (1 + pick(8)) * kPage);
                p.reference.Sync(at, n);
                p.through.Sync(at, n);
                break;
            }
            default: {
                const u64 at = pick(size / kPage) * kPage;
                const u64 n = std::min(size - at, (1 + pick(8)) * kPage);
                p.reference.Download(at, n);
                p.through.Download(at, n);
                break;
            }
            }
        }
        CHECK(p.reference.SameNow(p.through));
        CHECK(Same(p.reference, p.through));
    }
    std::printf("full overwrite randomized: %llu skipped downloads, %llu fault path\n",
                static_cast<unsigned long long>(skipped), static_cast<unsigned long long>(faulted));
    CHECK(skipped > 20 && faulted > 20);
}

void Add(std::atomic<u64>& counter, u64 value) {
    counter.fetch_add(value, std::memory_order_relaxed);
}

// The log line of every session: one a minute, only for windows where something was counted.
void TestTelemetry() {
    namespace Stats = AlnWriteThroughStats;
    using Clock = Stats::Reporter::Clock;
    Stats::Counters counters;
    Stats::Reporter reporter;
    const Clock::time_point start{};
    CHECK(reporter.Poll(start, true, counters).empty());

    Add(counters.write_faults, 120);
    Add(counters.downloads, 30);
    Add(counters.read_downloads, 2);
    Add(counters.download_waits, 28);
    Add(counters.download_bytes, 1536 * 1024);
    Add(counters.download_ns, 45'500'000);
    Add(counters.write_throughs, 900);
    Add(counters.write_through_bytes, 3 * 1024 * 1024);
    Add(counters.write_through_ns, 12'000'000);
    Add(counters.source_fallbacks, 4);
    Add(counters.other_fallbacks, 1);
    CHECK(reporter.Poll(start + std::chrono::seconds(59), true, counters).empty());
    const auto lines = reporter.Poll(start + std::chrono::seconds(60), true, counters);
    CHECK(lines.size() == 2);
    if (lines.size() == 2) {
        const std::string* first = &lines[0];
        CHECK(first->rfind("GPU Write-Through ON, last 60 s: 120 write faults, 30 GPU data downloads (2 after reads, "
                           "28 waited for the GPU, 1536.0 KiB, 45.5 ms waiting), 900 write-throughs (3072.0 KiB, 12.0 ms), 5 fallbacks (4 GPU-modified source, 1 other); ",
                           0) == 0);
        CHECK(first->find("session: 120 write faults, 30 GPU data downloads (45.5 ms waiting), 900 write-throughs "
                          "(3072.0 KiB), 5 fallbacks") != std::string::npos);
    }

    CHECK(reporter.Poll(start + std::chrono::seconds(120), true, counters).empty());

    Add(counters.write_faults, 7);
    Add(counters.downloads, 2);
    Add(counters.download_ns, 1'000'000);
    const auto third_lines = reporter.Poll(start + std::chrono::seconds(185), false, counters);
    CHECK(third_lines.size() == 2);
    if (!third_lines.empty()) {
        const std::string* third = &third_lines[0];
        CHECK(third->rfind("GPU Write-Through OFF, last 65 s: 7 write faults, 2 GPU data downloads (0 after reads, "
                           "0 waited for the GPU, 0.0 KiB, 1.0 ms waiting), 0 write-throughs (0.0 KiB, 0.0 ms), 0 fallbacks",
                           0) == 0);
        CHECK(third->find("session: 127 write faults, 32 GPU data downloads (46.5 ms waiting), 900 write-throughs") !=
              std::string::npos);
    }

    std::atomic<u64> waited{0};
    {
        const Stats::ScopedNs timer{waited};
        volatile u64 spin = 0;
        for (int i = 0; i < 100000; ++i) {
            spin = spin + 1;
        }
    }
    CHECK(waited.load() > 0);

    const auto before = Stats::Take(counters);
    Add(counters.other_fallbacks, 3);
    const auto delta = Stats::Since(Stats::Take(counters), before);
    CHECK(delta.other_fallbacks == 3 && delta.write_faults == 0 && !delta.Empty());
    CHECK(Stats::Snapshot{}.Empty());
}

// Issue #5: the session the report sent ended 51 s after the first frame, before the first minute line. Closing the
// window logs what no minute line covered, once, and nothing when every count was already reported.
void TestWindowClosedTelemetry() {
    namespace Stats = AlnWriteThroughStats;
    using Clock = Stats::Reporter::Clock;
    const Clock::time_point start{};
    {
        Stats::Counters counters;
        Stats::Reporter reporter;
        CHECK(reporter.Final(start, false, counters).empty());
        CHECK(reporter.Poll(start, false, counters).empty());
        Add(counters.write_faults, 2468);
        Add(counters.downloads, 2468);
        Add(counters.download_waits, 2468);
        Add(counters.download_bytes, 2468ull * 64 * 1024);
        Add(counters.download_ns, 10'800'000'000ull);
        CHECK(reporter.Poll(start + std::chrono::milliseconds(50'900), false, counters).empty());
        const auto closed_lines = reporter.Final(start + std::chrono::milliseconds(50'900), false, counters);
        CHECK(closed_lines.size() == 2);
        if (!closed_lines.empty()) {
            const std::string* closed = &closed_lines[0];
            CHECK(closed->rfind("GPU Write-Through OFF, window closed, last 50 s: 2468 write faults, 2468 GPU data "
                                "downloads (0 after reads, 2468 waited for the GPU, 157952.0 KiB, 10800.0 ms waiting), "
                                "0 write-throughs",
                                0) == 0);
            CHECK(closed->find("session: 2468 write faults, 2468 GPU data downloads (10800.0 ms waiting)") !=
                  std::string::npos);
        }
        CHECK(reporter.Final(start + std::chrono::seconds(51), false, counters).empty());
    }
    {
        Stats::Counters counters;
        Stats::Reporter reporter;
        CHECK(reporter.Poll(start, true, counters).empty());
        Add(counters.write_faults, 100);
        Add(counters.write_throughs, 40);
        Add(counters.write_through_bytes, 4096);
        CHECK(reporter.Poll(start + std::chrono::seconds(60), true, counters).size() == 1);
        CHECK(reporter.Final(start + std::chrono::seconds(75), true, counters).empty());
        Add(counters.write_faults, 3);
        Add(counters.source_fallbacks, 1);
        const auto closed_lines = reporter.Final(start + std::chrono::seconds(90), true, counters);
        CHECK(closed_lines.size() == 1);
        if (!closed_lines.empty()) {
            const std::string* closed = &closed_lines[0];
            CHECK(closed->rfind("GPU Write-Through ON, window closed, last 15 s: 3 write faults, 0 GPU data downloads",
                                0) == 0);
            CHECK(closed->find("0 write-throughs (0.0 KiB, 0.0 ms), 1 fallbacks (1 GPU-modified source, 0 other)") !=
                  std::string::npos);
            CHECK(closed->find("session: 103 write faults, 0 GPU data downloads (0.0 ms waiting), 40 write-throughs "
                               "(4.0 KiB), 1 fallbacks") != std::string::npos);
        }
    }
}

std::string ReadSource(const char* relative) {
    std::ifstream in(std::string(ALN_SOURCE_DIR) + "/" + relative, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string Function(const std::string& source, const std::string& signature) {
    const auto start = source.find(signature);
    if (start == std::string::npos) {
        return {};
    }
    const auto end = source.find("\n}\n", start);
    return source.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

bool Has(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

// 15, 18: off by default the fault path is untouched; when on, textures and buffers see the same steps
// as a write fault, on the GPU thread.
void TestSources() {
    const std::string raster = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp");
    const std::string cache = ReadSource("gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp");
    const std::string tracker = ReadSource("gpu/shadps4/video_core/buffer_cache/memory_tracker.h");
    const std::string shim = ReadSource("gpu/shim/alngpu.cpp");
    const std::string runtime = ReadSource("src/runtime.c");

    const std::string fault = Function(raster, "bool Rasterizer::OnWriteFault(");
    CHECK(Has(fault, "if (!InvalidateGuestRange(addr, 8, assume_locks, VideoCore::BufferReadback::WriteFault))"));
    CHECK(Has(fault, "buffer_cache.ExtendWriteFault(addr);"));
    CHECK(!Has(fault, "GuestWriteThrough"));

    const std::string bulk = Function(raster, "bool Rasterizer::GuestBulkWrite(");
    CHECK(Has(bulk, "WriteThrough::Choose(dst, src, size, IsGpuSideThread(), is_gpu_modified)"));
    // ALN-SRRNAQ: the full overwrite is tried first, off the GPU thread, whatever the experiment; then only with it on.
    CHECK(bulk.find("WriteThrough::IsFullOverwrite(") < bulk.find("if (!write_through) {"));
    CHECK(bulk.find("if (!write_through) {") < bulk.find("WriteThrough::Choose("));
    CHECK(Has(bulk, "!IsGpuSideThread() && OverwriteGpuPages(dst, src, value, size)"));
    const std::string overwrite = Function(raster, "bool Rasterizer::OverwriteGpuPages(");
    CHECK(Has(overwrite, "DrainDrawPipe();"));
    CHECK(Has(overwrite, "!IsMapped(dst, size) || memory->ClampRangeSize(dst, size) != size"));
    CHECK(overwrite.find("CaptureBytes(src, value, size)") < overwrite.find("buffer_cache.OverwriteGpuPages(dst, bytes)"));
    CHECK(overwrite.find("texture_cache.ResolveReadbacks(dst, size, false, VideoCore::ReadbackSource::CpuWrite)") <
          overwrite.find("buffer_cache.OverwriteGpuPages(dst, bytes)"));
    CHECK(overwrite.find("buffer_cache.OverwriteGpuPages(dst, bytes)") < overwrite.find("texture_cache.InvalidateMemory(dst, size);"));
    CHECK(Has(overwrite, "buffer_cache.ExtendWriteFault(dst);"));
    CHECK(Has(overwrite, "stats.full_overwrites.fetch_add(1") && Has(overwrite, "stats.full_overwrite_bytes.fetch_add(size"));
    const std::string drop = Function(cache, "bool BufferCache::OverwriteGpuPages(");
    CHECK(Has(drop, "liverpool->SendCommand<true>("));
    CHECK(drop.find("GuestWriteThrough::IsFullOverwrite(device_addr, nullptr,") < drop.find("memory->TryWriteBacking("));
    CHECK(drop.find("memory->TryWriteBacking(") < drop.find("gpu_modified_ranges.Subtract(covered.addr, covered.size);"));
    CHECK(drop.find("gpu_modified_ranges.Subtract(covered.addr, covered.size);") <
          drop.find("memory_tracker->UnmarkRegionAsGpuModified(covered.addr, covered.size);"));
    CHECK(drop.find("memory_tracker->UnmarkRegionAsGpuModified(covered.addr, covered.size);") <
          drop.find("memory_tracker->MarkRegionAsCpuModified(device_addr, bytes.size());"));
    CHECK(Has(bulk, "DrainDrawPipe();"));
    CHECK(Has(bulk, "!IsMapped(dst, size) || memory->ClampRangeSize(dst, size) != size"));
    CHECK(Has(bulk, "texture_cache.ResolveReadbacks(dst, size, false, VideoCore::ReadbackSource::CpuWrite)"));
    CHECK(Has(bulk, "texture_cache.InvalidateMemory(dst, size);"));
    CHECK(bulk.find("WriteGuestThrough(dst, bytes)") < bulk.find("texture_cache.InvalidateMemory(dst, size);"));

    const std::string write = Function(cache, "bool BufferCache::WriteGuestThrough(");
    CHECK(Has(write, "liverpool->SendCommand<true>("));
    CHECK(Has(write, "GuestWriteThrough::Apply("));
    CHECK(Has(write, "memory_tracker->MarkGuestWrite("));
    CHECK(Has(write, "memory->TryWriteBacking("));
    const std::string upload = Function(cache, "void BufferCache::UploadGuestRange(");
    CHECK(Has(upload, "EnsureResident(arena, first_block, last_block);"));
    CHECK(Has(upload, "UploadCopies(arena, copies, size)"));
    CHECK(Has(upload, "FollowMigration(arena, device_addr, size, first_block, last_block)"));

    const size_t index_guard = tracker.find("if (page_index >= NUM_HIGH_PAGES) {");
    CHECK(index_guard != std::string::npos && index_guard < tracker.find("auto* manager{top_tier[page_index]};"));

    const std::string mark = Function(tracker, "std::vector<GuestWriteThrough::Run> MarkGuestWrite(");
    CHECK(Has(mark, "std::scoped_lock lk{manager->lock};"));
    CHECK(Has(mark, "ChangeRegionState<Type::CPU, true>(run.addr, run.size)"));

    CHECK(Has(shim, "static const bool write_through = AlnSettings::Get().gpu_write_through.load();"));
    CHECK(Has(shim, "GuestBulkWrite(reinterpret_cast<VAddr>(dst), src, value, size, write_through)"));
    CHECK(!Has(shim, "if (write_through) {"));
    for (const char* call : {"guest_memset(", "guest_memcpy(", "guest_memmove("}) {
        const std::string body = Function(runtime, std::string("static ABI void *") + call);
        CHECK(body.find("guest_write_through(") < body.find("return mem"));
    }

    // The Issue #13 indicators are counted and reported whatever ALN_FRAME_STATS says.
    CHECK(Has(bulk, "stats.source_fallbacks.fetch_add(1"));
    CHECK(Has(bulk, "stats.write_throughs.fetch_add(1"));
    CHECK(Has(bulk, "stats.write_through_bytes.fetch_add(size"));
    CHECK(Has(bulk, "ScopedNs timer{stats.write_through_ns}"));
    size_t other = 0;
    for (size_t at = bulk.find("stats.other_fallbacks.fetch_add(1"); at != std::string::npos;
         at = bulk.find("stats.other_fallbacks.fetch_add(1", at + 1)) {
        ++other;
    }
    CHECK(other == 2);
    const std::string read = Function(cache, "void BufferCache::ReadMemory(");
    CHECK(Has(read, "stats.downloads.fetch_add(1"));
    CHECK(Has(read, "if (!is_write) {\n            stats.read_downloads.fetch_add(1"));
    CHECK(Has(read, "ScopedNs timer{stats.download_ns}"));
    CHECK(Has(read, "} else if (cause == BufferReadback::WriteFault) {\n            stats.write_fault_downloads.fetch_add(1"));
    CHECK(Has(read, "stats.invalidate_downloads.fetch_add(1"));
    CHECK(Has(raster, "buffer_cache.ReadMemory(addr, size, VideoCore::BufferReadback::CpuRead, assume_locks);"));
    // One waited download per scheduler.Finish(), only when something was recorded (DownloadBatch::Download).
    const std::string download = Function(cache, "struct BufferCache::DownloadOps {");
    const auto finish = download.find("cache.scheduler.Finish();");
    const auto waits = download.find("stats.download_waits.fetch_add(1");
    CHECK(waits != std::string::npos && waits < finish);
    CHECK(download.find("stats.download_bytes.fetch_add(bytes") < finish);
    CHECK(finish < download.find("AlnWriteThroughStats::AddWait(") &&
          download.find("AlnWriteThroughStats::AddWait(") < download.find("staging.buffer->Invalidate(staging.offset, bytes);"));
    const auto reclaim = cache.find("bool BufferCache::ReclaimForBacking(");
    CHECK(reclaim != std::string::npos && cache.find("scheduler.Finish();") < reclaim);
    CHECK(cache.find("scheduler.Finish();", reclaim) == cache.rfind("scheduler.Finish();"));
    const std::string pages = ReadSource("gpu/shadps4/video_core/page_manager.cpp");
    const auto fault_call = pages.find("const bool handled = rasterizer->OnWriteFault(addr, is_gpu_thread);");
    CHECK(fault_call != std::string::npos &&
          pages.find("counters.write_faults.fetch_add(1", fault_call) != std::string::npos);
    // Polled every vblank on the present thread, before anything returns early, and flushed when the window closes
    // (also when the frame rate summary is too short to print).
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    const std::string tick = Function(driver, "    void Tick(std::chrono::steady_clock::time_point now) {");
    const auto poll = tick.find("write_through_report_.Poll(now, write_through)");
    CHECK(Has(tick, "const bool write_through = AlnSettings::Get().gpu_write_through.load();"));
    CHECK(poll != std::string::npos && poll < tick.find("return;"));
    const auto closed = tick.find("write_through_report_.Final(now, write_through)");
    CHECK(closed != std::string::npos && closed > tick.find("if (report != AlnFrameReport::Report::Minute) {") &&
          closed < tick.find("final_summary.Done();"));
    const std::string flip = Function(driver, "bool VideoOutDriver::Flip(");
    CHECK(Has(flip, "flip_filter.Presents(") && !Has(flip, "write_through"));
    for (const std::string* text : {&raster, &cache, &pages, &driver}) {
        CHECK(!Has(*text, "AlnStats::write_through") && !Has(*text, "AlnStats::fault_downloads"));
    }
}

} // namespace

int main() {
    TestEligibility();
    TestSplitByPage();
    TestFullPageOverwrite();
    TestSmallWrites();
    TestDistinctPartsOfOnePage();
    TestReadAfterDownload();
    TestNeighboursAreNotRefreshed();
    TestLaterReadsOfUnrefreshedGpuData();
    TestReusedBuffer();
    TestUnmappedAndRemapped();
    TestCrossingPages();
    TestOrderingAndFallbacks();
    TestComparisonCatchesDiscardedGpuBytes();
    TestFullOverwriteDecision();
    TestFullOverwriteMatchesFaultPathNow();
    TestFullOverwriteRandomized();
    TestRandomized();
    TestTelemetry();
    TestWindowClosedTelemetry();
    TestSources();
    std::printf("gpu write-through tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
