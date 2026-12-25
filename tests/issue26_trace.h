// Submission histories shaped like issue #26, recorded through the GPU trace or through a copy of its source with one
// change made at build time (issue26_mutants.cmake).
#pragma once

#include <atomic>
#include <thread>
#include <vector>

#include "common/types.h"

namespace Issue26 {

inline constexpr u64 LostTick = 5377833;
inline constexpr u64 PresentTick = 91000;

// The compute shaders the report lists for that draw tick, in its order.
inline constexpr u32 Shaders[] = {
    0x446e75d5, 0x5c8cbb4b, 0x0f4f28d9, 0xe688ee6e, 0xcd193ba1, 0x2ece81fc, 0x99dc323f, 0x70c48c47,
    0x4f070cf0, 0xc1505534, 0x1f91fd43, 0xac5cc9fe, 0xe1bcafaa, 0x3af9bf92, 0xd4555d2b, 0x752efa32,
    0x32af9c25, 0x28460670, 0x38a81d4d, 0x6c68a23f, 0x50478daf, 0xd59a98e1, 0x33cee6a1, 0xa54f2e7f,
    0x2d04be9f, 0x4855a58e, 0x3687b8c5, 0x925a52cd, 0x90ed2d0e, 0xc56951eb, 0xc221ffa9, 0x0fbce462,
    0xdcb656ec, 0x6609289a, 0x8f454411, 0xe223c94d, 0xd2a1f015, 0xf945c4a7, 0x0b762202, 0xd3a7c64f,
};
inline constexpr u32 NumShaders = sizeof(Shaders) / sizeof(Shaders[0]);
static_assert(NumShaders == 40);

struct Dispatch {
    u64 cs{};
    u32 x{}, y{}, z{};
    u64 args{}; ///< guest address of an indirect dispatch's arguments, 0 for a direct one
    bool barrier{};
};

enum class Shape : u32 { Mixed, Direct, Indirect };

// The report lists only the shaders: these group counts, arguments and barriers only tell the dispatches apart.
constexpr Dispatch MakeDispatch(u32 i, Shape shape) {
    const bool indirect = shape == Shape::Indirect || (shape == Shape::Mixed && i % 5 == 3);
    return {
        .cs = i < NumShaders ? Shaders[i] : 0x10000u + i,
        .x = i + 1,
        .y = 1 + i % 3,
        .z = 1,
        .args = indirect ? 0xFFF000000000ull + i * 12ull : 0,
        .barrier = shape == Shape::Indirect || (shape == Shape::Mixed && i % 7 == 0),
    };
}

enum class Scenario : u32 {
    LostSubmission, ///< the 40 dispatches, a present submission recorded among them, two failures in a row
    FullHistory,    ///< as many dispatches as are kept
    OneTooMany,
    Wraparound,      ///< 1000 indirect dispatches behind barriers
    LongStall,       ///< 79 more submissions before the failure
    Neighbours,      ///< three unfinished submissions with 40, 3 and no dispatches
    ConcurrentWriters,
    Count,
};

inline constexpr u32 Writers = 4;
inline constexpr u32 DispatchesPerWriter = 30;

} // namespace Issue26

struct TraceVariant {
    const char* id;
    void (*run)(Issue26::Scenario);
};

extern const TraceVariant TraceMutants[];
extern const u32 TraceMutantCount;
