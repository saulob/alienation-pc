// cs 0x898d5278, 0xc6ca9ba2 and 0x5a5761c1 have a spawn loop revision 6 of the pass left without an end on records with
// huge values. No report's unfinished ticks name them. Read from each prepared build, they run on ordinary and on broken
// records, and what each lane appends and writes is compared with the unchanged shader and with counts and places worked
// out here. cs 0x6bd822e2, which the same rule of the pass reaches, is held to the same checks.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "bugreports01_loops.h"
#include "issue26_check.h"
#include "video_core/pipeline_cache_policy.h"
#include "video_core/renderer_vulkan/vk_spirv_revision.h"

// The recompiler passes read the runtime toggles.
extern "C" std::uint64_t runtime_disabled_optimizations = 0;

namespace {

using namespace BugReports01;

constexpr float Inf = std::numeric_limits<float>::infinity();
constexpr float Nan = std::numeric_limits<float>::quiet_NaN();
constexpr u32 Wave = 64;
constexpr u64 Sample = 2000;    // iterations after which a lane counts as still looping
constexpr u64 Limit = 1u << 16; // more than any ordinary lane here needs
constexpr u32 LongSpent = 1u << 20;
constexpr const char* Revision6 = "as-revision-6-left-it";

constexpr u32 Bits(float value) {
    return std::bit_cast<u32>(value);
}

s32 Truncated(float value) {
    if (std::isnan(value)) {
        return 0;
    }
    return value >= 2147483648.0f ? INT32_MAX : value <= -2147483648.0f ? INT32_MIN : s32(value);
}

u32 TruncatedUnsigned(float value) {
    return std::isnan(value) || value <= 0.0f ? 0u : value >= 4294967296.0f ? UINT32_MAX : u32(value);
}

float Length(const std::vector<u32>& record, u32 word) {
    const auto square = [&](u32 k) {
        const float value = std::bit_cast<float>(record[word + k]);
        return value * value;
    };
    return std::sqrt(square(2) + (square(1) + square(0)));
}

// What one thread does in one loop, worked out from its record without the shader.
struct LoopWork {
    u32 pool;
    u32 appends; ///< per iteration
    u32 first;
    u64 iterations;
};

// A word of a particle that says from which iteration it is.
struct Mark {
    u32 offset;
    u32 word;
    u32 value;
};

struct Scene {
    const char* what;
    Records records; ///< of the first particles; the ones after them repeat these
};

struct Subject {
    u32 hash;
    u32 first_release; ///< the same code in CUSA00062 1.00
    const char* effect;
    u32 threads;          ///< of a workgroup, from the shader's own header
    u32 threads_per_record;
    u32 loops;
    u32 bounded_before;
    bool in_constants;    ///< its record is a constant buffer
    std::vector<u32> append_pools; ///< by append, in program order
    std::vector<u32> budgets;      ///< by pool
    std::vector<bool> keeps_draws; ///< by loop: the random state is read later
    std::vector<LoopWork> (*work)(const std::vector<u32>& record, u32 thread);
    std::vector<Mark> (*marks)(const std::vector<u32>& record, u32 loop, u32 index);
    std::vector<Scene> ordinary;
    std::vector<Scene> broken;
    std::vector<Scene> harmless; ///< broken as well, but no loop of theirs is long
    bool reached_by_rule{};      ///< the change for another shader ends this one too
};

// cs 0x898d5278: a direction (its length is the reach), half an angle, and the row's owner.
std::vector<u32> Cone(float x, float y, float z, float angle, u32 owner = 7) {
    std::vector<u32> record(12);
    record[7] = Bits(x);
    record[8] = Bits(y);
    record[9] = Bits(z);
    record[10] = Bits(angle);
    record[11] = owner;
    return record;
}

std::vector<LoopWork> ConeWork(const std::vector<u32>& record, u32 thread) {
    if (s32(record[11]) < 0) {
        return {};
    }
    const float reach = Length(record, 7);
    const s32 points = Truncated(25.0f * reach);
    const u32 share = (u32(points) + 63) >> 6;
    const u32 lane = thread & 63;
    const u32 first = lane * share;
    const s64 count = s64(std::min(points, s32(first + share))) - s32(first);
    const u32 area = TruncatedUnsigned(0.25f * (std::bit_cast<float>(record[10]) * (reach * reach)));
    const s32 inside = s32((area >> 6) + (lane < (area & 63)));
    const u64 along = u64(std::max<s64>(count, 0));
    return {{0, 2, first, along}, {1, 1, first, along}, {2, 1, 0, u64(std::max(inside, 0))}};
}

std::vector<Mark> ConeMarks(const std::vector<u32>& record, u32 loop, u32 index) {
    if (loop == 2) {
        return {{16, 3, 1}};
    }
    const float step = 1.0f / float(Truncated(25.0f * Length(record, 7)));
    return {{0, 3, Bits(float(s32(index)) * step)}, {16, 3, 1}};
}

// cs 0xc6ca9ba2: a place, a direction (its length is the reach), turns, a vector, sizes, a count and whether it lives.
std::vector<u32> Spiral(float x, float y, float z, u32 count, u32 alive = 1) {
    std::vector<u32> record(17, Bits(0.5f));
    record[0] = Bits(1.0f);
    record[1] = Bits(2.0f);
    record[2] = Bits(3.0f);
    record[3] = Bits(x);
    record[4] = Bits(y);
    record[5] = Bits(z);
    record[8] = Bits(9.0f);
    record[15] = count;
    record[16] = alive;
    return record;
}

const std::vector<u32> DeadBeam = Spiral(1.0f, 0.0f, 0.0f, 1, 0);

std::vector<LoopWork> SpiralWork(const std::vector<u32>& record, u32 thread) {
    if (record[16] == 0) {
        return {};
    }
    const s32 points = Truncated(30.0f * Length(record, 3));
    const u32 share = (u32(points) + 11) / 12;
    const u32 first = thread % 12 * share;
    const s64 count = s64(std::min(points, s32(first + share))) - s32(first);
    const auto trips = [&](u32 shift) { return u64(std::max(s32(record[15] << shift), 0)); };
    return {{0, 1, first, u64(std::max<s64>(count, 0))}, {1, 1, 0, trips(5)}, {1, 1, 0, trips(7)}};
}

std::vector<Mark> SpiralMarks(const std::vector<u32>& record, u32 loop, u32 index) {
    if (loop != 0) {
        return {{16, 0, 0}};
    }
    const float step = 1.0f / float(Truncated(30.0f * Length(record, 3)));
    return {{28, 1, Bits(float(s32(index)) * step)}};
}

// cs 0x5a5761c1: a place, a count and four words for each particle, in a constant buffer.
std::vector<u32> Grid(u32 count) {
    return {Bits(100.0f), Bits(20.0f), Bits(-30.0f), count, 11, 12, 13, 14};
}

std::vector<LoopWork> GridWork(const std::vector<u32>& record, u32) {
    return {{0, 1, 0, record[3]}};
}

std::vector<Mark> GridMarks(const std::vector<u32>& record, u32, u32 index) {
    const auto at = [&](u32 k) { return std::bit_cast<float>(record[k]); };
    return {{0, 0, Bits(-8.0f + (at(0) + float(index & 15)))},
            {0, 1, Bits(at(1) + float(index >> 4 & 15))},
            {0, 2, Bits(-8.0f + (at(2) + float(index >> 8)))},
            {0, 3, Bits(1000.0f)},
            {16, 0, record[4]},
            {16, 3, record[7]}};
}

// cs 0x6bd822e2: a count shared by 16 threads and the row's owner.
std::vector<u32> Burst(u32 count, u32 owner = 7) {
    return {0, 0, 0, count, 0, owner};
}

std::vector<LoopWork> BurstWork(const std::vector<u32>& record, u32 thread) {
    if (s32(record[5]) < 0) {
        return {};
    }
    return {{0, 1, 0, (record[3] >> 4) + ((thread & 15) < (record[3] & 15))}};
}

std::vector<Mark> BurstMarks(const std::vector<u32>&, u32, u32) {
    return {{16, 0, Bits(2.0f)}, {24, 3, 1}};
}

std::vector<Subject> Subjects() {
    return {
        {.hash = 0x898d5278, .first_release = 0xe8ebd68f, .effect = "two edges, a middle line and the area of a cone",
         .threads = 1024, .threads_per_record = 64, .loops = 3, .bounded_before = 2, .in_constants = false,
         .append_pools = {0, 0, 1, 2}, .budgets = {4096, 4096, 8192}, .keeps_draws = {false, false, false},
         .work = ConeWork, .marks = ConeMarks,
         .ordinary = {{"cones of the size of an attack",
                       {Cone(12.0f, 0.0f, 16.0f, 1.2f), Cone(0.0f, 0.0f, 12.5f, 1.5f), Cone(1.0f, 1.0f, 1.0f, 0.1f)}},
                      {"rows without an owner between them",
                       {Cone(5.0f, 0.0f, 0.0f, 1.0f, 0xFFFFFFFF), Cone(8.0f, 1.0f, 2.0f, 1.2f, 0)}},
                      {"a point, a cone shorter than a step and one of a single step",
                       {Cone(0.0f, 0.0f, 0.0f, 1.0f), Cone(0.03f, 0.0f, 0.0f, 1.0f), Cone(0.05f, 0.0f, 0.0f, 1.0f)}}},
         .broken = {{"a reach of a million", {Cone(1.0e6f, 0.0f, 0.0f, 0.5f)}},
                    {"an infinite reach", {Cone(0.0f, Inf, 0.0f, 0.5f)}},
                    {"a reach whose square is infinite", {Cone(1.0e30f, 0.0f, -1.0e30f, 0.5f)}},
                    {"a reach past every integer with no angle", {Cone(-1.0e9f, 0.0f, 0.0f, 0.0f)}},
                    {"a reach of a million with an angle that is no number", {Cone(1.0e6f, 0.0f, 0.0f, Nan)}}},
         .harmless = {{"a reach that is no number", {Cone(Nan, 0.0f, 1.0f, 0.5f)}},
                      {"an infinite angle", {Cone(1.0f, 0.0f, 0.0f, Inf)}},
                      {"a negative angle", {Cone(3.0f, 0.0f, 0.0f, -1.0f)}},
                      {"memory nothing wrote", {std::vector<u32>(12)}}}},
        {.hash = 0xc6ca9ba2, .first_release = 0x1d92192b, .effect = "a line wound around a beam, and two sprays of sparks",
         .threads = 768, .threads_per_record = 12, .loops = 3, .bounded_before = 2, .in_constants = false,
         .append_pools = {0, 1, 1}, .budgets = {8000, 8192}, .keeps_draws = {false, true, false},
         .work = SpiralWork, .marks = SpiralMarks,
         .ordinary = {{"beams across a room",
                       {Spiral(3.0f, 0.0f, 4.0f, 1), Spiral(0.0f, 0.5f, 12.0f, 0), Spiral(1.0f, 1.0f, 1.0f, 0),
                        Spiral(2.0f, 0.0f, 0.0f, 0), Spiral(0.3f, 0.0f, 0.1f, 0), Spiral(0.0f, 7.0f, 0.0f, 0)}},
                      {"dead rows between them", {Spiral(9.0f, 9.0f, 9.0f, 1, 0), Spiral(6.0f, 2.0f, 1.0f, 0)}},
                      {"no reach and a single step", {Spiral(0.0f, 0.0f, 0.0f, 0), Spiral(0.04f, 0.0f, 0.0f, 0)}}},
         .broken = {{"a reach of a million", {Spiral(1.0e6f, 0.0f, 0.0f, 1)}},
                    {"an infinite reach among dead rows",
                     {Spiral(0.0f, 0.0f, -Inf, 0), DeadBeam, DeadBeam, DeadBeam, DeadBeam, DeadBeam}},
                    {"an infinite reach in every row", {Spiral(0.0f, 0.0f, -Inf, 0)}},
                    {"a reach whose square is infinite", {Spiral(1.0e30f, 1.0e30f, 0.0f, 1)}},
                    {"a reach and a count of a million", {Spiral(1.0e6f, 0.0f, 0.0f, 1000000)}}},
         .harmless = {{"a reach that is no number", {Spiral(0.0f, Nan, 0.0f, 1)}},
                      {"a count that shifts to nothing", {Spiral(1.0f, 0.0f, 0.0f, 0x08000000)}},
                      {"a negative count", {Spiral(1.0f, 0.0f, 0.0f, 0xFF000000)}},
                      {"memory nothing wrote", {std::vector<u32>(17)}}}},
        {.hash = 0x5a5761c1, .first_release = 0xb1331f67, .effect = "a block of places on a 16 x 16 grid",
         .threads = 1, .threads_per_record = 1, .loops = 1, .bounded_before = 0, .in_constants = true,
         .append_pools = {0}, .budgets = {64}, .keeps_draws = {false}, .work = GridWork, .marks = GridMarks,
         .ordinary = {{"a row and a bit", {Grid(20)}}, {"none", {Grid(0)}}, {"one", {Grid(1)}},
                      {"one less than the pool", {Grid(63)}}, {"the whole pool", {Grid(64)}},
                      {"one more than the pool", {Grid(65)}}, {"far more than the pool", {Grid(1500)}}},
         .broken = {{"every bit of the count set", {Grid(0xFFFFFFFF)}},
                    {"a count of 2^31", {Grid(0x80000000)}},
                    {"the largest signed count", {Grid(0x7FFFFFFF)}},
                    {"a number with a fraction for a count", {Grid(Bits(1.0f))}},
                    {"no number for a count", {Grid(Bits(Nan))}}},
         .harmless = {{"memory nothing wrote", {std::vector<u32>(8)}}}},
        {.hash = 0x6bd822e2, .first_release = 0x4b2a26ee, .effect = "a cloud, reached by the rule for cs 0x5a5761c1",
         .threads = 1024, .threads_per_record = 16, .loops = 1, .bounded_before = 0, .in_constants = false,
         .append_pools = {0}, .budgets = {32000}, .keeps_draws = {false}, .work = BurstWork, .marks = BurstMarks,
         .ordinary = {{"bursts of any size", {Burst(100), Burst(0), Burst(1), Burst(500), Burst(16)}},
                      {"rows without an owner between them", {Burst(300, 0x80000000), Burst(33)}}},
         .broken = {{"every bit of the count set, once", {Burst(0xFFFFFFFF), Burst(1, 1u << 31), Burst(1, 1u << 31),
                                                          Burst(1, 1u << 31)}},
                    {"every bit of the count set in every row", {Burst(0xFFFFFFFF)}},
                    {"a number with a fraction for a count", {Burst(Bits(1.0f))}}},
         .harmless = {{"memory nothing wrote", {std::vector<u32>(6)}}}, .reached_by_rule = true},
    };
}

// The shader over its records and constants, for one wave of a workgroup.
struct Place {
    u32 group{};
    u32 wave{};

    u32 FirstThread(const Subject& subject) const {
        return group * subject.threads + wave * Wave;
    }
};

const std::vector<u32>& RecordOf(const Subject& subject, const Scene& scene, u32 thread) {
    return scene.records[thread / subject.threads_per_record % scene.records.size()];
}

RunConfig ConfigOf(const Subject& subject, const Scene& scene, const Place& place, std::map<u32, u32> starts) {
    constexpr u32 Constants = 0x10000000; // the harness's addresses of constants lie above every record
    RunConfig config;
    config.emitter = [&subject, &scene](u32 index, u32 offset) {
        if (index >= Constants) {
            return !subject.in_constants                   ? Bits(1.5f + 0.25f * float(offset & 63))
                   : offset < scene.records.front().size() ? scene.records.front()[offset]
                                                           : 0u;
        }
        const std::vector<u32>& record = scene.records[index % scene.records.size()];
        return offset / 4 < record.size() ? record[offset / 4] : 0u;
    };
    config.undefined = [&subject, group = place.group](const IR::Inst& inst) {
        for (const auto& use : inst.Uses()) {
            const IR::Value factor = use.user->GetOpcode() == IR::Opcode::IMul32 ? use.user->Arg(1) : IR::Value{};
            if (subject.threads > 1 && !factor.IsEmpty() && factor.IsImmediate() && factor.U32() == subject.threads) {
                return group;
            }
        }
        return 0u;
    };
    config.first_lane = place.wave * Wave;
    config.lanes = std::min(subject.threads, Wave);
    config.separate_counters = true;
    config.counter_starts = std::move(starts);
    config.iteration_cap = Limit;
    return config;
}

std::vector<IR::Inst*> AppendsOf(const IR::Program& program) {
    std::vector<IR::Inst*> appends;
    for (IR::Block* block : program.blocks) {
        for (IR::Inst& inst : *block) {
            if (inst.GetOpcode() == IR::Opcode::BufferAtomicIAdd32) {
                appends.push_back(&inst);
            }
        }
    }
    return appends;
}

struct Written {
    u32 site;
    u32 offset;
    u32 count;
    std::array<u32, 4> data;

    bool operator==(const Written&) const = default;
};

// All a lane writes to the slot of one append.
struct Slot {
    u32 append;
    u32 slot;
    std::vector<Written> words;

    bool SameAs(const Slot& other) const {
        return append == other.append && words == other.words;
    }
};

using LaneSlots = std::vector<std::vector<Slot>>; // by pool

std::vector<LaneSlots> SlotsOf(const Subject& subject, const IR::Program& program, const RunResult& result) {
    const std::vector<IR::Inst*> appends = AppendsOf(program);
    std::map<const IR::Inst*, u32> sites;
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            if (std::string_view{IR::NameOf(inst.GetOpcode())}.starts_with("StoreBuffer")) {
                sites.emplace(&inst, u32(sites.size()));
            }
        }
    }
    std::vector<LaneSlots> lanes(result.lanes.size(), LaneSlots(subject.budgets.size()));
    for (const StoreEvent& event : result.stores) {
        const IR::Inst* taken = event.site->Arg(1).Inst()->Arg(0).Inst();
        const u32 append = u32(std::ranges::find(appends, taken) - appends.begin());
        std::vector<Slot>& slots = lanes[event.lane][subject.append_pools.at(append)];
        if (slots.empty() || slots.back().append != append || slots.back().slot != event.index) {
            slots.push_back({append, event.index, {}});
        }
        slots.back().words.push_back({sites.at(event.site), event.offset, event.count, event.data});
    }
    return lanes;
}

std::vector<std::vector<LoopWork>> WorkOf(const Subject& subject, const Scene& scene, const Place& place) {
    std::vector<std::vector<LoopWork>> work;
    for (u32 lane = 0; lane < std::min(subject.threads, Wave); ++lane) {
        const u32 thread = place.FirstThread(subject) + lane;
        work.push_back(subject.work(RecordOf(subject, scene, thread), thread));
    }
    return work;
}

std::vector<u64> TotalsOf(const Subject& subject, const std::vector<std::vector<LoopWork>>& work, u64 lanes = ~0ull) {
    std::vector<u64> totals(subject.budgets.size());
    for (size_t lane = 0; lane < work.size(); ++lane) {
        for (const LoopWork& loop : work[lane]) {
            totals[loop.pool] += lanes >> lane & 1 ? loop.iterations * loop.appends : 0;
        }
    }
    return totals;
}

// The most iterations of any lane, as the unchanged shader has to run them.
u64 LongestLane(const std::vector<std::vector<LoopWork>>& work) {
    u64 longest = 0;
    for (const auto& loops : work) {
        u64 lane = 0;
        for (const LoopWork& loop : loops) {
            lane += loop.iterations;
        }
        longest = std::max(longest, lane);
    }
    return longest;
}

// The most a lane may run once every loop has an end.
u64 LongestAllowed(const Subject& subject, const std::vector<LoopWork>& loops) {
    u64 most = 0;
    for (size_t k = 0; k < loops.size(); ++k) {
        const u64 budget = subject.budgets[loops[k].pool];
        most += std::min(loops[k].iterations,
                         subject.keeps_draws[k] ? 2 * budget + 2 : budget / loops[k].appends + 2);
    }
    return most;
}

// Whatever order the lanes ran in: each pool filled without a gap and no further, the counter where every append leaves
// it, and each lane's particles its own first ones, in order. A counter that passes 2^32 starts over, in the unchanged
// shader too: such a pool is filled again, and only its bounds are checked. `scripts` holds what a lane writes
// with the pools to itself.
std::string Unlawful(const Subject& subject, const Scene& scene, const Place& place, const IR::Program& program,
                     const RunConfig& config, const RunResult& result, const std::vector<LaneSlots>* scripts) {
    if (const std::string error = ErrorOf(result); !error.empty()) {
        return "interpreter: " + error;
    }
    if (const u32 capped = CappedLanes(result)) {
        return fmt::format("{} lane(s) still looping after {} iterations", capped, config.iteration_cap);
    }
    if (result.unset_reads != 0) {
        return fmt::format("{} operands read before anything wrote them", result.unset_reads);
    }
    const auto work = WorkOf(subject, scene, place);
    const std::vector<u64> totals = TotalsOf(subject, work, config.lane_mask);
    const std::vector<LaneSlots> lanes = SlotsOf(subject, program, result);
    for (u32 pool = 0; pool < subject.budgets.size(); ++pool) {
        const auto at = config.counter_starts.find(pool);
        const u64 start = at == config.counter_starts.end() ? config.counter_start : at->second;
        const auto end = result.counters.find(pool);
        const u32 counted = end == result.counters.end() ? u32(start) : end->second;
        if (counted != u32(start + totals[pool])) {
            return fmt::format("counter {} ends at {:#x} instead of {:#x}", pool, counted, u32(start + totals[pool]));
        }
        std::vector<u32> taken;
        for (const LaneSlots& lane : lanes) {
            for (const Slot& slot : lane[pool]) {
                taken.push_back(slot.slot);
            }
        }
        std::ranges::sort(taken);
        if (start + totals[pool] > ~0u) {
            const u64 turns = ((start + totals[pool]) >> 32) + 1;
            if (!taken.empty() && taken.back() >= subject.budgets[pool]) {
                return fmt::format("slot {} is past the end of pool {}", taken.back(), pool);
            }
            if (taken.size() > turns * (subject.budgets[pool] + lanes.size())) {
                return fmt::format("pool {} has {} particles in {} turns", pool, taken.size(), turns);
            }
            continue;
        }
        const u64 full = std::max<u64>(start, std::min<u64>(subject.budgets[pool], start + totals[pool]));
        if (taken.size() != full - start) {
            return fmt::format("pool {} has {} particles instead of {}", pool, taken.size(), full - start);
        }
        for (size_t k = 0; k < taken.size(); ++k) {
            if (taken[k] != start + k) {
                return fmt::format("slot {} of pool {} is not written once", start + k, pool);
            }
        }
        for (u32 lane = 0; lane < lanes.size(); ++lane) {
            const std::vector<Slot>& own = lanes[lane][pool];
            size_t loop = 0;
            u64 done = 0; // appends of the loops of this pool before `loop`
            for (size_t k = 0; k < own.size(); ++k) {
                if (k != 0 && own[k].slot <= own[k - 1].slot) {
                    return fmt::format("lane {} writes slot {} after slot {}", lane, own[k].slot, own[k - 1].slot);
                }
                while (work[lane][loop].pool != pool || k - done >= work[lane][loop].iterations * work[lane][loop].appends) {
                    done += work[lane][loop].pool == pool ? work[lane][loop].iterations * work[lane][loop].appends : 0;
                    if (++loop == work[lane].size()) {
                        return fmt::format("lane {} has {} particles too many in pool {}", lane, own.size() - k, pool);
                    }
                }
                const LoopWork& in = work[lane][loop];
                const u32 index = in.first + u32((k - done) / in.appends);
                const u32 thread = place.FirstThread(subject) + lane;
                for (const Mark& mark : subject.marks(RecordOf(subject, scene, thread), u32(loop), index)) {
                    const auto word = std::ranges::find(own[k].words, mark.offset, &Written::offset);
                    if (word == own[k].words.end() || word->data[mark.word] != mark.value) {
                        return fmt::format("lane {} particle {} of pool {} is not that of index {}", lane, k, pool, index);
                    }
                }
                if (scripts && (k >= (*scripts)[lane][pool].size() || !own[k].SameAs((*scripts)[lane][pool][k]))) {
                    return fmt::format("lane {} particle {} of pool {} is not the one it makes alone", lane, k, pool);
                }
            }
        }
    }
    return {};
}

// What each lane writes when it runs alone from empty pools, by the unchanged shader.
std::vector<LaneSlots> ScriptsOf(const Subject& subject, const Scene& scene, const Place& place,
                                 const IR::Program& program) {
    std::vector<LaneSlots> scripts;
    for (u32 lane = 0; lane < std::min(subject.threads, Wave); ++lane) {
        RunConfig config = ConfigOf(subject, scene, place, {});
        config.lane_mask = 1ull << lane;
        const RunResult alone = Interpreter{program, config}.Run();
        if (!ErrorOf(alone).empty() || CappedLanes(alone) != 0) {
            throw std::runtime_error(fmt::format("{} alone: {}", lane, RealShader::Describe(alone)));
        }
        scripts.push_back(SlotsOf(subject, program, alone)[lane]);
    }
    return scripts;
}

std::unique_ptr<Translated> TranslateSubject(const Subject& subject, u32 hash, const std::vector<u32>& code,
                                             const SpawnPasses& passes, u32 subgroup = 32) {
    return Translate(code, hash, true, false, subgroup, subject.threads, passes);
}

constexpr const char* Free = "free pools";
constexpr const char* AlmostSpent = "pools with three slots left";
constexpr const char* Spent = "spent pools";
constexpr const char* LongAgoSpent = "long spent pools";

// Free pools, pools that just hold everything, that lack one slot, with three slots left, spent and long spent ones.
std::vector<std::pair<std::string, std::map<u32, u32>>> FillsOf(const Subject& subject, const std::vector<u64>& totals) {
    std::vector<std::pair<std::string, std::map<u32, u32>>> fills;
    const auto add = [&](const char* what, const auto& start) {
        std::map<u32, u32> starts;
        for (u32 pool = 0; pool < subject.budgets.size(); ++pool) {
            starts[pool] = start(subject.budgets[pool], totals[pool]);
        }
        fills.emplace_back(what, std::move(starts));
    };
    const auto room = [](u32 budget, u64 total) { return u32(budget - std::min<u64>(budget, total)); };
    add(Free, [](u32, u64) { return 0u; });
    add("pools that just hold them", room);
    add("pools one slot too small", [&](u32 budget, u64 total) { return std::min(room(budget, total) + 1, budget); });
    add(AlmostSpent, [](u32 budget, u64) { return budget - 3; });
    add(Spent, [](u32 budget, u64) { return budget; });
    add(LongAgoSpent, [](u32, u64) { return LongSpent; });
    return fills;
}

// Every order in which one wave can run: as a whole, or as the subgroups of a narrower GPU one after another.
struct Schedule {
    Order order;
    u32 subgroup;
};
constexpr Schedule Schedules[] = {{Order::Serial, 64},   {Order::RoundRobin, 64}, {Order::Random, 64},
                                  {Order::Subgroups, 8}, {Order::Subgroups, 16},  {Order::Subgroups, 32}};

// Interleaved lanes matter where the pool runs out: every order and width there, a whole wave and halves of it on
// the other pools. The later builds have the first one's code (LoadShaders compares it) and repeat only some of the orders.
bool Runs(const Schedule& schedule, const std::string& fill, bool every_order) {
    if (schedule.order == Order::Serial || (every_order && fill == AlmostSpent)) {
        return true;
    }
    const bool narrow = schedule.order == Order::Subgroups && schedule.subgroup == 32;
    return narrow ? every_order || fill == Free || fill == AlmostSpent : every_order && schedule.order == Order::RoundRobin;
}

struct Shaders {
    std::unique_ptr<Translated> plain;    ///< without the passes
    std::unique_ptr<Translated> released; ///< with those of revision 6
    std::unique_ptr<Translated> now;
};

void CheckOrdinary(const Subject& subject, const Shaders& shaders, bool every_order, size_t& particles) {
    for (const Scene& scene : subject.ordinary) {
        const auto scripts = ScriptsOf(subject, scene, {}, *shaders.plain->program);
        const auto totals = TotalsOf(subject, WorkOf(subject, scene, {}));
        for (const auto& [fill, starts] : FillsOf(subject, totals)) {
            for (const Schedule& schedule : Schedules) {
                if (!Runs(schedule, fill, every_order)) {
                    continue;
                }
                const CheckedInput input(fmt::format("{}, {}, {}, subgroups of {}", scene.what, fill,
                                                     NameOf(schedule.order), schedule.subgroup));
                RunConfig config = ConfigOf(subject, scene, {}, starts);
                config.order = schedule.order;
                config.subgroup_size = schedule.subgroup;
                const RunResult before = Interpreter{*shaders.plain->program, config}.Run();
                const RunResult after = Interpreter{*shaders.now->program, config}.Run();
                const auto unlawful = [&](const Translated& shader, const RunResult& result) {
                    return Unlawful(subject, scene, {}, *shader.program, config, result, &scripts);
                };
                const std::string wrong_before = unlawful(*shaders.plain, before);
                const std::string wrong_after = unlawful(*shaders.now, after);
                CHECK_SEEN(wrong_before.empty(), "unchanged: " + wrong_before);
                CHECK_SEEN(wrong_after.empty(), wrong_after);
                const auto expected = Particles(*shaders.plain->program, before);
                const auto seen = Particles(*shaders.now->program, after);
                const bool spent = std::ranges::any_of(starts, [&, &starts = starts](const auto& start) {
                    return start.second + totals[start.first] > subject.budgets[start.first];
                });
                if (schedule.order == Order::Serial || !spent) {
                    CHECK_SEEN(expected == seen, FirstDifference(expected, seen));
                }
                CHECK_SEEN(spent ? MostIterations(after) <= MostIterations(before)
                                 : MostIterations(after) == MostIterations(before),
                           fmt::format("{} iterations instead of {}", MostIterations(after), MostIterations(before)));
                particles += seen.size();
            }
        }
    }
}

// Whole workgroups, wave after wave, on one set of counters, with the odd waves missing half of their lanes.
void CheckWorkgroups(const Subject& subject, const Shaders& shaders, u32 groups) {
    const Scene& scene = subject.ordinary.front();
    std::map<u32, u32> starts;
    for (u32 group = 0; group < groups; ++group) {
        for (u32 wave = 0; wave < std::max(subject.threads / Wave, 1u); ++wave) {
            const Place place{group, wave};
            const CheckedInput input(fmt::format("workgroup {}, wave {}", group, wave));
            const auto scripts = ScriptsOf(subject, scene, place, *shaders.plain->program);
            RunConfig config = ConfigOf(subject, scene, place, starts);
            config.order = Order::RoundRobin;
            config.lane_mask = wave % 2 ? 0x5555555555555555 : ~0ull;
            const RunResult before = Interpreter{*shaders.plain->program, config}.Run();
            const RunResult after = Interpreter{*shaders.now->program, config}.Run();
            const std::string seen = Unlawful(subject, scene, place, *shaders.now->program, config, after, &scripts);
            CHECK_SEEN(seen.empty(), seen);
            CHECK_SEEN(before.counters == after.counters,
                       RealShader::Describe(before) + "; now " + RealShader::Describe(after));
            starts = after.counters;
        }
    }
}

struct Longest {
    u64 before{}; ///< iterations the unchanged shader has to run
    u64 after{};
};

void CheckBroken(const Subject& subject, const Shaders& shaders, bool every_order, Longest& longest) {
    for (const bool harmless : {false, true}) {
        for (const Scene& scene : harmless ? subject.harmless : subject.broken) {
            const auto work = WorkOf(subject, scene, {});
            for (const auto& [fill, starts] : FillsOf(subject, TotalsOf(subject, work))) {
                const bool any_order = fill == Free || fill == AlmostSpent;
                // No pool holds what a long loop wants, so the pools made to fit it are as good as free.
                if (!any_order && (!every_order || (!harmless && fill != Spent && fill != LongAgoSpent))) {
                    continue;
                }
                const CheckedInput input(fmt::format("{}, {}", scene.what, fill));
                RunConfig config = ConfigOf(subject, scene, {}, starts);
                if (!harmless) {
                    config.iteration_cap = Sample;
                    config.lane_mask = 0x0101010101010101;
                    for (const Translated* spinning : {shaders.plain.get(), shaders.released.get()}) {
                        const RunResult spins = Interpreter{*spinning->program, config}.Run();
                        CHECK_SEEN(ErrorOf(spins).empty() && CappedLanes(spins) != 0,
                                   "before: " + RealShader::Describe(spins));
                    }
                    // The first particles of the first lane are those of the unchanged shader.
                    config.lane_mask = 1;
                    const auto original = Particles(*shaders.plain->program,
                                                    Interpreter{*shaders.plain->program, config}.Run());
                    config.iteration_cap = Limit;
                    const auto alone = Particles(*shaders.now->program, Interpreter{*shaders.now->program, config}.Run());
                    CHECK_SEEN(alone.size() >= original.size() &&
                                   std::equal(original.begin(), original.end(), alone.begin()),
                               FirstDifference(original, alone));
                    config.lane_mask = ~0ull;
                }
                for (const Schedule& schedule : Schedules) {
                    if (!Runs(schedule, fill, every_order && any_order)) {
                        continue;
                    }
                    const CheckedInput order(fmt::format("{}, subgroups of {}", NameOf(schedule.order), schedule.subgroup));
                    config.order = schedule.order;
                    config.subgroup_size = schedule.subgroup;
                    config.iteration_cap = Limit;
                    const RunResult ends = Interpreter{*shaders.now->program, config}.Run();
                    const std::string seen = Unlawful(subject, scene, {}, *shaders.now->program, config, ends, nullptr);
                    CHECK_SEEN(seen.empty(), seen);
                    for (size_t lane = 0; lane < work.size(); ++lane) {
                        const u64 allowed = LongestAllowed(subject, work[lane]);
                        CHECK_SEEN(ends.lanes[lane].iterations <= allowed,
                                   fmt::format("lane {}: {} iterations, at most {} are needed", lane,
                                               ends.lanes[lane].iterations, allowed));
                    }
                    if (!harmless) {
                        longest.after = std::max(longest.after, MostIterations(ends));
                    }
                }
            }
            if (!harmless) {
                longest.before = std::max(longest.before, LongestLane(work));
            }
        }
    }
}

// A broken record among ordinary ones takes nothing from them but the slots any particle may take.
void CheckNeighbours(const Subject& subject, const Shaders& shaders, bool every_order) {
    if (subject.threads_per_record >= Wave || subject.in_constants) {
        return;
    }
    Scene scene = subject.ordinary.front();
    scene.what = "a broken record between ordinary ones";
    scene.records[1] = subject.broken.front().records.front();
    for (const Schedule& schedule : Schedules) {
        if (!Runs(schedule, Free, every_order)) {
            continue;
        }
        const CheckedInput input(fmt::format("{}, {}", scene.what, NameOf(schedule.order)));
        RunConfig config = ConfigOf(subject, scene, {}, {});
        config.order = schedule.order;
        config.subgroup_size = schedule.subgroup;
        config.iteration_cap = Limit;
        const RunResult ends = Interpreter{*shaders.now->program, config}.Run();
        const std::string seen = Unlawful(subject, scene, {}, *shaders.now->program, config, ends, nullptr);
        CHECK_SEEN(seen.empty(), seen);
    }
}

void CheckGarbage(const Subject& subject, const Shaders& shaders, bool every_order) {
    for (u64 seed = 1; seed <= (every_order ? 8 : 2); ++seed) {
        for (const u32 start : {0u, LongSpent}) {
            const CheckedInput input(fmt::format("memory of any content, seed {}, counters from {}", seed, start));
            RunConfig config = ConfigOf(subject, subject.ordinary.front(), {}, {});
            config.emitter = [seed](u32 index, u32 offset) { return Garbage(seed, index, offset); };
            config.counter_start = start;
            config.iteration_cap = Limit;
            const RunResult result = Interpreter{*shaders.now->program, config}.Run();
            CHECK_SEEN(ErrorOf(result).empty() && CappedLanes(result) == 0, RealShader::Describe(result));
        }
    }
}

std::string Immediate(const IR::Value& value) {
    switch (value.Type()) {
    case IR::Type::U1:
        return value.U1() ? "true" : "false";
    case IR::Type::U32:
        return std::to_string(value.U32());
    case IR::Type::F32:
        return fmt::format("{:#x}f", Bits(value.F32()));
    case IR::Type::U64:
        return fmt::format("{}l", value.U64());
    case IR::Type::Attribute:
        return fmt::format("attribute {}", u32(value.Attribute()));
    default:
        return fmt::format("type {}", u32(value.Type()));
    }
}

std::vector<std::string> Shape(const IR::Program& program) {
    std::vector<std::string> out;
    std::map<const IR::Inst*, size_t> names;
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            names.emplace(&inst, names.size());
        }
    }
    for (const IR::Block* block : program.blocks) {
        out.push_back("block");
        for (const IR::Inst& inst : *block) {
            std::string text{IR::NameOf(inst.GetOpcode())};
            for (size_t k = 0; k < inst.NumArgs(); ++k) {
                const IR::Value arg = inst.Arg(k);
                text += arg.IsImmediate() ? " #" + Immediate(arg) : fmt::format(" %{}", names.at(arg.Inst()));
            }
            text += fmt::format(" flags {:#x}", inst.GetOpcode() == IR::Opcode::Phi ? 0 : inst.Flags<u32>());
            out.push_back(std::move(text));
        }
    }
    return out;
}

u32 CountIn(const IR::Program& program, std::initializer_list<std::string_view> names, bool in_loops) {
    u32 count = 0;
    int depth = 0;
    for (const Node& node : program.syntax_list) {
        depth += node.type == Node::Type::Loop;
        depth -= node.type == Node::Type::Repeat;
        if (node.type != Node::Type::Block) {
            continue;
        }
        // The header comes before its Loop node.
        const bool header = &node != &program.syntax_list.back() && (&node + 1)->type == Node::Type::Loop;
        for (const IR::Inst& inst : *node.data.block) {
            const std::string_view name{IR::NameOf(inst.GetOpcode())};
            count += (!in_loops || depth != 0 || header) &&
                     (names.size() == 0 ||
                      std::ranges::any_of(names, [&](std::string_view part) { return name.find(part) != name.npos; }));
        }
    }
    return count;
}

// The lane masks, shared memory and barriers a wave could depend on: none of these shaders has one, so every subgroup
// size gets the same translation, and the end the loops get adds none.
void CheckTranslations(const Subject& subject, u32 hash, const std::vector<u32>& code, const Shaders& shaders) {
    CHECK_SEEN(shaders.plain->loops_bounded == 0 && shaders.released->loops_bounded == subject.bounded_before &&
                   shaders.now->loops_bounded == subject.loops,
               fmt::format("{} loop(s) with an end, {} before", shaders.now->loops_bounded,
                           shaders.released->loops_bounded));
    const auto shape = Shape(*shaders.now->program);
    for (const u32 subgroup : {8u, 16u, 32u, 64u, 128u}) {
        const CheckedInput input(fmt::format("subgroups of {}", subgroup));
        const auto shader = TranslateSubject(subject, hash, code, SpawnPasses{}, subgroup);
        CHECK(Shape(*shader->program) == shape);
        CHECK_SEEN(shader->barriers_placed == 0, fmt::format("{} barriers", shader->barriers_placed));
    }
    for (const Translated* shader : {shaders.plain.get(), shaders.now.get()}) {
        CHECK(CountIn(*shader->program, {"Barrier", "Ballot", "Shared", "Subgroup", "ReadLane", "ReadFirstLane"},
                      false) == 0);
        CHECK(CountIn(*shader->program, {"BufferAtomic"}, false) == subject.append_pools.size());
        CHECK(CountIn(*shader->program, {"Atomic"}, false) == subject.append_pools.size());
    }
    const u32 revision = Vulkan::SpirvRevision(shaders.now->info);
    CHECK_SEEN(revision == Optimization::SpawnLoopShaderRevision, fmt::format("revision {}", revision));
}

struct Loaded {
    std::string build;
    u32 hash;
    const Subject* subject;
    std::vector<u32> code;
};

void CheckSubject(const Loaded& loaded, bool every_order) {
    const Subject& subject = *loaded.subject;
    const CheckedInput input(fmt::format("{} cs {:#010x}", loaded.build, loaded.hash));
    const Shaders shaders{TranslateSubject(subject, loaded.hash, loaded.code, Untouched),
                          TranslateSubject(subject, loaded.hash, loaded.code, *MutantPasses(Revision6)),
                          TranslateSubject(subject, loaded.hash, loaded.code, SpawnPasses{})};
    size_t particles = 0;
    Longest longest;
    CheckTranslations(subject, loaded.hash, loaded.code, shaders);
    CheckOrdinary(subject, shaders, every_order, particles);
    CheckWorkgroups(subject, shaders, every_order ? 2 : 1);
    CheckBroken(subject, shaders, every_order, longest);
    CheckNeighbours(subject, shaders, every_order);
    CheckGarbage(subject, shaders, every_order);
    CHECK_SEEN(particles != 0, "no ordinary record made a particle");
    const auto counts = [&](bool in_loops) {
        return std::pair{CountIn(*shaders.released->program, {}, in_loops), CountIn(*shaders.now->program, {}, in_loops)};
    };
    const auto [all_before, all_now] = counts(false);
    const auto [loops_before, loops_now] = counts(true);
    std::printf("  %s cs %#010x (%s, groups of %u): %u of %u loop(s) end, %u with revision 6; %zu ordinary stores as "
                "before; on broken records the longest lane runs %llu iterations instead of %llu; IR instructions %u -> "
                "%u, %u -> %u of them in loops, no barrier, atomic or shared memory added\n",
                loaded.build.c_str(), loaded.hash, subject.effect, subject.threads, shaders.now->loops_bounded,
                subject.loops, shaders.released->loops_bounded, particles, static_cast<unsigned long long>(longest.after),
                static_cast<unsigned long long>(longest.before), all_before, all_now, loops_before, loops_now);
}

// Loop shapes built by hand.

// A loop that hands on a value computed before its check, and maybe its random state.
struct HandsValueOn : Flow {
    static constexpr u32 Budget = 256;
    enum class Kind {
        Unchanging, ///< of values from before the loop
        Read,       ///< of memory read in every iteration
        Total,      ///< of the indices so far
        SecondEnd,  ///< unchanging, and only read where the loop ends by its check, not by its other end
        Draws,      ///< the random state
    };
    enum Words : u32 { Trips, Held, Live, LastSlot };

    explicit HandsValueOn(Kind kind) {
        const IR::U32 trips = Word(Trips);
        const IR::U32 held = Word(Held);
        const IR::U32 last_slot = Word(LastSlot);
        const Loop loop = Begin(Ir().Imm32(0u), trips, Ir().Imm1(true));
        IR::Inst* total = kind == Kind::Total ? Carry(loop, held) : nullptr;
        IR::Inst* random = kind == Kind::Draws ? Carry(loop, held) : nullptr;
        IR::IREmitter r{*loop.range};
        const IR::U32 base = kind == Kind::Read ? IR::U32{r.LoadBufferU32(1, r.Imm32(EmitterBuffer), r.Imm32(u32(Live)), {})}
                             : total            ? IR::U32{IR::Value{total}}
                                                : held;
        const IR::U32 value{r.IAdd(r.ShiftLeftLogical(base, r.Imm32(1u)), r.Imm32(5u))};
        std::vector<std::pair<IR::Inst*, IR::U32>> carried;
        if (total) {
            carried.emplace_back(total, IR::U32{r.IAdd(base, IR::U32{IR::Value{loop.index}})});
        }
        IR::U32 data{IR::Value{loop.index}};
        if (random) {
            IR::IREmitter b = Ir();
            data = Draw(b, IR::U32{IR::Value{random}});
            carried.emplace_back(random, data);
        }
        const IR::U32 slot = Emit(loop.still, 0, Budget, 0, data);
        const size_t repeat = program.syntax_list.size() + 1;
        End(loop, loop.passed, carried);
        if (kind == Kind::SecondEnd) {
            IR::IREmitter c{*loop.cont};
            program.syntax_list[repeat].data.repeat.cond = c.ConditionRef(c.ILessThan(slot, last_slot, false));
            Keep(Join(loop.merge, loop.range, value, loop.cont, held));
        } else {
            Keep(random ? IR::Value{random} : IR::Value{value});
        }
    }
};

using Kind = HandsValueOn::Kind;

// The range checks of a shape, without the sign.
void MakeUnsigned(HandBuilt& shader) {
    for (IR::Block* block : shader.program.blocks) {
        for (IR::Inst& inst : *block) {
            if (inst.GetOpcode() == IR::Opcode::SLessThan32) {
                inst.ReplaceOpcode(IR::Opcode::ULessThan32);
            }
        }
    }
}

template <typename Shape, typename... Args>
Outcome RunShape(const SpawnPasses& passes, bool is_unsigned, const Input& in, Args... args) {
    Shape shader{args...};
    if (is_unsigned) {
        MakeUnsigned(shader);
    }
    passes.bound(shader.program);
    return RunShader(shader, in);
}

std::string EndsLike(const Outcome& before, const Outcome& after, const std::string& what) {
    if (!before.error.empty() || !after.error.empty() || before.capped + after.capped != 0 ||
        before.records != after.records || before.counters != after.counters || before.kept != after.kept) {
        return fmt::format("{}: {}, kept {:#x}; now {}, kept {:#x}", what, Describe(before),
                           before.kept.empty() ? 0 : before.kept.begin()->second, Describe(after),
                           after.kept.empty() ? 0 : after.kept.begin()->second);
    }
    return {};
}

std::string UnchangingValueMayLeave(const SpawnPasses& passes) {
    const Input spent{.words = {0x7FFFFFFF, 21}, .counters = {{0u, HandsValueOn::Budget}}, .lanes = 4, .cap = 4096};
    const Outcome ends = RunShape<HandsValueOn>(passes, false, spent, Kind::Unchanging);
    if (!ends.error.empty() || ends.capped != 0) {
        return "the pool spent: " + Describe(ends);
    }
    for (const u32 trips : {0u, 1u, 255u, 256u, 257u, 5000u, 0x80000000u}) {
        for (const u32 start : {0u, 200u, 256u}) {
            const Input in{.words = {trips, 21}, .counters = {{0u, start}}, .lanes = 3};
            const std::string seen =
                EndsLike(RunShape<HandsValueOn>(Untouched, false, in, Kind::Unchanging),
                         RunShape<HandsValueOn>(passes, false, in, Kind::Unchanging),
                         fmt::format("{:#x} trips from counter {}", trips, start));
            if (!seen.empty()) {
                return seen;
            }
        }
    }
    return {};
}

std::string ChangingValueKeepsTheLoop(const SpawnPasses& passes, Kind kind) {
    const Input in{.words = {5000, 21, 0, 300}};
    const auto run = [&](const SpawnPasses& with) {
        HandsValueOn shader{kind};
        with.bound(shader.program);
        // The word at Live counts how often it was read, as memory another lane writes would change.
        u32 reads = 0;
        RunConfig config;
        config.emitter = [&](u32 index, u32) {
            return index == HandsValueOn::Live ? ++reads : index < in.words.size() ? in.words[index] : 0u;
        };
        config.separate_counters = true;
        config.lanes = 1;
        config.iteration_cap = in.cap;
        const RunResult result = Interpreter{shader.program, config}.Run();
        Outcome out{.error = ErrorOf(result), .capped = CappedLanes(result), .iterations = MostIterations(result),
                    .counters = result.counters};
        for (const StoreEvent& event : result.stores) {
            if (event.index >= AfterLoop) {
                out.kept[event.index - AfterLoop] = event.data[0];
            } else {
                out.records.emplace_back(event.index, event.data[0]);
            }
        }
        return out;
    };
    return EndsLike(run(Untouched), run(passes), "read after the loop");
}

std::string ReadValueKeepsTheLoop(const SpawnPasses& passes) {
    return ChangingValueKeepsTheLoop(passes, Kind::Read);
}

std::string TotalKeepsTheLoop(const SpawnPasses& passes) {
    return ChangingValueKeepsTheLoop(passes, Kind::Total);
}

std::string SecondEndKeepsTheLoop(const SpawnPasses& passes) {
    return ChangingValueKeepsTheLoop(passes, Kind::SecondEnd);
}

std::string UnsignedCountsEnd(const SpawnPasses& passes) {
    for (const u32 trips : {0x7FFFFFFFu, 0x80000000u, 0xFFFFFF00u, 0xFFFFFFFFu}) {
        const Input in{.words = {trips, 0x9E3779B9}, .counters = {{0u, 250u}}, .cap = 4096};
        const Outcome ends = RunShape<HandsValueOn>(passes, true, in, Kind::Draws);
        if (!ends.error.empty() || ends.capped != 0 || ends.counters.at(0) != 250u + trips || ends.records.size() != 6) {
            return fmt::format("{:#x} trips: {}", trips, Describe(ends));
        }
    }
    for (const u32 trips : {0u, 1u, 256u, 300u, 512u, 513u}) {
        const Input in{.words = {trips, 0x9E3779B9}, .counters = {{0u, 100u}}, .lanes = 1};
        const Outcome before = RunShape<HandsValueOn>(Untouched, true, in, Kind::Draws);
        const Outcome after = RunShape<HandsValueOn>(passes, true, in, Kind::Draws);
        // The state is that of the original while the lane alone wants no more than the pool once it is spent.
        const std::string seen = trips <= 412 ? EndsLike(before, after, fmt::format("{} trips", trips))
                                 : before.records == after.records && before.counters == after.counters
                                     ? std::string{}
                                     : Describe(before) + "; now " + Describe(after);
        if (!seen.empty()) {
            return seen;
        }
    }
    return {};
}

std::string IndexPastTheSignIsOrdinary(const SpawnPasses& passes) {
    using Curve = IndexDecides::Curve;
    size_t records = 0;
    for (const u32 first : {0u, 0x7FFFF000u, 0x80000000u, 0xFFFF0000u}) {
        for (const Curve curve : {Curve::Ring, Curve::CrossesZero, Curve::Wave}) {
            const float at = std::abs(float(s32(first + 0xC00)));
            const float low = curve == Curve::Ring ? std::sqrt(at) : 0.0f;
            const float high = curve == Curve::Ring ? std::sqrt(at + 600.0f) : curve == Curve::Wave ? 0.2f : at * at;
            const Input in{.words = {first + 0x2000, first, Bits(1.0f), Bits(low), Bits(high), 0}, .cap = 1u << 15};
            const Outcome before = RunShape<IndexDecides>(Untouched, true, in, curve);
            const Outcome after = RunShape<IndexDecides>(passes, true, in, curve);
            // As with a sign, a lane that fills the pool alone may leave the spent counter lower.
            const auto spent = [](const Outcome& out) {
                return out.counters.empty() ? 0u : std::min(out.counters.at(0), IndexDecides::Budget);
            };
            if (!before.error.empty() || !after.error.empty() || before.capped + after.capped != 0 ||
                before.records != after.records || spent(before) != spent(after)) {
                return fmt::format("indices from {:#x}, curve {}: {}; now {}", first, int(curve), Describe(before),
                                   Describe(after));
            }
            records += before.records.size();
        }
    }
    return records != 0 ? std::string{} : "no index past 2^31 makes a record";
}

// No name of an earlier translation, with or without the 64-lane masks' own revision, answers for one of this one.
std::string EarlierBinariesAreRefused(const SpawnPasses& passes) {
    using PipelineCachePolicy::ShaderBinaryName;
    const HandBuilt gds;
    Info plain{};
    plain.hw_stage = HwStage::Compute;
    plain.buffers.push_back(BufferResource{.buffer_type = BufferType::Guest});
    std::set<u32> earlier;
    for (u32 spawn = 0; spawn <= 6; ++spawn) {
        earlier.insert(spawn);
        for (u32 wave64 = 100; wave64 <= Optimization::Wave64LoweringRevision; ++wave64) {
            earlier.insert(spawn + wave64);
        }
    }
    const u32 alone = passes.revision(gds.info);
    const u32 combined = alone + Optimization::Wave64LoweringRevision;
    for (const Subject& subject : Subjects()) {
        for (const u32 hash : {subject.hash, subject.first_release}) {
            for (const u32 revision : {alone, combined}) {
                const std::string name = ShaderBinaryName(hash, 0, revision);
                for (const u32 old : earlier) {
                    if (name == ShaderBinaryName(hash, 0, old)) {
                        return fmt::format("the store answers with {}", name);
                    }
                }
            }
        }
    }
    return passes.revision(plain) == 0 ? std::string{} : "a shader without counters is translated again";
}

void TestRevisionsCompose() {
    Info info = HandBuilt{}.info;
    CHECK(Vulkan::SpirvRevision(info) == 7);
    info.wave64_fallback_ballot = true;
    CHECK(Vulkan::SpirvRevision(info) == 7 + Optimization::Wave64LoweringRevision);
    info.cached_wave64_revision = 0;
    CHECK(Vulkan::SpirvRevision(info) == 7);
}

void TestShapesEmit() {
    const auto count = [](const SpawnPasses& passes, bool is_unsigned, Kind kind, spv::Op op) {
        HandsValueOn shader{kind};
        if (is_unsigned) {
            MakeUnsigned(shader);
        }
        passes.bound(shader.program);
        const Spirv spirv = Parse(RealShader::Emit(shader, 64));
        return std::ranges::count_if(spirv.ops, [&](const SpirvOp& at) { return at.op == op; });
    };
    for (const auto& [is_unsigned, kind] : {std::pair{false, Kind::Unchanging}, std::pair{true, Kind::Unchanging},
                                            std::pair{true, Kind::Draws}}) {
        const CheckedInput input(fmt::format("unsigned {}, kind {}", is_unsigned, int(kind)));
        const auto added = [&](spv::Op op) {
            return count(SpawnPasses{}, is_unsigned, kind, op) - count(Untouched, is_unsigned, kind, op);
        };
        CHECK_SEEN(added(spv::Op::OpPhi) == 1 && added(spv::Op::OpSelect) == 1,
                   fmt::format("{} OpPhi, {} OpSelect added", added(spv::Op::OpPhi), added(spv::Op::OpSelect)));
        CHECK(added(spv::Op::OpControlBarrier) == 0 && added(spv::Op::OpMemoryBarrier) == 0 &&
              added(spv::Op::OpAtomicIAdd) == 0 && added(spv::Op::OpLoopMerge) == 0);
    }
}

// Counter-proofs.

const std::vector<Loaded>* g_loaded{};

const Loaded& Newest(u32 hash) {
    const auto found = std::ranges::find(*g_loaded, hash, &Loaded::hash);
    if (found == g_loaded->end()) {
        throw std::runtime_error(fmt::format("cs {:#010x} is in no prepared build", hash));
    }
    return *found;
}

std::string BrokenSceneEnds(const SpawnPasses& passes, u32 hash) {
    const Loaded& loaded = Newest(hash);
    const Subject& subject = *loaded.subject;
    const auto shader = TranslateSubject(subject, hash, loaded.code, passes);
    for (const Scene& scene : subject.broken) {
        for (const auto& [fill, starts] : FillsOf(subject, TotalsOf(subject, WorkOf(subject, scene, {})))) {
            RunConfig config = ConfigOf(subject, scene, {}, starts);
            config.iteration_cap = 1u << 15;
            if (hash == 0x5a5761c1) {
                config.iteration_cap = Sample;
            }
            config.lane_mask = 0x1111;
            const RunResult result = Interpreter{*shader->program, config}.Run();
            const std::string seen = Unlawful(subject, scene, {}, *shader->program, config, result, nullptr);
            if (!seen.empty()) {
                return fmt::format("cs {:#010x}, {}, {}: {}", hash, scene.what, fill, seen);
            }
        }
    }
    return {};
}

std::string ConeEnds(const SpawnPasses& passes) {
    return BrokenSceneEnds(passes, 0x898d5278);
}

std::string SpiralEnds(const SpawnPasses& passes) {
    return BrokenSceneEnds(passes, 0xc6ca9ba2);
}

std::string GridEnds(const SpawnPasses& passes) {
    return BrokenSceneEnds(passes, 0x5a5761c1);
}

std::string OrdinaryParticlesStay(const SpawnPasses& passes, u32 hash) {
    const Loaded& loaded = Newest(hash);
    const Subject& subject = *loaded.subject;
    const auto plain = TranslateSubject(subject, hash, loaded.code, Untouched);
    const auto shader = TranslateSubject(subject, hash, loaded.code, passes);
    for (const Scene& scene : subject.ordinary) {
        const auto scripts = ScriptsOf(subject, scene, {}, *plain->program);
        for (const auto& [fill, starts] : FillsOf(subject, TotalsOf(subject, WorkOf(subject, scene, {})))) {
            RunConfig config = ConfigOf(subject, scene, {}, starts);
            const RunResult result = Interpreter{*shader->program, config}.Run();
            const std::string seen = Unlawful(subject, scene, {}, *shader->program, config, result, &scripts);
            if (!seen.empty()) {
                return fmt::format("cs {:#010x}, {}, {}: {}", hash, scene.what, fill, seen);
            }
        }
    }
    return {};
}

std::string ConeStays(const SpawnPasses& passes) {
    return OrdinaryParticlesStay(passes, 0x898d5278);
}

std::string SpiralStays(const SpawnPasses& passes) {
    return OrdinaryParticlesStay(passes, 0xc6ca9ba2);
}

std::string GridStays(const SpawnPasses& passes) {
    return OrdinaryParticlesStay(passes, 0x5a5761c1);
}

struct Proof : CounterProof {
    std::string (*check)(const SpawnPasses&);
    bool needs_game;
};

constexpr const char* ConeEnd = "cs 0x898d5278 ends on every broken record with its counters where every append leaves them";
constexpr const char* SpiralEnd = "cs 0xc6ca9ba2 ends on every broken record with its counters where every append leaves them";
constexpr const char* GridEnd = "cs 0x5a5761c1 ends on every broken count with its counter where every append leaves it";
constexpr const char* ConeSame = "cs 0x898d5278 makes the particles of ordinary records";
constexpr const char* SpiralSame = "cs 0xc6ca9ba2 makes the particles of ordinary records";
constexpr const char* GridSame = "cs 0x5a5761c1 makes the particles of ordinary counts";
constexpr const char* Unchanging = "a value no iteration changes may be read after a loop that ends early";
constexpr const char* ReadLater = "a loop is not changed when a value it reads from memory is used later";
constexpr const char* TotalLater = "a loop is not changed when a running total is used later";
constexpr const char* TwoEnds = "a loop with a second end is not changed when a value of it is used later";
constexpr const char* UnsignedEnd = "a loop with an unsigned count past 2^31 ends";
constexpr const char* StoreRefuses = "SPIR-V of every earlier revision is refused";

constexpr Proof Proofs[] = {
    {{Revision6, ConeEnd, "cs 0x898d5278, a reach of a million, free pools: 4 lane(s) still looping"}, ConeEnds, true},
    {{Revision6, SpiralEnd, "cs 0xc6ca9ba2, a reach of a million, free pools: 4 lane(s) still looping"}, SpiralEnds, true},
    {{Revision6, GridEnd, "cs 0x5a5761c1, every bit of the count set, free pools: 1 lane(s) still looping"}, GridEnds, true},
    {{"unchanging-value-refuses-the-loop", ConeEnd, "lane(s) still looping"}, ConeEnds, true},
    {{"unchanging-value-refuses-the-loop", SpiralEnd, "lane(s) still looping"}, SpiralEnds, true},
    {{"unsigned-range-refused", GridEnd, "1 lane(s) still looping"}, GridEnds, true},
    {{"index-left-behind", GridEnd, "1 lane(s) still looping"}, GridEnds, true},
    {{"counter-left-behind", ConeEnd, "counter 0 ends at"}, ConeEnds, true},
    {{"counter-left-behind", SpiralEnd, "counter 0 ends at"}, SpiralEnds, true},
    {{"counter-left-behind", GridEnd, "counter 0 ends at"}, GridEnds, true},
    {{"rest-read-before-the-step", ConeEnd, "operands read before anything wrote them"}, ConeEnds, true},
    {{"half-full-pool-counts-as-spent", ConeSame, "particles instead of"}, ConeStays, true},
    {{"half-full-pool-counts-as-spent", SpiralSame, "particles instead of"}, SpiralStays, true},
    {{"half-full-pool-counts-as-spent", GridSame, "particles instead of"}, GridStays, true},
    {{"unchanging-value-refuses-the-loop", Unchanging, "the pool spent: "}, UnchangingValueMayLeave, false},
    {{"memory-read-counts-as-unchanging", ReadLater, "read after the loop: "}, ReadValueKeepsTheLoop, false},
    {{"running-total-counts-as-unchanging", TotalLater, "read after the loop: "}, TotalKeepsTheLoop, false},
    {{"second-end-not-looked-at", TwoEnds, "read after the loop: "}, SecondEndKeepsTheLoop, false},
    {{"rest-compared-with-a-sign", UnsignedEnd, "1 lane(s) stopped by the iteration limit"}, UnsignedCountsEnd, false},
    {{"unsigned-range-refused", UnsignedEnd, "1 lane(s) stopped by the iteration limit"}, UnsignedCountsEnd, false},
    {{"earlier-binaries-accepted", StoreRefuses, "the store answers with"}, EarlierBinariesAreRefused, false},
};

void TestCounterProofs() {
    std::map<std::string_view, std::string> baselines;
    std::set<std::string_view> used;
    CheckProperty("an unsigned index past 2^31 decides as before", [] { return IndexPastTheSignIsOrdinary(SpawnPasses{}); });
    for (const Proof& proof : Proofs) {
        used.insert(proof.mutant);
        if (proof.needs_game && g_loaded->empty()) {
            std::printf("  SKIPPED counter-proof %s: no prepared stream.dat\n", proof.mutant);
            continue;
        }
        if (!baselines.contains(proof.property)) {
            baselines[proof.property] = CheckProperty(proof.property, [&] { return proof.check(SpawnPasses{}); });
        }
        const SpawnPasses* passes = MutantPasses(proof.mutant);
        CHECK_SEEN(passes != nullptr, proof.mutant);
        if (passes) {
            CheckMutant(proof, baselines[proof.property], [&] { return proof.check(*passes); });
        }
    }
    CHECK_SEEN(used.size() == SpawnMutantCount, fmt::format("{} of {} changed copies", used.size(), SpawnMutantCount));
}

// Each shader is in 1.06 and in the Asian 1.00 under one hash; the European 1.00 has the same code under another, which
// the fourth word of the code repeats in some form.
std::vector<Loaded> LoadShaders(const std::vector<Subject>& subjects) {
    constexpr size_t OwnWord = 3;
    std::set<u64> wanted;
    for (const Subject& subject : subjects) {
        wanted.insert({subject.hash, subject.first_release});
    }
    std::vector<Loaded> loaded;
    for (const char* build : {"CUSA00062-1.06", "CUSA04430-1.00", "CUSA00062-1.00"}) {
        const auto stream = std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared" / build / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            std::printf("  SKIPPED %s: no prepared stream.dat\n", build);
            continue;
        }
        const CheckedInput input(build);
        const Codes codes = CollectShaders(stream, wanted);
        const bool first_release = std::string_view{build} == "CUSA00062-1.00";
        for (const Subject& subject : subjects) {
            const u32 hash = first_release ? subject.first_release : subject.hash;
            const u32 other = first_release ? subject.hash : subject.first_release;
            const CheckedInput shader(fmt::format("cs {:#010x}", hash));
            CHECK(codes.contains(hash) && !codes.contains(other));
            if (!codes.contains(hash)) {
                continue;
            }
            loaded.push_back({build, hash, &subject, codes.at(hash)});
            const auto same = std::ranges::find(loaded, &subject, &Loaded::subject);
            std::vector<u32> expected = same->code;
            std::vector<u32> seen = loaded.back().code;
            CHECK(expected.size() == seen.size() && seen.size() > OwnWord);
            expected[OwnWord] = seen[OwnWord] = 0;
            CHECK(expected == seen);
            CHECK(Shape(*TranslateSubject(subject, same->hash, same->code, Untouched)->program) ==
                  Shape(*TranslateSubject(subject, hash, loaded.back().code, Untouched)->program));
        }
    }
    return loaded;
}

} // namespace

int main() {
    const std::vector<Subject> subjects = Subjects();
    const std::vector<Loaded> loaded = LoadShaders(subjects);
    g_loaded = &loaded;
    TestRevisionsCompose();
    TestShapesEmit();
    TestCounterProofs();
    for (const Loaded& shader : loaded) {
        try {
            CheckSubject(shader, shader.build == loaded.front().build && !shader.subject->reached_by_rule);
        } catch (const std::exception& e) {
            ++g_failures;
            PrintRecord(fmt::format("FAIL {} cs {:#010x}: NOT ANALYSED, {}", shader.build, shader.hash, e.what()));
        }
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
