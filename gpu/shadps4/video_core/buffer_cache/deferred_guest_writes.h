// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <mutex>
#include <span>
#include <utility>
#include <vector>
#include "common/types.h"

namespace VideoCore {

/// Guest memcpy, memmove and memset into pages that hold GPU-modified data. All their bytes are known, so guest memory has
/// them at once and the GPU's copy gets exactly them before it is used next: the guest waits for nothing and no other
/// byte of the page changes. The recording thread holds the lock while it moves GPU data to guest memory.
class DeferredGuestWrites {
public:
    static constexpr u64 MaxBytes = 64_KB;
    static constexpr u64 MaxPendingBytes = 4_MB;
    static constexpr std::size_t MaxPendingWrites = 4096;
    using Lock = std::unique_lock<std::recursive_mutex>;

    [[nodiscard]] Lock Hold() {
        return Lock{mutex};
    }

    [[nodiscard]] bool Pending() const {
        return pending.load(std::memory_order_acquire);
    }

    /// Any guest thread. False when nothing was kept and the caller has to write through the fault path.
    ///   write_guest(address, bytes) -> bool, before mark_pages(address, size) -> runs {addr, size, gpu_modified}: a page
    ///   the GPU takes over in between is found GPU-modified by mark_pages, and its bytes are kept for the GPU.
    template <typename WriteGuest, typename MarkPages>
    [[nodiscard]] bool Write(VAddr address, std::span<const u8> bytes, WriteGuest&& write_guest, MarkPages&& mark_pages) {
        const Lock lock{mutex};
        if (bytes.empty() || bytes.size() > MaxBytes || pending_bytes + bytes.size() > MaxPendingBytes ||
            writes.size() >= MaxPendingWrites || !write_guest(address, bytes)) {
            return false;
        }
        for (const auto& run : mark_pages(address, u64{bytes.size()})) {
            if (run.gpu_modified) {
                const auto part = bytes.subspan(run.addr - address, run.size);
                writes.push_back({run.addr, {part.begin(), part.end()}});
                pending_bytes += run.size;
            }
        }
        pending.store(!writes.empty(), std::memory_order_release);
        return true;
    }

    /// Recording thread, lock held: apply(address, bytes) in the order the guest wrote.
    template <typename ApplyWrite>
    void Apply(ApplyWrite&& apply) {
        const std::vector<Entry> taken = std::exchange(writes, {});
        pending_bytes = 0;
        pending.store(false, std::memory_order_relaxed);
        for (const Entry& write : taken) {
            apply(write.address, std::span<const u8>{write.bytes});
        }
    }

private:
    struct Entry {
        VAddr address;
        std::vector<u8> bytes;
    };
    std::recursive_mutex mutex;
    std::atomic<bool> pending{false};
    u64 pending_bytes = 0;
    std::vector<Entry> writes;
};

} // namespace VideoCore
