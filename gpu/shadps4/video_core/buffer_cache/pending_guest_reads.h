// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <vector>
#include "common/types.h"

namespace VideoCore {

/// Guest ranges that copies handed to the recording and copy threads have yet to read. All reads of
/// an epoch are done when Scheduler::WaitHostCopies returns, which starts the next one.
class PendingGuestReads {
public:
    void Add(u64 epoch, VAddr address, u64 size) {
        if (epoch != current_epoch) {
            current_epoch = epoch;
            ranges.clear();
        }
        ranges.push_back({address, address + size});
    }

    [[nodiscard]] bool Overlap(u64 epoch, VAddr address, u64 size) const {
        return epoch == current_epoch && std::ranges::any_of(ranges, [&](const Range& range) {
                   return range.start < address + size && address < range.end;
               });
    }

private:
    struct Range {
        VAddr start;
        VAddr end;
    };
    u64 current_epoch{};
    std::vector<Range> ranges;
};

} // namespace VideoCore
