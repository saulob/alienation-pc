// SPDX-License-Identifier: GPL-2.0-or-later
// Guest memcpy, memmove and memset into pages that hold GPU-modified data. Always: a write replacing every GPU-modified
// page its fault would download skips that download. What the game first fills its new buffers with (src/effect_counts.h),
// and as a developer experiment (ALN_DEV_GPU_WRITE_THROUGH=1) every other write: the bytes go into guest memory and
// exactly those bytes are uploaded to the arena. Free of Vulkan, tested headless.
#pragma once

#include <algorithm>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

#include "common/alignment.h"
#include "common/types.h"

namespace VideoCore::GuestWriteThrough {

/// The window a write fault downloads around the faulting address (BufferCache::ReadMemory).
inline constexpr u64 FAULT_DOWNLOAD_WINDOW = 512_KB;
/// Larger writes keep the fault path: their bytes are captured before anything is written.
inline constexpr u64 MAX_BYTES = 16_MB;

inline const char* StatusLine(bool enabled) {
    return enabled ? "GPU Write-Through: ON (experimental)" : "GPU Write-Through: OFF (default)";
}

inline bool Eligible(u64 addr, u64 size) {
    return size != 0 && size <= MAX_BYTES &&
           addr <= std::numeric_limits<u64>::max() - FAULT_DOWNLOAD_WINDOW - size;
}

struct Range {
    u64 addr;
    u64 size;
};

/// Where the fault path would refresh guest memory from the GPU for a write to [addr, addr + size).
inline Range FaultRefreshWindow(u64 addr, u64 size) {
    const u64 start = Common::AlignDown(addr, FAULT_DOWNLOAD_WINDOW);
    return {start, Common::AlignUp(addr + size, FAULT_DOWNLOAD_WINDOW) - start};
}

/// The part of [addr, addr + size) inside `window`; size 0 when they do not meet.
inline Range Intersect(u64 addr, u64 size, Range window) {
    const u64 start = std::max(addr, window.addr);
    const u64 end = std::min(addr + size, window.addr + window.size);
    return start < end ? Range{start, end - start} : Range{start, 0};
}

/// The whole pages inside [addr, addr + size); size 0 when there is none.
inline Range CoveredPages(u64 addr, u64 size, u64 page_size) {
    const u64 start = Common::AlignUp(addr, page_size);
    const u64 end = Common::AlignDown(addr + size, page_size);
    return start < end ? Range{start, end - start} : Range{start, 0};
}

/// True when the fault path would download only GPU data this write replaces: GPU-modified pages exist in the write's
/// whole pages and nowhere else in its download window, and the source holds none. Skipping that download changes no
/// byte the guest can see.
template <typename IsGpuModified>
bool IsFullOverwrite(u64 dst, const void* src, u64 size, u64 page_size, IsGpuModified&& is_gpu_modified) {
    if (!Eligible(dst, size) || size < page_size) {
        return false;
    }
    const Range covered = CoveredPages(dst, size, page_size);
    if (covered.size == 0 || !is_gpu_modified(covered.addr, covered.size)) {
        return false;
    }
    if (src && (!Eligible(reinterpret_cast<u64>(src), size) || is_gpu_modified(reinterpret_cast<u64>(src), size))) {
        return false;
    }
    const Range window = FaultRefreshWindow(dst, size);
    const u64 covered_end = covered.addr + covered.size;
    const u64 window_end = window.addr + window.size;
    const bool before = covered.addr > window.addr && is_gpu_modified(window.addr, covered.addr - window.addr);
    const bool after = window_end > covered_end && is_gpu_modified(covered_end, window_end - covered_end);
    return !before && !after;
}

enum class Path { FaultPath, SourceKeepsFaultPath, WriteThrough };

/// The checks before anything is written. A source the fault path's download would have refreshed keeps
/// that path, so the copy still reads the GPU's data.
template <typename IsGpuModified>
Path Choose(u64 dst, const void* src, u64 size, bool gpu_side_thread, IsGpuModified&& is_gpu_modified) {
    if (!Eligible(dst, size) || gpu_side_thread || !is_gpu_modified(dst, size)) {
        return Path::FaultPath;
    }
    if (!src) {
        return Path::WriteThrough;
    }
    const u64 from = reinterpret_cast<u64>(src);
    if (!Eligible(from, size)) {
        return Path::FaultPath;
    }
    const Range read = Intersect(from, size, FaultRefreshWindow(dst, size));
    return read.size != 0 && is_gpu_modified(read.addr, read.size) ? Path::SourceKeepsFaultPath
                                                                    : Path::WriteThrough;
}

struct Run {
    u64 addr;
    u64 size;
    bool gpu_modified;
};

/// [addr, addr + size) cut at page boundaries into runs of pages that agree on is_gpu_page(page).
template <typename IsGpuPage>
std::vector<Run> SplitByPage(u64 addr, u64 size, u64 page_size, IsGpuPage&& is_gpu_page) {
    std::vector<Run> runs;
    const u64 end = addr + size;
    for (u64 at = addr; at < end;) {
        const u64 page = Common::AlignDown(at, page_size);
        const u64 next = std::min(end, page + page_size);
        const bool gpu_modified = is_gpu_page(page);
        if (!runs.empty() && runs.back().gpu_modified == gpu_modified) {
            runs.back().size += next - at;
        } else {
            runs.push_back({at, next - at, gpu_modified});
        }
        at = next;
    }
    return runs;
}

/// What the guest call leaves at its destination, taken before any byte lands (memmove may overlap).
inline std::vector<u8> CaptureBytes(const void* src, int value, u64 size) {
    std::vector<u8> bytes(size, static_cast<u8>(value));
    if (src) {
        std::memcpy(bytes.data(), src, size);
    }
    return bytes;
}

/// Pages without GPU-modified data become CPU-modified before the bytes land, as after a write fault.
/// Pages with GPU-modified data stay so and receive exactly the written bytes; the GPU's other bytes there
/// are never replaced. False when the bytes could not be written: nothing is uploaded and the caller
/// writes them through the fault path.
template <typename MarkPages, typename WriteGuest, typename Upload>
bool Apply(u64 addr, std::span<const u8> bytes, MarkPages&& mark_pages, WriteGuest&& write_guest,
           Upload&& upload) {
    const std::vector<Run> runs = mark_pages(addr, u64{bytes.size()});
    if (!write_guest(addr, bytes)) {
        return false;
    }
    for (const Run& run : runs) {
        if (run.gpu_modified) {
            upload(run.addr, run.size);
        }
    }
    return true;
}

} // namespace VideoCore::GuestWriteThrough
