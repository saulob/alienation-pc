// SPDX-License-Identifier: GPL-2.0-or-later
// A warning that can repeat for every allocation under memory pressure: the first 16 in full, then every 512th with its
// running count, so a long stretch stays visible without filling the session log a Bug Report sends.
#pragma once
#include <atomic>
#include <cstdint>

namespace AlnLogRepeat {

inline bool ShouldLog(std::uint64_t occurrence) {
    return occurrence < 16 || occurrence % 512 == 0;
}

// The occurrence number of this event (0 for the first).
inline std::uint64_t Next(std::atomic<std::uint64_t>& counter) {
    return counter.fetch_add(1, std::memory_order_relaxed);
}

} // namespace AlnLogRepeat
