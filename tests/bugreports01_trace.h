// The unfinished ticks of the five reports as submissions, and a device that is lost while a wait runs, played through the
// GPU trace and the tick waits or through copies of their sources with one change (bugreports01_mutants.cmake).
#pragma once

#include <iterator>

#include "bugreports01_reports.h"
#include "common/types.h"

namespace BugReports01 {

inline constexpr u32 NumReports = u32(std::size(Reports));
// After the reports: more unfinished submissions than the trace lists by shader.
inline constexpr u32 LongStall = NumReports;
inline constexpr u32 StallTicks = 12;
inline constexpr u64 FirstStalledTick = 2001;

// The logs only count the shaders of some ticks, and the dispatches before the newest 32: stand-ins tell those apart.
constexpr u32 ShaderOf(const Tick& tick, u32 n) {
    return tick.listed.empty() ? 0x10000u + u32(tick.tick % 256) * 256 + n : tick.listed[n];
}

constexpr Dispatch DispatchOf(const Tick& tick, u32 n) {
    const u32 older = tick.dispatches - u32(tick.newest.size());
    if (n >= older) {
        return tick.newest[n - older];
    }
    return {ShaderOf(tick, n % tick.compute), u16(1 + n), 1, 1};
}

constexpr Tick StalledTick(u32 n) {
    return {FirstStalledTick + n, 2, 0, 3, {}, {}};
}

struct WaitOutcome {
    u64 known{}; ///< the completed tick a report of the loss names
    u32 waits{};
};

} // namespace BugReports01

struct ReplayVariant {
    const char* id;
    void (*run)(u32 history);
};

extern const ReplayVariant ReplayMutants[];
extern const u32 ReplayMutantCount;

struct WaitVariant {
    const char* id;
    BugReports01::WaitOutcome (*run)(u64 known, u64 reached, u64 tick);
};

extern const WaitVariant WaitMutants[];
extern const u32 WaitMutantCount;
