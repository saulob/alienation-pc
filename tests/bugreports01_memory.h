// A particle pool only the GPU has written, copied back to the guest around the page of a guest write and uploaded again:
// the way of a record through the buffer cache's range set, or a copy of it with one change (bugreports01_mutants.cmake).
#pragma once

#include <algorithm>
#include <cstring>
#include <vector>

#include "common/types.h"

namespace BugReports01 {

inline constexpr u64 GuestPage = 4096;
inline constexpr u64 WrittenPage = 4;
inline constexpr u32 PoolPages = 8;

// `written` is what the GPU holds, `older` what the guest's memory still does; the result is the GPU's next copy.
template <typename Ranges>
std::vector<u32> PoolAfterCopies(const std::vector<u32>& written, const std::vector<u32>& older) {
    const u64 size = written.size() * sizeof(u32);
    std::vector<u32> guest = older;
    Ranges only_on_gpu;
    only_on_gpu.Add(0, size);
    const auto copy_back = [&](u64 begin, u64 bytes) {
        only_on_gpu.ForEachInRange(begin, bytes, [&](u64 from, u64 to) {
            std::memcpy(reinterpret_cast<u8*>(guest.data()) + from, reinterpret_cast<const u8*>(written.data()) + from,
                        to - from);
        });
        only_on_gpu.Subtract(begin, bytes);
    };
    copy_back(WrittenPage * GuestPage, GuestPage);
    copy_back(0, size);
    return guest;
}

} // namespace BugReports01

struct CopyVariant {
    const char* id;
    std::vector<u32> (*run)(const std::vector<u32>& written, const std::vector<u32>& older);
};

extern const CopyVariant CopyMutants[];
extern const u32 CopyMutantCount;
