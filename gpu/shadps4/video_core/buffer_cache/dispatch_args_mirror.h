// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "common/types.h"

namespace VideoCore {

/// Indirect dispatch arguments the GPU writes. The guest CPU reads them back as plain memory a few frames later, which no
/// page protection reports, so every written value is copied to guest memory once the GPU is done with it.
/// Complete and Cancel may run on any thread; everything else belongs to the thread that records.
class DispatchArgsMirror {
public:
    static constexpr u32 ArgsBytes = 3 * sizeof(u32);
    static constexpr u32 Stride = 16; ///< of the copies in a batch
    static constexpr u64 UnusedSubmissions = 8;

    /// The arguments copied by one submission; an address becomes 0 when the guest takes its memory back first.
    using Batch = std::shared_ptr<std::vector<VAddr>>;

    void NoteDispatch(VAddr args) {
        known[args].last_dispatch = submission;
    }

    void NoteWrite(VAddr address, u64 size) {
        const VAddr end = address + size;
        auto it = known.upper_bound(address >= ArgsBytes ? address - ArgsBytes : 0);
        for (; it != known.end() && it->first < end; ++it) {
            it->second.written = true;
        }
    }

    /// How many arguments the GPU was given lately.
    [[nodiscard]] u64 Known() const {
        return known.size();
    }

    /// Takes the arguments written since the last call. `take(address)` records a copy, or returns false when the GPU no
    /// longer owns the memory. Null when there is nothing to copy.
    template <typename Take>
    [[nodiscard]] Batch EndSubmission(Take&& take) {
        auto batch = std::make_shared<std::vector<VAddr>>();
        for (auto it = known.begin(); it != known.end();) {
            auto& [address, args] = *it;
            if (args.written && take(address)) {
                batch->push_back(address);
            }
            args.written = false;
            it = submission - args.last_dispatch >= UnusedSubmissions ? known.erase(it) : std::next(it);
        }
        ++submission;
        if (batch->empty()) {
            return nullptr;
        }
        std::scoped_lock lock{pending_mutex};
        pending.push_back(batch);
        return batch;
    }

    /// The guest writes the range next, or already has newer contents: copies of it still under way are dropped.
    void Cancel(VAddr address, u64 size) {
        std::scoped_lock lock{pending_mutex};
        for (const auto& batch : pending) {
            for (VAddr& args : *batch) {
                if (args != 0 && args < address + size && address < args + ArgsBytes) {
                    args = 0;
                }
            }
        }
    }

    /// The GPU is done with the batch: `write(index, address)` for every copy still wanted, before a Cancel returns.
    template <typename Write>
    void Complete(const Batch& batch, Write&& write) {
        std::scoped_lock lock{pending_mutex};
        for (size_t index = 0; index < batch->size(); ++index) {
            if (const VAddr args = (*batch)[index]) {
                write(index, args);
            }
        }
        std::erase(pending, batch);
    }

private:
    struct Args {
        u64 last_dispatch{};
        bool written{};
    };
    std::map<VAddr, Args> known;
    u64 submission{};
    std::mutex pending_mutex;
    std::vector<Batch> pending;
};

} // namespace VideoCore
