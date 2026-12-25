// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include "common/types.h"

namespace VideoCore {

/// Where guest writes keep hitting pages with GPU-modified data, that data is copied out with the submission that wrote it
/// and put in guest memory once the GPU is done, so a later write finds clean pages instead of waiting for a download.
/// A copy counts only while its bytes are the newest: a later GPU write to them cuts it. Free of Vulkan: `ops` records the
/// copies and owns the page tracking. IsHot and NoteUse belong to any thread, the rest to the thread that records.
template <typename Staging>
class ReadbackAhead {
public:
    static constexpr u64 WindowBytes = 512_KB; ///< what one write fault downloads
    static constexpr u64 PageBytes = 4_KB;     ///< of the page tracking
    static constexpr u64 Slots = 1024;
    static constexpr u64 IdleSubmissions = 240;
    static constexpr u64 MaxWindowBytes = 128_KB;
    static constexpr u64 MaxCaptureBytes = 1_MB;
    static constexpr std::size_t MaxPieces = 16384;
    static constexpr std::size_t MaxInFlight = 64;
    static constexpr u64 StagingAlignment = 64;

    struct Copy {
        VAddr start;
        u64 size;
        u64 staging_offset;
    };

    struct Stats {
        u64 captures = 0, captured_bytes = 0, landed_bytes = 0, superseded_bytes = 0, refused = 0;
    };

    [[nodiscard]] bool IsHot(VAddr address) const {
        const u64 window = address / WindowBytes;
        return slots[window % Slots].key.load(std::memory_order_relaxed) == window + 1;
    }

    /// The guest wrote to the window without waiting: it is worth copying further on.
    void NoteUse(VAddr address) {
        if (IsHot(address)) {
            slots[address / WindowBytes % Slots].last_use.store(submission.load(std::memory_order_relaxed),
                                                                std::memory_order_relaxed);
        }
    }

    /// The guest had to ask for GPU data of the window. False when another window in use has its place.
    bool MakeHot(VAddr address) {
        const u64 window = address / WindowBytes;
        Slot& slot = slots[window % Slots];
        const u64 key = slot.key.load(std::memory_order_relaxed);
        if (key != window + 1) {
            if (key != 0 && !Idle(slot)) {
                return false;
            }
            slot.key.store(window + 1, std::memory_order_relaxed);
            slot.dirty = false;
            MarkDirty(window);
        }
        slot.last_use.store(submission.load(std::memory_order_relaxed), std::memory_order_relaxed);
        return true;
    }

    /// The bytes change on the GPU from here on: copies made of them are old.
    void NoteGpuWrite(VAddr address, u64 size) {
        if (size == 0 || address > ~u64{0} - size) {
            return;
        }
        stats.superseded_bytes += Cut(address, address + size);
        const u64 first = address / WindowBytes;
        const u64 count = std::min<u64>((address + size - 1) / WindowBytes - first + 1, Slots);
        if (count == Slots) {
            for (const Slot& slot : slots) {
                const u64 key = slot.key.load(std::memory_order_relaxed);
                if (key > first && key <= (address + size - 1) / WindowBytes + 1) {
                    MarkDirty(key - 1);
                }
            }
            return;
        }
        for (u64 i = 0; i < count; ++i) {
            MarkDirty(first + i);
        }
    }

    /// Guest memory has the bytes now, or never needs them: copies of them must not land any more.
    void Drop(VAddr address, u64 size) {
        if (size != 0 && address <= ~u64{0} - size) {
            Cut(address, address + size);
        }
    }

    [[nodiscard]] bool HasDirty() const {
        return !dirty_windows.empty();
    }

    /// Records copies of the GPU-modified ranges of hot windows that no copy holds, `first` before the others. Ops:
    ///   ForEachGpuRange(start, end, f(start, end)), Request(bytes) -> Staging that is false when there is none,
    ///   Record(window_start, staging, copies) -> false when the window cannot be copied, Tick()
    template <typename Ops>
    void Capture(Ops&& ops, VAddr first = 0) {
        if (dirty_windows.empty() || batches.size() >= MaxInFlight) {
            return;
        }
        if (const auto it = std::ranges::find(dirty_windows, first / WindowBytes); it != dirty_windows.end()) {
            std::iter_swap(dirty_windows.begin(), it);
        }
        copies.clear();
        taken.clear();
        postponed.clear();
        u64 total = 0;
        for (const u64 window : dirty_windows) {
            Slot& slot = slots[window % Slots];
            if (slot.key.load(std::memory_order_relaxed) != window + 1) {
                continue;
            }
            slot.dirty = false;
            if (Idle(slot)) {
                slot.key.store(0, std::memory_order_relaxed);
                continue;
            }
            const std::size_t begin = copies.size();
            u64 bytes = total;
            ops.ForEachGpuRange(window * WindowBytes, (window + 1) * WindowBytes, [&](VAddr start, VAddr end) {
                Walk(start, end, [&](VAddr from, VAddr to, const Piece* piece) {
                    if (!piece) {
                        copies.push_back({from, to - from, bytes});
                        bytes = (bytes + (to - from) + StagingAlignment - 1) & ~(StagingAlignment - 1);
                    }
                });
            });
            if (copies.size() == begin) {
                continue;
            }
            if (bytes - total > MaxWindowBytes) {
                copies.resize(begin);
                slot.key.store(0, std::memory_order_relaxed);
                ++stats.refused;
                continue;
            }
            if (bytes > MaxCaptureBytes || pieces.size() + copies.size() > MaxPieces) {
                copies.resize(begin);
                postponed.push_back(window);
                continue;
            }
            total = bytes;
            taken.push_back({window, begin, copies.size()});
        }
        dirty_windows.clear();
        if (!taken.empty()) {
            Record(ops, total);
        }
        for (const u64 window : postponed) {
            MarkDirty(window);
        }
    }

    /// The submission that brings guest memory everything the GPU holds in [start, end), 0 when nothing is missing.
    /// Nothing when some of it was not copied.
    template <typename Ops>
    [[nodiscard]] std::optional<u64> RequiredTick(VAddr start, VAddr end, Ops&& ops) const {
        u64 tick = 0;
        bool copied = true;
        ops.ForEachGpuRange(start, end, [&](VAddr range_start, VAddr range_end) {
            Walk(range_start, range_end, [&](VAddr, VAddr, const Piece* piece) {
                copied &= piece != nullptr;
                if (piece) {
                    tick = std::max(tick, batches[piece->batch - batches.front().id].tick);
                }
            });
        });
        return copied ? std::optional{tick} : std::nullopt;
    }

    [[nodiscard]] bool InFlight() const {
        return !batches.empty();
    }
    [[nodiscard]] u64 OldestTick() const {
        return batches.front().tick;
    }

    /// Puts the copies of finished submissions in guest memory. Ops:
    ///   Invalidate(staging), WriteBack(address, staging, staging_offset, size) also ends the range's GPU tracking,
    ///   HasGpuRange(address, size), Clean(address, size) for pages left without GPU data, Release(staging)
    template <typename Ops>
    void Land(u64 completed_tick, Ops&& ops) {
        while (!batches.empty() && batches.front().tick <= completed_tick) {
            Batch& batch = batches.front();
            bool visible = false;
            for (const u64 window : batch.windows) {
                VAddr clean_from = 0;
                const VAddr end = (window + 1) * WindowBytes;
                for (auto it = pieces.lower_bound(window * WindowBytes); it != pieces.end() && it->first < end;) {
                    if (it->second.batch != batch.id) {
                        ++it;
                        continue;
                    }
                    if (!std::exchange(visible, true)) {
                        ops.Invalidate(batch.staging);
                    }
                    const VAddr start = it->first;
                    const u64 size = it->second.end - start;
                    ops.WriteBack(start, batch.staging, it->second.offset, size);
                    stats.landed_bytes += size;
                    landed.push_back({start, start + size});
                    it = pieces.erase(it);
                }
                for (const auto& [start, stop] : landed) {
                    clean_from = ForEachPageWithoutGpuData(std::max(clean_from, start & ~(PageBytes - 1)), stop, ops);
                }
                landed.clear();
            }
            ops.Release(batch.staging);
            batches.pop_front();
        }
    }

    /// ops.Clean for every run of pages of [start, end) that has no GPU-modified range; returns where the next page begins.
    template <typename Ops>
    static VAddr ForEachPageWithoutGpuData(VAddr start, VAddr end, Ops&& ops) {
        VAddr run = 0;
        VAddr page = start & ~(PageBytes - 1);
        for (; page < end; page += PageBytes) {
            const bool clean = !ops.HasGpuRange(page, PageBytes);
            if (clean && run == 0) {
                run = page;
            } else if (!clean && run != 0) {
                ops.Clean(run, page - run);
                run = 0;
            }
        }
        if (run != 0) {
            ops.Clean(run, page - run);
        }
        return page;
    }

    /// End of a guest submission: the unit in which windows go out of use.
    void EndSubmission() {
        submission.fetch_add(1, std::memory_order_relaxed);
    }

    [[nodiscard]] const Stats& GetStats() const {
        return stats;
    }
    [[nodiscard]] std::size_t LivePieces() const {
        return pieces.size();
    }
    [[nodiscard]] std::size_t BatchesInFlight() const {
        return batches.size();
    }

private:
    struct Slot {
        std::atomic<u64> key{0}; ///< window + 1, 0 when free
        std::atomic<u64> last_use{0};
        bool dirty = false; ///< in dirty_windows
    };
    struct Piece {
        VAddr end;
        u64 batch;
        u64 offset;
    };
    struct Batch {
        u64 id;
        u64 tick;
        Staging staging;
        std::vector<u64> windows;
    };
    struct TakenWindow {
        u64 window;
        std::size_t begin;
        std::size_t end;
    };

    [[nodiscard]] bool Idle(const Slot& slot) const {
        return submission.load(std::memory_order_relaxed) - slot.last_use.load(std::memory_order_relaxed) >=
               IdleSubmissions;
    }

    void MarkDirty(u64 window) {
        Slot& slot = slots[window % Slots];
        if (!slot.dirty && slot.key.load(std::memory_order_relaxed) == window + 1) {
            slot.dirty = true;
            dirty_windows.push_back(window);
        }
    }

    /// f(start, end, piece) over [start, end) in order; the piece is null where no copy holds the bytes.
    template <typename Func>
    void Walk(VAddr start, VAddr end, Func&& f) const {
        auto it = pieces.upper_bound(start);
        if (it != pieces.begin() && std::prev(it)->second.end > start) {
            --it;
        }
        while (start < end) {
            if (it == pieces.end() || it->first >= end) {
                f(start, end, static_cast<const Piece*>(nullptr));
                return;
            }
            if (it->first > start) {
                f(start, it->first, static_cast<const Piece*>(nullptr));
                start = it->first;
            }
            const VAddr stop = std::min(end, it->second.end);
            f(start, stop, &it->second);
            start = stop;
            ++it;
        }
    }

    u64 Cut(VAddr start, VAddr end) {
        u64 bytes = 0;
        auto it = pieces.lower_bound(start);
        if (it != pieces.begin() && std::prev(it)->second.end > start) {
            --it;
        }
        while (it != pieces.end() && it->first < end) {
            const VAddr from = it->first;
            const Piece piece = it->second;
            it = pieces.erase(it);
            if (from < start) {
                pieces.emplace_hint(it, from, Piece{start, piece.batch, piece.offset});
            }
            if (piece.end > end) {
                it = pieces.emplace_hint(it, end, Piece{piece.end, piece.batch, piece.offset + (end - from)});
            }
            bytes += std::min(end, piece.end) - std::max(start, from);
        }
        return bytes;
    }

    template <typename Ops>
    void Record(Ops& ops, u64 total) {
        const Staging staging = ops.Request(total);
        if (!staging) {
            ++stats.refused;
            for (const TakenWindow& window : taken) {
                postponed.push_back(window.window);
            }
            return;
        }
        std::vector<u64> windows;
        for (TakenWindow& window : taken) {
            const std::span ranges{copies.data() + window.begin, window.end - window.begin};
            if (ops.Record(window.window * WindowBytes, staging, ranges)) {
                windows.push_back(window.window);
            } else {
                slots[window.window % Slots].key.store(0, std::memory_order_relaxed);
                window.end = window.begin;
                ++stats.refused;
            }
        }
        const u64 id = ++last_batch;
        for (const TakenWindow& window : taken) {
            for (std::size_t i = window.begin; i < window.end; ++i) {
                pieces.emplace(copies[i].start, Piece{copies[i].start + copies[i].size, id, copies[i].staging_offset});
                stats.captured_bytes += copies[i].size;
            }
        }
        ++stats.captures;
        batches.push_back({id, ops.Tick(), staging, std::move(windows)});
    }

    std::array<Slot, Slots> slots{};
    std::atomic<u64> submission{0};
    std::vector<u64> dirty_windows;
    std::map<VAddr, Piece> pieces; ///< by start, disjoint, each within one window
    std::deque<Batch> batches;     ///< in submission order, ids without gaps
    u64 last_batch = 0;
    Stats stats;
    std::vector<Copy> copies;
    std::vector<TakenWindow> taken;
    std::vector<u64> postponed;
    std::vector<std::pair<VAddr, VAddr>> landed;
};

} // namespace VideoCore
