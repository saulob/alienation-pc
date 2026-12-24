// SPDX-License-Identifier: GPL-2.0-or-later
// Which code of the game writes to pages the GPU wrote (Issue #13): each such write can hold the game until the GPU is
// done. Counted by the image offset of the writing instruction, or of the caller when a library function writes.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace AlnWriteFaultSites {

inline std::atomic<std::uintptr_t> image{0};
inline std::atomic<std::uint64_t> image_size{0};

struct Site {
    std::atomic<std::uint32_t> offset{0};
    std::atomic<std::uint64_t> faults{0}, waits{0};
};
inline std::array<Site, 512> sites;
inline std::atomic<std::uint64_t> unplaced{0};

inline bool InImage(std::uintptr_t address) {
    const std::uintptr_t base = image.load(std::memory_order_relaxed);
    return base != 0 && address > base && address - base < image_size.load(std::memory_order_relaxed);
}

/// The image offset for a write at `rip`: its own, or the first return address into the image on the stack, looked for no
/// further than the page the stack pointer is in: the stack can end there.
inline std::uint32_t Offset(std::uintptr_t rip, const std::uintptr_t* stack) {
    const std::uintptr_t base = image.load(std::memory_order_relaxed);
    if (InImage(rip)) {
        return std::uint32_t(rip - base);
    }
    const std::size_t words = (4096 - (reinterpret_cast<std::uintptr_t>(stack) & 4095)) / sizeof(*stack);
    for (std::size_t i = 0; i < words; ++i) {
        if (!InImage(stack[i]) || stack[i] - base < 8) {
            continue;
        }
        const auto* after = reinterpret_cast<const std::uint8_t*>(stack[i]);
        // call rel32, call [rip+disp32] or call through a register or memory operand
        if (after[-5] == 0xe8 || after[-6] == 0xff || after[-3] == 0xff || after[-2] == 0xff) {
            return std::uint32_t(stack[i] - base);
        }
    }
    return 0;
}

inline void Add(std::uint32_t offset, std::uint64_t waits) {
    if (offset != 0) {
        for (std::size_t i = 0, at = (offset * 2654435761u) >> 23; i < sites.size(); ++i, at = (at + 1) % sites.size()) {
            Site& site = sites[at];
            std::uint32_t held = site.offset.load(std::memory_order_relaxed);
            if (held == 0 && site.offset.compare_exchange_strong(held, offset, std::memory_order_relaxed)) {
                held = offset;
            }
            if (held == offset) {
                site.faults.fetch_add(1, std::memory_order_relaxed);
                site.waits.fetch_add(waits, std::memory_order_relaxed);
                return;
            }
        }
    }
    unplaced.fetch_add(1, std::memory_order_relaxed);
}

/// The sites with the most GPU waits since the last call, per frame.
inline std::string Line(std::uint64_t frames) {
    static std::array<std::pair<std::uint64_t, std::uint64_t>, 512> last{};
    static std::uint64_t last_unplaced = 0;
    struct Row {
        std::uint32_t offset;
        std::uint64_t faults, waits;
    };
    std::vector<Row> rows;
    for (std::size_t i = 0; i < sites.size(); ++i) {
        const std::uint64_t faults = sites[i].faults.load(std::memory_order_relaxed),
                            waits = sites[i].waits.load(std::memory_order_relaxed);
        if (faults != last[i].first) {
            rows.push_back({sites[i].offset.load(std::memory_order_relaxed), faults - last[i].first, waits - last[i].second});
        }
        last[i] = {faults, waits};
    }
    const std::uint64_t lost = unplaced.load(std::memory_order_relaxed);
    const std::uint64_t unknown = lost - last_unplaced;
    last_unplaced = lost;
    if (rows.empty() && unknown == 0) {
        return {};
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return a.waits != b.waits ? a.waits > b.waits : a.faults > b.faults;
    });
    const double per = 1.0 / double(std::max<std::uint64_t>(frames, 1));
    std::string line = "Writes to pages the GPU wrote, GPU waits/faults a frame by game code:";
    char text[80];
    for (std::size_t i = 0; i < rows.size() && i < 12; ++i) {
        std::snprintf(text, sizeof(text), " %#x %.2f/%.2f", rows[i].offset, double(rows[i].waits) * per, double(rows[i].faults) * per);
        line += text;
    }
    std::snprintf(text, sizeof(text), "; %zu places, %.2f not placed", rows.size(), double(unknown) * per);
    return line + text;
}

} // namespace AlnWriteFaultSites
