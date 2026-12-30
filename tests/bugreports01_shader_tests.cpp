// Six reports of version 0.3.0 that ended with a lost device (ALN-G88X4L, ALN-MQ2MMS, ALN-UT46H3, ALN-Q9NHM3,
// ALN-Z4QR4W and ALN-92UYZJ) name the compute shaders of the ticks the GPU had not finished. The spawn loops among them
// that issue #26 did not end are run here, built by hand and read from the prepared builds, on records their effects
// write and on records no effect writes; each property is also checked on copies of the passes with one change. No log
// holds the records the GPU had: the ones here are made up, and what they show is what the shaders do with such records,
// not what happened.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <fmt/format.h>

#include "bugreports01_loops.h"
#include "bugreports01_memory.h"
#include "bugreports01_reports.h"
#include "issue26_check.h"
#include "issue26_trace.h"
#include "video_core/buffer_cache/range_set.h"
#include "video_core/pipeline_cache_policy.h"

// The recompiler passes read the runtime toggles.
extern "C" std::uint64_t runtime_disabled_optimizations = 0;

namespace {

using namespace BugReports01;

constexpr float Inf = std::numeric_limits<float>::infinity();
constexpr float Nan = std::numeric_limits<float>::quiet_NaN();
constexpr u32 Endless = 0x7FFFFFFF;
constexpr const char* BeforeThisLot = "as-issue-26-left-it";
constexpr const char* DeadEdgeRefused = "dead-edge-refuses-the-loop";

constexpr u32 Bits(float value) {
    return std::bit_cast<u32>(value);
}

template <typename Shape, typename... Args>
Outcome Run(const SpawnPasses& passes, const Input& in, Args... args) {
    Shape shader{args...};
    passes.bound(shader.program);
    return RunShader(shader, in);
}

std::string Ends(const Outcome& out, const std::string& what) {
    if (!out.error.empty()) {
        return what + ": " + out.error;
    }
    return out.capped == 0 ? std::string{}
                           : fmt::format("{}: {} lane(s) still looping after {} iterations", what, out.capped,
                                         out.iterations);
}

std::string Same(const Outcome& before, const Outcome& after, const std::string& what) {
    if (!before.error.empty() || !after.error.empty()) {
        return what + ": " + before.error + after.error;
    }
    if (after == before) {
        return {};
    }
    return fmt::format("{}: {} of {} records, {} of {} iterations, random state {}", what, after.records.size(),
                       before.records.size(), after.iterations, before.iterations,
                       after.kept == before.kept ? "kept" : "changed");
}

// Two pools in one loop.

constexpr u32 AnyState = 0x9E3779B9;

std::vector<u32> PoolWords(u32 trips, float first_below, float second_above, u32 random = AnyState, u32 on = 1) {
    return {trips, random, Bits(first_below), Bits(second_above), on};
}

std::map<u32, u32> PoolCounters(u32 first, u32 second) {
    return {{0u, first}, {TwoPools::SecondCounter, second}};
}

const std::map<u32, u32> BothSpent = PoolCounters(TwoPools::FirstBudget, TwoPools::SecondBudget);

std::string BothPoolsSpentEnds(const SpawnPasses& passes) {
    // No draw takes from both pools in the first case, every other one does in the second.
    for (const auto& [below, above] : {std::pair{0.4f, 0.4f}, std::pair{0.75f, 0.25f}}) {
        const Input in{.words = PoolWords(Endless, below, above), .counters = BothSpent, .lanes = 4, .cap = 4096};
        if (std::string seen = Ends(Run<TwoPools>(passes, in), fmt::format("draws below {} and above {}", below, above));
            !seen.empty()) {
            return seen;
        }
    }
    return {};
}

std::string OneSpentPoolLeavesTheOther(const SpawnPasses& passes) {
    for (const bool first_spent : {false, true}) {
        const Input in{.words = PoolWords(3000, 0.4f, 0.4f),
                       .counters = first_spent ? PoolCounters(TwoPools::FirstBudget, 0) : PoolCounters(0, 64)};
        const Outcome before = Run<TwoPools>(Untouched, in);
        const Outcome after = Run<TwoPools>(passes, in);
        const size_t budget = first_spent ? TwoPools::SecondBudget : TwoPools::FirstBudget;
        if (!before.error.empty() || !after.error.empty() || after.capped != 0) {
            return Describe(before) + "; " + Describe(after);
        }
        if (before.records.size() != budget || after.records != before.records) {
            return fmt::format("the {} pool spent: {} of {} records in the other one", first_spent ? "first" : "second",
                               after.records.size(), budget);
        }
    }
    return {};
}

std::string OrdinaryPoolLanesAreUntouched(const SpawnPasses& passes) {
    for (const u32 trips : {0u, 1u, 5u, 64u, 65u, 256u, 320u, 321u, 0x80000000u, 0xFFFFFFFFu}) {
        for (const auto& [first, second] : {std::pair{0u, 0u}, std::pair{250u, 60u}, std::pair{256u, 64u},
                                            std::pair{0xFFFFFFF0u, 0xFFFFFFF0u}}) {
            for (const auto& [order, seed] : {std::pair{Order::Serial, 1ull}, std::pair{Order::RoundRobin, 1ull},
                                              std::pair{Order::Random, 1ull}, std::pair{Order::Random, 2ull}}) {
                const Input in{.words = PoolWords(trips, 0.5f, 0.4f), .counters = PoolCounters(first, second),
                               .lanes = 3, .order = order, .seed = seed};
                std::string seen = Same(Run<TwoPools>(Untouched, in), Run<TwoPools>(passes, in),
                                        fmt::format("{:#x} trips, counters {:#x} and {:#x}, {}, seed {}", trips, first,
                                                    second, NameOf(order), seed));
                if (!seen.empty()) {
                    return seen;
                }
            }
        }
    }
    return {};
}

// 34 of the 2^32 random states never reach a draw above 0.95 (issue26_shader_tests.cpp); one of them is its own next.
constexpr u32 StuckState = 0x4e045a62;
constexpr u32 RejectedStates[] = {StuckState, 0x1b38c6eb, 0x0cb2a2cc};

std::string RepeatingDrawsEnd(const SpawnPasses& passes) {
    for (const u32 state : RejectedStates) {
        const Input in{.words = PoolWords(Endless, 0x1p-31f, 0.95f, state), .cap = 256};
        const Outcome out = Run<TwoPools>(passes, in);
        if (std::string seen = Ends(out, fmt::format("both pools free, random state {:#x}", state)); !seen.empty()) {
            return seen;
        }
        if (!out.records.empty()) {
            return fmt::format("state {:#x} is accepted {} times", state, out.records.size());
        }
    }
    return {};
}

std::string RejectedAppendsAreNoProgress(const SpawnPasses& passes) {
    const Input in{.words = PoolWords(Endless, 0.5f, 0.95f, StuckState), .counters = PoolCounters(256, 0), .cap = 256};
    return Ends(Run<TwoPools>(passes, in), "the first pool spent, the second out of reach");
}

std::string ImpossiblePoolsEnd(const SpawnPasses& passes) {
    for (const auto& [above, on] : {std::pair{1.0f, 1u}, std::pair{2.0f, 1u}, std::pair{Inf, 1u}, std::pair{Nan, 1u},
                                    std::pair{0.25f, 0u}}) {
        const Input in{.words = PoolWords(Endless, 0.75f, above, AnyState, on), .counters = PoolCounters(256, 0),
                       .lanes = 2, .cap = 4096};
        std::string seen = Ends(Run<TwoPools>(passes, in),
                                fmt::format("the first pool spent, the second for draws above {}{}", above,
                                            on ? "" : " and switched off"));
        if (!seen.empty()) {
            return seen;
        }
    }
    return {};
}

std::string PoolLoopKeepsItsIndex(const SpawnPasses& passes) {
    TwoPools shader{true};
    const size_t before = shader.InstCount();
    const u32 bounded = passes.bound(shader.program);
    return bounded == 0 && shader.InstCount() == before ? std::string{}
                                                        : fmt::format("{} loop(s) rewritten", bounded);
}

// The index alone decides.

using Curve = IndexDecides::Curve;

std::vector<u32> CurveWords(u32 trips, u32 first, float scale, float low, float high, float extra = 0.0f) {
    return {trips, first, Bits(scale), Bits(low), Bits(high), Bits(extra)};
}

struct CurveCase {
    const char* what;
    Curve curve;
    std::vector<u32> words;
};

std::string UnreachableRingEnds(const SpawnPasses& passes) {
    const CurveCase cases[] = {
        {"a ring between two steps", Curve::Ring, CurveWords(Endless, 0, 1.0f, 0.5f, 0.500001f)},
        {"a ring far outside", Curve::Ring, CurveWords(Endless, 0, 1.0f, 1.0e6f, 2.0e6f)},
        {"no width", Curve::Ring, CurveWords(Endless, 0, 1.0e-3f, 1.0f, 1.0f)},
        {"limits that are no numbers", Curve::Ring, CurveWords(Endless, 0, 1.0f, Nan, Nan)},
        {"infinite steps", Curve::Ring, CurveWords(Endless, 0, Inf, 1.0f, 2.0f)},
        {"a weighted ring between two steps", Curve::Weighted, CurveWords(Endless, 0, 1.0f, 50.0f, 50.0001f, 30.0f)},
        {"a root that runs out", Curve::RunsOut, CurveWords(Endless, 0, 1.0f, 0.0f, 0.0f, 1000.0f)},
        {"a square below nothing", Curve::CrossesZero, CurveWords(Endless, 0x80000000, 1.0f, 0.0f, 0.0f)},
        {"a value only the first iterations read", Curve::ReadInside,
         CurveWords(Endless, 0, 1.0f, 1.0f, 1000.0f, 100.0f)},
    };
    for (const CurveCase& c : cases) {
        const Outcome out = Run<IndexDecides>(passes, {.words = c.words, .lanes = 2, .cap = 200}, c.curve);
        if (std::string seen = Ends(out, c.what); !seen.empty()) {
            return seen;
        }
        if (!out.records.empty()) {
            return fmt::format("{}: {} records", c.what, out.records.size());
        }
    }
    return {};
}

// Wherever the few accepted indices are, a lane that wants far more than the pool holds still finds each of them.
std::string EveryRingRecordIsFound(const SpawnPasses& passes, Curve curve) {
    constexpr u32 Trips = 20000;
    for (u32 n = 0; n < 24; ++n) {
        // Between two values that are read and differ nothing is skipped, so those have to follow within the budget.
        const u32 at = 3 + n * (curve == Curve::ReadInside ? 10 : n * 31);
        const u32 width = 1 + n % 3;
        std::vector<u32> words;
        switch (curve) {
        case Curve::Ring:
            words = CurveWords(Trips, 0, 1.0f, std::sqrt(float(at) - 0.5f), std::sqrt(float(at + width) - 0.5f));
            break;
        case Curve::Weighted:
            words = CurveWords(Trips, 0, 1.0f, std::sqrt(float(at) - 0.5f), std::sqrt(float(at + width) - 0.5f),
                               std::sqrt(float(at + width) - 0.5f));
            break;
        case Curve::RunsOut:
            words = CurveWords(Trips, 0, 1.0f, 0.0f, std::sqrt(float(width) + 0.5f), float(at + width));
            break;
        case Curve::CrossesZero:
            words = CurveWords(Trips, 0u - at, 1.0f, 0.0f, float(width * width) + 0.5f);
            break;
        case Curve::ReadInside:
            words = CurveWords(Trips, 0, 1.0f, 1.0f, float(at) - 0.5f, float(at + width) - 0.5f);
            break;
        case Curve::Wave:
            return "a wave has no single ring";
        }
        const Input in{.words = words, .cap = 1u << 16};
        const Outcome before = Run<IndexDecides>(Untouched, in, curve);
        const Outcome after = Run<IndexDecides>(passes, in, curve);
        if (!before.error.empty() || !after.error.empty() || before.capped + after.capped != 0) {
            return Describe(before) + "; " + Describe(after);
        }
        if (before.records.empty() || after.records != before.records || after.counters != before.counters) {
            return fmt::format("{} of {} records around index {}", after.records.size(), before.records.size(),
                               curve == Curve::CrossesZero ? 0 : at);
        }
        if (at > 2000 && before.iterations <= after.iterations) {
            return fmt::format("nothing skipped in {} iterations", after.iterations);
        }
    }
    return {};
}

std::string RisingRingIsFound(const SpawnPasses& passes) {
    for (const Curve curve : {Curve::Ring, Curve::Weighted, Curve::ReadInside}) {
        if (std::string seen = EveryRingRecordIsFound(passes, curve); !seen.empty()) {
            return seen;
        }
    }
    return {};
}

std::string RootThatRunsOutIsFound(const SpawnPasses& passes) {
    return EveryRingRecordIsFound(passes, Curve::RunsOut);
}

std::string RingAroundZeroIsFound(const SpawnPasses& passes) {
    return EveryRingRecordIsFound(passes, Curve::CrossesZero);
}

std::string FruitlessSearchEnds(const SpawnPasses& passes) {
    const CurveCase cases[] = {
        {"a wave that never gets there", Curve::Wave, CurveWords(Endless, 0, 0.05f, 0.0f, 2.0f)},
        {"values that all differ", Curve::ReadInside, CurveWords(Endless, 0, 1.0f, 1.0f, 1.0e30f, 1.0e9f)},
    };
    for (const CurveCase& c : cases) {
        const Outcome out = Run<IndexDecides>(passes, {.words = c.words, .lanes = 2, .cap = 1024}, c.curve);
        if (std::string seen = Ends(out, c.what); !seen.empty()) {
            return seen;
        }
        if (!out.records.empty() || out.iterations != IndexDecides::Budget) {
            return fmt::format("{}: {} records, {} iterations", c.what, out.records.size(), out.iterations);
        }
    }
    return {};
}

std::string SparseSearchFillsThePool(const SpawnPasses& passes) {
    const Input in{.words = CurveWords(20000, 0, 0.05f, 0.0f, 0.99f), .cap = 1u << 16};
    const Outcome before = Run<IndexDecides>(Untouched, in, Curve::Wave);
    const Outcome after = Run<IndexDecides>(passes, in, Curve::Wave);
    if (!before.error.empty() || !after.error.empty() || before.capped + after.capped != 0) {
        return Describe(before) + "; " + Describe(after);
    }
    return before.records.size() == IndexDecides::Budget && after.records == before.records
               ? std::string{}
               : fmt::format("{} of {} records along the wave", after.records.size(), before.records.size());
}

std::string OrdinaryCurveLanesAreUntouched(const SpawnPasses& passes) {
    for (const u32 trips : {0u, 1u, 200u, IndexDecides::Budget, IndexDecides::Budget + 1, 0x80000000u, 0xFFFFFFFFu}) {
        for (const u32 start : {0u, 250u, 256u, 0xFFFFFFFAu}) {
            for (const Order order : {Order::Serial, Order::RoundRobin, Order::Random}) {
                const Input in{.words = CurveWords(trips, 0, 0.01f, 0.5f, 0.9f), .counters = {{0u, start}}, .lanes = 3,
                               .order = order};
                for (const Curve curve : {Curve::Ring, Curve::Wave}) {
                    std::string seen =
                        Same(Run<IndexDecides>(Untouched, in, curve), Run<IndexDecides>(passes, in, curve),
                             fmt::format("{:#x} trips from counter {:#x}, {}", trips, start, NameOf(order)));
                    if (!seen.empty()) {
                        return seen;
                    }
                }
            }
        }
    }
    return {};
}

// An inner loop hands its index on.

using Exit = HandsIndexOn::Exit;
using Inner = HandsIndexOn::Inner;

std::string StandingIndexEnds(const SpawnPasses& passes) {
    for (const Exit exit : {Exit::Plain, Exit::WithDeadEdge}) {
        const Input in{.words = {1000, 20}, .lanes = 2, .cap = 4096};
        const Outcome out = Run<HandsIndexOn>(passes, in, exit, Inner::Fixed);
        const char* what = exit == Exit::Plain ? "plain exit" : "exit with a dead edge";
        if (std::string seen = Ends(out, what); !seen.empty()) {
            return seen;
        }
        // The first round and the one that ends where it began, both whole.
        if (out.records.size() != 2 * 2 * 20) {
            return fmt::format("{}: {} records", what, out.records.size());
        }
    }
    return {};
}

std::string SpentInnerLoopEnds(const SpawnPasses& passes) {
    constexpr u32 InnerTrips = 1u << 24;
    for (const Exit exit : {Exit::Plain, Exit::WithDeadEdge}) {
        const Input in{.words = {1000, InnerTrips}, .counters = {{0u, HandsIndexOn::Budget}}, .cap = 4096};
        const Outcome out = Run<HandsIndexOn>(passes, in, exit, Inner::Fixed);
        const char* what = exit == Exit::Plain ? "plain exit" : "exit with a dead edge";
        if (std::string seen = Ends(out, what); !seen.empty()) {
            return seen;
        }
        if (out.kept.at(0) != InnerTrips + 1) {
            return fmt::format("{}: the outer loop goes on from {:#x} instead of {:#x}", what, out.kept.at(0),
                               InnerTrips + 1);
        }
    }
    return {};
}

std::string OrdinaryRoundsAreUntouched(const SpawnPasses& passes) {
    for (const auto& [outer, inner] : {std::pair{15u, 20u}, std::pair{1u, 5u}, std::pair{0u, 9u}, std::pair{200u, 257u}}) {
        for (const u32 start : {0u, 250u, 256u}) {
            const Input in{.words = {outer, inner}, .counters = {{0u, start}}, .lanes = 3, .order = Order::RoundRobin};
            std::string seen = Same(Run<HandsIndexOn>(Untouched, in, Exit::Plain, Inner::Fixed),
                                    Run<HandsIndexOn>(passes, in, Exit::Plain, Inner::Fixed),
                                    fmt::format("{} around {}, counter {}", outer, inner, start));
            if (!seen.empty()) {
                return seen;
            }
        }
    }
    return {};
}

std::string TriedAgainIsNotStuck(const SpawnPasses& passes) {
    const Input in{.words = {40, AnyState}};
    return Same(Run<TriesAgain>(Untouched, in), Run<TriesAgain>(passes, in), "40 records, one draw in four accepted");
}

std::string InnerLoopThatChangesIsNotStuck(const SpawnPasses& passes) {
    const Input in{.words = {8, 0, 0, 0, 0, 0, 0, 0, 3, 3, 3, 9}};
    return Same(Run<HandsIndexOn>(Untouched, in, Exit::Plain, Inner::ByRound),
                Run<HandsIndexOn>(passes, in, Exit::Plain, Inner::ByRound), "inner loops of 3, 3, 3 and 9");
}

// A register used again.

using Slot = ReusedRegister::Slot;

std::string ReusedRegisterEnds(const SpawnPasses& passes) {
    constexpr u32 Held = 77;
    const Input spent{.words = {Endless, Held}, .counters = {{0u, 256u}}, .lanes = 4, .cap = 4096};
    if (std::string seen = Ends(Run<ReusedRegister>(passes, spent, Slot::Dropped), "the pool spent"); !seen.empty()) {
        return seen;
    }
    for (const u32 trips : {0u, 1u, 200u, 256u, 300u, 3000u, 0x80000000u}) {
        for (const u32 start : {0u, 250u, 256u, 1000u}) {
            const Input in{.words = {trips, Held}, .counters = {{0u, start}}, .lanes = 3};
            const Outcome before = Run<ReusedRegister>(Untouched, in, Slot::Dropped);
            const Outcome after = Run<ReusedRegister>(passes, in, Slot::Dropped);
            if (!before.error.empty() || !after.error.empty() || before.capped != 0 || after.capped != 0 ||
                after.records != before.records || after.counters != before.counters || after.kept != before.kept) {
                return fmt::format("{:#x} trips from counter {:#x}: {}; now {}", trips, start, Describe(before),
                                   Describe(after));
            }
        }
    }
    return {};
}

std::string SlotReadLaterKeepsTheLoop(const SpawnPasses& passes) {
    ReusedRegister shader{Slot::ReadLater};
    const size_t before = shader.InstCount();
    const u32 bounded = passes.bound(shader.program);
    return bounded == 0 && shader.InstCount() == before ? std::string{}
                                                        : fmt::format("{} loop(s) rewritten", bounded);
}

std::string ReleasedBinariesAreRefused(const SpawnPasses& passes) {
    using PipelineCachePolicy::ShaderBinaryName;
    const HandBuilt gds;
    for (const u32 hash : {0x75b5dfe2u, 0x00ef4d71u, 0x5c7533eeu, 0x878fd566u, 0x262174e9u, 0x71a55369u, 0xde5cc361u,
                           0x8c0c9537u}) {
        const std::string name = ShaderBinaryName(hash, 0, passes.revision(gds.info));
        // 3 is in version 0.3.0; 4 ended the loops of issue #26 and none of these, 5 all but the last, 6 all of them.
        for (const u32 earlier : {0u, 1u, 2u, 3u, 4u, 5u, 6u}) {
            if (name == ShaderBinaryName(hash, 0, earlier)) {
                return fmt::format("the store answers with {}", name);
            }
        }
    }
    return {};
}

enum class Family { Pools, Curves, Nested, Registers, Store };

struct Proof : CounterProof {
    std::string (*check)(const SpawnPasses&);
    Family family;
};

constexpr const char* PoolsSpent = "a loop with two spent pools ends";
constexpr const char* PoolsLeft = "a spent pool does not end the lane while the other one has slots";
constexpr const char* PoolsOrdinary = "a lane that wants no more than both pools hold keeps every draw";
constexpr const char* PoolsRepeat = "a lane whose draws repeat without a record ends";
constexpr const char* PoolsRejected = "an append without a slot is no progress";
constexpr const char* PoolsImpossible = "a pool no draw can reach does not keep the lane";
constexpr const char* PoolsIndex = "a loop with two pools whose index is read later is not changed";
constexpr const char* CurveEnds = "a loop whose index never meets the condition ends";
constexpr const char* CurveRising = "every record of a ring is found";
constexpr const char* CurveRunsOut = "records before a root runs out of numbers are found";
constexpr const char* CurveZero = "records around index zero are found from a negative one";
constexpr const char* CurveFruitless = "a lane that finds no place in as many tries as the pool has slots ends";
constexpr const char* CurveSparse = "records far apart still fill the pool";
constexpr const char* CurveOrdinary = "a lane that wants no more than the pool holds skips nothing";
constexpr const char* NestedStands = "a loop whose index stands still ends";
constexpr const char* NestedSpent = "an inner loop ends with the pool and hands its last index on";
constexpr const char* NestedAgain = "an index tried again is not stuck";
constexpr const char* NestedByRound = "an inner loop that ends elsewhere later is not stuck";
constexpr const char* NestedOrdinary = "ordinary rounds of nested loops are not changed";
constexpr const char* RegisterEnds = "a loop whose slot only a dead edge hands on ends and keeps every record";
constexpr const char* RegisterRead = "a loop whose slot is read later is not changed";
constexpr const char* StoreRefuses = "SPIR-V of version 0.3.0 is not reused";

constexpr Proof Proofs[] = {
    {{BeforeThisLot, PoolsSpent, "still looping after 4096"}, BothPoolsSpentEnds, Family::Pools},
    {{"spent-pool-forgotten", PoolsSpent, "draws below 0.4 and above 0.4: 4 lane(s) still looping"}, BothPoolsSpentEnds,
     Family::Pools},
    {{"one-spent-pool-ends-the-lane", PoolsLeft, "of 256 records in the other one"}, OneSpentPoolLeavesTheOther,
     Family::Pools},
    {{"one-pool-counts-for-both", PoolsOrdinary, "random state changed"}, OrdinaryPoolLanesAreUntouched, Family::Pools},
    {{"repeating-draws-not-noticed", PoolsRepeat, "random state 0x4e045a62: 1 lane(s) still looping"}, RepeatingDrawsEnd,
     Family::Pools},
    {{"rejected-append-counts-as-progress", PoolsRejected, "1 lane(s) still looping"}, RejectedAppendsAreNoProgress,
     Family::Pools},
    {{"impossible-pool-keeps-the-lane", PoolsImpossible, "draws above 1: 2 lane(s) still looping"}, ImpossiblePoolsEnd,
     Family::Pools},
    {{"any-value-may-leave-two-pools", PoolsIndex, "1 loop(s) rewritten"}, PoolLoopKeepsItsIndex, Family::Pools},
    {{"index-decided-loop-left-alone", CurveEnds, "a ring between two steps: 2 lane(s) still looping"},
     UnreachableRingEnds, Family::Curves},
    {{"unread-value-stops-the-skip", CurveEnds, "only the first iterations read: 2 lane(s) still looping"},
     UnreachableRingEnds, Family::Curves},
    {{"far-end-not-looked-at", CurveRising, "records around index"}, RisingRingIsFound, Family::Curves},
    {{"skips-one-too-many", CurveRising, "records around index"}, RisingRingIsFound, Family::Curves},
    {{"formula-change-not-looked-at", CurveRising, "records around index"}, RisingRingIsFound, Family::Curves},
    {{"no-number-not-noticed", CurveRunsOut, "records around index"}, RootThatRunsOutIsFound, Family::Curves},
    {{"both-signs-alike", CurveZero, "records around index 0"}, RingAroundZeroIsFound, Family::Curves},
    {{"search-without-an-end", CurveFruitless, "a wave that never gets there: 2 lane(s) still looping"},
     FruitlessSearchEnds, Family::Curves},
    {{"misses-kept-after-an-append", CurveSparse, "of 256 records along the wave"}, SparseSearchFillsThePool,
     Family::Curves},
    {{"ordinary-lane-skips", CurveOrdinary, "iterations, random state kept"}, OrdinaryCurveLanesAreUntouched,
     Family::Curves},
    {{"standing-index-not-noticed", NestedStands, "plain exit: 2 lane(s) still looping"}, StandingIndexEnds,
     Family::Nested},
    {{"inner-loop-left-alone", NestedSpent, "plain exit: 1 lane(s) still looping"}, SpentInnerLoopEnds, Family::Nested},
    {{"dead-edge-counts-as-an-exit", NestedSpent, "exit with a dead edge: 1 lane(s) still looping"}, SpentInnerLoopEnds,
     Family::Nested},
    {{"inner-loop-ends-one-too-far", NestedSpent, "goes on from 0x1000002 instead of 0x1000001"}, SpentInnerLoopEnds,
     Family::Nested},
    {{"any-standing-index-ends", NestedAgain, "one draw in four accepted: "}, TriedAgainIsNotStuck, Family::Nested},
    {{"changing-inner-loop-is-stuck", NestedByRound, "inner loops of 3, 3, 3 and 9: "}, InnerLoopThatChangesIsNotStuck,
     Family::Nested},
    {{DeadEdgeRefused, RegisterEnds, "the pool spent: 4 lane(s) still looping after 4096"}, ReusedRegisterEnds,
     Family::Registers},
    {{"slot-read-later-ignored", RegisterRead, "1 loop(s) rewritten"}, SlotReadLaterKeepsTheLoop, Family::Registers},
    {{"earlier-binaries-accepted", StoreRefuses, "the store answers with"}, ReleasedBinariesAreRefused, Family::Store},
};

void TestCounterProofs(const std::set<Family>& families) {
    std::map<std::string_view, std::string> baselines;
    const auto baseline = [&](const char* property, std::string (*check)(const SpawnPasses&)) {
        if (!baselines.contains(property)) {
            baselines[property] = CheckProperty(property, [&] { return check(SpawnPasses{}); });
        }
    };
    if (families.contains(Family::Nested)) {
        baseline(NestedOrdinary, OrdinaryRoundsAreUntouched);
    }
    CHECK(SpawnMutantCount == std::size(Proofs));
    for (const Proof& proof : Proofs) {
        if (!families.contains(proof.family)) {
            continue;
        }
        baseline(proof.property, proof.check);
        const SpawnPasses* passes = MutantPasses(proof.mutant);
        CHECK_SEEN(passes != nullptr, proof.mutant);
        if (passes) {
            CheckMutant(proof, baselines[proof.property], [&] { return proof.check(*passes); });
        }
    }
}

// What the passes add to these loops has to survive the SPIR-V back end as well.
void TestShapesEmit() {
    const auto count = [](HandBuilt& shader, const SpawnPasses& passes, spv::Op op) {
        passes.bound(shader.program);
        const Spirv spirv = Parse(RealShader::Emit(shader, 64));
        return std::ranges::count_if(spirv.ops, [&](const SpirvOp& at) { return at.op == op; });
    };
    const auto added = [&](const auto& build, spv::Op op) {
        return count(*build(), SpawnPasses{}, op) - count(*build(), Untouched, op);
    };
    const auto pools = [] { return std::make_unique<TwoPools>(); };
    CHECK_SEEN(added(pools, spv::Op::OpPhi) >= 4, fmt::format("{} OpPhi added", added(pools, spv::Op::OpPhi)));
    for (const Curve curve : {Curve::Ring, Curve::Weighted, Curve::RunsOut, Curve::CrossesZero, Curve::ReadInside,
                              Curve::Wave}) {
        const CheckedInput input(fmt::format("curve {}", int(curve)));
        const auto build = [curve] { return std::make_unique<IndexDecides>(curve); };
        CHECK(added(build, spv::Op::OpPhi) >= 3);
        CHECK(curve == Curve::Wave || added(build, spv::Op::OpIsNan) >= 1);
        CHECK(added(build, spv::Op::OpLoopMerge) == 0);
    }
    for (const Exit exit : {Exit::Plain, Exit::WithDeadEdge}) {
        const auto build = [exit] { return std::make_unique<HandsIndexOn>(exit, Inner::Fixed); };
        CHECK_SEEN(added(build, spv::Op::OpSelect) >= 2, fmt::format("{} OpSelect added", added(build, spv::Op::OpSelect)));
    }
    const auto reused = [] { return std::make_unique<ReusedRegister>(Slot::Dropped); };
    CHECK_SEEN(added(reused, spv::Op::OpPhi) >= 1, fmt::format("{} OpPhi added", added(reused, spv::Op::OpPhi)));
}

// The logs.

// Every compute shader the logs name, by the ticks of one report or of all.
std::set<u64> NamedShaders(const Report* only) {
    std::set<u64> named;
    for (const Report& report : Reports) {
        for (const Tick& tick : report.ticks) {
            if (!only || only == &report) {
                named.insert(tick.listed.begin(), tick.listed.end());
            }
        }
    }
    return named;
}

void TestReportsAreConsistent() {
    constexpr size_t Kept = 32; // of version 0.3.0
    std::set<u64> common(std::begin(Issue26::Shaders), std::end(Issue26::Shaders));
    for (const Report& report : Reports) {
        const CheckedInput input(report.id);
        const std::set<u64> named = NamedShaders(&report);
        std::erase_if(common, [&](u64 hash) { return !named.contains(hash); });
        u64 expected = report.completed;
        for (const Tick& tick : report.ticks) {
            CHECK(tick.tick == ++expected);
            const bool counted_only = tick.listed.empty() && tick.compute != 0;
            CHECK(counted_only || tick.listed.size() == tick.compute);
            CHECK(tick.newest.size() == (counted_only ? 0 : std::min<size_t>(tick.dispatches, Kept)));
            for (const Dispatch& dispatch : tick.newest) {
                CHECK(std::ranges::find(tick.listed, dispatch.cs) != tick.listed.end());
                CHECK((dispatch.x == 0) == (dispatch.y == 0) && (dispatch.x == 0) == (dispatch.z == 0));
            }
        }
        CHECK(expected == report.waited);
    }
    // In the ticks of all six and of issue #26: recorded there, which does not make them the cause.
    const std::set<u64> expected{0x1f91fd43, 0x28460670, 0x2d04be9f, 0x33cee6a1, 0x3687b8c5, 0x38a81d4d, 0x4855a58e,
                                 0x4f070cf0, 0x70c48c47, 0xa54f2e7f, 0xac5cc9fe, 0xc1505534, 0xd59a98e1};
    std::string seen;
    for (const u64 hash : common) {
        seen += fmt::format(" {:#010x}", hash);
    }
    CHECK_SEEN(common == expected, "in every report:" + seen);
}

// A spawner of the reports, or of the same shape, that issue #26 left without an end on some records.
struct Suspect {
    u32 hash;
    const char* pools;
    Family family;
    u32 bounded_before; // loops, with the passes of issue #26
    u32 bounded;
    u64 lanes;          // the ones that read the records
    std::map<u32, u32> nearly_spent; // by the word of the counter
    std::vector<Records> ordinary; // of the size the effects' own numbers give
    std::vector<Records> broken;   // no effect writes them
    const char* before = BeforeThisLot;
    bool ends_when_spent{};  // no random state to keep: a lane stops at a spent pool even if it wants little
    u32 first_release{};     // the same code in CUSA00062 1.00
};

std::vector<u32> Words(u32 count, float value) {
    return std::vector<u32>(count, Bits(value));
}

// cs 0x75b5dfe2: a row that names its parent, and the parent, which has to name itself.
Records RingRecords(float radius, float ring, u32 row = 1) {
    std::vector<u32> child = Words(7, 0.5f);
    child[5] = row;
    child[6] = 1;
    std::vector<u32> parent = Words(11, 0.5f);
    parent[3] = Bits(radius);
    parent[4] = Bits(ring);
    parent[10] = row;
    Records records(row + 1);
    records[0] = child;
    records[row] = parent;
    return records;
}

// cs 0x00ef4d71: how far the emitter moved and how fast it goes set the count.
Records TrailRecords(float cap, float speed, float age) {
    std::vector<u32> record = Words(19, 0.5f);
    record[0] = record[1] = record[2] = Bits(1.0f);
    record[10] = Bits(cap);
    record[11] = record[12] = record[13] = Bits(speed);
    record[14] = Bits(age);
    record[18] = 0;
    return Records(8, record);
}

// cs 0x71a55369: a radius, a density and a count.
Records AreaRecords(float radius, float density, u32 count) {
    std::vector<u32> record = Words(9, 0.5f);
    record[3] = Bits(radius);
    record[4] = Bits(density);
    record[8] = count;
    return {record};
}

// cs 0x5c7533ee: a radius and a density.
Records DiscRecords(float radius, float density) {
    return {{Bits(0.1f), Bits(0.2f), Bits(0.3f), Bits(radius), Bits(density), 1}};
}

// cs 0x878fd566: a row that names its parent, and the parent's length.
Records BeamRecords(float length, float time) {
    std::vector<u32> child = Words(11, 0.5f);
    child[8] = Bits(1.0f);
    child[9] = child[10] = 1;
    std::vector<u32> parent = Words(14, 0.5f);
    parent[4] = Bits(length);
    parent[5] = parent[6] = 0;
    parent[12] = Bits(time);
    parent[13] = 1;
    return {child, parent};
}

// cs 0x262174e9: a rate over the age of the effect.
Records BurstRecords(float rate, float age) {
    std::vector<u32> record = Words(17, 0.5f);
    record[2] = Bits(age);
    record[3] = Bits(1.0f);
    record[13] = Bits(rate);
    record[15] = 0;
    record[16] = 1;
    return {record};
}

// cs 0x8c0c9537: the last place of a particle, which names it, and the particle: 32 new ones for every unit between.
Records PathRecords(float distance) {
    std::vector<u32> last = Words(7, 0.5f);
    last[5] = 1;
    last[6] = 1;
    std::vector<u32> particle = Words(15, 0.5f);
    particle[0] = Bits(0.5f + distance);
    particle[14] = 1;
    return {last, particle};
}

std::vector<Suspect> Suspects() {
    constexpr u64 All = ~0ull;
    return {
        {0x75b5dfe2, "20096 and 64", Family::Curves, 1, 1, All, {{0u, 60u}, {1u, 20092u}},
         {RingRecords(0.5f, 0.5f), RingRecords(2.0f, 0.5f), RingRecords(5.0f, 0.5f)},
         {RingRecords(1.0e6f, 0.5f), RingRecords(Inf, 0.5f), RingRecords(200.0f, 5.0f)}},
        {0x00ef4d71, "8000, 8000 and 6400", Family::Pools, 1, 2, All, {{0u, 7996u}, {1u, 6396u}, {2u, 7996u}},
         {TrailRecords(8.0f, 4.0f, 0.5f), TrailRecords(40.0f, 30.0f, 0.2f)},
         {TrailRecords(1.0e5f, 1.0e5f, 0.5f), TrailRecords(1.0e9f, 1.0e9f, 0.1f)}},
        {0x71a55369, "30272", Family::Nested, 0, 2, All, {{0u, 30268u}},
         {AreaRecords(1.0f, 2.0f, 1), AreaRecords(5.0f, 8.0f, 2)},
         {AreaRecords(100.0f, 1.0f, 1), AreaRecords(100.0f, 1.0f, 0x20000000)}},
        {0x5c7533ee, "1536 and 1536", Family::Pools, 1, 2, All, {{1u, 1532u}, {2u, 1532u}},
         {DiscRecords(3.0f, 2.0f), DiscRecords(30.0f, 2.0f)}, {DiscRecords(1.0e6f, 1.0f), DiscRecords(Inf, 1.0f)}},
        {0x878fd566, "50048", Family::Curves, 1, 1, 0x7FFF, {{1u, 50044u}},
         {BeamRecords(2.0f, 0.5f), BeamRecords(20.0f, 0.3f)}, {BeamRecords(1.0e6f, 0.5f)}},
        {0x262174e9, "6400", Family::Curves, 1, 1, All, {{1u, 6396u}},
         {BurstRecords(10.0f, 0.5f), BurstRecords(200.0f, 0.3f)},
         {BurstRecords(1.0e9f, -1.0f), BurstRecords(1.0e5f, -2.0f)}},
        {0x8c0c9537, "15040 and 256", Family::Registers, 0, 1, All, {{0u, 252u}, {1u, 15036u}},
         {PathRecords(0.0f), PathRecords(2.0f), PathRecords(20.0f)}, {PathRecords(1.0e6f), PathRecords(Inf)},
         DeadEdgeRefused, true, 0x6b17daf4},
    };
}

// The counters of a run: free pools, pools with four slots left, spent pools.
RunConfig WithCounters(const Records& records, const Suspect& suspect, u32 fill) {
    constexpr u32 Spent = 1u << 20;
    RunConfig config = RecordConfig(records, fill == 0 ? 0 : Spent);
    if (fill == 1) {
        config.counter_starts = suspect.nearly_spent;
    }
    config.lane_mask = suspect.lanes;
    return config;
}

const char* const Fills[] = {"free", "nearly spent", "spent"};

void CheckSuspect(const char* build, const Suspect& suspect, u32 hash, const std::vector<u32>& code) {
    constexpr u64 Limit = 1u << 15;
    constexpr u64 Sample = 2000;
    const SpawnPasses* released = MutantPasses(suspect.before);
    CHECK(released != nullptr);
    if (!released) {
        return;
    }
    const CheckedInput input(fmt::format("{} cs {:#010x}", build, hash));
    const auto plain = Translate(code, hash, false, false, 32, 1024);
    const auto before = Translate(code, hash, true, false, 32, 1024, *released);
    const auto now = Translate(code, hash, true, false, 32, 1024);
    const auto wide = Translate(code, hash, true, false, 64, 1024);
    CHECK_SEEN(before->loops_bounded == suspect.bounded_before && now->loops_bounded == suspect.bounded &&
                   wide->loops_bounded == suspect.bounded,
               fmt::format("{} loop(s) with an end, {} before, {} on 64 lanes", now->loops_bounded,
                           before->loops_bounded, wide->loops_bounded));

    size_t written = 0;
    for (size_t n = 0; n < suspect.ordinary.size(); ++n) {
        for (u32 fill = 0; fill < std::size(Fills); ++fill) {
            for (const Order order : {Order::Serial, Order::RoundRobin,
                                      suspect.ends_when_spent ? Order::Keyed : Order::Random}) {
                const CheckedInput from(fmt::format("ordinary records {}, {} pools, {}", n, Fills[fill], NameOf(order)));
                RunConfig config = WithCounters(suspect.ordinary[n], suspect, fill);
                config.order = order;
                config.iteration_cap = Limit;
                const RunResult a = Interpreter{*plain->program, config}.Run();
                const RunResult b = Interpreter{*now->program, config}.Run();
                CHECK_SEEN(ErrorOf(a).empty() && ErrorOf(b).empty(), RealShader::Describe(a) + "; now " +
                                                                         RealShader::Describe(b));
                CHECK_SEEN(CappedLanes(a) == 0 && CappedLanes(b) == 0 && a.counters == b.counters,
                           RealShader::Describe(a) + "; now " + RealShader::Describe(b));
                auto expected = Particles(*plain->program, a);
                auto seen = Particles(*now->program, b);
                // A lane that stops at a spent pool writes what follows the loop before the others are done.
                if (suspect.ends_when_spent && fill != 0) {
                    std::ranges::stable_sort(expected, {}, &RealShader::Particle::lane);
                    std::ranges::stable_sort(seen, {}, &RealShader::Particle::lane);
                }
                CHECK_SEEN(expected == seen, FirstDifference(expected, seen));
                CHECK_SEEN(MostIterations(a) == MostIterations(b) ||
                               (suspect.ends_when_spent && fill != 0 && MostIterations(b) < MostIterations(a)),
                           fmt::format("{} iterations instead of {}", MostIterations(b), MostIterations(a)));
                CHECK_SEEN(b.unset_reads == 0 || a.unset_reads != 0,
                           fmt::format("{} operands read before anything wrote them", b.unset_reads));
                written += expected.size();
            }
        }
    }
    CHECK_SEEN(written != 0, "no ordinary record made a particle");

    u64 longest = 0;
    u32 endless = 0;
    for (size_t n = 0; n < suspect.broken.size(); ++n) {
        for (const u32 fill : {1u, 2u}) {
            const CheckedInput from(fmt::format("broken records {}, {} pools", n, Fills[fill]));
            RunConfig config = WithCounters(suspect.broken[n], suspect, fill);
            config.iteration_cap = Limit;
            const RunResult ends = Interpreter{*now->program, config}.Run();
            const RunResult ends_wide = Interpreter{*wide->program, config}.Run();
            CHECK_SEEN(ErrorOf(ends).empty() && CappedLanes(ends) == 0, RealShader::Describe(ends));
            CHECK_SEEN(Particles(*now->program, ends) == Particles(*wide->program, ends_wide) &&
                           ends.counters == ends_wide.counters,
                       "64 lanes: " + RealShader::Describe(ends_wide));
            longest = std::max(longest, MostIterations(ends));

            config.lane_mask &= 0x1111;
            config.iteration_cap = Sample;
            const RunResult spins = Interpreter{*before->program, config}.Run();
            CHECK_SEEN(ErrorOf(spins).empty() && CappedLanes(spins) != 0, "before: " + RealShader::Describe(spins));
            endless += CappedLanes(spins) != 0;

            // What one lane writes, slot by slot, is what the unchanged shader writes.
            config.lane_mask = 1;
            const auto original = Particles(*plain->program, Interpreter{*plain->program, config}.Run());
            config.iteration_cap = Limit;
            const auto alone = Particles(*now->program, Interpreter{*now->program, config}.Run());
            CHECK_SEEN(alone.size() >= original.size() && std::equal(original.begin(), original.end(), alone.begin()),
                       FirstDifference(original, alone));
        }
    }
    std::printf("  %s cs %#010x (pools of %s): %u loop(s) end, %u before; %zu ordinary records unchanged; on broken ones "
                "the longest lane ends after %llu iterations, before still looping after %llu in %u of %zu runs\n",
                build, hash, suspect.pools, now->loops_bounded, before->loops_bounded, written,
                static_cast<unsigned long long>(longest), static_cast<unsigned long long>(Sample), endless,
                2 * suspect.broken.size());
}

// Places each particle where the depth buffer shows a surface, so with the effect out of sight no iteration appends.
constexpr u32 PlacedOnScreen = 0xde5cc361;
constexpr u32 PlacedOnScreenBudget = 90176;

RunConfig NamedShaderConfig(u64 hash) {
    RunConfig config;
    config.separate_counters = true;
    config.iteration_cap = 1u << 15;
    if (hash == PlacedOnScreen) {
        config.lane_mask = 1;
        config.iteration_cap = 1u << 17;
    }
    return config;
}

void CheckUnseenEffect(const char* build, const std::vector<u32>& code) {
    const SpawnPasses* released = MutantPasses(BeforeThisLot);
    CHECK(released != nullptr);
    if (!released) {
        return;
    }
    const CheckedInput input(fmt::format("{} cs {:#010x} out of sight", build, PlacedOnScreen));
    // Position, count per area, radius.
    const Records records{{Bits(0.5f), Bits(0.5f), Bits(0.5f), 100, Bits(1.0e4f), 1, 1}};
    const auto before = Translate(code, PlacedOnScreen, true, false, 32, 1024, *released);
    const auto now = Translate(code, PlacedOnScreen, true, false, 32, 1024);
    RunConfig config = RecordConfig(records, 0);
    config.lane_mask = 1;
    config.iteration_cap = 2000;
    const RunResult spins = Interpreter{*before->program, config}.Run();
    CHECK_SEEN(ErrorOf(spins).empty() && CappedLanes(spins) == 1, "before: " + RealShader::Describe(spins));
    config.iteration_cap = 1u << 17;
    const RunResult ends = Interpreter{*now->program, config}.Run();
    CHECK_SEEN(ErrorOf(ends).empty() && CappedLanes(ends) == 0 && MostIterations(ends) == PlacedOnScreenBudget,
               RealShader::Describe(ends));
    std::printf("  %s cs %#010x out of sight: the lane ends after %llu iterations\n", build, PlacedOnScreen,
                static_cast<unsigned long long>(MostIterations(ends)));
}

struct LoopCount {
    u32 loops{};
    u32 appends{};
};

LoopCount CountLoops(const IR::Program& program) {
    LoopCount count;
    int depth = 0;
    for (const Node& node : program.syntax_list) {
        depth += node.type == Node::Type::Loop;
        depth -= node.type == Node::Type::Repeat;
        count.loops += node.type == Node::Type::Repeat;
        if (depth != 0 && node.type == Node::Type::Block) {
            for (const IR::Inst& inst : *node.data.block) {
                count.appends += std::string_view{IR::NameOf(inst.GetOpcode())}.starts_with("BufferAtomic");
            }
        }
    }
    return count;
}

// A shader the logs name, on memory of any content with its pools spent: every lane has to reach the end.
void CheckNamedShader(const char* build, u64 hash, const std::vector<u32>& code, bool detailed) {
    const SpawnPasses* released = MutantPasses(BeforeThisLot);
    CHECK(released != nullptr);
    if (!released) {
        return;
    }
    const CheckedInput input(fmt::format("{} cs {:#010x}", build, hash));
    const auto now = Translate(code, hash, true, false, 32, 1024);
    const LoopCount count = CountLoops(*now->program);
    if (count.loops == 0) {
        return;
    }
    const auto before = Translate(code, hash, true, false, 32, 1024, *released);
    CHECK_SEEN(now->loops_bounded >= before->loops_bounded,
               fmt::format("{} loop(s) with an end, {} before", now->loops_bounded, before->loops_bounded));
    u64 longest = 0;
    for (const u64 seed : {1ull, 2ull, 3ull}) {
        const CheckedInput from(fmt::format("memory of any content, seed {}, spent pools", seed));
        RunConfig config = NamedShaderConfig(hash);
        config.emitter = [seed](u32 index, u32 offset) { return Garbage(seed, index, offset); };
        config.counter_start = 1u << 20;
        const RunResult result = Interpreter{*now->program, config}.Run();
        CHECK_SEEN(ErrorOf(result).empty() && CappedLanes(result) == 0, RealShader::Describe(result));
        longest = std::max(longest, MostIterations(result));
    }
    if (detailed && count.appends != 0) {
        std::printf("  %s cs %#010llx: %u loop(s), %u append(s) in them, %u end with their pools, %u before; the longest "
                    "lane runs %llu iterations\n",
                    build, static_cast<unsigned long long>(hash), count.loops, count.appends, now->loops_bounded,
                    before->loops_bounded, static_cast<unsigned long long>(longest));
    }
}

// Memory.

constexpr const char* WholeRecord = "a record copied back in pieces is the one the GPU wrote";

struct PoolCopy {
    std::vector<u32> written;
    std::vector<u32> older;
};

// The record that lies across the end of the page a guest write took back, over memory another effect used before.
constexpr u32 SplitRow = u32(WrittenPage * GuestPage / (11 * sizeof(u32)));

PoolCopy SplitPool() {
    constexpr u32 Words = u32(PoolPages * GuestPage / sizeof(u32));
    PoolCopy pool{std::vector<u32>(Words), std::vector<u32>(Words, Bits(1.0e6f))};
    const Records records = RingRecords(2.0f, 0.5f, SplitRow);
    for (u32 row = 0; row < Words / 11; ++row) {
        std::ranges::copy(records[SplitRow], pool.written.begin() + row * 11);
        pool.written[row * 11 + 10] = row;
    }
    return pool;
}

Records RecordsFrom(const std::vector<u32>& pool) {
    Records records = RingRecords(2.0f, 0.5f, SplitRow);
    records[SplitRow].assign(pool.begin() + SplitRow * 11, pool.begin() + (SplitRow + 1) * 11);
    return records;
}

std::string CopiesAreWhole(std::vector<u32> (*run)(const std::vector<u32>&, const std::vector<u32>&)) {
    const PoolCopy pool = SplitPool();
    const std::vector<u32> back = run(pool.written, pool.older);
    const auto [a, b] = std::ranges::mismatch(pool.written, back);
    if (a == pool.written.end()) {
        return {};
    }
    const std::vector<u32> record = RecordsFrom(back)[SplitRow];
    return fmt::format("word {} of the pool is {:#x}; record {} names itself {} and holds radius {}",
                       a - pool.written.begin(), *b, SplitRow, record[10], std::bit_cast<float>(record[3]));
}

void TestCopiedRecords() {
    constexpr auto Production = &PoolAfterCopies<VideoCore::RangeSet>;
    const std::string baseline = CheckProperty(WholeRecord, [&] { return CopiesAreWhole(Production); });
    CHECK(CopyMutantCount == 1);
    for (u32 i = 0; i < CopyMutantCount; ++i) {
        CheckMutant({CopyMutants[i].id, WholeRecord, "record 372 names itself 372 and holds radius 1000000"}, baseline,
                    [&] { return CopiesAreWhole(CopyMutants[i].run); });
    }
}

// The same record in the game's own spawner: whole it makes its few particles; with the radius of older memory, which
// the shader's own test of the record lets through, the lanes only end with the passes of this lot.
void CheckCopiedRecordInShader(const char* build, const std::vector<u32>& code) {
    constexpr u32 Hash = 0x75b5dfe2;
    const SpawnPasses* released = MutantPasses(BeforeThisLot);
    CHECK(released != nullptr);
    if (!released) {
        return;
    }
    const CheckedInput input(fmt::format("{} cs {:#010x} on a record copied back in pieces", build, Hash));
    const PoolCopy pool = SplitPool();
    const Records whole = RecordsFrom(PoolAfterCopies<VideoCore::RangeSet>(pool.written, pool.older));
    const Records mixed = RecordsFrom(CopyMutants[0].run(pool.written, pool.older));
    const auto before = Translate(code, Hash, true, false, 32, 1024, *released);
    const auto now = Translate(code, Hash, true, false, 32, 1024);
    const auto run = [](const Translated& shader, const Records& records, u64 cap) {
        RunConfig config = RecordConfig(records, 1u << 20);
        config.lane_mask = 0x1111;
        config.iteration_cap = cap;
        return Interpreter{*shader.program, config}.Run();
    };
    const RunResult ordinary = run(*before, whole, 2000);
    CHECK_SEEN(ErrorOf(ordinary).empty() && CappedLanes(ordinary) == 0 && MostIterations(ordinary) == 7,
               RealShader::Describe(ordinary));
    const RunResult spins = run(*before, mixed, 2000);
    CHECK_SEEN(ErrorOf(spins).empty() && CappedLanes(spins) == 4, "before: " + RealShader::Describe(spins));
    const RunResult ends = run(*now, mixed, 1u << 15);
    CHECK_SEEN(ErrorOf(ends).empty() && CappedLanes(ends) == 0, RealShader::Describe(ends));
}

struct Selection {
    const Report* report{};
    bool first_mission{};
};

bool Lists(const Report& report, u32 hash) {
    return NamedShaders(&report).contains(hash);
}

// Issue #8 names no shader. What a first mission can hand the spawners is memory no effect has written yet, and after a
// restart what the last attempt left.
void CheckFirstMission(const char* build, u64 hash, const std::vector<u32>& code) {
    const CheckedInput input(fmt::format("{} cs {:#010x}", build, hash));
    const auto now = Translate(code, hash, true, false, 32, 1024);
    const auto check = [&](const char* what, bool written, u32 start) {
        const CheckedInput from(fmt::format("{}, counters from {}", what, start));
        RunConfig config = NamedShaderConfig(hash);
        config.emitter = [written](u32 index, u32 offset) { return written ? Garbage(9, index, offset) : 0u; };
        config.counter_start = start;
        const RunResult result = Interpreter{*now->program, config}.Run();
        CHECK_SEEN(ErrorOf(result).empty() && CappedLanes(result) == 0, RealShader::Describe(result));
        CHECK_SEEN(written || MostIterations(result) < 64, RealShader::Describe(result));
    };
    check("memory nothing wrote", false, 0);
    check("memory nothing wrote", false, 1u << 20);
    check("memory of an earlier attempt", true, 1u << 20);
}

constexpr u32 OnlyIn106 = 0x878fd566; // the only one of the suspects

struct BuildShaders {
    std::string build;
    std::set<u64> own;  ///< the suspects found by the hash 1.06 gives them
    std::set<u64> same; ///< by their code
};

std::string SuspectsAreFound(const std::vector<BuildShaders>& builds, std::set<u64> BuildShaders::*found) {
    for (const BuildShaders& shaders : builds) {
        for (const Suspect& suspect : Suspects()) {
            const bool there = suspect.hash != OnlyIn106 || shaders.build == "CUSA00062-1.06";
            if ((shaders.*found).contains(suspect.hash) != there) {
                return fmt::format("cs {:#010x} is {}found in {}", suspect.hash, there ? "not " : "", shaders.build);
            }
        }
    }
    return {};
}

// A search by the hashes of 1.06 in every build has to be noticed: CUSA00062 1.00 has the code under others.
void TestSuspectsAreFound(const std::vector<BuildShaders>& builds) {
    constexpr const char* Property = "each build is searched for the suspects it has";
    const std::string baseline = CheckProperty(Property, [&] { return SuspectsAreFound(builds, &BuildShaders::same); });
    if (std::ranges::none_of(builds, [](const BuildShaders& b) { return b.build == "CUSA00062-1.00"; })) {
        return;
    }
    CheckMutant({"hashes-of-106-in-every-build", Property, "is not found in CUSA00062-1.00"}, baseline, [&] {
        MutationReached();
        return SuspectsAreFound(builds, &BuildShaders::own);
    });
}

void TestRealShaders(const Selection& selection, const std::set<Family>& families) {
    const std::vector<Suspect> suspects = Suspects();
    const std::set<u64> named = NamedShaders(selection.report);
    std::set<u64> wanted = named;
    for (const Suspect& suspect : suspects) {
        wanted.insert(suspect.hash);
        if (suspect.first_release != 0) {
            wanted.insert(suspect.first_release);
        }
    }
    constexpr u32 InOlderBuilds = 219;
    Codes reference;
    std::vector<BuildShaders> builds;
    for (const char* build : {"CUSA00062-1.06", "CUSA04430-1.00", "CUSA00062-1.00"}) {
        const auto stream = std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared" / build / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            std::printf("  SKIPPED %s: no prepared stream.dat\n", build);
            continue;
        }
        const Codes codes = CollectShaders(stream, wanted);
        const bool reported = std::string_view{build} == "CUSA00062-1.06";
        if (reported) {
            reference = codes;
        }
        const Codes same = std::string_view{build} == "CUSA00062-1.00" ? CollectSameShaders(stream, reference) : codes;
        u32 present = 0;
        for (const auto& [hash, code] : same) {
            present += named.contains(hash);
            try {
                if (selection.first_mission) {
                    CheckFirstMission(build, hash, code);
                } else if (named.contains(hash)) {
                    CheckNamedShader(build, hash, code, reported);
                }
            } catch (const std::exception& e) {
                std::printf("FAIL %s cs %#010llx: NOT ANALYSED, %s\n", build, static_cast<unsigned long long>(hash),
                            e.what());
                ++g_failures;
            }
        }
        CHECK_SEEN(reported ? present == named.size() : selection.report ? present != 0 : present == InOlderBuilds,
                   fmt::format("{} of {} named shaders in {}", present, named.size(), build));
        std::printf("  %s: %u of the %zu compute shaders the logs name\n", build, present, named.size());
        builds.push_back({build, {}, {}});
        for (const Suspect& suspect : suspects) {
            if (codes.contains(suspect.hash)) {
                builds.back().own.insert(suspect.hash);
            }
            const auto it = same.find(suspect.hash);
            if (it == same.end()) {
                continue;
            }
            builds.back().same.insert(suspect.hash);
            CHECK(reported || codes.contains(suspect.hash) || suspect.first_release == 0 ||
                  codes.contains(suspect.first_release));
            const bool wanted_here =
                selection.report ? Lists(*selection.report, suspect.hash) : families.contains(suspect.family);
            if (wanted_here && !selection.first_mission) {
                CheckSuspect(build, suspect, suspect.hash, it->second);
            }
        }
        if (const auto it = same.find(0x75b5dfe2);
            it != same.end() && (!selection.report || Lists(*selection.report, 0x75b5dfe2))) {
            CheckCopiedRecordInShader(build, it->second);
        }
        if (const auto it = same.find(PlacedOnScreen); it != same.end() && !selection.first_mission) {
            CheckUnseenEffect(build, it->second);
        }
    }
    if (!selection.report && !selection.first_mission) {
        TestSuspectsAreFound(builds);
    }
}

// Of the code alone: a branch back and an append to a GDS counter. A constant may look like either; the check of the
// shader then finds no loop.
bool LooksLikeSpawner(const std::vector<u32>& code) {
    const auto goes_back = [](u32 word) {
        const u32 op = (word >> 16) & 0x7F;
        return word >> 23 == 0x17F && op >= 2 && op <= 9 && (word & 0x8000) != 0;
    };
    const auto appends = [](u32 word) {
        return word >> 26 == 0x36 && ((word >> 17) & 1) != 0 && ((word >> 18) & 0xFF) == 62;
    };
    return std::ranges::any_of(code, goes_back) && std::ranges::any_of(code, appends);
}

bool EndsWithoutThePasses(u64 hash, const std::vector<u32>& code) {
    const auto plain = Translate(code, hash, true, false, 32, 1024, Untouched);
    RunConfig config = NamedShaderConfig(hash);
    config.emitter = [](u32 index, u32 offset) { return Garbage(1, index, offset); };
    config.counter_start = 1u << 20;
    config.lane_mask = 0x1111;
    return CappedLanes(Interpreter{*plain->program, config}.Run()) == 0;
}

// The spawners whose code is not the same in the three builds. No log names those of the older two.
void TestOwnSpawners() {
    constexpr const char* Builds[] = {"CUSA00062-1.06", "CUSA04430-1.00", "CUSA00062-1.00"};
    std::map<std::string_view, Codes> spawners;
    std::map<std::vector<u32>, std::set<std::string_view>> holders;
    for (const char* build : Builds) {
        const auto stream = std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared" / build / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            std::printf("  SKIPPED spawners of %s: no prepared stream.dat\n", build);
            continue;
        }
        Codes& found = spawners[build];
        ForEachBlock(stream, [&](const std::vector<u8>& block) {
            CodesInBlock(block, [&](u64 hash, std::vector<u32> code) {
                if (LooksLikeSpawner(code)) {
                    holders[WithoutOwnWord(code)].insert(build);
                    found.try_emplace(hash, std::move(code));
                }
            });
            return true;
        });
    }
    for (const auto& [build, codes] : spawners) {
        const std::string name{build};
        u32 own = 0;
        u32 endless = 0;
        for (const auto& [hash, code] : codes) {
            if (holders.at(WithoutOwnWord(code)).size() == std::size(Builds)) {
                continue;
            }
            ++own;
            try {
                CheckNamedShader(name.c_str(), hash, code, true);
                endless += !EndsWithoutThePasses(hash, code);
            } catch (const std::exception& e) {
                std::printf("FAIL %s cs %#010llx: NOT ANALYSED, %s\n", name.c_str(),
                            static_cast<unsigned long long>(hash), e.what());
                ++g_failures;
            }
        }
        CHECK_SEEN(own != 0 && endless != 0, fmt::format("{} spawners not in every build, {} endless without the passes",
                                                         own, endless));
        std::printf("  %s: %u spawners whose code is not in every build, %u of them endless without the passes\n",
                    name.c_str(), own, endless);
    }
}

// The loop shapes a report's ticks hold.
std::set<Family> FamiliesOf(const Report& report) {
    std::set<Family> families{Family::Store};
    for (const Suspect& suspect : Suspects()) {
        if (Lists(report, suspect.hash)) {
            families.insert(suspect.family);
        }
    }
    return families;
}

} // namespace

// Without arguments the whole lot; --report ALN-XXXXXX what one report's ticks hold; --first-mission what issue #8 can
// be asked about.
int main(int argc, char** argv) {
    Selection selection;
    std::set<Family> families{Family::Pools, Family::Curves, Family::Nested, Family::Registers, Family::Store};
    if (argc == 3 && std::string_view{argv[1]} == "--report") {
        const auto* report =
            std::ranges::find_if(Reports, [&](const Report& r) { return std::string_view{argv[2]} == r.id; });
        if (report == std::end(Reports)) {
            std::printf("FAIL no report %s\n", argv[2]);
            return 2;
        }
        selection.report = report;
        families = FamiliesOf(*report);
    } else if (argc == 2 && std::string_view{argv[1]} == "--first-mission") {
        selection.first_mission = true;
    } else if (argc != 1) {
        return 2;
    }
    TestReportsAreConsistent();
    TestCounterProofs(families);
    if (!selection.report) {
        TestShapesEmit();
    }
    if (!selection.report || Lists(*selection.report, 0x75b5dfe2)) {
        TestCopiedRecords();
    }
    TestRealShaders(selection, families);
    if (!selection.report && !selection.first_mission) {
        TestOwnSpawners();
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
