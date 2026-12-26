#pragma once
#include "common/types.h"

namespace Common {

// How a compute shader's reads of a 64-lane mask were translated for a narrower subgroup, by rising severity: from
// Divergent on, some lane gets a mask without the lanes of the other subgroups. Part of the stored shader entry.
enum class LaneMasks : u32 { None, Unread, Completed, CompletedEarlier, Divergent, NoSharedMemory, SubgroupWidth };

constexpr const char* LaneMasksText(LaneMasks masks) noexcept {
    switch (masks) {
    case LaneMasks::None:
        return "none";
    case LaneMasks::Unread:
        return "never read";
    case LaneMasks::Completed:
        return "complete";
    case LaneMasks::CompletedEarlier:
        return "complete, taken before the branch";
    case LaneMasks::Divergent:
        return "INCOMPLETE in non-uniform control flow";
    case LaneMasks::NoSharedMemory:
        return "INCOMPLETE without shared memory left";
    case LaneMasks::SubgroupWidth:
        return "INCOMPLETE on this subgroup width";
    }
    return "unknown";
}

constexpr bool LaneMasksIncomplete(LaneMasks masks) noexcept {
    return masks >= LaneMasks::Divergent;
}

} // namespace Common
