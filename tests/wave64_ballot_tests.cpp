// The 64-lane masks of the game's compute shaders on 32-lane subgroups. The lowering's own programs are run against a
// machine that executes 64-lane waves; then every shader of the three builds whose mask it cannot complete is run with
// the masks a console gives, with half of them and with arbitrary ones. The memory is made up: nothing here is a record
// of the game, a GPU or a driver.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include <fmt/format.h>

#include "common/alignment.h"
#include "issue26_check.h"
#include "video_core/renderer_vulkan/vk_spirv_revision.h"
#include "wave64_passes.h"
#include "wave64_programs.h"

// The recompiler passes read the runtime toggles.
extern "C" std::uint64_t runtime_disabled_optimizations = 0;

namespace {

using namespace Wave64;

constexpr const char* BeforeThisLot = "masks-kept-as-in-0.3.0";
constexpr u32 PreviousRevision = 106;
#ifdef _WIN32
constexpr const char* Platform = "Windows";
#else
constexpr const char* Platform = "Linux";
#endif

const Wave64Lowering* FindLowering(std::string_view id) {
    for (u32 i = 0; i < LoweringMutantCount; ++i) {
        if (id == LoweringMutants[i].id) {
            return &LoweringMutants[i].passes;
        }
    }
    return nullptr;
}

std::string Problem(const Seen& seen) {
    if (!seen.stray.empty()) {
        return seen.stray;
    }
    std::string error = ErrorOf(seen.run.run);
    if (error.empty() && seen.run.run.unset_reads != 0) {
        error = fmt::format("{} operands read before anything wrote them", seen.run.run.unset_reads);
    }
    return error;
}

const std::vector<Pattern>& AllPatterns() {
    static const std::vector<Pattern> patterns = Patterns(4);
    return patterns;
}

const Size Sizes[] = {{32, 1, 1}, {33, 1, 1}, {48, 1, 1},  {63, 1, 1},  {64, 1, 1}, {65, 1, 1},
                      {96, 1, 1}, {128, 1, 1}, {256, 1, 1}, {8, 8, 1}, {4, 4, 6},  {5, 13, 1}};

// What a wave's lanes store, by the definition of the instructions alone.
RunResult ByDefinition(Shape shape, const Pattern& pattern, u32 threads) {
    const auto bit = [&](u32 lane, Field field) { return WordOf(pattern, lane * Fields + field) != 0; };
    const auto active = [&](u32 lane) {
        return (shape == Shape::Straight || bit(lane, Guard)) && (shape != Shape::Nested || bit(lane, Inner));
    };
    RunResult out;
    out.lanes.resize(threads);
    for (u32 lane = 0; lane < threads; ++lane) {
        if (!active(lane)) {
            continue;
        }
        std::array<u32, 3> stored{}; // low half, high half, rank
        for (u32 other = lane / 64 * 64; other < std::min(threads, lane / 64 * 64 + 64); ++other) {
            if (active(other) && bit(other, Predicate)) {
                stored[other % 64 / 32] |= 1u << (other % 32);
                stored[2] += other < lane;
            }
        }
        for (u32 n = 0; n < stored.size(); ++n) {
            out.stores.push_back({.site = nullptr, .lane = lane, .index = lane * MaskShader::StoresPerLane + n,
                                  .offset = 0, .count = 1, .data = {stored[n]}, .ordinal = 0});
        }
    }
    return out;
}

std::string MachineRunsWaves() {
    for (const Shape shape : {Shape::Straight, Shape::Branch, Shape::Nested}) {
        for (const Size& size : Sizes) {
            for (const Pattern& pattern : AllPatterns()) {
                const Seen seen = RunGroup(Unlowered(shape), shape, pattern, {.size = size});
                std::string wrong = Problem(seen);
                if (wrong.empty()) {
                    wrong = FirstDifference(ByDefinition(shape, pattern, Threads(size)), seen.run.run);
                }
                if (!wrong.empty()) {
                    return fmt::format("{}, {} threads, {}: {}", NameOf(shape), Threads(size), pattern.name, wrong);
                }
            }
        }
    }
    return {};
}

std::string CompareWithWaves(const Seen& wave, const Lowered& lowered, Shape shape, const Size& size,
                             const Pattern& pattern, Schedule schedule, u64 seed = 1, u32 subgroup = 32) {
    const Seen seen = RunGroup(lowered.shader->program, shape, pattern,
                               {.size = size, .subgroup = subgroup, .schedule = schedule, .seed = seed,
                                .shared_bytes = lowered.shared_bytes});
    std::string wrong = Problem(wave) + Problem(seen);
    if (wrong.empty()) {
        wrong = FirstDifference(wave.run.run, seen.run.run);
    }
    return wrong.empty() ? wrong
                         : fmt::format("{}, {} threads, {}, {}: {}", NameOf(shape), Threads(size), pattern.name,
                                       NameOf(schedule), wrong);
}

std::string CompleteMasksAreTheWaves(const Wave64Lowering& passes) {
    for (const Shape shape : {Shape::Straight, Shape::Branch, Shape::Nested, Shape::Twice, Shape::AfterLoop}) {
        for (const Size& size : Sizes) {
            const Lowered lowered = Lower(passes, shape, size);
            const LaneMasks expected = Threads(size) <= 32                                          ? LaneMasks::None
                                       : shape == Shape::Straight || shape == Shape::AfterLoop ? LaneMasks::Completed
                                                                                               : LaneMasks::CompletedEarlier;
            if (lowered.info().lane_masks != expected) {
                return fmt::format("{}, {} threads: the mask is {} instead of {}", NameOf(shape), Threads(size),
                                   Common::LaneMasksText(lowered.info().lane_masks), Common::LaneMasksText(expected));
            }
            const bool every_order = Threads(size) == 64 || Threads(size) == 96;
            for (const Pattern& pattern : AllPatterns()) {
                const Seen wave = RunGroup(Unlowered(shape), shape, pattern, {.size = size});
                for (const Schedule schedule : Schedules) {
                    if (!every_order && schedule != Schedule::LowerFirst && schedule != Schedule::Interleaved) {
                        continue;
                    }
                    std::string wrong = CompareWithWaves(wave, lowered, shape, size, pattern, schedule);
                    if (!wrong.empty()) {
                        return wrong;
                    }
                }
            }
        }
    }
    return {};
}

std::string OrdersAgree(const Lowered& lowered, Shape shape, const Size& size, const Pattern& pattern) {
    const auto run = [&](Schedule schedule, u64 seed) {
        return RunGroup(lowered.shader->program, shape, pattern,
                        {.size = size, .subgroup = 32, .schedule = schedule, .seed = seed,
                         .shared_bytes = lowered.shared_bytes});
    };
    const Seen wave = RunGroup(Unlowered(shape), shape, pattern, {.size = size});
    const Seen lower = run(Schedule::LowerFirst, 1);
    // Lower and upper first run either side of every pair of subgroups up to its barrier before the other one.
    for (const auto& [schedule, seed] :
         {std::pair{Schedule::UpperFirst, u64{1}}, {Schedule::FirstDelayed, 1}, {Schedule::Interleaved, 1},
          {Schedule::RandomAhead, 1}, {Schedule::RandomAhead, 2}, {Schedule::RandomAhead, 3}}) {
        const Seen other = run(schedule, seed);
        std::string wrong = Problem(lower) + Problem(other);
        if (wrong.empty()) {
            wrong = FirstDifference(other.run.run, lower.run.run);
        }
        if (!wrong.empty()) {
            return fmt::format("{}, {} threads, {}: {} against {}: {}; the 64-lane wave has the {}", NameOf(shape),
                               Threads(size), pattern.name, NameOf(Schedule::LowerFirst), NameOf(schedule), wrong,
                               FirstDifference(wave.run.run, other.run.run).empty()   ? "second"
                               : FirstDifference(wave.run.run, lower.run.run).empty() ? "first"
                                                                                      : "values of neither");
        }
    }
    return CompareWithWaves(wave, lowered, shape, size, pattern, Schedule::LowerFirst);
}

std::string AnyOrderOfSubgroups(const Wave64Lowering& passes) {
    const Shape shape = Shape::Twice;
    const Pattern* const patterns[] = {&AllPatterns().front(), &AllPatterns()[12], &AllPatterns().back()};
    for (const u32 threads : {33u, 63u, 64u, 65u, 127u, 128u, 256u, 512u, 1024u}) {
        const Size size{threads, 1, 1};
        const Lowered lowered = Lower(passes, shape, size);
        for (const Pattern* pattern : patterns) {
            if (std::string wrong = OrdersAgree(lowered, shape, size, *pattern); !wrong.empty()) {
                return wrong;
            }
        }
    }
    const Size size{256, 1, 1};
    const Lowered lowered = Lower(passes, shape, size);
    for (u64 seed = 1; seed <= 64; ++seed) {
        const Pattern& pattern = AllPatterns()[seed % AllPatterns().size()];
        const Seen wave = RunGroup(Unlowered(shape), shape, pattern, {.size = size});
        std::string wrong = CompareWithWaves(wave, lowered, shape, size, pattern, Schedule::Random, seed);
        if (!wrong.empty()) {
            return fmt::format("order {}: {}", seed, wrong);
        }
    }
    return {};
}

// Exactly the races asked for: one missing and one more are both failures.
std::string RacesDiffer(const Seen& seen, const std::set<Race>& expected) {
    if (std::string problem = Problem(seen); !problem.empty()) {
        return problem;
    }
    std::set<Race> found;
    std::string examples;
    for (const auto& [race, example] : seen.run.races) {
        found.insert(race);
        examples += (examples.empty() ? "" : "; ") + example;
    }
    if (found == expected) {
        return {};
    }
    return fmt::format("{} kind(s) of race instead of {}: {}", found.size(), expected.size(),
                       examples.empty() ? "none" : examples);
}

std::vector<Schedule> AllSchedules() {
    std::vector<Schedule> schedules{std::begin(Schedules), std::end(Schedules)};
    schedules.push_back(Schedule::RandomAhead);
    return schedules;
}

std::string RacesAreToldApart() {
    using enum Access;
    const SharedStep wait{};
    const Race read_write{Reads, Writes, false};
    const Race read_change{Reads, Changes, false};
    const Race write_change{Writes, Changes, false};
    const auto across = [](Race race) {
        race.across_subgroups = true;
        return race;
    };
    const struct {
        const char* name;
        std::vector<SharedStep> steps;
        std::set<Race> races;
    } cases[] = {
        {"a write its subgroup reads", {{Writes, 0, 0}, {Reads, 31, 0}}, {read_write}},
        {"a write another subgroup reads", {{Writes, 0, 0}, {Reads, 32, 0}}, {across(read_write)}},
        {"a word used again under its readers",
         {{Reads, 31, 0}, {Reads, 32, 0}, {Writes, 0, 0}},
         {read_write, across(read_write)}},
        {"an atomic its subgroup reads plainly", {{Changes, 31, 0}, {Reads, 0, 0}}, {read_change}},
        {"an atomic another subgroup reads plainly", {{Reads, 0, 0}, {Changes, 32, 0}}, {across(read_change)}},
        {"a plain write under atomics",
         {{Writes, 0, 0}, {Changes, 1, 0}, {Changes, 32, 0}},
         {write_change, across(write_change)}},
        {"two plain writes", {{Writes, 0, 0}, {Writes, 32, 0}}, {across({Writes, Writes, false})}},
        {"one race does not hide another",
         {{Writes, 0, 0}, {Reads, 1, 0}, {Changes, 32, 0}},
         {read_write, across(write_change), across(read_change)}},
        {"a race on either side of a barrier and none through it",
         {{Writes, 0, 0}, {Reads, 1, 0}, wait, {Changes, 32, 0}, {Reads, 0, 0}},
         {read_write, across(read_change)}},
        {"barriers between", {{Writes, 0, 0}, wait, {Reads, 31, 0}, {Reads, 32, 0}, wait, {Writes, 0, 0}}, {}},
        {"atomics of several subgroups and waves",
         {{Changes, 0, 0}, {Changes, 31, 0}, {Changes, 32, 0}, {Changes, 64, 0}},
         {}},
        {"one lane alone", {{Writes, 5, 0}, {Reads, 5, 0}, {Changes, 5, 0}, {Writes, 5, 0}}, {}},
        {"words of their own", {{Writes, 0, 0}, {Reads, 32, 4}, {Changes, 1, 8}, {Writes, 64, 12}}, {}},
        {"waves with words of their own",
         {{Writes, 0, 0}, {Writes, 64, 8}, wait, {Changes, 0, 0}, {Changes, 64, 8}, wait, {Reads, 0, 0},
          {Reads, 64, 8}},
         {}},
    };
    for (const auto& [name, steps, races] : cases) {
        const SharedShader shader{steps};
        for (const Schedule schedule : AllSchedules()) {
            const Seen seen{GroupMachine{shader.program, RunConfig{},
                                         {.size = {96, 1, 1}, .subgroup = 32, .schedule = schedule, .shared_bytes = 16}}
                                .Run()};
            if (std::string wrong = RacesDiffer(seen, races); !wrong.empty()) {
                return fmt::format("{}, {}: {}", name, NameOf(schedule), wrong);
            }
            if (!races.empty() && (RacesDiffer(seen, {}).empty() ||
                                   RacesDiffer(seen, {across({Writes, Writes, false}), read_change}).empty())) {
                return fmt::format("{}: another expectation is accepted", name);
            }
        }
    }
    return {};
}

std::string BarriersOrderEveryAccess() {
    const auto run = [](const Lowered& lowered, Shape shape, u32 threads, Schedule schedule) {
        return RunGroup(lowered.shader->program, shape, AllPatterns().front(),
                        {.size = {threads, 1, 1}, .subgroup = 32, .schedule = schedule,
                         .shared_bytes = lowered.shared_bytes});
    };
    // The scratch addresses follow from the lane alone, so one schedule has every race of the group.
    for (const u32 threads : {33u, 63u, 64u, 65u, 127u, 128u, 256u, 512u, 1024u}) {
        for (const Shape shape : {Shape::Straight, Shape::Branch, Shape::Nested, Shape::Twice, Shape::AfterLoop}) {
            const Lowered lowered = Lower(Wave64Lowering{}, shape, {threads, 1, 1});
            if (std::string wrong = RacesDiffer(run(lowered, shape, threads, Schedule::LowerFirst), {});
                !wrong.empty()) {
                return fmt::format("{}, {} threads: {}", NameOf(shape), threads, wrong);
            }
        }
    }
    const struct {
        const char* id;
        std::optional<std::pair<Access, Access>> races;
    } lowerings[] = {
        {nullptr, std::nullopt},
        {"no-wait-for-the-cleared-words", std::pair{Access::Writes, Access::Changes}},
        {"no-wait-for-the-other-half", std::pair{Access::Reads, Access::Changes}},
        {"no-wait-for-the-last-reader", std::pair{Access::Reads, Access::Writes}},
    };
    const Wave64Lowering production{};
    for (const auto& [id, kinds] : lowerings) {
        const Wave64Lowering* const passes = id ? FindLowering(id) : &production;
        if (!passes) {
            return fmt::format("{} is missing", id);
        }
        std::set<Race> expected;
        if (kinds) {
            expected = {{kinds->first, kinds->second, false}, {kinds->first, kinds->second, true}};
        }
        const Lowered lowered = Lower(*passes, Shape::Twice, {33, 1, 1});
        for (const Schedule schedule : AllSchedules()) {
            if (std::string wrong = RacesDiffer(run(lowered, Shape::Twice, 33, schedule), expected); !wrong.empty()) {
                return fmt::format("{}, {}: {}", id ? id : "the lowering itself", NameOf(schedule), wrong);
            }
        }
    }
    return {};
}

std::string IncompleteMasksAreTold(const Wave64Lowering& passes) {
    for (const Shape shape : {Shape::LoadedInside, Shape::InLoop}) {
        for (const Size& size : {Size{64, 1, 1}, Size{96, 1, 1}}) {
            const Lowered lowered = Lower(passes, shape, size);
            bool differs = false;
            for (const Pattern& pattern : AllPatterns()) {
                const Seen seen = RunGroup(lowered.shader->program, shape, pattern,
                                           {.size = size, .subgroup = 32, .shared_bytes = lowered.shared_bytes});
                if (std::string wrong = Problem(seen); !wrong.empty()) {
                    return fmt::format("{}, {} threads, {}: {}", NameOf(shape), Threads(size), pattern.name, wrong);
                }
                differs |= !FirstDifference(RunGroup(Unlowered(shape), shape, pattern, {.size = size}).run.run,
                                            seen.run.run)
                                .empty();
            }
            const LaneMasks told = lowered.info().lane_masks;
            if (differs != Common::LaneMasksIncomplete(told) || told != LaneMasks::Divergent) {
                return fmt::format("{}, {} threads: lanes {} the wave's mask and the mask is {}", NameOf(shape),
                                   Threads(size), differs ? "miss part of" : "have", Common::LaneMasksText(told));
            }
        }
    }
    return {};
}

// Where the other subgroup cannot be asked, a lane still finds its own half where the console has it.
std::string IncompleteMasksKeepTheirHalf(const Wave64Lowering& passes) {
    const Size size{128, 1, 1};
    const Shape shape = Shape::LoadedInside;
    const Lowered lowered = Lower(passes, shape, size);
    for (const Pattern& pattern : AllPatterns()) {
        const Seen seen = RunGroup(lowered.shader->program, shape, pattern,
                                   {.size = size, .subgroup = 32, .shared_bytes = lowered.shared_bytes});
        if (std::string wrong = Problem(seen); !wrong.empty()) {
            return pattern.name + ": " + wrong;
        }
        RunResult expected = ByDefinition(shape, pattern, Threads(size));
        for (StoreEvent& store : expected.stores) {
            const u32 half = store.lane % 64 / 32;
            const u32 word = store.index % MaskShader::StoresPerLane;
            if (word < 2 && word != half) {
                store.data[0] = 0;
            } else if (word == 2) {
                const u32 own = (&store)[int(half) - 2].data[0];
                store.data[0] = u32(std::popcount(own & ((1u << (store.lane % 32)) - 1)));
            }
        }
        if (std::string wrong = FirstDifference(expected, seen.run.run); !wrong.empty()) {
            return fmt::format("{}: {}", pattern.name, wrong);
        }
    }
    return {};
}

std::string SharedMemoryStaysInItsLimit(const Wave64Lowering& passes) {
    constexpr u32 Limit = 64 * 1024;
    for (const u32 own : {0u, 12u, Limit - 16, Limit - 12, Limit - 8, Limit - 4, Limit}) {
        const Size size{128, 1, 1};
        const Lowered lowered = Lower(passes, Shape::Straight, size, 32, own);
        const bool fits = Common::AlignUp(own, 8) + 16 <= Limit;
        const LaneMasks expected = fits ? LaneMasks::Completed : LaneMasks::NoSharedMemory;
        if (lowered.shared_bytes > Limit) {
            return fmt::format("{} bytes of the shader's own: {} bytes past the limit", own, lowered.shared_bytes - Limit);
        }
        if (lowered.info().lane_masks != expected) {
            return fmt::format("{} bytes of the shader's own: the mask is {}", own,
                               Common::LaneMasksText(lowered.info().lane_masks));
        }
    }
    return {};
}

// The production lowering leaves what it replaced to the dead code elimination: nothing may read it until then.
std::string NothingReadsAReplacedMask(const Wave64Lowering& passes) {
    for (const Shape shape : AllShapes) {
        for (const auto& [threads, subgroup] :
             {std::pair{64u, 8u}, {64u, 16u}, {64u, 32u}, {64u, 64u}, {64u, 128u}, {33u, 32u}, {1024u, 32u}}) {
            Lowered lowered = LowerOnly(passes, shape, {threads, 1, 1}, subgroup);
            IR::Program& program = lowered.shader->program;
            std::string wrong = BrokenOperand(program);
            if (wrong.empty()) {
                RunAfterWave64(program);
                wrong = BrokenOperand(program);
            }
            if (wrong.empty() && CountRemoved(program) != 0) {
                wrong = "a removed instruction outlives the dead code elimination";
            }
            if (!wrong.empty()) {
                return fmt::format("{}, {} threads, {} lanes: {}", NameOf(shape), threads, subgroup, wrong);
            }
        }
    }
    return {};
}

IR::Inst* FindInst(const IR::Program& program, IR::Opcode op) {
    for (IR::Block* block : program.blocks) {
        const auto found = std::ranges::find(*block, op, &IR::Inst::GetOpcode);
        if (found != block->end()) {
            return &*found;
        }
    }
    throw std::runtime_error(fmt::format("no {} in the program", IR::NameOf(op)));
}

std::string RemovedInstructionsAreToldFromReadOnes() {
    const Pattern& pattern = AllPatterns().front();
    const Group group{.size = {64, 1, 1}, .subgroup = 32, .shared_bytes = 64};
    Lowered lowered = LowerOnly(Wave64Lowering{}, Shape::Straight, group.size);
    IR::Program& program = lowered.shader->program;
    if (CountRemoved(program) == 0) {
        return "the lowering removed nothing";
    }
    if (std::string broken = BrokenOperand(program); !broken.empty()) {
        return broken;
    }
    if (const std::string error = Problem(RunGroup(program, Shape::Straight, pattern, group));
        error != "unsupported opcode Void") {
        return "the machine runs a removed instruction: " + error;
    }
    RunAfterWave64(program);
    if (std::string error = Problem(RunGroup(program, Shape::Straight, pattern, group)); !error.empty()) {
        return "behind the dead code elimination: " + error;
    }

    MaskShader operand{Shape::Straight};
    FindInst(operand.program, IR::Opcode::Ballot)->Invalidate();
    if (const std::string seen = BrokenOperand(operand.program); seen != "UnpackUint2x32 reads a removed instruction") {
        return "an operand: " + seen;
    }
    MaskShader merge{Shape::Complement};
    IR::Inst* const phi = FindInst(merge.program, IR::Opcode::Phi);
    for (size_t arg = 0; arg < phi->NumArgs(); ++arg) {
        if (!phi->Arg(arg).IsImmediate()) {
            phi->Arg(arg).Inst()->Invalidate();
        }
    }
    if (const std::string seen = BrokenOperand(merge.program); seen != "Phi reads a removed instruction") {
        return "a merge: " + seen;
    }
    MaskShader branch{Shape::Branch};
    FindInst(branch.program, IR::Opcode::ConditionRef)->Invalidate();
    if (const std::string seen = BrokenOperand(branch.program); seen != "a branch reads a removed instruction") {
        return "a condition: " + seen;
    }
    return {};
}

std::string ProgramsGetThePassesOfTheRecompiler() {
    std::ifstream file{std::filesystem::path{ALN_SOURCE_DIR} / "gpu/shadps4/shader_recompiler/recompiler.cpp"};
    const std::string source{std::istreambuf_iterator<char>{file}, {}};
    constexpr std::string_view Call = "Shader::Optimization::";
    size_t at = source.find("Shader::Optimization::LowerWave64BallotPass(");
    if (at == std::string::npos) {
        return "the recompiler has no wave64 lowering";
    }
    for (const std::string_view pass : AfterWave64) {
        at = source.find(Call, at + 1);
        if (at == std::string::npos || !std::string_view{source}.substr(at + Call.size()).starts_with(pass)) {
            return fmt::format("{} does not come next in the recompiler", pass);
        }
    }
    return {};
}

std::string EveryWidthAndGroupSize(const Wave64Lowering& passes) {
    const Pattern* const patterns[] = {&AllPatterns()[8], &AllPatterns()[12], &AllPatterns().back()};
    for (const u32 threads : {33u, 64u, 256u, 512u, 1024u}) {
        const Size size{threads, 1, 1};
        for (const auto& [shape, subgroups] : std::initializer_list<std::pair<Shape, std::vector<u32>>>{
                 {Shape::Straight, {32, 64}},
                 {Shape::Branch, {32, 64}},
                 {Shape::Twice, {32, 64}},
                 {Shape::Complement, {8, 16, 32, 64}},
                 {Shape::Exclusive, {8, 16, 32, 64}}}) {
            for (const u32 subgroup : subgroups) {
                const Lowered lowered = Lower(passes, shape, size, subgroup);
                for (const Pattern* pattern : patterns) {
                    const Seen wave = RunGroup(Unlowered(shape), shape, *pattern, {.size = size});
                    for (const Schedule schedule : {Schedule::UpperFirst, Schedule::Interleaved}) {
                        std::string wrong =
                            CompareWithWaves(wave, lowered, shape, size, *pattern, schedule, 1, subgroup);
                        if (!wrong.empty()) {
                            return fmt::format("{} lanes: {}", subgroup, wrong);
                        }
                    }
                }
            }
        }
    }
    return {};
}

constexpr Shape UnreadShapes[] = {Shape::Complement, Shape::Exclusive, Shape::Chosen, Shape::NeverLeaves};

std::string UnreadRanksCostNothing(const Wave64Lowering& passes) {
    for (const Shape shape : UnreadShapes) {
        for (const Size& size : {Size{64, 1, 1}, Size{96, 1, 1}, Size{1024, 1, 1}}) {
            const Lowered lowered = Lower(passes, shape, size);
            if (lowered.info().lane_masks != LaneMasks::Unread || lowered.ballots != 0 ||
                lowered.info().shared_memory_scratch_size != 0) {
                return fmt::format("{}: {} mask(s) kept, {}, {} scratch bytes", NameOf(shape), lowered.ballots,
                                   Common::LaneMasksText(lowered.info().lane_masks),
                                   lowered.info().shared_memory_scratch_size);
            }
            if (Threads(size) > 96) {
                continue;
            }
            for (const Pattern& pattern : AllPatterns()) {
                const Seen wave = RunGroup(Unlowered(shape), shape, pattern, {.size = size});
                std::string wrong = CompareWithWaves(wave, lowered, shape, size, pattern, Schedule::Interleaved);
                if (!wrong.empty()) {
                    return wrong;
                }
            }
        }
    }
    return {};
}

// Independent of the pass: whatever a ballot returns, an unread rank changes no store and a read one does.
std::string ArbitraryMasksTellReadFromUnread() {
    const auto stores = [](Shape shape, const Pattern& pattern, u64 mask_seed) {
        Group group{.size = {128, 1, 1}};
        group.ballot = [mask_seed](u32 lane, u64) {
            return u64(Garbage(mask_seed, lane, 0)) << 32 | Garbage(mask_seed, lane, 4);
        };
        return RunGroup(Unlowered(shape), shape, pattern, group);
    };
    const auto changes = [&](Shape shape) {
        return std::ranges::any_of(AllPatterns(), [&](const Pattern& pattern) {
            return !FirstDifference(stores(shape, pattern, 1).run.run, stores(shape, pattern, 2).run.run).empty();
        });
    };
    for (const Shape shape : UnreadShapes) {
        if (changes(shape)) {
            return fmt::format("{}: the mask reaches a store", NameOf(shape));
        }
    }
    for (const Shape shape : {Shape::Overlapping, Shape::Carried, Shape::AsAddress, Shape::AsCondition,
                              Shape::ToOtherLanes, Shape::ChangesItsMind}) {
        if (!changes(shape)) {
            return fmt::format("{}: no mask reaches a store", NameOf(shape));
        }
    }
    return {};
}

std::string ReadRanksAreKept(const Wave64Lowering& passes, std::initializer_list<Shape> shapes) {
    for (const Shape shape : shapes) {
        const Lowered lowered = Lower(passes, shape, {64, 1, 1});
        if (lowered.info().lane_masks == LaneMasks::Unread || lowered.ballots == 0) {
            return fmt::format("{}: the mask is {}, {} left", NameOf(shape),
                               Common::LaneMasksText(lowered.info().lane_masks), lowered.ballots);
        }
    }
    return {};
}

std::string StoredRanksAreKept(const Wave64Lowering& passes) {
    return ReadRanksAreKept(passes, {Shape::Overlapping, Shape::Carried, Shape::AsAddress, Shape::ToOtherLanes});
}

std::string DecidingRanksAreKept(const Wave64Lowering& passes) {
    return ReadRanksAreKept(passes, {Shape::AsCondition});
}

std::string RanksOfTheLastIterationAreKept(const Wave64Lowering& passes) {
    return ReadRanksAreKept(passes, {Shape::ChangesItsMind});
}

std::string OnlyTranslationsOfNowAreReused(const Wave64Lowering& passes) {
    for (const Shape shape : {Shape::Straight, Shape::Branch, Shape::LoadedInside, Shape::Complement}) {
        const Lowered lowered = Lower(passes, shape, {64, 1, 1});
        const u32 revision = passes.revision(lowered.info());
        if (revision != PreviousRevision + 1) {
            return fmt::format("{}: revision {}", NameOf(shape), revision);
        }
        const Lowered native = Lower(passes, shape, {64, 1, 1}, 64);
        if (passes.revision(native.info()) != 0 || native.info().lane_masks != LaneMasks::None) {
            return fmt::format("{} on 64 lanes: revision {}", NameOf(shape), passes.revision(native.info()));
        }
    }
    return {};
}

Info Restored(const Info& fresh) {
    Info restored{};
    static_cast<InfoPersistent&>(restored) = fresh;
    return restored;
}

std::string MetadataSurvivesTheCache(const Wave64Metadata& metadata) {
    for (const Shape shape : {Shape::Straight, Shape::Branch, Shape::LoadedInside, Shape::Complement}) {
        const Lowered lowered = Lower(Wave64Lowering{}, shape, {64, 1, 1});
        Serialization::Archive written;
        metadata.write(written, lowered.info());
        Serialization::Archive stored{written.TakeOff()};
        Info restored = Restored(lowered.info());
        if (!metadata.read(stored, restored)) {
            return fmt::format("{}: the entry is refused", NameOf(shape));
        }
        if (restored.lane_masks != lowered.info().lane_masks) {
            return fmt::format("{}: the mask was {} and is {} after the cache", NameOf(shape),
                               Common::LaneMasksText(lowered.info().lane_masks),
                               Common::LaneMasksText(restored.lane_masks));
        }
        if (Vulkan::SpirvRevision(restored) != Vulkan::SpirvRevision(lowered.info())) {
            return fmt::format("{}: SPIR-V revision {} instead of {}", NameOf(shape), Vulkan::SpirvRevision(restored),
                               Vulkan::SpirvRevision(lowered.info()));
        }
    }
    return {};
}

std::string EarlierEntriesAreMadeAnew(const Wave64Metadata& metadata) {
    const auto read = [&](std::initializer_list<u32> words, Info& info) {
        Serialization::Archive written;
        Serialization::Writer writer{written};
        for (const u32 word : words) {
            writer.Write(word);
        }
        Serialization::Archive stored{written.TakeOff()};
        return metadata.read(stored, info);
    };
    Info info{};
    info.hw_stage = HwStage::Compute;
    for (const u32 earlier : {100u, 104u, 105u, PreviousRevision}) {
        if (read({Vulkan::Wave64MetaTag, earlier}, info)) {
            return fmt::format("an entry of revision {} is reused", earlier);
        }
    }
    // Versions before this one wrote no strategy, and the first ones nothing at all.
    info = {};
    if (!read({Vulkan::Wave64MetaTag, 0}, info) || info.cached_wave64_revision != 0u ||
        info.lane_masks != LaneMasks::None) {
        return "an entry without a mask is lost";
    }
    info = {};
    if (!read({}, info) || info.cached_wave64_revision) {
        return "an entry without metadata is lost";
    }
    return {};
}

struct LoweringProof : CounterProof {
    std::string (*check)(const Wave64Lowering&);
};
struct MetadataProof : CounterProof {
    std::string (*check)(const Wave64Metadata&);
};

constexpr const char* Complete = "a completed mask is the one the 64-lane wave has";
constexpr const char* Told = "a mask is called incomplete exactly where lanes miss part of it";
constexpr const char* OwnHalf = "an incomplete mask holds the lane's own half in its place";
constexpr const char* InLimit = "the scratch words stay in the device's shared memory";
constexpr const char* Unread = "a rank no lane reads costs no mask, barrier or shared memory";
constexpr const char* Reaching = "a rank that reaches memory or another lane keeps its mask";
constexpr const char* Deciding = "a rank that decides a branch keeps its mask";
constexpr const char* LastIteration = "a flag read anew says nothing of the last iteration";
constexpr const char* Revision = "a lowered shader has the revision of this lowering";
constexpr const char* Replaced = "nothing reads a mask the lowering replaced";
constexpr const char* AnyOrder = "the order of the subgroups changes nothing";
constexpr const char* Travels = "a restored shader still tells how its masks were made";
constexpr const char* Refused = "SPIR-V of an earlier lowering is made anew";

const LoweringProof LoweringProofs[] = {
    {{BeforeThisLot, Unread, "mask(s) kept"}, UnreadRanksCostNothing},
    {{"upper-half-lost", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"lower-half-lost", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"halves-swapped", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"index-inside-the-subgroup", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"lanes-outside-the-branch-counted", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"bit-31-lost", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"upper-rank-from-the-lower-half", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"waves-share-their-words", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"words-of-the-last-mask-kept", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"no-wait-for-the-cleared-words", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"no-wait-for-the-other-half", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"no-wait-for-the-last-reader", Complete, " instead of "}, CompleteMasksAreTheWaves},
    {{"no-wait-for-the-last-reader", AnyOrder, " instead of "}, AnyOrderOfSubgroups},
    {{"replaced-mask-still-read", Replaced, "UnpackUint2x32 reads a removed instruction"}, NothingReadsAReplacedMask},
    {{"branch-taken-for-uniform", Told, " barrier"}, IncompleteMasksAreTold},
    {{"loop-taken-for-uniform", Told, " barrier"}, IncompleteMasksAreTold},
    {{"guarded-load-moved", Told, "loads outside its branch"}, IncompleteMasksAreTold},
    {{"incomplete-called-complete", Told, "miss part of the wave's mask and the mask is complete"},
     IncompleteMasksAreTold},
    {{"own-half-always-low", OwnHalf, " instead of "}, IncompleteMasksKeepTheirHalf},
    {{"shared-memory-limit-ignored", InLimit, "past the limit"}, SharedMemoryStaysInItsLimit},
    {{"complement-not-understood", Unread, "a rank read where it was not made: 1 mask(s) kept"}, UnreadRanksCostNothing},
    {{"both-conditions-not-understood", Unread, "a rank between exclusive branches: 1 mask(s) kept"},
     UnreadRanksCostNothing},
    {{"chosen-constant-not-understood", Unread, "a rank behind a chosen constant: 1 mask(s) kept"},
     UnreadRanksCostNothing},
    {{"closed-exit-not-understood", Unread, "a rank behind a closed exit: 1 mask(s) kept"}, UnreadRanksCostNothing},
    {{"stores-not-seen", Reaching, "the mask is never read"}, StoredRanksAreKept},
    {{"merges-lose-the-rank", Reaching, "the mask is never read"}, StoredRanksAreKept},
    {{"branches-not-seen", Deciding, "the mask is never read"}, DecidingRanksAreKept},
    {{"flags-of-the-last-iteration-trusted", LastIteration, "the mask is never read"}, RanksOfTheLastIterationAreKept},
    {{"revision-of-0.3.0", Revision, "revision 106"}, OnlyTranslationsOfNowAreReused},
};

const MetadataProof MetadataProofs[] = {
    {{"strategy-not-written", Travels, "after the cache"}, MetadataSurvivesTheCache},
    {{"strategy-not-restored", Travels, "after the cache"}, MetadataSurvivesTheCache},
    {{"any-revision-reused", Refused, "of revision 100 is reused"}, EarlierEntriesAreMadeAnew},
};

template <typename Passes, typename Proofs, typename Mutant>
void TestProofs(const char* what, const Proofs& proofs, const Mutant* mutants, u32 count) {
    std::map<std::string_view, std::string> baselines;
    std::set<std::string_view> used;
    for (const auto& proof : proofs) {
        if (!baselines.contains(proof.property)) {
            baselines[proof.property] = CheckProperty(proof.property, [&] { return proof.check(Passes{}); });
        }
        const Mutant* const mutant = std::find_if(
            mutants, mutants + count, [&](const Mutant& m) { return std::string_view{m.id} == proof.mutant; });
        CHECK_SEEN(mutant != mutants + count, proof.mutant);
        if (mutant != mutants + count) {
            used.insert(proof.mutant);
            CheckMutant(proof, baselines[proof.property], [&] { return proof.check(mutant->passes); });
        }
    }
    CHECK_SEEN(used.size() == count, fmt::format("{} of {} changed copies are checked", used.size(), count));
    PrintRecord(fmt::format("REPORT COUNTER-PROOFS {} {} | {} changed copies | {} checks of them", Platform, what,
                            used.size(), std::size(proofs)));
}

// What the lowering emits has to come out of the SPIR-V back end as well.
void TestProgramsEmit() {
    for (const auto& [shape, ballots, barriers] :
         {std::tuple{Shape::Straight, 0, 3}, std::tuple{Shape::Branch, 0, 3}, std::tuple{Shape::Twice, 0, 11},
          std::tuple{Shape::LoadedInside, 1, 0}, std::tuple{Shape::Complement, 0, 0},
          std::tuple{Shape::NeverLeaves, 0, 0}}) {
        const CheckedInput input(NameOf(shape));
        const Lowered lowered = LowerOnly(Wave64Lowering{}, shape, {64, 1, 1});
        RunAfterWave64(lowered.shader->program);
        lowered.shader->program.syntax_list.pop_back(); // Emit ends the program itself
        const Spirv spirv = Parse(RealShader::Emit(*lowered.shader, 64));
        const auto count = [&](spv::Op op) {
            return std::ranges::count_if(spirv.ops, [&](const SpirvOp& at) { return at.op == op; });
        };
        CHECK_SEEN(count(spv::Op::OpGroupNonUniformBallot) == ballots && count(spv::Op::OpControlBarrier) == barriers,
                   fmt::format("{} ballots, {} barriers", count(spv::Op::OpGroupNonUniformBallot),
                               count(spv::Op::OpControlBarrier)));
    }
}

// Every compute shader of the prepared builds whose masks 0.3.0 left incomplete. All read them for the rank of an append
// only. `threads` is the group's size where a log of the game gives it.
struct GameShader {
    u32 hash;
    u32 threads;
    u32 masks;
    const char* report; ///< the players' reports whose unfinished ticks name it
};

const GameShader GameShaders[] = {
    {0x8c0c9537, 1024, 1, "MQ2MMS UT46H3 Q9NHM3 Z4QR4W"},
    {0x7d39f28a, 64, 1, "MQ2MMS UT46H3 Z4QR4W"},
    {0xb662691b, 512, 1, "MQ2MMS"},
    {0x983cb9a0, 64, 1, "UT46H3"},
    {0x7e147ee8, 64, 1, "UT46H3 (log only)"},
    {0x66668492, 64, 1, nullptr},
    {0x91516e37, 64, 2, nullptr},
    {0x1016fb25, 64, 1, nullptr},
    {0x7c0fca31, 64, 1, nullptr},
    // 1.00, in the order of their counterparts above
    {0x6b17daf4, 1024, 1, nullptr},
    {0xd01a721e, 64, 1, nullptr},
    {0x11322aac, 512, 1, nullptr},
    {0xf3af79cd, 64, 1, nullptr},
    {0x6179c6fe, 64, 1, nullptr},
    {0x3d668243, 64, 1, nullptr},
    {0xe43627d6, 64, 2, nullptr},
    {0x5764af3e, 64, 1, nullptr},
    {0x4b5e0643, 64, 1, nullptr},
    {0x2e0077ce, 64, 1, nullptr},
    {0xf36e047f, 64, 1, nullptr},
    // 1.00 of Asia
    {0x4af67012, 64, 1, nullptr},
    {0x0ff5bc4a, 64, 1, nullptr},
};

// Zeros, small numbers, ordinary floats and, now and then, any bits.
u32 AnyWord(u64 seed, u32 index, u32 offset) {
    const u32 pick = Garbage(seed, index, offset);
    const u32 bits = Garbage(~seed, index, offset);
    switch (pick >> 29) {
    case 0:
        return 0;
    case 1:
    case 2:
        return 1 + (bits & 3);
    case 3:
    case 4:
    case 5:
        return std::bit_cast<u32>(float(bits & 0xFFFF) / 16384.0f);
    case 6:
        return std::bit_cast<u32>(float(bits & 0xFFFF) / -16384.0f);
    default:
        return bits;
    }
}

struct Totals {
    u32 shaders{};
    u32 incomplete_before{};
    u32 incomplete_now{};
    u32 unread{};
    u64 masks_read{};
    u64 stores{};
};

GroupRun RunShader(const Translated& shader, u32 threads, u32 subgroup, u64 seed,
                   std::function<u64(u32, u64)> ballot = {}) {
    RunConfig config;
    config.emitter = [seed](u32 index, u32 offset) { return AnyWord(seed, index, offset); };
    config.undefined_from_emitter = true;
    config.separate_counters = true;
    config.counter_start = seed % 4 == 3 ? 1u << 20 : 0;
    config.iteration_cap = 16;
    config.image_sample = {0x3F000000, 0x3F000000, 0x3F000000, 0x3F000000};
    Group group{.size = {threads, 1, 1}, .subgroup = subgroup, .fixed_slots = true, .ballot = std::move(ballot)};
    group.compare = [seed](u32 lane, u32 compare, u32 nth) {
        return (Garbage(seed ^ (u64(lane) << 32), compare, nth) & 1) != 0;
    };
    return GroupMachine{*shader.program, std::move(config), group}.Run();
}

void TestGameShader(const char* build, const GameShader& shader, const std::vector<u32>& code, Totals& totals) {
    const CheckedInput input(fmt::format("{} cs {:#010x}", build, shader.hash));
    const Wave64Lowering* before_passes = FindLowering(BeforeThisLot);
    CHECK(before_passes != nullptr);
    if (!before_passes) {
        return;
    }
    const auto translate = [&](u32 subgroup, auto lower) {
        SpawnPasses passes{};
        passes.wave64 = lower;
        return Translate(code, shader.hash, false, false, subgroup, shader.threads, passes);
    };
    const auto console = translate(64, nullptr);
    const auto native = translate(64, Wave64Lowering{}.lower);
    const auto before = translate(32, before_passes->lower);
    const auto now = translate(32, Wave64Lowering{}.lower);

    const u32 masks = CountBallots(*console->program);
    CHECK_SEEN(masks == shader.masks, fmt::format("{} masks", masks));
    CHECK(native->info.lane_masks == LaneMasks::None && CountBallots(*native->program) == masks);
    CHECK_SEEN(before->info.lane_masks == LaneMasks::Divergent, Common::LaneMasksText(before->info.lane_masks));
    CHECK_SEEN(now->info.lane_masks == LaneMasks::Unread && CountBallots(*now->program) == 0 &&
                   now->info.shared_memory_scratch_size == 0,
               fmt::format("{}, {} masks, {} scratch bytes", Common::LaneMasksText(now->info.lane_masks),
                           CountBallots(*now->program), now->info.shared_memory_scratch_size));
    CHECK(Optimization::Wave64BinaryRevision(now->info) == PreviousRevision + 1);
    for (const auto* translated : {&console, &native, &before, &now}) {
        const std::string broken = BrokenOperand(*(*translated)->program);
        CHECK_SEEN(broken.empty(), broken);
    }

    const u64 seeds = shader.threads > 512 ? 16 : shader.threads > 64 ? 12 : 48;
    u32 differ_before = 0, differ_now = 0, differ_arbitrary = 0;
    u64 masks_read = 0, stores = 0;
    u32 barriers = 0;
    for (u64 seed = 1; seed <= seeds; ++seed) {
        const CheckedInput from(fmt::format("memory of seed {}", seed));
        const GroupRun wave = RunShader(*console, shader.threads, 64, seed);
        const GroupRun arbitrary = RunShader(*console, shader.threads, 64, seed, [seed](u32 lane, u64) {
            return u64(Garbage(seed + 1000, lane, 0)) << 32 | Garbage(seed + 1000, lane, 4);
        });
        const GroupRun old = RunShader(*before, shader.threads, 32, seed);
        const GroupRun fixed = RunShader(*now, shader.threads, 32, seed);
        for (const GroupRun* run : {&wave, &arbitrary, &old, &fixed}) {
            CHECK_SEEN(ErrorOf(run->run).empty() && run->compares == wave.compares, ErrorOf(run->run));
            CHECK(run->run.atomics == wave.run.atomics && run->run.counters == wave.run.counters);
        }
        const std::string wrong = FirstDifference(wave.run, fixed.run);
        CHECK_SEEN(wrong.empty(), wrong);
        differ_now += !wrong.empty();
        differ_before += !FirstDifference(wave.run, old.run).empty();
        differ_arbitrary += !FirstDifference(wave.run, arbitrary.run).empty();
        masks_read += wave.ballots;
        stores += wave.run.stores.size();
        barriers += fixed.barriers;
    }
    CHECK_SEEN(differ_arbitrary == 0, fmt::format("arbitrary masks change {} of {} runs", differ_arbitrary, seeds));
    CHECK_SEEN(masks_read != 0 && stores != 0, fmt::format("{} masks read, {} stores", masks_read, stores));

    PrintRecord(fmt::format("REPORT cs {:#010x} | {} | group {} | subgroup 32 | masks {} | 0.3.0 {} | now {} | runs that "
                            "differ from 64 lanes {} -> {}, with arbitrary masks {} of {} | barriers {} | scratch {} | "
                            "revision {} | {}",
                            shader.hash, build, shader.threads, masks, Common::LaneMasksText(before->info.lane_masks),
                            Common::LaneMasksText(now->info.lane_masks), differ_before, differ_now, differ_arbitrary,
                            seeds, barriers, now->info.shared_memory_scratch_size,
                            Optimization::Wave64BinaryRevision(now->info),
                            shader.report ? shader.report : "in no report"));
    ++totals.shaders;
    totals.incomplete_before += Common::LaneMasksIncomplete(before->info.lane_masks);
    totals.incomplete_now += Common::LaneMasksIncomplete(now->info.lane_masks);
    totals.unread += masks;
    totals.masks_read += masks_read;
    totals.stores += stores;
}

void TestGameShaders() {
    std::set<u64> wanted;
    for (const GameShader& shader : GameShaders) {
        wanted.insert(shader.hash);
    }
    CHECK(wanted.size() == std::size(GameShaders));
    Totals totals;
    std::set<u64> found;
    u32 builds = 0;
    for (const auto& [build, expected] :
         {std::pair{"CUSA00062-1.06", 9u}, std::pair{"CUSA00062-1.00", 11u}, std::pair{"CUSA04430-1.00", 11u}}) {
        const auto stream = std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared" / build / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            PrintRecord(fmt::format("  SKIPPED {}: no prepared stream.dat", build));
            continue;
        }
        ++builds;
        const Codes codes = CollectShaders(stream, wanted);
        CHECK_SEEN(codes.size() == expected, fmt::format("{}: {} shaders", build, codes.size()));
        for (const GameShader& shader : GameShaders) {
            const auto code = codes.find(shader.hash);
            if (code == codes.end()) {
                continue;
            }
            found.insert(shader.hash);
            try {
                TestGameShader(build, shader, code->second, totals);
            } catch (const std::exception& error) {
                ++g_failures;
                PrintRecord(fmt::format("FAIL {} cs {:#010x}: NOT ANALYSED, {}", build, shader.hash, error.what()));
            }
        }
    }
    CHECK_SEEN(builds != 3 || found.size() == wanted.size(), fmt::format("{} of {} shaders", found.size(), wanted.size()));
    PrintRecord(fmt::format("REPORT TOTAL {} | {} builds | {} shaders | incomplete {} -> {} | masks proven unread {} | {} "
                            "masks read and {} stores compared",
                            Platform, builds, totals.shaders, totals.incomplete_before, totals.incomplete_now,
                            totals.unread, totals.masks_read, totals.stores));
}

// Two streams on one open file, as the runners of both platforms give them to a suite.
struct SharedLog {
    FILE* out = std::tmpfile();
    FILE* err{};

    SharedLog() {
        if (out) {
#ifdef _WIN32
            err = _fdopen(_dup(_fileno(out)), "w+b");
#else
            err = fdopen(dup(fileno(out)), "w+b");
#endif
        }
        if (!err) {
            throw std::runtime_error("no temporary file");
        }
    }
    ~SharedLog() {
        std::fclose(err);
        std::fclose(out);
    }
    SharedLog(const SharedLog&) = delete;
    SharedLog& operator=(const SharedLog&) = delete;

    std::multiset<std::string> Lines() {
        std::fflush(out);
        std::fseek(out, 0, SEEK_SET);
        std::multiset<std::string> lines;
        std::string line;
        for (int c = std::fgetc(out); c != EOF; c = std::fgetc(out)) {
            if (c == '\n') {
                lines.insert(std::exchange(line, {}));
            } else {
                line += char(c);
            }
        }
        if (!line.empty()) {
            lines.insert(line);
        }
        return lines;
    }
};

std::string RecordsStayWhole() {
    constexpr u32 Count = 400;
    const auto record = [](u32 n) {
        return fmt::format("MUTATION DETECTED m{} | property: p | expected: e | observed: {}", n,
                           std::string(n % 50 == 0 ? 10000 : 100 + n % 300, 'o'));
    };
    const auto warning = [](u32 n) { return fmt::format("GPU [Render.Recompiler] <Warning> message {}", n); };
    std::multiset<std::string> expected;
    for (u32 n = 0; n < Count; ++n) {
        expected.insert(record(n));
        expected.insert(warning(n));
    }

    SharedLog together;
    std::thread other{[&] {
        for (u32 n = 0; n < Count; ++n) {
            PrintRecord(warning(n), together.err);
        }
    }};
    for (u32 n = 0; n < Count; ++n) {
        PrintRecord(record(n), together.out);
    }
    other.join();
    if (together.Lines() != expected) {
        return "a line is torn, lost or doubled";
    }

    SharedLog buffered;
    for (u32 n = 0; n < Count; ++n) {
        std::fprintf(buffered.out, "%s\n", record(n).c_str());
        PrintRecord(warning(n), buffered.err);
    }
    return buffered.Lines() == expected ? "a buffered stream keeps them whole too: the check sees nothing" : "";
}

} // namespace

int main(int argc, char**) {
    if (argc != 1) {
        return 2;
    }
    CheckProperty("the reference machine runs 64-lane waves", MachineRunsWaves);
    CheckProperty("arbitrary masks tell a rank that is read from one that is not", ArbitraryMasksTellReadFromUnread);
    CheckProperty("a record stays whole among the messages of the recompiler", RecordsStayWhole);
    CheckProperty("the small programs get the passes of the recompiler", ProgramsGetThePassesOfTheRecompiler);
    CheckProperty("a removed instruction is told from one that is still read", RemovedInstructionsAreToldFromReadOnes);
    CheckProperty("every subgroup width and group size stores what 64-lane waves store",
                  [] { return EveryWidthAndGroupSize(Wave64Lowering{}); });
    CheckProperty("a race is told from the accesses a barrier orders", RacesAreToldApart);
    CheckProperty("barriers order every access to the scratch words", BarriersOrderEveryAccess);
    TestProofs<Wave64Lowering>("lowering", LoweringProofs, LoweringMutants, LoweringMutantCount);
    TestProofs<Wave64Metadata>("metadata", MetadataProofs, MetadataMutants, MetadataMutantCount);
    TestProgramsEmit();
    TestGameShaders();
    PrintRecord(fmt::format("{} checks, {} failures", g_checks, g_failures));
    return g_failures == 0 ? 0 : 1;
}
