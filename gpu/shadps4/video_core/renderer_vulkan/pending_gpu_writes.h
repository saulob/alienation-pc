// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <vector>
#include "common/types.h"

namespace Vulkan {

/// Guest ranges written by work the GPU command thread handed to the draw recording thread. A position is the end of the
/// packet that writes; `reached(position)` tells whether the recording thread has run it.
class PendingGpuWrites {
public:
    /// The writes noted until EndPacket belong to a packet that is still being put together: nobody can have run it.
    void BeginPacket() {
        in_packet = true;
    }

    void EndPacket(u64 position) {
        in_packet = false;
        for (auto& write : writes) {
            if (write.position == Unposted) {
                write.position = position;
            }
        }
    }

    void Note(VAddr address, u64 size, u64 head) {
        if (!size) {
            return;
        }
        const u64 position = in_packet ? Unposted : head;
        const VAddr end = address + size;
        lowest = std::min(lowest, address);
        highest = std::max(highest, end);
        // Draws write the same buffers over and over: an entry for the range only moves on.
        for (auto& write : writes) {
            if (address <= write.end && write.begin <= end) {
                write.begin = std::min(write.begin, address);
                write.end = std::max(write.end, end);
                write.position = position;
                return;
            }
        }
        writes.push_back({address, end, position});
    }

    template <typename Reached>
    [[nodiscard]] bool Overlaps(VAddr address, u64 size, Reached&& reached) {
        const VAddr end = address + size;
        if (writes.empty() || address >= highest || end <= lowest) {
            return false;
        }
        if ((++checks & 63) == 0) {
            DropReached(reached);
        }
        return std::ranges::any_of(writes, [&](const Write& write) {
            return address < write.end && write.begin < end && !reached(write.position);
        });
    }

    /// Whether guest memory holds what a read recorded now would see. The queued writes are looked at first: the recording
    /// thread marks a range GPU modified before its packet counts as reached.
    template <typename Reached, typename GpuModified>
    [[nodiscard]] bool GuestMemoryIsCurrent(VAddr address, u64 size, Reached&& reached, GpuModified&& gpu_modified) {
        return !Overlaps(address, size, reached) && !gpu_modified(address, size);
    }

private:
    struct Write {
        VAddr begin;
        VAddr end;
        u64 position;
    };
    static constexpr u64 Unposted = ~u64{0};

    template <typename Reached>
    void DropReached(Reached&& reached) {
        std::erase_if(writes, [&](const Write& write) { return reached(write.position); });
        lowest = ~VAddr{0};
        highest = 0;
        for (const auto& write : writes) {
            lowest = std::min(lowest, write.begin);
            highest = std::max(highest, write.end);
        }
    }

    std::vector<Write> writes;
    VAddr lowest = ~VAddr{0}, highest = 0;
    u32 checks = 0;
    bool in_packet = false;
};

} // namespace Vulkan
