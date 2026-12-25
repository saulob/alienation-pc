// Issue #26: draw tick 5377833 never completed; it held 40 compute dispatches. Their shaders are read from the prepared
// builds, translated with the production passes and run lane by lane, next to hand-built loops of the shapes the spawn
// passes accept and refuse. Each property is also checked on copies of the passes with one change. No Vulkan, no
// window.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <spirv/unified1/spirv.hpp11>

#include "common/object_pool.h"
#include "issue26_check.h"
#include "issue26_dma.h"
#include "real_shader_harness.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/ir/passes/wave64_revision.h"
#include "spawn_passes.h"
#include "video_core/pipeline_cache_policy.h"

// The recompiler passes read the runtime toggles.
extern "C" std::uint64_t runtime_disabled_optimizations = 0;

namespace {

using namespace RealShader;
using Node = IR::AbstractSyntaxNode;

constexpr u32 Budget = 256;
constexpr u32 EmitterBuffer = 0;
constexpr u32 ParticleBuffer = 1;
constexpr u32 GdsBuffer = 2;
constexpr u32 AfterLoop = 0x100000;
constexpr u32 ArgsSlot = 0x200000;
constexpr u32 PadThreads = 63;
constexpr float LoopThreshold = 0.95f;

const SpawnPasses Untouched{[](IR::Program&) { return 0u; },
                            [](IR::Program&, const RuntimeInfo&, const Profile&) { return 0u; },
                            Optimization::SpawnLoopBoundRevision};

const SpawnPasses* MutantPasses(std::string_view id) {
    for (u32 i = 0; i < SpawnMutantCount; ++i) {
        if (id == SpawnMutants[i].id) {
            return &SpawnMutants[i].passes;
        }
    }
    return nullptr;
}

struct HandBuilt {
    Common::ObjectPool<IR::Inst> insts{1024};
    Common::ObjectPool<IR::Block> block_pool{32};
    Info info{};
    IR::Program program{info};

    HandBuilt() {
        info.hw_stage = HwStage::Compute;
        info.sw_stage = SwStage::Compute;
        constexpr IR::Type U32 = IR::Type::U32;
        info.buffers.push_back(BufferResource{.used_types = U32, .buffer_type = BufferType::Guest});
        info.buffers.push_back(BufferResource{.used_types = U32, .buffer_type = BufferType::Guest, .is_written = true});
        info.buffers.push_back(
            BufferResource{.used_types = U32, .buffer_type = BufferType::GdsBuffer, .is_written = true});
    }

    IR::Block* NewBlock() {
        return block_pool.Create(insts);
    }
    void Place(IR::Block* block) {
        program.blocks.push_back(block);
        program.syntax_list.push_back(Node{.data = {.block = block}, .type = Node::Type::Block});
    }
    void Open(const IR::U1& cond, IR::Block* body, IR::Block* merge) {
        Node node{.type = Node::Type::If};
        node.data.if_node = {cond, body, merge};
        program.syntax_list.push_back(node);
    }
    void Close(IR::Block* merge) {
        Node node{.type = Node::Type::EndIf};
        node.data.end_if.merge = merge;
        program.syntax_list.push_back(node);
    }
    static IR::Inst* NewPhi(IR::Block* block, IR::Type type) {
        IR::Inst* phi = &*block->PrependNewInst(block->end(), IR::Opcode::Phi);
        phi->SetFlags(type);
        return phi;
    }
    static IR::U32 Append(IR::IREmitter& ir, u32 counter = 0) {
        return IR::U32{ir.BufferAtomicIAdd(ir.Imm32(GdsBuffer), ir.Imm32(counter), ir.Imm32(1u), {})};
    }
    static void Store(IR::IREmitter& ir, const IR::Value& index, const IR::Value& value) {
        ir.StoreBufferU32(1, ir.Imm32(ParticleBuffer), index, value, {});
    }

    size_t InstCount() const {
        size_t n = 0;
        for (const IR::Block* block : program.blocks) {
            n += size_t(std::distance(block->begin(), block->end()));
        }
        return n;
    }
};

enum class Kept { RandomState, Index };
enum class Accept { HalfTheDraws, AboveConstant, AboveLoaded, BelowLoaded };

// Loop 1 of cs 0x2d04be9f appends under a random draw, loops 1 and 2 of cs 0x4855a58e on every iteration; the lane's
// random state goes on to the next loop in all three.
struct Shape {
    bool conditional{};
    Kept kept{Kept::RandomState};
    bool constant_trips{};
    Accept accept{Accept::HalfTheDraws};
    bool writes_when_full{};  // the store sits where the append found no slot
};

// One step of the particle shaders' random state.
u32 Step(u32 state) {
    state = state * 1664525u + 1013904223u;
    state ^= state << 13;
    state ^= state >> 17;
    return state ^ (state << 5);
}

struct LoopShader : HandBuilt {
    static IR::U32 Draw(IR::IREmitter& ir, const IR::U32& state) {
        IR::U32 v{ir.IAdd(ir.IMul(state, ir.Imm32(1664525u)), ir.Imm32(1013904223u))};
        v = IR::U32{ir.BitwiseXor(ir.ShiftLeftLogical(v, ir.Imm32(13u)), v)};
        v = IR::U32{ir.BitwiseXor(ir.ShiftRightLogical(v, ir.Imm32(17u)), v)};
        return IR::U32{ir.BitwiseXor(ir.ShiftLeftLogical(v, ir.Imm32(5u)), v)};
    }

    explicit LoopShader(const Shape& shape) {
        IR::Block* pre = NewBlock();
        IR::Block* header = NewBlock();
        IR::Block* range = NewBlock();
        IR::Block* body = NewBlock();
        IR::Block* write = NewBlock();
        IR::Block* latch = NewBlock();
        IR::Block* cont = NewBlock();
        IR::Block* merge = NewBlock();

        IR::IREmitter p{*pre};
        const IR::U32 lane = p.GetAttributeU32(IR::Attribute::LocalInvocationId);
        const IR::U32 loaded{p.LoadBufferU32(1, p.Imm32(EmitterBuffer), p.Imm32(0u), {})};
        const IR::U32 chosen{p.Select(p.ILessThan(lane, p.Imm32(4u), false), p.Imm32(17u), p.Imm32(16u))};
        const IR::U32 trips = shape.constant_trips ? chosen : loaded;
        const IR::U32 loaded_seed{p.LoadBufferU32(1, p.Imm32(EmitterBuffer), p.Imm32(1u), {})};
        const IR::U32 seed{p.BitwiseXor(loaded_seed, lane)};
        const IR::U32 loaded_threshold{p.LoadBufferU32(1, p.Imm32(EmitterBuffer), p.Imm32(2u), {})};
        const IR::F32 threshold = p.BitCast<IR::F32>(loaded_threshold);
        Place(pre);

        IR::Inst* index = NewPhi(header, IR::Type::U32);
        IR::Inst* active = NewPhi(header, IR::Type::U1);
        IR::Inst* random = NewPhi(header, IR::Type::U32);
        Place(header);
        Node loop{.type = Node::Type::Loop};
        loop.data.loop = {range, cont, merge};
        program.syntax_list.push_back(loop);

        IR::IREmitter r{*range};
        const IR::U1 in_range = r.ILessThan(IR::U32{IR::Value{index}}, trips, true);
        const IR::U1 still = r.LogicalAnd(IR::U1{IR::Value{active}}, in_range);
        const IR::U1 leave = r.ConditionRef(r.LogicalNot(still));
        Place(range);
        Node brk{.type = Node::Type::Break};
        brk.data.break_node = {leave, merge, body};
        program.syntax_list.push_back(brk);

        IR::IREmitter b{*body};
        const IR::U32 drawn = Draw(b, IR::U32{IR::Value{random}});
        IR::U32 next_random = drawn;
        if (shape.conditional) {
            IR::Block* inner = NewBlock();
            IR::Block* inner_end = NewBlock();
            const IR::F32 fraction{b.FPMul(b.ConvertUToF(32, 32, drawn), b.Imm32(0x1p-32f))};
            const IR::U1 passes = shape.accept == Accept::HalfTheDraws
                                      ? b.IGreaterThan(drawn, b.Imm32(0x80000000u), false)
                                  : shape.accept == Accept::AboveConstant
                                      ? b.FPLessThan(b.Imm32(LoopThreshold), fraction)
                                  : shape.accept == Accept::AboveLoaded ? b.FPGreaterThan(fraction, threshold)
                                                                        : b.FPLessThan(fraction, threshold);
            const IR::U1 hit = b.LogicalAnd(still, passes);
            const IR::U1 open = b.ConditionRef(hit);
            Place(body);
            Open(open, inner, latch);
            IR::IREmitter in{*inner};
            const IR::U32 redrawn = Draw(in, drawn);
            const IR::U32 slot = Append(in);
            const IR::U1 under = in.IGreaterThan(in.Imm32(Budget), slot, false);
            const IR::U1 accepted = in.ConditionRef(in.LogicalAnd(hit, under));
            Place(inner);
            Open(accepted, write, inner_end);
            IR::IREmitter w{*write};
            Store(w, slot, redrawn);
            Place(write);
            Close(inner_end);
            Place(inner_end);
            Close(latch);
            IR::Inst* joined = NewPhi(latch, IR::Type::U32);
            joined->AddPhiOperand(body, drawn);
            joined->AddPhiOperand(inner_end, redrawn);
            next_random = IR::U32{IR::Value{joined}};
        } else {
            const IR::U32 slot = Append(b);
            const IR::U1 under = b.IGreaterThan(b.Imm32(Budget), slot, false);
            const IR::U1 reached = shape.writes_when_full ? b.LogicalNot(under) : under;
            const IR::U1 accepted = b.ConditionRef(b.LogicalAnd(still, reached));
            Place(body);
            Open(accepted, write, latch);
            IR::IREmitter w{*write};
            Store(w, slot, drawn);
            Place(write);
            Close(latch);
        }

        IR::IREmitter l{*latch};
        const IR::U32 next{l.IAdd(IR::U32{IR::Value{index}}, l.Imm32(1u))};
        Place(latch);
        IR::IREmitter c{*cont};
        const IR::U1 again = c.ConditionRef(c.Imm1(true));
        Place(cont);
        Node repeat{.type = Node::Type::Repeat};
        repeat.data.repeat = {again, header, merge};
        program.syntax_list.push_back(repeat);

        IR::IREmitter m{*merge};
        const IR::Value left{shape.kept == Kept::Index ? index : random};
        Store(m, m.IAdd(lane, m.Imm32(AfterLoop)), left);
        Place(merge);

        index->AddPhiOperand(pre, IR::Value{0u});
        index->AddPhiOperand(cont, next);
        active->AddPhiOperand(pre, IR::Value{true});
        active->AddPhiOperand(cont, still);
        random->AddPhiOperand(pre, seed);
        random->AddPhiOperand(cont, next_random);
    }
};

// Around the pad: nothing, a branch some lanes return from, or a loop.
enum class Flow { Straight, SomeLanesReturn, InLoop };

// The shader that ends an effect's list: every lane appends an empty record, then lane 0 appends once more to read how
// many there are and writes the next indirect dispatch's group count.
struct PadShader : HandBuilt {
    explicit PadShader(u32 args_counter = 0, Flow flow = Flow::Straight) {
        IR::Block* pre = NewBlock();
        IR::Block* again = NewBlock();
        IR::Block* left = NewBlock();
        if (flow != Flow::Straight) {
            IR::Block* entry = NewBlock();
            IR::IREmitter e{*entry};
            const IR::U1 leaves = e.ConditionRef(
                e.IGreaterThan(e.GetAttributeU32(IR::Attribute::LocalInvocationId), e.Imm32(40u), false));
            Place(entry);
            if (flow == Flow::SomeLanesReturn) {
                IR::Block* gone = NewBlock();
                Open(leaves, gone, pre);
                Place(gone);
                program.syntax_list.push_back(Node{.type = Node::Type::Return});
                Close(pre);
            } else {
                Node loop{.type = Node::Type::Loop};
                loop.data.loop = {pre, again, left};
                program.syntax_list.push_back(loop);
            }
        }
        IR::Block* write = NewBlock();
        IR::Block* mid = NewBlock();
        IR::Block* args = NewBlock();
        IR::Block* done = NewBlock();

        IR::IREmitter p{*pre};
        const IR::U32 lane = p.GetAttributeU32(IR::Attribute::LocalInvocationId);
        const IR::U32 slot = Append(p);
        const IR::U1 accepted = p.ConditionRef(p.IGreaterThan(p.Imm32(Budget), slot, false));
        Place(pre);
        Open(accepted, write, mid);
        IR::IREmitter w{*write};
        Store(w, slot, w.Imm32(0u));
        Place(write);
        Close(mid);

        IR::IREmitter t{*mid};
        const IR::U1 first = t.ConditionRef(t.IEqual(lane, t.Imm32(0u)));
        Place(mid);
        Open(first, args, done);
        IR::IREmitter a{*args};
        const IR::U32 total = Append(a, args_counter);
        Store(a, a.Imm32(ArgsSlot), a.ShiftRightLogical(a.UMin(a.Imm32(Budget), total), a.Imm32(5u)));
        Place(args);
        Close(done);
        Place(done);
        if (flow == Flow::InLoop) {
            IR::IREmitter r{*again};
            const IR::U1 more = r.ConditionRef(r.IEqual(lane, r.Imm32(1u)));
            Place(again);
            Node repeat{.type = Node::Type::Repeat};
            repeat.data.repeat = {more, program.blocks.front(), left};
            program.syntax_list.push_back(repeat);
            Place(left);
        }
    }
};

std::string ErrorOf(const RunResult& result) {
    if (!result.error.empty()) {
        return result.error;
    }
    for (const LaneSummary& lane : result.lanes) {
        if (!lane.error.empty()) {
            return lane.error;
        }
    }
    return {};
}

u32 CappedLanes(const RunResult& result) {
    return u32(std::ranges::count_if(result.lanes, [](const LaneSummary& lane) { return lane.capped; }));
}

u64 MostIterations(const RunResult& result) {
    u64 most = 0;
    for (const LaneSummary& lane : result.lanes) {
        most = std::max(most, lane.iterations - lane.capped);
    }
    return most;
}

std::string Describe(const RunResult& result) {
    std::string out = fmt::format("{} stores, {} atomics, at most {} iterations", result.stores.size(), result.atomics,
                                  MostIterations(result));
    for (const auto& [address, value] : result.counters) {
        out += fmt::format(", counter {:#x} at {}", address, value);
    }
    if (const u32 capped = CappedLanes(result)) {
        const auto first = std::ranges::find(result.lanes, true, &LaneSummary::capped);
        out += fmt::format(", {} lane(s) stopped by the iteration limit, first lane {}", capped,
                           first - result.lanes.begin());
    }
    const std::string error = ErrorOf(result);
    return error.empty() ? out : fmt::format("{}, interpreter: {}", out, error);
}

struct LoopCase {
    Shape shape{};
    u32 trips{};
    u32 start{};
    u32 lanes{1};
    Order order{Order::Serial};
    u64 seed{1};
    u64 mask{~0ull};
    u64 cap{1u << 14};
    u32 random{0x9E3779B9u};
    float threshold{};
};

struct LoopRun {
    std::string error;
    u32 capped{};
    u64 iterations{};
    u32 counter{};
    std::vector<std::pair<u32, u32>> slots{};
    std::map<u32, u32> kept{};

    bool operator==(const LoopRun&) const = default;
};

LoopRun RunLoop(const LoopCase& c, const SpawnPasses& passes) {
    LoopShader shader{c.shape};
    passes.bound(shader.program);
    RunConfig config;
    config.emitter = [&c](u32 index, u32) {
        return index == 0 ? c.trips : index == 1 ? c.random : std::bit_cast<u32>(c.threshold);
    };
    config.counter_start = c.start;
    config.lanes = c.lanes;
    config.lane_mask = c.mask;
    config.order = c.order;
    config.seed = c.seed;
    config.iteration_cap = c.cap;
    const RunResult result = Interpreter{shader.program, config}.Run();
    LoopRun run{.error = ErrorOf(result), .capped = CappedLanes(result), .iterations = MostIterations(result),
                .counter = result.counter};
    if (run.error.empty() && result.unset_reads != 0) {
        run.error = fmt::format("{} operands read before anything wrote them", result.unset_reads);
    }
    for (const StoreEvent& event : result.stores) {
        if (event.index >= AfterLoop) {
            run.kept[event.index - AfterLoop] = event.data[0];
        } else {
            run.slots.emplace_back(event.index, event.data[0]);
        }
    }
    std::ranges::sort(run.slots);
    return run;
}

struct PadRun {
    std::string error;
    u32 barriers{};
    u32 groups{};
};

PadRun RunPad(const SpawnPasses& passes, u32 threads, u32 subgroup, u32 start, u32 args_counter = 0) {
    PadShader shader{args_counter};
    RuntimeInfo runtime_info{};
    runtime_info.Initialize(HwStage::Compute, SwStage::Compute);
    runtime_info.hw.cs.workgroup_size = {threads, 1, 1};
    Profile profile{};
    profile.subgroup_size = subgroup;
    PadRun run;
    run.barriers = passes.order(shader.program, runtime_info, profile);
    if (threads > 64) {
        return run;
    }
    RunConfig config;
    config.emitter = [](u32, u32) { return 0u; };
    config.counter_start = start;
    config.lanes = threads;
    config.subgroup_size = subgroup;
    config.order = Order::Subgroups;
    config.separate_counters = true;
    const RunResult result = Interpreter{shader.program, config}.Run();
    run.error = ErrorOf(result);
    for (const StoreEvent& event : result.stores) {
        if (event.index == ArgsSlot) {
            run.groups = event.data[0];
        }
    }
    return run;
}

std::string LoopEnds(const Shape& shape, const SpawnPasses& passes) {
    const LoopRun run = RunLoop({.shape = shape, .trips = 1u << 24, .start = Budget, .lanes = 4}, passes);
    if (!run.error.empty()) {
        return run.error;
    }
    return run.capped == 0 ? std::string{}
                           : fmt::format("{} of 4 lanes still appending to a spent pool after {} iterations",
                                         run.capped, run.iterations);
}

std::string ConditionalLoopEnds(const SpawnPasses& passes) {
    return LoopEnds({.conditional = true}, passes);
}

std::string RandomStateLoopEnds(const SpawnPasses& passes) {
    return LoopEnds({}, passes);
}

// A lane that wants no more than the pool holds runs every iteration, so its later random draws are the original's.
std::string OrdinaryLanesAreUntouched(const SpawnPasses& passes) {
    for (const bool conditional : {false, true}) {
        for (const u32 trips : {1u, 5u, Budget, Budget + 1}) {
            for (const u32 start : {0u, Budget - 3, Budget}) {
                const LoopCase c{.shape = {.conditional = conditional}, .trips = trips, .start = start, .lanes = 3};
                const LoopRun before = RunLoop(c, Untouched);
                const LoopRun after = RunLoop(c, passes);
                if (!before.error.empty() || !after.error.empty()) {
                    return before.error + after.error;
                }
                if (after != before) {
                    return fmt::format("{} trips from counter {}: {} iterations instead of {}, random state {}", trips,
                                       start, after.iterations, before.iterations,
                                       after.kept == before.kept ? "kept" : "changed");
                }
            }
        }
    }
    return {};
}

std::string CounterEndsAtTheOriginalValue(const SpawnPasses& passes) {
    constexpr u32 Trips = 100000;
    for (const u32 start : {0u, Budget - 1, Budget, 1000000u}) {
        const LoopRun run = RunLoop({.trips = Trips, .start = start, .lanes = 4}, passes);
        const u32 expected = start + 4 * Trips;
        if (!run.error.empty() || run.capped != 0 || run.counter != expected) {
            return fmt::format("from {}: counter {} instead of {}, {} lane(s) capped {}", start, run.counter, expected,
                               run.capped, run.error);
        }
    }
    return {};
}

std::string EndsWithoutParticles(const LoopCase& c, const SpawnPasses& passes, const std::string& what) {
    const LoopRun run = RunLoop(c, passes);
    if (!run.error.empty()) {
        return run.error;
    }
    if (run.capped != 0) {
        return fmt::format("{}: {} of {} lanes still looping after {} iterations", what, run.capped, c.lanes,
                           run.iterations);
    }
    return run.counter == 0 && run.slots.empty() ? std::string{} : fmt::format("{}: {} appended", what, run.counter);
}

// Zero probability, a limit past the largest draw and a comparison with NaN, with every slot of the pool free.
std::string ImpossibleDrawsEnd(const SpawnPasses& passes) {
    constexpr float Inf = std::numeric_limits<float>::infinity();
    constexpr float Nan = std::numeric_limits<float>::quiet_NaN();
    for (const auto& [accept, threshold] :
         {std::pair{Accept::AboveLoaded, 1.0f}, std::pair{Accept::AboveLoaded, 2.0f},
          std::pair{Accept::AboveLoaded, Inf}, std::pair{Accept::AboveLoaded, Nan},
          std::pair{Accept::BelowLoaded, 0.0f}, std::pair{Accept::BelowLoaded, -0.0f},
          std::pair{Accept::BelowLoaded, -1.0f}, std::pair{Accept::BelowLoaded, Nan}}) {
        const LoopCase c{.shape = {.conditional = true, .accept = accept}, .trips = 1u << 24, .lanes = 4,
                         .threshold = threshold};
        const char* side = accept == Accept::AboveLoaded ? "above" : "below";
        const std::string seen = EndsWithoutParticles(c, passes, fmt::format("draws {} {}", side, threshold));
        if (!seen.empty()) {
            return seen;
        }
    }
    return {};
}

// 34 of the 2^32 random states never reach a draw above 0.95: they form these three cycles.
constexpr std::pair<u32, u32> RejectedCycles[] = {{0x4e045a62, 1}, {0x1b38c6eb, 5}, {0x0cb2a2cc, 28}};

std::string RepeatingStateEnds(const SpawnPasses& passes) {
    for (const auto& [state, length] : RejectedCycles) {
        u32 at = state;
        for (u32 i = 0; i < length; ++i) {
            at = Step(at);
            if (LoopThreshold < 0x1p-32f * float(at)) {
                return fmt::format("state {:#x} does reach an accepted draw", state);
            }
        }
        if (at != state) {
            return fmt::format("state {:#x} does not repeat after {} draws", state, length);
        }
        const LoopCase c{.shape = {.conditional = true, .accept = Accept::AboveConstant}, .trips = 1u << 24,
                         .cap = 256, .random = state};
        if (std::string seen = EndsWithoutParticles(c, passes, fmt::format("a cycle of {}", length)); !seen.empty()) {
            return seen;
        }
    }
    return {};
}

// The longest wait of any random state for a draw above 0.95 is 460 draws, after 0xf3d5bb34. Every iteration still runs
// although the lane asks for more than the pool, and what is read after the loop stays the same.
std::string LongWaitsKeepEverything(const SpawnPasses& passes) {
    constexpr u32 Waits = 0xf3d5bb34;
    u32 at = Step(Waits);
    u32 waited = 1;
    while (!(LoopThreshold < 0x1p-32f * float(at)) && waited < 1000) {
        at = Step(at);
        ++waited;
    }
    if (waited != 460) {
        return fmt::format("the state waits {} draws, not 460", waited);
    }
    for (const auto& [accept, threshold] :
         {std::pair{Accept::AboveConstant, 0.0f}, std::pair{Accept::AboveLoaded, LoopThreshold},
          std::pair{Accept::AboveLoaded, 0x1.fffffep-1f}, std::pair{Accept::BelowLoaded, 0x1p-20f}}) {
        const LoopCase c{.shape = {.conditional = true, .accept = accept}, .trips = 3000, .random = Waits,
                         .threshold = threshold};
        const LoopRun before = RunLoop(c, Untouched);
        const LoopRun after = RunLoop(c, passes);
        if (!before.error.empty() || !after.error.empty()) {
            return before.error + after.error;
        }
        if (after != before) {
            return fmt::format("{} of {} iterations, {} of {} particles, random state {}", after.iterations,
                               before.iterations, after.slots.size(), before.slots.size(),
                               after.kept == before.kept ? "kept" : "changed");
        }
    }
    return {};
}

// A lane that asks for far more than the pool takes every slot left, with the particles the original writes there.
std::string PoolIsFilled(const SpawnPasses& passes) {
    for (const bool conditional : {false, true}) {
        for (const u32 start : {0u, 7u}) {
            const LoopCase c{.shape = {.conditional = conditional}, .trips = 1u << 20, .start = start, .cap = 4096};
            const LoopRun before = RunLoop(c, Untouched);
            const LoopRun after = RunLoop(c, passes);
            if (!after.error.empty()) {
                return after.error;
            }
            if (before.slots.size() != Budget - start || after.slots != before.slots) {
                return fmt::format("{} appends from counter {}: {} of {} particles written",
                                   conditional ? "conditional" : "plain", start, after.slots.size(), Budget - start);
            }
        }
    }
    return {};
}

std::string LeftAlone(const Shape& shape, const SpawnPasses& passes) {
    LoopShader shader{shape};
    const size_t before = shader.InstCount();
    const u32 bounded = passes.bound(shader.program);
    return bounded == 0 && shader.InstCount() == before ? std::string{}
                                                        : fmt::format("{} loop(s) rewritten", bounded);
}

std::string OnlyRandomStateMayLeave(const SpawnPasses& passes) {
    return LeftAlone({.kept = Kept::Index}, passes);
}

std::string ConstantTripsAreLeftAlone(const SpawnPasses& passes) {
    return LeftAlone({.constant_trips = true}, passes);
}

std::string FullPoolBranchIsLeftAlone(const SpawnPasses& passes) {
    return LeftAlone({.writes_when_full = true}, passes);
}

std::string GroupCountSeesTheWholeGroup(const SpawnPasses& passes) {
    for (const u32 subgroup : {8u, 16u, 32u}) {
        for (const u32 start : {0u, 1u, 33u, Budget - 40, Budget, 0x7FFFFFFFu}) {
            const PadRun run = RunPad(passes, PadThreads, subgroup, start);
            const u32 expected = std::min(Budget, start + PadThreads) >> 5;
            if (!run.error.empty() || run.groups != expected) {
                return fmt::format("{} records before, subgroups of {}: {} group(s) instead of {} {}", start, subgroup,
                                   run.groups, expected, run.error);
            }
        }
    }
    return {};
}

std::vector<u32> Emit(HandBuilt& shader, u32 threads) {
    RuntimeInfo runtime_info{};
    runtime_info.Initialize(HwStage::Compute, SwStage::Compute);
    runtime_info.hw.cs.workgroup_size = {threads, 1, 1};
    Profile profile{};
    profile.subgroup_size = 32;
    profile.max_shared_memory_size = 64 * 1024;
    profile.supported_spirv = 0x00010500;
    profile.support_int64 = true;
    profile.supports_workgroup_explicit_memory_layout = true;
    profile.support_fp32_signed_zero_inf_nan_preserve = true;
    profile.support_fp32_denorm_flush = true;
    shader.program.syntax_list.push_back(Node{.type = Node::Type::Return});
    shader.program.post_order_blocks.assign(shader.program.blocks.rbegin(), shader.program.blocks.rend());
    Optimization::CollectShaderInfoPass(shader.program, profile);
    Backend::Bindings bindings{};
    return Backend::SPIRV::EmitSPIRV(profile, runtime_info, shader.program, bindings);
}

struct SpirvOp {
    spv::Op op;
    std::vector<u32> args;
};

struct Spirv {
    std::map<u32, u32> constants;
    std::vector<SpirvOp> ops;
};

Spirv Parse(const std::vector<u32>& code) {
    Spirv out;
    for (size_t at = 5; at < code.size() && (code[at] >> 16) != 0; at += code[at] >> 16) {
        SpirvOp op{spv::Op(code[at] & 0xFFFF), {code.begin() + at + 1, code.begin() + at + (code[at] >> 16)}};
        if (op.op == spv::Op::OpConstant && op.args.size() == 3) {
            out.constants[op.args[1]] = op.args[2];
        }
        out.ops.push_back(std::move(op));
    }
    return out;
}

// In the SPIR-V: append, storage buffer memory released to the whole group, the group meets, the same memory acquired,
// append. The barrier's own semantics count when they name storage buffers too.
std::string AppendsAreOrderedInSpirv(const SpawnPasses& passes) {
    PadShader shader;
    RuntimeInfo runtime_info{};
    runtime_info.Initialize(HwStage::Compute, SwStage::Compute);
    runtime_info.hw.cs.workgroup_size = {PadThreads, 1, 1};
    Profile profile{};
    profile.subgroup_size = 32;
    passes.order(shader.program, runtime_info, profile);
    const Spirv spirv = Parse(Emit(shader, PadThreads));

    const auto covers = [&](u32 scope_id, u32 semantics_id) {
        const auto scope = spv::Scope(spirv.constants.at(scope_id));
        const u32 semantics = spirv.constants.at(semantics_id);
        return (scope == spv::Scope::Workgroup || scope == spv::Scope::Device) &&
               (semantics & u32(spv::MemorySemanticsMask::AcquireRelease)) != 0 &&
               (semantics & u32(spv::MemorySemanticsMask::UniformMemory)) != 0;
    };
    u32 appends = 0;
    bool released = false;
    bool met = false;
    bool acquired = false;
    for (const SpirvOp& op : spirv.ops) {
        if (op.op == spv::Op::OpAtomicIAdd) {
            ++appends;
        } else if (appends != 1) {
            continue;
        } else if (op.op == spv::Op::OpMemoryBarrier && covers(op.args[0], op.args[1])) {
            released |= !met;
            acquired |= met;
        } else if (op.op == spv::Op::OpControlBarrier &&
                   spv::Scope(spirv.constants.at(op.args[0])) == spv::Scope::Workgroup) {
            met = true;
            released |= covers(op.args[1], op.args[2]);
            acquired |= covers(op.args[1], op.args[2]);
        }
    }
    return appends == 2 && released && met && acquired
               ? std::string{}
               : fmt::format("{} append(s), {}released, {}met, {}acquired", appends, released ? "" : "not ",
                             met ? "" : "not ", acquired ? "" : "not ");
}

// Lanes that returned never reach a barrier, and lanes may leave a loop after different numbers of rounds.
std::string NoBarrierInDivergentFlow(const SpawnPasses& passes) {
    std::string seen;
    for (const auto& [flow, name] : {std::pair{Flow::SomeLanesReturn, "after some lanes returned"},
                                     std::pair{Flow::InLoop, "inside a loop"}}) {
        PadShader shader{0, flow};
        RuntimeInfo runtime_info{};
        runtime_info.Initialize(HwStage::Compute, SwStage::Compute);
        runtime_info.hw.cs.workgroup_size = {PadThreads, 1, 1};
        Profile profile{};
        profile.subgroup_size = 32;
        if (const u32 placed = passes.order(shader.program, runtime_info, profile)) {
            seen += fmt::format("{} barrier(s) {}; ", placed, name);
        }
    }
    return seen;
}

std::string WholeGroupMeetsTheBarrier(const SpawnPasses& passes) {
    return RunPad(passes, PadThreads, 32, 1).error;
}

std::string NoBarrierWhereNoneIsNeeded(const SpawnPasses& passes) {
    const u32 wide = RunPad(passes, PadThreads, 64, 0).barriers + RunPad(passes, PadThreads, 128, 0).barriers;
    const u32 large = RunPad(passes, 1024, 32, 0).barriers;
    const u32 other = RunPad(passes, PadThreads, 32, 0, 1).barriers;
    return wide + large + other == 0
               ? std::string{}
               : fmt::format("{} on 64-lane subgroups, {} in a 1024-lane group, {} for another counter", wide, large,
                             other);
}

// SPIR-V a 0.3.0 store holds (_r3) must not answer for a shader the passes now change; the others keep their name.
std::string OldBinariesAreRefused(const SpawnPasses& passes) {
    using PipelineCachePolicy::ShaderBinaryName;
    const HandBuilt gds;
    Info plain{};
    plain.hw_stage = HwStage::Compute;
    plain.sw_stage = SwStage::Compute;
    plain.buffers.push_back(BufferResource{.buffer_type = BufferType::Guest});
    const std::string name = ShaderBinaryName(0x2d04be9f, 0, passes.revision(gds.info));
    for (const u32 released : {0u, 1u, 2u, 3u}) {
        if (name == ShaderBinaryName(0x2d04be9f, 0, released)) {
            return fmt::format("the store answers with {}", name);
        }
    }
    if (name != ShaderBinaryName(0x2d04be9f, 0, 4)) {
        return fmt::format("revision 4 is not used: {}", name);
    }
    const std::string unchanged = ShaderBinaryName(0xe89ed7bb, 0, passes.revision(plain));
    return unchanged == ShaderBinaryName(0xe89ed7bb, 0, 0) ? std::string{}
                                                           : fmt::format("a shader without GDS became {}", unchanged);
}

struct Proof : CounterProof {
    std::string (*check)(const SpawnPasses&);
};

constexpr const char* ConditionalEnds = "a loop that appends under a condition ends once the pool is spent";
constexpr const char* RandomStateEnds = "a loop whose random state is read later ends once the pool is spent";
constexpr const char* OrdinaryLane = "a lane within the budget keeps its random draws";
constexpr const char* CounterKept = "the GDS counter ends at the original value";
constexpr const char* EverySlot = "every free slot of the pool is written";
constexpr const char* IndexReadLater = "a loop whose index is read later is not changed";
constexpr const char* ConstantTrips = "a loop with a constant trip count is not changed";
constexpr const char* FullPoolWrite = "a loop that writes where the pool is full is not changed";
constexpr const char* GroupCount = "the group count sees every lane's append";
constexpr const char* NoNeedlessBarrier = "no barrier where the order is not at stake";
constexpr const char* WholeGroup = "every lane of the group reaches the barrier";
constexpr const char* OldBinaries = "SPIR-V of an older revision is not reused";
constexpr const char* ImpossibleDraw = "a loop whose condition no draw can meet ends";
constexpr const char* RepeatingState = "a lane whose random state repeats without an append ends";
constexpr const char* LongWait = "a lane that waits long for an accepted draw keeps everything";
constexpr const char* SpirvOrder = "the SPIR-V orders the appends of the whole group";
constexpr const char* DivergentFlow = "no barrier where lanes may not arrive together";

constexpr Proof Proofs[] = {
    {{"conditional-loop-left-alone", ConditionalEnds, "still appending to a spent pool"}, ConditionalLoopEnds},
    {{"budget-test-under-the-condition-not-found", ConditionalEnds, "still appending to a spent pool"},
     ConditionalLoopEnds},
    {{"full-pool-branch-reads-as-guarded", FullPoolWrite, "1 loop(s) rewritten"}, FullPoolBranchIsLeftAlone},
    {{"random-state-loop-left-alone", RandomStateEnds, "still appending to a spent pool"}, RandomStateLoopEnds},
    {{"every-spent-lane-ends", OrdinaryLane, "random state changed"}, OrdinaryLanesAreUntouched},
    {{"ends-one-particle-early", OrdinaryLane, "random state changed"}, OrdinaryLanesAreUntouched},
    {{"counter-step-off-by-one", CounterKept, "instead of 400000"}, CounterEndsAtTheOriginalValue},
    {{"half-the-budget", EverySlot, "conditional appends from counter"}, PoolIsFilled},
    {{"skipped-append-reads-as-spent", EverySlot, "conditional appends from counter"}, PoolIsFilled},
    {{"any-value-may-leave-the-loop", IndexReadLater, "1 loop(s) rewritten"}, OnlyRandomStateMayLeave},
    {{"constant-trips-rewritten", ConstantTrips, "1 loop(s) rewritten"}, ConstantTripsAreLeftAlone},
    {{"no-wave-order", GroupCount, "group(s) instead of"}, GroupCountSeesTheWholeGroup},
    {{"memory-barrier-only", GroupCount, "group(s) instead of"}, GroupCountSeesTheWholeGroup},
    {{"barrier-in-large-groups", NoNeedlessBarrier, "1 in a 1024-lane group"}, NoBarrierWhereNoneIsNeeded},
    {{"barrier-for-one-lane", WholeGroup, "without reaching the barrier"}, WholeGroupMeetsTheBarrier},
    {{"old-binaries-accepted", OldBinaries, "the store answers with"}, OldBinariesAreRefused},
    {{"impossible-draw-not-noticed", ImpossibleDraw, "draws above 1: 4 of 4 lanes still looping"}, ImpossibleDrawsEnd},
    {{"limit-of-one-left-out", ImpossibleDraw, "draws above 1: 4 of 4 lanes still looping"}, ImpossibleDrawsEnd},
    {{"repeating-state-not-noticed", RepeatingState, "a cycle of 1: 1 of 1 lanes still looping"}, RepeatingStateEnds},
    {{"one-rejection-ends-the-lane", LongWait, "1 of 3000 iterations"}, LongWaitsKeepEverything},
    {{"ordinary-lane-loses-its-draws", OrdinaryLane, "random state changed"}, OrdinaryLanesAreUntouched},
    {{"barrier-without-release", SpirvOrder, "not released, met, acquired"}, AppendsAreOrderedInSpirv},
    {{"barrier-without-acquire", SpirvOrder, " released, met, not acquired"}, AppendsAreOrderedInSpirv},
    {{"barrier-of-one-subgroup", SpirvOrder, "not released, met, not acquired"}, AppendsAreOrderedInSpirv},
    {{"barrier-after-a-return", DivergentFlow, "after some lanes returned"}, NoBarrierInDivergentFlow},
    {{"barrier-inside-a-loop", DivergentFlow, "inside a loop"}, NoBarrierInDivergentFlow},
};

// Whether a proof is about the appends that end a particle list, the part every effect of the game depends on.
bool IsAboutListEnds(const Proof& proof) {
    const std::string_view property = proof.property;
    return property == GroupCount || property == WholeGroup || property == SpirvOrder;
}

// The production passes first, then the same check on each changed copy.
void TestPropertiesAndCounterProofs(bool (*wanted)(const Proof&) = [](const Proof&) { return true; }) {
    std::map<std::string_view, std::string> baselines;
    for (const Proof& proof : Proofs) {
        if (wanted(proof) && !baselines.contains(proof.property)) {
            baselines[proof.property] = CheckProperty(proof.property, [&] { return proof.check(SpawnPasses{}); });
        }
    }
    CHECK(SpawnMutantCount == std::size(Proofs));
    for (const Proof& proof : Proofs) {
        if (!wanted(proof)) {
            continue;
        }
        const SpawnPasses* passes = MutantPasses(proof.mutant);
        CHECK_SEEN(passes != nullptr, proof.mutant);
        if (passes) {
            CheckMutant(proof, baselines[proof.property], [&] { return proof.check(*passes); });
        }
    }
}

bool SlotsTakenOnce(const std::vector<std::pair<u32, u32>>& slots, u32 start) {
    for (size_t i = 0; i < slots.size(); ++i) {
        if (slots[i].first != start + i || slots[i].first >= Budget) {
            return false;
        }
    }
    return true;
}

std::string Describe(const LoopRun& run) {
    return fmt::format(
        "counter {}, {} particles from slot {}, {} iterations, {} lane(s) stopped by the iteration limit{}",
        run.counter, run.slots.size(), run.slots.empty() ? 0 : run.slots.front().first, run.iterations, run.capped,
        run.error.empty() ? "" : ", interpreter: " + run.error);
}

void TestExtremeTrips() {
    constexpr u32 Trips[] = {0,          1,          Budget - 1, Budget,    Budget + 1,
                             Budget + 2, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF};
    for (const bool conditional : {false, true}) {
        for (const u32 trips : Trips) {
            const u32 runs = s32(trips) > 0 ? trips : 0;
            for (const u32 start : {0u, Budget - 1, Budget, Budget + 1, 1000000u}) {
                const CheckedInput input(fmt::format("{} appends, {:#x} trips, counter from {}",
                                                     conditional ? "conditional" : "plain", trips, start));
                const LoopRun run = RunLoop({.shape = {.conditional = conditional}, .trips = trips, .start = start},
                                            SpawnPasses{});
                CHECK_SEEN(run.error.empty(), Describe(run));
                CHECK_SEEN(run.capped == 0, Describe(run));
                CHECK_SEEN(SlotsTakenOnce(run.slots, start), Describe(run));
                if (conditional) {
                    CHECK_SEEN(run.counter - start <= runs, Describe(run));
                } else {
                    CHECK_SEEN(run.counter == start + runs, Describe(run));
                    CHECK_SEEN(run.slots.size() == std::min(runs, start < Budget ? Budget - start : 0u), Describe(run));
                }
            }
        }
    }
    // A counter that wraps inside ordinary loops is left where the original leaves it.
    const LoopCase wrap{.trips = 100, .start = 0xFFFFFF00u, .lanes = 8};
    CHECK(RunLoop(wrap, SpawnPasses{}) == RunLoop(wrap, Untouched));
}

const char* NameOf(Order order) {
    switch (order) {
    case Order::Serial:
        return "one lane after another";
    case Order::RoundRobin:
        return "lanes in turn";
    case Order::Random:
        return "random lanes";
    case Order::Subgroups:
        return "one subgroup after another";
    case Order::Keyed:
        return "random lanes, the same relative order";
    }
    return "?";
}

// Whatever order the lanes' appends reach the counter in, the pool is filled with the particles of the original run.
void TestInterleavings() {
    for (const bool conditional : {false, true}) {
        for (const u32 trips : {40u, Budget + 50, 1u << 22}) {
            for (const u64 mask : {~0ull, 0x15ull}) {
                for (const auto& [order, seed] : {std::pair{Order::Serial, 1ull}, std::pair{Order::RoundRobin, 1ull},
                                                  std::pair{Order::Subgroups, 1ull}, std::pair{Order::Random, 1ull},
                                                  std::pair{Order::Random, 2ull}, std::pair{Order::Random, 3ull}}) {
                    const CheckedInput input(fmt::format("{} appends, {} trips, lane mask {:#x}, {}, seed {}",
                                                         conditional ? "conditional" : "plain", trips, mask & 0xFF,
                                                         NameOf(order), seed));
                    LoopCase c{.shape = {.conditional = conditional}, .trips = trips, .start = Budget - 20, .lanes = 8,
                               .order = order, .seed = seed, .mask = mask};
                    const LoopRun now = RunLoop(c, SpawnPasses{});
                    c.cap = 1000;
                    const LoopRun original = RunLoop(c, Untouched);
                    CHECK_SEEN(now.error.empty() && original.error.empty(),
                               Describe(now) + "; original " + Describe(original));
                    CHECK_SEEN(now.capped == 0, Describe(now));
                    CHECK_SEEN(now.slots == original.slots, Describe(now) + "; original " + Describe(original));
                    CHECK_SEEN(now.slots.size() == 20 && SlotsTakenOnce(now.slots, Budget - 20), Describe(now));
                    if (!conditional) {
                        CHECK_SEEN(now.counter == Budget - 20 + trips * u32(std::popcount(mask & 0xFF)), Describe(now));
                    }
                }
            }
        }
    }
}

// The values the bound adds have to survive the SPIR-V back end as well.
void TestBoundedLoopsEmit() {
    for (const Accept accept :
         {Accept::HalfTheDraws, Accept::AboveConstant, Accept::AboveLoaded, Accept::BelowLoaded}) {
        const auto phis = [&](const SpawnPasses& passes) {
            LoopShader shader{Shape{.conditional = true, .accept = accept}};
            passes.bound(shader.program);
            const Spirv spirv = Parse(Emit(shader, 64));
            return std::ranges::count_if(spirv.ops, [](const SpirvOp& op) { return op.op == spv::Op::OpPhi; });
        };
        // The append index, whether it appended, and the state to compare with.
        const auto added = phis(SpawnPasses{}) - phis(Untouched);
        CHECK_SEEN(added == 3, fmt::format("accept kind {}: {} OpPhi added", u32(accept), added));
    }
}

struct Particle {
    u32 lane;
    u32 site;
    u32 index;
    u32 offset;
    u32 count;
    std::array<u32, 4> data;

    auto operator<=>(const Particle&) const = default;
};

std::vector<Particle> Particles(const IR::Program& program, const RunResult& result) {
    std::map<const IR::Inst*, u32> sites;
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            if (std::string_view{IR::NameOf(inst.GetOpcode())}.starts_with("StoreBuffer")) {
                sites.emplace(&inst, u32(sites.size()));
            }
        }
    }
    std::vector<Particle> out;
    for (const StoreEvent& event : result.stores) {
        out.push_back({event.lane, sites.at(event.site), event.index, event.offset, event.count, event.data});
    }
    return out;
}

std::string FirstDifference(const std::vector<Particle>& expected, const std::vector<Particle>& seen) {
    size_t i = 0;
    while (i < std::min(expected.size(), seen.size()) && expected[i] == seen[i]) {
        ++i;
    }
    if (i == expected.size() && i == seen.size()) {
        return "no difference";
    }
    const auto text = [i](const std::vector<Particle>& from) {
        if (i >= from.size()) {
            return std::string{"nothing"};
        }
        const Particle& p = from[i];
        return fmt::format("lane {} store {} slot {} offset {} data {:#x} {:#x} {:#x} {:#x}", p.lane, p.site, p.index,
                           p.offset, p.data[0], p.data[1], p.data[2], p.data[3]);
    };
    return fmt::format("{} stores instead of {}, at #{}: {} instead of {}", seen.size(), expected.size(), i, text(seen),
                       text(expected));
}

// The stores a lane makes for one accepted append of one loop; `slots` keeps the slot each of them went to.
struct Emitted {
    std::map<u32, std::pair<u32, std::array<u32, 4>>> fields; // by store: words and data
    std::set<u32> slots;
};

// By loop (0 outside any) and lane, in the order the lane emits them.
using Emissions = std::map<std::pair<size_t, u32>, std::vector<Emitted>>;

Emissions EmissionsOf(const IR::Program& program, const RunResult& result) {
    std::map<const IR::Block*, size_t> loop_of;
    std::vector<size_t> open{0};
    for (size_t n = 0; n < program.syntax_list.size(); ++n) {
        const Node& node = program.syntax_list[n];
        if (node.type == Node::Type::Loop) {
            open.push_back(n);
        } else if (node.type == Node::Type::Repeat) {
            open.pop_back();
        } else if (node.type == Node::Type::Block) {
            loop_of[node.data.block] = open.back();
        }
    }
    const std::vector<Particle> particles = Particles(program, result);
    Emissions out;
    for (size_t i = 0; i < particles.size(); ++i) {
        const Particle& p = particles[i];
        const StoreEvent& event = result.stores[i];
        auto& emitted = out[{loop_of.at(event.site->GetParent()), p.lane}];
        emitted.resize(std::max<size_t>(emitted.size(), event.ordinal + 1));
        emitted[event.ordinal].fields[p.site] = {p.count, p.data};
        emitted[event.ordinal].slots.insert(p.index);
    }
    return out;
}

// Which lane gets which slot is up to the hardware. What it is not: every slot of `expected` is written as often, all
// fields of a particle go to one slot, a lane's slots ascend, and its particles are, in order and field by field, ones
// the unchanged shader makes for that lane. `every` is a run of it whose appends all find a slot.
std::string SameButForTheOrder(const IR::Program& plain, const RunResult& expected, const RunResult& every,
                               const IR::Program& changed, const RunResult& seen) {
    const auto places = [](const IR::Program& program, const RunResult& result) {
        std::vector<std::array<u32, 4>> out;
        for (const Particle& p : Particles(program, result)) {
            out.push_back({p.site, p.index, p.offset, p.count});
        }
        std::ranges::sort(out);
        return out;
    };
    const auto wanted = places(plain, expected);
    const auto written = places(changed, seen);
    if (wanted != written) {
        const auto [a, b] = std::ranges::mismatch(wanted, written);
        const bool lost = b == written.end() || (a != wanted.end() && *a < *b);
        const auto& at = lost ? *a : *b;
        return fmt::format("{} stores instead of {}, store {} to slot {} {}", written.size(), wanted.size(), at[0],
                           at[1], lost ? "is lost" : "is one too many");
    }
    const Emissions possible = EmissionsOf(plain, every);
    for (const auto& [key, emitted] : EmissionsOf(changed, seen)) {
        const auto it = possible.find(key);
        size_t next = 0;
        u32 last_slot = 0;
        for (size_t i = 0; i < emitted.size(); ++i) {
            const std::string who = fmt::format("lane {}, loop node {}, particle {}", key.second, key.first, i);
            if (emitted[i].slots.size() != 1) {
                return fmt::format("{}: fields in {} slots", who, emitted[i].slots.size());
            }
            const u32 slot = *emitted[i].slots.begin();
            if (i != 0 && slot <= last_slot) {
                return fmt::format("{}: slot {} after slot {}", who, slot, last_slot);
            }
            last_slot = slot;
            while (it != possible.end() && next < it->second.size() && it->second[next].fields != emitted[i].fields) {
                ++next;
            }
            if (it == possible.end() || next++ == it->second.size()) {
                return fmt::format("{}: slot {} holds a particle the unchanged shader does not make for the lane", who,
                                   slot);
            }
        }
    }
    return {};
}

using Codes = std::map<u64, std::vector<u32>>;
using Records = std::vector<std::vector<u32>>;

Codes CollectShaders(const std::filesystem::path& stream, const std::set<u64>& wanted) {
    Codes found;
    ForEachBlock(stream, [&](const std::vector<u8>& block) {
        CodesInBlock(block, [&](u64 hash, std::vector<u32> code) {
            if (wanted.contains(hash)) {
                found.try_emplace(hash, std::move(code));
            }
        });
        return found.size() < wanted.size();
    });
    return found;
}

RunConfig RecordConfig(const Records& records, u32 start) {
    RunConfig config;
    config.emitter = [&records](u32 index, u32 offset) {
        return index < records.size() && offset / 4 < records[index].size() ? records[index][offset / 4] : 0u;
    };
    config.counter_start = start;
    config.separate_counters = true;
    return config;
}

// What a slot nobody wrote may hold: any bits.
u32 Garbage(u64 seed, u32 index, u32 offset) {
    u64 x = seed * 0x9E3779B97F4A7C15ull + (u64(index) << 32 | offset);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return u32((x ^ (x >> 31)) >> 32);
}

struct IssueShader {
    u32 hash;
    u32 loops;
    u32 bounded;
};

// The compute shaders of tick 5377833 as the report lists them.
constexpr IssueShader IssueShaders[] = {
    {0x446e75d5, 0, 0}, {0x5c8cbb4b, 1, 1}, {0x0f4f28d9, 0, 0}, {0xe688ee6e, 0, 0}, {0xcd193ba1, 0, 0},
    {0x2ece81fc, 0, 0}, {0x99dc323f, 0, 0}, {0x70c48c47, 0, 0}, {0x4f070cf0, 1, 1}, {0xc1505534, 0, 0},
    {0x1f91fd43, 0, 0}, {0xac5cc9fe, 0, 0}, {0xe1bcafaa, 1, 1}, {0x3af9bf92, 0, 0}, {0xd4555d2b, 0, 0},
    {0x752efa32, 2, 1}, {0x32af9c25, 1, 1}, {0x28460670, 0, 0}, {0x38a81d4d, 1, 1}, {0x6c68a23f, 0, 0},
    {0x50478daf, 0, 0}, {0xd59a98e1, 0, 0}, {0x33cee6a1, 0, 0}, {0xa54f2e7f, 0, 0}, {0x2d04be9f, 2, 2},
    {0x4855a58e, 3, 3}, {0x3687b8c5, 0, 0}, {0x925a52cd, 0, 0}, {0x90ed2d0e, 1, 1}, {0xc56951eb, 0, 0},
    {0xc221ffa9, 0, 0}, {0x0fbce462, 1, 1}, {0xdcb656ec, 0, 0}, {0x6609289a, 0, 0}, {0x8f454411, 0, 0},
    {0xe223c94d, 1, 1}, {0xd2a1f015, 0, 0}, {0xf945c4a7, 1, 1}, {0x0b762202, 0, 0}, {0xd3a7c64f, 1, 1},
};
static_assert(std::size(IssueShaders) == 40);

struct Pad {
    u32 hash;
    u32 threads;
    u32 capacity; // of the list the pad ends
};

// The first two end the lists cs 0x2d04be9f and cs 0x4855a58e read; the others are the two larger group sizes.
constexpr Pad Pads[] = {{0x1a5f2115, 31, 4160}, {0x00b8ea01, 15, 1088},  {0xb47fa47c, 50, 1088},
                        {0xffa9525f, 50, 256},  {0x005eab51, 63, 40064}, {0x0221bab8, 63, 8000}};

constexpr u32 Issue10Shaders[] = {0xe114750a, 0x8cdf3073, 0x7e147ee8, 0x1016fb25};

struct Features {
    u32 loops{};
    u32 appends{};
    u32 ballots{};
    u32 buffers{};
    u32 images{};
};

Features Inspect(const IR::Program& program) {
    Features f;
    for (const Node& node : program.syntax_list) {
        f.loops += node.type == Node::Type::Repeat;
    }
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            const std::string_view name{IR::NameOf(inst.GetOpcode())};
            f.appends += name.starts_with("BufferAtomic");
            f.ballots += name == "Ballot";
            f.buffers += name.starts_with("LoadBuffer") || name.starts_with("StoreBuffer");
            f.images += name.starts_with("ImageSample") || name.starts_with("ImageRead");
        }
    }
    return f;
}

u64 LongestLanes(const RunResult& result, size_t count) {
    std::vector<u32> lanes(result.lanes.size());
    std::iota(lanes.begin(), lanes.end(), 0u);
    std::ranges::stable_sort(lanes, std::greater{}, [&](u32 lane) { return result.lanes[lane].iterations; });
    u64 mask = 0;
    for (size_t i = 0; i < std::min(count, lanes.size()); ++i) {
        mask |= 1ull << lanes[i];
    }
    return mask;
}

// Every shader of the tick translated for 32- and 64-lane subgroups and run on records of arbitrary bits with its pools
// already spent: each lane has to reach the end.
void CheckIssueShader(const char* build, const IssueShader& shader, const std::vector<u32>& code, bool detailed) {
    constexpr u32 Sampled = 4;
    constexpr u64 SampleLimit = 1024;
    const auto narrow = Translate(code, shader.hash, true, false, 32, 1024);
    const auto wide = Translate(code, shader.hash, true, false, 64, 1024);
    const auto plain = Translate(code, shader.hash, false, false, 32, 1024);
    const Features f = Inspect(*plain->program);
    CHECK_SEEN(f.loops == shader.loops, fmt::format("{} loop(s) instead of {}", f.loops, shader.loops));
    CHECK_SEEN(narrow->loops_bounded == shader.bounded && wide->loops_bounded == shader.bounded,
               fmt::format("{} loop(s) end with the pool on 32-lane subgroups and {} on 64, instead of {}",
                           narrow->loops_bounded, wide->loops_bounded, shader.bounded));
    CHECK_SEEN(narrow->barriers_placed == 0 && wide->barriers_placed == 0,
               fmt::format("{} and {} barrier(s)", narrow->barriers_placed, wide->barriers_placed));

    u64 longest = 0;
    u64 before = 0;
    u32 stopped = 0;
    u32 spinning = 0;
    std::string error;
    for (const u64 seed : {1ull, 2ull, 3ull}) {
        const CheckedInput input(fmt::format("records of arbitrary bits, seed {}, counters from {}", seed, 1u << 20));
        RunConfig config;
        config.emitter = [seed](u32 index, u32 offset) { return Garbage(seed, index, offset); };
        config.counter_start = 1u << 20;
        config.separate_counters = true;
        config.iteration_cap = 1u << 15;
        const RunResult now = Interpreter{*narrow->program, config}.Run();
        const RunResult native = Interpreter{*wide->program, config}.Run();
        error = error.empty() ? ErrorOf(now) + ErrorOf(native) : error;
        CHECK_SEEN(CappedLanes(now) == 0 && CappedLanes(native) == 0,
                   Describe(now) + "; 64 lanes: " + Describe(native));
        CHECK_SEEN(f.ballots != 0 || Particles(*narrow->program, now) == Particles(*wide->program, native),
                   FirstDifference(Particles(*wide->program, native), Particles(*narrow->program, now)));
        CHECK_SEEN(f.ballots != 0 || now.counters == native.counters,
                   Describe(now) + "; 64 lanes: " + Describe(native));
        longest = std::max(longest, MostIterations(now));
        stopped = std::max(stopped, CappedLanes(now));
        if (f.loops != 0) {
            config.lane_mask = LongestLanes(now, Sampled);
            config.iteration_cap = SampleLimit;
            const RunResult old = Interpreter{*plain->program, config}.Run();
            before = std::max(before, MostIterations(old));
            spinning = std::max(spinning, CappedLanes(old));
        }
    }
    CHECK_SEEN(error.empty(), error);
    if (!detailed && error.empty() && stopped == 0) {
        return;
    }
    std::string outcome = "every lane ends";
    if (!error.empty()) {
        outcome = "NOT ANALYSED, " + error;
    } else if (stopped != 0) {
        outcome = fmt::format("{} LANE(S) STOPPED BY THE LIMIT of {} iterations", stopped, 1u << 15);
    } else if (f.loops != 0 && longest == 0) {
        outcome = "no lane enters a loop on these records";
    } else if (f.loops != 0) {
        outcome =
            fmt::format("longest lane {} iterations; without the passes {}", longest,
                        spinning ? fmt::format("{} of {} lanes still looping after {}", spinning, Sampled, SampleLimit)
                                 : std::to_string(before));
    }
    std::printf("  %s cs %#010x: %zu dwords, %u loop(s) of which %u end with the pool, %u append(s), %u ballot(s), "
                "%u buffer and %u image accesses; %s\n",
                build, shader.hash, code.size(), f.loops, narrow->loops_bounded, f.appends, f.ballots, f.buffers,
                f.images, outcome.c_str());
}

// A spawner of the tick, and the word of its records that sets how many iterations its lanes run.
struct Spawner {
    const char* build;
    u32 hash;
    const char* released; // the copy of the passes that leaves alone what version 0.3.0 left alone
    u32 budget;
    u32 count_word;
    std::vector<Records> written; // by the shaders that fill its list
    Records unwritten;            // the count of a slot nobody wrote
    Records harmless;             // counts no lane runs an iteration for
};

// On records its writers produce the spawner still does everything the unchanged one does, and on the others it ends.
void CheckSpawner(const Spawner& spawner, const std::vector<u32>& code) {
    const SpawnPasses* released = MutantPasses(spawner.released);
    CHECK_SEEN(released != nullptr, spawner.released);
    if (!released) {
        return;
    }
    const auto plain = Translate(code, spawner.hash, false, false, 32, 1024);
    const auto old = Translate(code, spawner.hash, true, false, 32, 1024, *released);
    const auto now = Translate(code, spawner.hash, true, false, 32, 1024);
    CHECK_SEEN(old->loops_bounded < now->loops_bounded,
               fmt::format("{} loop(s) bounded, {} in 0.3.0", now->loops_bounded, old->loops_bounded));
    const auto word = [&](const std::vector<u32>& record) { return record[spawner.count_word]; };

    for (const Records& records : spawner.written) {
        RunConfig unlimited = RecordConfig(records, 0);
        unlimited.atomics_return_zero = true;
        const RunResult every = Interpreter{*plain->program, unlimited}.Run();
        CHECK_SEEN(ErrorOf(every).empty() && CappedLanes(every) == 0, Describe(every));
        for (const u32 start : {0u, spawner.budget - 4, spawner.budget, 100000u}) {
            for (const Order order : {Order::Serial, Order::RoundRobin, Order::Keyed, Order::Random}) {
                RunConfig config = RecordConfig(records, start);
                config.order = order;
                const CheckedInput input(fmt::format("{} record(s), word {} of the first {:#x}, counters from {}, {}, "
                                                     "seed {}, 64 lanes, plain and bounded translation",
                                                     records.size(), spawner.count_word, word(records[0]), start,
                                                     NameOf(order), config.seed));
                const RunResult a = Interpreter{*plain->program, config}.Run();
                const RunResult b = Interpreter{*now->program, config}.Run();
                CHECK_SEEN(ErrorOf(a).empty() && ErrorOf(b).empty(), Describe(a) + "; bounded: " + Describe(b));
                CHECK_SEEN(CappedLanes(a) == 0 && CappedLanes(b) == 0, Describe(a) + "; bounded: " + Describe(b));
                CHECK_SEEN(b.unset_reads == 0 || a.unset_reads != 0,
                           fmt::format("{} operands read before anything wrote them", b.unset_reads));
                CHECK_SEEN(a.counters == b.counters, Describe(a) + "; bounded: " + Describe(b));
                if (order == Order::Random) {
                    // A lane that ends early leaves the later random turns to other lanes.
                    const std::string same = SameButForTheOrder(*plain->program, a, every, *plain->program, a);
                    CHECK_SEEN(same.empty(), "the unchanged shader itself: " + same);
                    const std::string changed = SameButForTheOrder(*plain->program, a, every, *now->program, b);
                    CHECK_SEEN(changed.empty(), changed);
                } else {
                    CHECK_SEEN(Particles(*plain->program, a) == Particles(*now->program, b),
                               FirstDifference(Particles(*plain->program, a), Particles(*now->program, b)));
                }
            }
        }
    }

    for (const std::vector<u32>& record : spawner.unwritten) {
        const CheckedInput input(
            fmt::format("a record nobody wrote, word {} = {:#x}", spawner.count_word, word(record)));
        const Records records(2, record);
        RunConfig config = RecordConfig(records, spawner.budget - 4);
        config.iteration_cap = 1u << 15;
        const RunResult ends = Interpreter{*now->program, config}.Run();
        CHECK_SEEN(ErrorOf(ends).empty() && CappedLanes(ends) == 0,
                   fmt::format("counters from {}: {}", spawner.budget - 4, Describe(ends)));
        RunConfig empty_pool = RecordConfig(records, 0);
        empty_pool.iteration_cap = 1u << 15;
        const RunResult fills = Interpreter{*now->program, empty_pool}.Run();
        CHECK_SEEN(ErrorOf(fills).empty() && CappedLanes(fills) == 0, "counters from 0: " + Describe(fills));
        std::set<std::tuple<u32, u32, u32>> places;
        for (const Particle& p : Particles(*now->program, ends)) {
            // Later lanes may meet a counter that wrapped, as they do in the original.
            CHECK_SEEN(p.lane >= 8 || places.emplace(p.site, p.index, p.offset).second,
                       fmt::format("lane {} writes slot {} again", p.lane, p.index));
        }

        config.lane_mask = 0xF;
        config.iteration_cap = 4096;
        const RunResult spins = Interpreter{*old->program, config}.Run();
        CHECK_SEEN(ErrorOf(spins).empty() && CappedLanes(spins) == 4, "0.3.0: " + Describe(spins));

        // The first lane's accepted particles, slot by slot, are the ones the unchanged shader writes.
        config.lane_mask = 1;
        const RunResult original = Interpreter{*plain->program, config}.Run();
        config.iteration_cap = 1u << 15;
        const RunResult first = Interpreter{*now->program, config}.Run();
        const std::vector<Particle> a = Particles(*plain->program, original);
        const std::vector<Particle> b = Particles(*now->program, first);
        CHECK_SEEN(!a.empty() && b.size() >= a.size() && std::equal(a.begin(), a.end(), b.begin()),
                   FirstDifference(a, b));
        const auto ending = [](const RunResult& result) {
            const u32 capped = CappedLanes(result);
            return capped ? fmt::format("{} LANE(S) STOPPED BY THE LIMIT", capped)
                          : fmt::format("the longest lane ends after {} iterations", MostIterations(result));
        };
        std::printf(
            "  %s cs %#010x, record word %u = %#x: %s with the pool nearly spent, %s with an empty one; %u of 4 "
            "lanes of the 0.3.0 translation still looping after %llu\n",
            spawner.build, spawner.hash, spawner.count_word, word(record), ending(ends).c_str(), ending(fills).c_str(),
            CappedLanes(spins), static_cast<unsigned long long>(MostIterations(spins)));
    }
    for (const std::vector<u32>& record : spawner.harmless) {
        const CheckedInput input(fmt::format("word {} = {:#x}, counters from 0", spawner.count_word, word(record)));
        const Records records(2, record);
        const RunConfig config = RecordConfig(records, 0);
        const RunResult a = Interpreter{*plain->program, config}.Run();
        const RunResult b = Interpreter{*now->program, config}.Run();
        CHECK_SEEN(ErrorOf(a).empty() && ErrorOf(b).empty() && CappedLanes(a) == 0 && a.counters == b.counters,
                   Describe(a) + "; bounded: " + Describe(b));
        CHECK_SEEN(Particles(*plain->program, a) == Particles(*now->program, b),
                   FirstDifference(Particles(*plain->program, a), Particles(*now->program, b)));
    }
}

std::vector<u32> RadiusRecord(float radius) {
    std::vector<u32> record(9, std::bit_cast<u32>(0.5f));
    record[7] = std::bit_cast<u32>(radius);
    record[8] = 1;
    return record;
}

std::vector<u32> CountRecord(u32 count) {
    std::vector<u32> record(13, std::bit_cast<u32>(0.5f));
    record[4] = count;
    record[12] = 1;
    return record;
}

constexpr u32 Inverse(u32 odd) {
    u32 inverse = odd;
    for (u32 i = 0; i < 4; ++i) {
        inverse *= 2u - odd * inverse;
    }
    return inverse;
}

constexpr u32 UndoXorShift(u32 value, u32 shift) {
    u32 out = value;
    for (u32 known = shift; known < 32; known += shift) {
        out = value ^ (out >> shift);
    }
    return out;
}

// cs 0x2d04be9f hashes a constant of the effect and the thread's number into its first random state: the constant that
// starts thread 0 at `state`.
constexpr u32 EffectConstant(u32 state) {
    const u32 mixed = UndoXorShift(UndoXorShift(state, 15) * Inverse(668265261u), 4) * Inverse(9u);
    return UndoXorShift(mixed ^ 61u, 16) ^ 1423349737u;
}

// A lane of the real shader that starts in a cycle without an accepted draw leaves it, with its pool still empty.
void CheckRepeatingState(const char* build, u32 hash, const std::vector<u32>& code) {
    constexpr u64 Limit = 1u << 14;
    const SpawnPasses* blind = MutantPasses("repeating-state-not-noticed");
    CHECK(blind != nullptr);
    if (!blind) {
        return;
    }
    const auto now = Translate(code, hash, true, false, 32, 1024);
    const auto spins = Translate(code, hash, true, false, 32, 1024, *blind);
    const Records records(1, RadiusRecord(1.0e6f));
    for (const auto& [state, length] : RejectedCycles) {
        const CheckedInput input(fmt::format("lane 0 from random state {:#x}, a cycle of {} rejected draws, empty pool",
                                             state, length));
        RunConfig config = RecordConfig(records, 0);
        config.emitter = [record = config.emitter, constant = EffectConstant(state)](u32 index, u32 offset) {
            return index != 0 && offset == 2 ? constant : record(index, offset);
        };
        config.lane_mask = 1;
        config.iteration_cap = Limit;
        const RunResult before = Interpreter{*spins->program, config}.Run();
        const RunResult after = Interpreter{*now->program, config}.Run();
        CHECK_SEEN(ErrorOf(before).empty() && CappedLanes(before) == 1 && before.stores.empty(),
                   "without the state check: " + Describe(before));
        CHECK_SEEN(ErrorOf(after).empty() && CappedLanes(after) == 0, Describe(after));
        std::printf(
            "  %s cs %#010x from a cycle of %u rejected draws: %s after %llu iterations; without the state check "
            "%s after %llu\n",
            build, hash, length, CappedLanes(after) ? "STILL LOOPING" : "ends",
            static_cast<unsigned long long>(MostIterations(after)), CappedLanes(before) ? "still looping" : "ENDS",
            static_cast<unsigned long long>(MostIterations(before)));
    }
}

void CheckReportedSpawners(const char* build, const Codes& codes) {
    constexpr float Inf = std::numeric_limits<float>::infinity();
    constexpr float Nan = std::numeric_limits<float>::quiet_NaN();
    if (const auto it = codes.find(0x2d04be9f); it != codes.end()) {
        const CheckedInput input(fmt::format("{} cs {:#010x}", build, it->first));
        CheckSpawner(
            {.build = build,
             .hash = 0x2d04be9f,
             .released = "conditional-loop-left-alone",
             .budget = 1024,
             .count_word = 7,
             .written = {{RadiusRecord(3.0f), RadiusRecord(6.0f)}, {RadiusRecord(4.5f)}, {RadiusRecord(20.0f)}},
             .unwritten = {RadiusRecord(1.0e6f), RadiusRecord(Inf), RadiusRecord(-5.0e4f), RadiusRecord(3.0e38f)},
             .harmless = {RadiusRecord(0.0f), RadiusRecord(Nan), RadiusRecord(-0.0f)}},
            it->second);
        CheckRepeatingState(build, 0x2d04be9f, it->second);
    }
    if (const auto it = codes.find(0x4855a58e); it != codes.end()) {
        const CheckedInput input(fmt::format("{} cs {:#010x}", build, it->first));
        CheckSpawner({.build = build, .hash = 0x4855a58e, .released = "random-state-loop-left-alone", .budget = 1088,
                      .count_word = 4,
                      .written = {{CountRecord(1)}, {CountRecord(2)}, {CountRecord(40)}},
                      .unwritten = {CountRecord(0x00FFFFFF), CountRecord(0x3F800000), CountRecord(0x7FC00000),
                                    CountRecord(0xFFFFFFFF)},
                      .harmless = {CountRecord(0), CountRecord(0x20000000)}},
                     it->second);
    }
}

// cs 0x4855a58e writes the list cs 0x2d04be9f reads. Whatever its own records hold, the radius it writes is from 3 to
// 6, for which no lane of the reader takes more than 4 and 3 rounds of its two loops: far below the 1024 and 2112 a
// lane has to ask for before the passes end one early. A record left over from an earlier frame is no different.
void CheckWrittenRecords(const char* build, const Codes& codes) {
    const auto writer_code = codes.find(0x4855a58e);
    const auto reader_code = codes.find(0x2d04be9f);
    if (writer_code == codes.end() || reader_code == codes.end()) {
        return;
    }
    const CheckedInput input(fmt::format("{} cs {:#010x} on records cs {:#010x} writes", build, reader_code->first,
                                         writer_code->first));
    const auto writer = Translate(writer_code->second, writer_code->first, true, false, 32, 1024);
    std::set<float> radii;
    const auto collect = [&](const RunConfig& given) {
        RunConfig config = given;
        config.iteration_cap = 1u << 15;
        const RunResult result = Interpreter{*writer->program, config}.Run();
        CHECK_SEEN(ErrorOf(result).empty() && CappedLanes(result) == 0, "writer: " + Describe(result));
        for (const Particle& p : Particles(*writer->program, result)) {
            if (p.count == 2 && p.offset == 7 * sizeof(u32)) {
                const float radius = std::bit_cast<float>(p.data[0]);
                CHECK_SEEN(p.data[1] == 1, fmt::format("slot {} marked {:#x}", p.index, p.data[1]));
                CHECK_SEEN(radius >= 3.0f && radius <= 6.0f, fmt::format("slot {} holds radius {}", p.index, radius));
                if (!std::isnan(radius)) {
                    radii.insert(radius);
                }
            }
        }
    };
    for (const float written : {1.234f, 1.35f, 4.5f, -1.0f, 0.0f, 1.0e30f, std::numeric_limits<float>::infinity(),
                                std::numeric_limits<float>::quiet_NaN()}) {
        std::vector<u32> record = CountRecord(1);
        record[3] = std::bit_cast<u32>(written);
        const Records records(1, record);
        collect(RecordConfig(records, 0));
    }
    for (u64 seed = 1; seed <= 16; ++seed) {
        RunConfig config;
        config.emitter = [seed](u32 index, u32 offset) { return Garbage(seed, index, offset); };
        config.separate_counters = true;
        collect(config);
    }
    CHECK(radii.size() >= 3);

    const auto reader = Translate(reader_code->second, reader_code->first, false, false, 32, 1024);
    u64 longest = 0;
    for (const float radius : radii) {
        const Records records(2, RadiusRecord(radius));
        const RunResult result = Interpreter{*reader->program, RecordConfig(records, 0)}.Run();
        CHECK_SEEN(ErrorOf(result).empty() && CappedLanes(result) == 0,
                   fmt::format("radius {}: {}", radius, Describe(result)));
        longest = std::max(longest, MostIterations(result));
    }
    CHECK_SEEN(longest != 0 && longest <= 4 + 3, fmt::format("{} iterations", longest));
    std::printf("  %s records cs 0x4855a58e writes hold radii from %g to %g: at most %llu iterations per lane in "
                "cs 0x2d04be9f\n",
                build, radii.empty() ? 0.0 : double(*radii.begin()), radii.empty() ? 0.0 : double(*radii.rbegin()),
                static_cast<unsigned long long>(longest));
}

// User data nobody bound reads 0, but for the size of the arguments buffer each store compares its index with.
u32 UndefinedInPad(const IR::Inst& undef) {
    constexpr u32 ArgsRecords = 8;
    const auto compared = [](const auto& self, const IR::Inst& value, int depth) -> bool {
        return std::ranges::any_of(value.Uses(), [&](const auto& use) {
            return (use.user->GetOpcode() == IR::Opcode::UGreaterThan32 && use.operand == 0) ||
                   (use.user->GetOpcode() == IR::Opcode::Phi && depth < 4 && self(self, *use.user, depth + 1));
        });
    };
    return compared(compared, undef, 0) ? ArgsRecords : 0u;
}

// What one group of a list end leaves: its empty records, without the lane that wrote each, and the group count of the
// next indirect dispatch.
struct PadOutput {
    RunResult result;
    std::vector<Particle> records;
    std::vector<u32> groups;
};

PadOutput RunRealPad(const Translated& shader, const Pad& pad, u32 subgroup, u32 start) {
    RunConfig config;
    config.emitter = [](u32, u32) { return 0u; };
    config.undefined = UndefinedInPad;
    config.lanes = pad.threads;
    config.subgroup_size = subgroup;
    config.order = Order::Subgroups;
    config.counter_start = start;
    config.separate_counters = true;
    PadOutput out{.result = Interpreter{*shader.program, config}.Run()};
    const std::vector<Particle> particles = Particles(*shader.program, out.result);
    for (size_t i = 0; i < particles.size(); ++i) {
        if (out.result.stores[i].site->GetOpcode() != IR::Opcode::StoreBufferFormatF32) {
            out.records.push_back(particles[i]);
            out.records.back().lane = 0;
        } else if (particles[i].index == 0) {
            out.groups.push_back(particles[i].data[0]);
        }
    }
    std::ranges::sort(out.records);
    return out;
}

// Each pad on 32-lane subgroups that run one after the other against the 64-lane wave of the console, and both against
// what the shader computes: groups of threads + 1 over the records in the list, its own included.
void CheckPad(const char* build, const Pad& pad, const std::vector<u32>& code) {
    constexpr u32 Starts[] = {0, 1, 5, 33, 1000, 1u << 20};
    const CheckedInput input(fmt::format("{} cs {:#010x}, one group of {} threads, list of {}", build, pad.hash,
                                         pad.threads, pad.capacity));
    const SpawnPasses* unordered = MutantPasses("no-wave-order");
    CHECK(unordered != nullptr);
    if (!unordered) {
        return;
    }
    const auto wave = Translate(code, pad.hash, true, false, 64, pad.threads);
    const auto now = Translate(code, pad.hash, true, false, 32, pad.threads);
    const auto old = Translate(code, pad.hash, true, false, 32, pad.threads, *unordered);
    CHECK_SEEN(wave->barriers_placed == 0 && now->barriers_placed == 1 && old->barriers_placed == 0,
               fmt::format("barriers: {} on 64-lane subgroups, {} on 32, {} without the pass", wave->barriers_placed,
                           now->barriers_placed, old->barriers_placed));
    u32 matched = 0;
    u32 lost = 0;
    for (const u32 start : Starts) {
        const CheckedInput from(fmt::format("{} records before", start));
        const u32 groups = std::min(pad.capacity, start + pad.threads) / (pad.threads + 1);
        const u32 free = start < pad.capacity ? std::min(pad.threads, pad.capacity - start) : 0;
        const PadOutput console = RunRealPad(*wave, pad, 64, start);
        const PadOutput ordered = RunRealPad(*now, pad, 32, start);
        const PadOutput before = RunRealPad(*old, pad, 32, start);
        bool right = true;
        for (const auto& [name, out] :
             {std::pair{"64-lane wave", &console}, std::pair{"32-lane subgroups", &ordered}}) {
            const std::string seen =
                fmt::format("{}: group count {} instead of {}, {}", name,
                            out->groups.empty() ? "never written" : std::to_string(out->groups.front()), groups,
                            Describe(out->result));
            std::set<u32> slots;
            for (const Particle& p : out->records) {
                slots.insert(p.index);
            }
            const bool filled = slots.size() == free && (free == 0 || (*slots.begin() == start &&
                                                                       *slots.rbegin() == start + free - 1));
            CHECK_SEEN(ErrorOf(out->result).empty() && CappedLanes(out->result) == 0, seen);
            CHECK_SEEN(out->groups == std::vector<u32>{groups}, seen);
            CHECK_SEEN(filled, fmt::format("{}: {} slots written instead of {}", name, slots.size(), free));
            right &= out->groups == std::vector<u32>{groups} && filled;
        }
        CHECK_SEEN(ordered.records == console.records, FirstDifference(console.records, ordered.records));
        CHECK_SEEN(ErrorOf(before.result).empty(), "without the pass: " + Describe(before.result));
        matched += right && ordered.records == console.records;
        lost += before.groups != console.groups;
    }
    // One 32-lane subgroup holds the smaller groups whole.
    CHECK_SEEN((pad.threads > 32) == (lost != 0),
               fmt::format("without the pass the group count differs for {} of {} starts", lost, std::size(Starts)));
    std::printf(
        "  %s cs %#010x: %u-thread list end, records and group count %s for %u of %zu starts; without the pass the "
        "group count differs for %u\n",
        build, pad.hash, pad.threads, matched == std::size(Starts) ? "as on the console" : "RIGHT ONLY", matched,
        std::size(Starts), lost);
}

void CheckPads(const char* build, const Codes& codes) {
    for (const Pad& pad : Pads) {
        if (const auto it = codes.find(pad.hash); it != codes.end()) {
            CheckPad(build, pad, it->second);
        } else {
            std::printf("  %s cs %#010x: absent\n", build, pad.hash);
        }
    }
}

void TestRealListEnds() {
    std::set<u64> wanted;
    for (const Pad& pad : Pads) {
        wanted.insert(pad.hash);
    }
    for (const char* build : {"CUSA00062-1.06", "CUSA04430-1.00"}) {
        const auto stream = std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared" / build / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            std::printf("  SKIPPED %s: no prepared stream.dat\n", build);
            continue;
        }
        const Codes codes = CollectShaders(stream, wanted);
        CHECK_SEEN(codes.size() == std::size(Pads), fmt::format("{} list ends in {}", codes.size(), build));
        CheckPads(build, codes);
    }
}

void TestRealShaders() {
    std::set<u64> wanted;
    for (const IssueShader& shader : IssueShaders) {
        wanted.insert(shader.hash);
    }
    for (const Pad& pad : Pads) {
        wanted.insert(pad.hash);
    }
    wanted.insert(std::begin(Issue10Shaders), std::end(Issue10Shaders));

    struct Build {
        const char* name;
        u32 present;
        bool reported;
    };
    for (const Build& build : {Build{"CUSA00062-1.06", 40, true}, Build{"CUSA04430-1.00", 36, false},
                               Build{"CUSA00062-1.00", 0, false}}) {
        const auto stream =
            std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared" / build.name / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            std::printf("  SKIPPED %s: no prepared stream.dat\n", build.name);
            continue;
        }
        const Codes codes = CollectShaders(stream, wanted);
        u32 present = 0;
        for (const IssueShader& shader : IssueShaders) {
            const auto it = codes.find(shader.hash);
            if (it == codes.end()) {
                continue;
            }
            ++present;
            const CheckedInput input(fmt::format("{} cs {:#010x}", build.name, shader.hash));
            try {
                CheckIssueShader(build.name, shader, it->second, build.reported);
            } catch (const std::exception& e) {
                std::printf("FAIL %s cs %#010x: NOT ANALYSED, %s\n", build.name, shader.hash, e.what());
                ++g_failures;
            }
        }
        CHECK_SEEN(present == build.present, fmt::format("{} of the tick's shaders in {}", present, build.name));
        std::printf("  %s: %u of the tick's 40 compute shaders present, %u absent\n", build.name, present,
                    40 - present);
        CheckReportedSpawners(build.name, codes);
        CheckWrittenRecords(build.name, codes);
        CheckPads(build.name, codes);
        for (const u32 hash : Issue10Shaders) {
            const auto it = codes.find(hash);
            if (it == codes.end()) {
                std::printf("  %s cs %#010x (issue #10): absent\n", build.name, hash);
                continue;
            }
            const auto translated = Translate(it->second, hash, true, false, 64, 1024);
            CHECK_SEEN(hash == 0x7e147ee8 || translated->loops_bounded != 0,
                       fmt::format("{} cs {:#010x}", build.name, hash));
            std::printf("  %s cs %#010x (issue #10): %u loop(s) end with the pool\n", build.name, hash,
                        translated->loops_bounded);
        }
    }
}

} // namespace

// --list-ends: only what the effects of issues #25, #11 and #23 need of it.
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view{argv[1]} == "--list-ends") {
        TestPropertiesAndCounterProofs(IsAboutListEnds);
        TestGuestDma();
        TestRealListEnds();
    } else {
        TestPropertiesAndCounterProofs();
        TestExtremeTrips();
        TestInterleavings();
        TestBoundedLoopsEmit();
        TestGuestDma();
        TestRealShaders();
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
