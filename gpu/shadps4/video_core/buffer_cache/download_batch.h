// SPDX-License-Identifier: GPL-2.0-or-later
// GPU-modified ranges of one or more arenas brought back to guest memory with one staging allocation and one GPU wait.
// Free of Vulkan: BufferCache supplies the operations, tests supply a byte model.
#pragma once

#include <span>
#include <utility>
#include <boost/container/small_vector.hpp>

#include "common/types.h"

namespace VideoCore::DownloadBatch {

/// Staging offsets of consecutive copies never share a cache line.
inline constexpr u64 STAGING_ALIGNMENT = 64;

template <typename Arena>
struct Run {
    const Arena* arena;
    VAddr addr;
    u64 size;
};

struct Copy {
    u64 src_offset; ///< in the arena
    u64 dst_offset; ///< in the staging allocation
    u64 size;
};

struct Result {
    u64 bytes = 0;
    u32 runs = 0; ///< runs that had GPU data
};

/// Every copy is recorded before the single wait, and guest memory and the tracker change only after it. Ops:
///   ForEachGpuRange(addr, size, f): f(start, end) for each GPU-modified range of the run, taken out of tracking
///   Request(bytes) -> staging, Copy(arena, staging, copies), Wait(staging)
///   WriteBack(guest_addr, staging, staging_offset, size), Unmark(addr, size)
template <typename Arena, typename Ops>
Result Download(std::span<const Run<Arena>> runs, Ops&& ops) {
    boost::container::small_vector<Copy, 4> copies;
    boost::container::small_vector<std::pair<std::size_t, std::size_t>, 2> run_copies;
    u64 total = 0;
    for (const auto& run : runs) {
        const std::size_t first = copies.size();
        const VAddr base = run.arena->CpuAddr();
        ops.ForEachGpuRange(run.addr, run.size, [&](VAddr start, VAddr end) {
            const u64 src = start - base;
            const u64 size = end - start;
            // Consecutive GPU ranges of this run share one copy. Never across runs: a copy reads
            // one arena, and another run's offset is unrelated even when the numbers touch.
            if (copies.size() != first && copies.back().src_offset + copies.back().size == src) {
                copies.back().size += size;
                total = (copies.back().dst_offset + copies.back().size + STAGING_ALIGNMENT - 1) &
                        ~(STAGING_ALIGNMENT - 1);
                return;
            }
            copies.push_back({src, total, size});
            total += (size + STAGING_ALIGNMENT - 1) & ~(STAGING_ALIGNMENT - 1);
        });
        run_copies.emplace_back(first, copies.size());
    }
    if (total == 0) {
        return {};
    }
    Result result{total, 0};
    auto staging = ops.Request(total);
    for (std::size_t i = 0; i < runs.size(); ++i) {
        const auto [first, last] = run_copies[i];
        if (first != last) {
            ops.Copy(*runs[i].arena, staging, std::span<const Copy>{copies.data() + first, last - first});
            ++result.runs;
        }
    }
    ops.Wait(staging);
    for (std::size_t i = 0; i < runs.size(); ++i) {
        const auto [first, last] = run_copies[i];
        if (first == last) {
            continue;
        }
        const VAddr base = runs[i].arena->CpuAddr();
        for (std::size_t c = first; c < last; ++c) {
            ops.WriteBack(base + copies[c].src_offset, staging, copies[c].dst_offset, copies[c].size);
        }
        ops.Unmark(runs[i].addr, runs[i].size);
    }
    return result;
}

} // namespace VideoCore::DownloadBatch
