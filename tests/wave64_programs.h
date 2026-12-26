// Small compute shaders that read a 64-lane mask, built by hand: where the pass completes the mask, where it cannot, and
// the append idiom of the game's particle shaders, whose lane rank no path reads.
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "bugreports01_loops.h"
#include "wave64_machine.h"
#include "wave64_passes.h"

namespace Wave64 {

using namespace RealShader;
using BugReports01::Flow;
using Common::LaneMasks;

// What memory gives a lane.
enum Field : u32 { Predicate, Guard, Inner, Number, Fields };

enum class Shape {
    Straight,      ///< a mask every lane reads
    Branch,        ///< in a branch only some lanes take
    Nested,        ///< in two of them
    Twice,         ///< three masks and a read of lane 47 that share the scratch words
    AfterLoop,     ///< behind a loop each lane leaves at its own time
    LoadedInside,  ///< its predicate is a load only the lanes of the branch may do
    InLoop,        ///< in a loop each lane leaves at its own time
    Complement,    ///< the rank is read where the branch that made it was not taken
    Exclusive,     ///< the two branches need opposite values of one flag
    Chosen,        ///< a constant picked by the first branch's condition decides the second
    NeverLeaves,   ///< read behind a loop exit that a constant closes
    Overlapping,   ///< read in a second branch both can take
    Carried,       ///< read in the next iteration
    AsAddress,     ///< only says where a constant goes
    AsCondition,   ///< only decides a branch
    ToOtherLanes,  ///< read by another lane
    ChangesItsMind ///< the flag that kept both apart is read anew in each iteration
};

inline constexpr Shape AllShapes[] = {
    Shape::Straight,   Shape::Branch,    Shape::Nested,       Shape::Twice,       Shape::AfterLoop, Shape::LoadedInside,
    Shape::InLoop,     Shape::Complement, Shape::Exclusive,   Shape::Chosen,      Shape::NeverLeaves, Shape::Overlapping,
    Shape::Carried,    Shape::AsAddress, Shape::AsCondition, Shape::ToOtherLanes, Shape::ChangesItsMind};

// The hash a small program has in the recompiler's messages, where no shader of the game has one.
inline constexpr u64 ProgramHash = 0xFFFF0000;

inline const char* NameOf(Shape shape) {
    switch (shape) {
    case Shape::Straight:
        return "a mask every lane reads";
    case Shape::Branch:
        return "a mask in a branch";
    case Shape::Nested:
        return "a mask in two branches";
    case Shape::Twice:
        return "masks that share scratch words";
    case Shape::AfterLoop:
        return "a mask behind a loop";
    case Shape::LoadedInside:
        return "a mask of a guarded load";
    case Shape::InLoop:
        return "a mask in a loop";
    case Shape::Complement:
        return "a rank read where it was not made";
    case Shape::Exclusive:
        return "a rank between exclusive branches";
    case Shape::Chosen:
        return "a rank behind a chosen constant";
    case Shape::NeverLeaves:
        return "a rank behind a closed exit";
    case Shape::Overlapping:
        return "a rank read in a second branch";
    case Shape::Carried:
        return "a rank read in the next iteration";
    case Shape::AsAddress:
        return "a rank used as an address";
    case Shape::AsCondition:
        return "a rank that decides a branch";
    case Shape::ToOtherLanes:
        return "a rank another lane reads";
    case Shape::ChangesItsMind:
        return "a rank read when the flag changed";
    }
    return "?";
}

struct MaskShader : Flow {
    static constexpr u32 StoresPerLane = 16;

    explicit MaskShader(Shape shape) {
        info.pgm_hash = ProgramHash + u64(shape);
        IR::IREmitter ir = Ir();
        lane = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
        const IR::U1 predicate = shape == Shape::LoadedInside ? IR::U1{} : Flag(Predicate);
        const IR::U1 guard = Flag(Guard);
        switch (shape) {
        case Shape::Straight:
            Keep(ReadMask(predicate));
            break;
        case Shape::Branch: {
            const Branch branch = If(guard);
            Keep(ReadMask(predicate));
            EndIf(branch);
            break;
        }
        case Shape::Nested: {
            const IR::U1 inner = Flag(Inner);
            const Branch outside = If(guard);
            const Branch inside = If(inner);
            Keep(ReadMask(predicate));
            EndIf(inside);
            EndIf(outside);
            break;
        }
        case Shape::Twice: {
            const IR::U1 inner = Flag(Inner);
            const IR::U32 number = Load(Number);
            Keep(ReadMask(predicate));
            Keep(ReadMask(inner));
            StoreNext(Ir().ReadLane(number, Ir().Imm32(47u)));
            const Branch branch = If(guard);
            Keep(ReadMask(inner));
            EndIf(branch);
            break;
        }
        case Shape::AfterLoop: {
            const Loop loop = Begin(Ir().Imm32(0u), Load(Number), Ir().Imm1(true));
            End(loop, loop.passed);
            Keep(ReadMask(predicate));
            break;
        }
        case Shape::LoadedInside: {
            const Branch branch = If(guard);
            Keep(ReadMask(Flag(Predicate)));
            EndIf(branch);
            break;
        }
        case Shape::InLoop: {
            const Loop loop = Begin(Ir().Imm32(0u), Load(Number), Ir().Imm1(true));
            Keep(ReadMask(predicate));
            End(loop, loop.passed);
            break;
        }
        case Shape::Complement:
            RankBetween(guard, Ir().LogicalNot(guard));
            break;
        case Shape::Exclusive: {
            IR::IREmitter at = Ir();
            const IR::U1 inner = Flag(Inner);
            RankBetween(at.LogicalAnd(guard, at.LogicalNot(inner)), at.LogicalAnd(guard, inner));
            break;
        }
        case Shape::Chosen: {
            IR::IREmitter at = Ir();
            const IR::U32 state{at.Select(guard, at.Imm32(1u), at.Imm32(2u))};
            RankBetween(at.IEqual(state, at.Imm32(1u)), at.IEqual(state, at.Imm32(2u)));
            break;
        }
        case Shape::NeverLeaves: {
            const Loop loop = Begin(Ir().Imm32(0u), Load(Number), Ir().Imm1(true));
            const IR::U32 rank = AppendWithRank(Flag(Predicate));
            IR::Block* const from = Leave(loop, Ir().Imm1(false));
            End(loop, loop.passed);
            StoreNext(Join(loop.merge, loop.range, IR::Value{0u}, from, rank));
            break;
        }
        case Shape::Overlapping:
            RankBetween(guard, Flag(Inner));
            break;
        case Shape::Carried: {
            const Loop loop = Begin(Ir().Imm32(0u), Load(Number), Ir().Imm1(true));
            IR::Inst* last = Carry(loop, Ir().Imm32(0u));
            StoreNext(IR::U32{IR::Value{last}});
            const IR::U32 rank = AppendWithRank(Flag(Predicate));
            End(loop, loop.passed, {{last, rank}});
            break;
        }
        case Shape::AsAddress: {
            const Branch branch = If(guard);
            const IR::U32 rank = AppendWithRank(Flag(Predicate));
            IR::IREmitter in = Ir();
            Store(in, in.IAdd(in.IMul(lane, in.Imm32(256u)), rank), in.Imm32(1u));
            EndIf(branch);
            break;
        }
        case Shape::AsCondition: {
            const Branch branch = If(guard);
            const IR::U32 rank = AppendWithRank(Flag(Predicate));
            const Branch high = If(Ir().IGreaterThan(rank, Ir().Imm32(3u), false));
            StoreNext(Ir().Imm32(1u));
            EndIf(high);
            EndIf(branch);
            break;
        }
        case Shape::ToOtherLanes: {
            const Branch branch = If(guard);
            const IR::U32 rank = AppendWithRank(Flag(Predicate));
            StoreNext(Ir().ReadFirstLane(rank));
            EndIf(branch);
            break;
        }
        case Shape::ChangesItsMind: {
            const Loop loop = Begin(Ir().Imm32(0u), Ir().Imm32(2u), Ir().Imm1(true));
            IR::Inst* last = Carry(loop, Ir().Imm32(0u));
            IR::IREmitter in = Ir();
            const IR::U32 at = in.IAdd(in.IMul(lane, in.Imm32(u32(Fields))), IR::U32{IR::Value{loop.index}});
            const IR::U1 now = in.INotEqual(IR::U32{in.LoadBufferU32(1, in.Imm32(EmitterBuffer), at, {})}, in.Imm32(0u));
            const Branch makes = If(now);
            const IR::U32 rank = AppendWithRank(Flag(Predicate));
            IR::Block* const made = EndIf(makes);
            const IR::U32 kept = Join(makes.merge, makes.before, IR::Value{last}, made, rank);
            const Branch reads = If(Ir().LogicalNot(now));
            StoreNext(IR::U32{IR::Value{last}});
            EndIf(reads);
            End(loop, loop.passed, {{last, kept}});
            break;
        }
        }
        program.syntax_list.push_back(Node{.type = Node::Type::Return});
        program.post_order_blocks.assign(program.blocks.rbegin(), program.blocks.rend());
    }

private:
    struct Mask {
        IR::U32 low;
        IR::U32 high;
        IR::U32 rank;
    };

    IR::U32 Load(Field field) {
        IR::IREmitter ir = Ir();
        const IR::U32 at = ir.IAdd(ir.IMul(lane, ir.Imm32(u32(Fields))), ir.Imm32(u32(field)));
        return IR::U32{ir.LoadBufferU32(1, ir.Imm32(EmitterBuffer), at, {})};
    }
    IR::U1 Flag(Field field) {
        const IR::U32 value = Load(field);
        return Ir().INotEqual(value, Ir().Imm32(0u));
    }
    Mask ReadMask(const IR::U1& predicate) {
        IR::IREmitter ir = Ir();
        const IR::Value halves = ir.UnpackUint2x32(ir.Ballot(predicate));
        const IR::U32 low{ir.CompositeExtract(halves, 0)};
        const IR::U32 high{ir.CompositeExtract(halves, 1)};
        return {low, high, ir.MaskedBitCount(high, ir.MaskedBitCount(low, ir.Imm32(0u), false), true)};
    }
    void StoreNext(const IR::Value& value) {
        IR::IREmitter ir = Ir();
        Store(ir, ir.IAdd(ir.IMul(lane, ir.Imm32(StoresPerLane)), ir.Imm32(stores++)), value);
    }
    void Keep(const Mask& mask) {
        StoreNext(mask.low);
        StoreNext(mask.high);
        StoreNext(mask.rank);
    }
    IR::U32 AppendWithRank(const IR::U1& predicate) {
        IR::IREmitter ir = Ir();
        const IR::U32 slot = Append(ir);
        const Mask mask = ReadMask(predicate);
        StoreNext(slot);
        return mask.rank;
    }
    void RankBetween(const IR::U1& makes, const IR::U1& reads) {
        const Branch first = If(makes);
        const IR::U32 rank = AppendWithRank(Flag(Predicate));
        IR::Block* const made = EndIf(first);
        const IR::U32 either = Join(first.merge, first.before, IR::Value{0u}, made, rank);
        const Branch second = If(reads);
        StoreNext(either);
        EndIf(second);
    }
    // Ends the block with an exit of the loop and returns it.
    IR::Block* Leave(const Loop& loop, const IR::U1& leaves) {
        IR::Block* const from = at;
        const IR::U1 condition = Ir().ConditionRef(leaves);
        at = NewBlock();
        Node node{.type = Node::Type::Break};
        node.data.break_node = {condition, loop.merge, at};
        program.syntax_list.push_back(node);
        Place(at);
        return from;
    }

    IR::U32 lane;
    u32 stores{};
};

// One lane's access to one shared word, or without one a barrier of the group.
struct SharedStep {
    std::optional<Access> how{};
    u32 lane{};
    u32 byte{};
};

struct SharedShader : Flow {
    explicit SharedShader(const std::vector<SharedStep>& steps) {
        const IR::U32 lane = Ir().GetAttributeU32(IR::Attribute::LocalInvocationIndex);
        for (const SharedStep& step : steps) {
            IR::IREmitter ir = Ir();
            if (!step.how) {
                ir.Barrier();
                continue;
            }
            const IR::U32 address{
                ir.Select(ir.IEqual(lane, ir.Imm32(step.lane)), ir.Imm32(step.byte), ir.Imm32(~0u))};
            switch (*step.how) {
            case Access::Reads:
                static_cast<void>(ir.LoadShared(32, false, address));
                break;
            case Access::Writes:
                ir.WriteShared(32, ir.Imm32(1u), address);
                break;
            case Access::Changes:
                static_cast<void>(ir.SharedAtomicOr(address, ir.Imm32(1u), false));
                break;
            }
        }
        program.syntax_list.push_back(Node{.type = Node::Type::Return});
        program.post_order_blocks.assign(program.blocks.rbegin(), program.blocks.rend());
    }
};

using Size = std::array<u32, 3>;

inline u32 Threads(const Size& size) {
    return size[0] * size[1] * size[2];
}

struct Lowered {
    std::unique_ptr<MaskShader> shader;
    u32 shared_bytes{};
    u32 ballots{};

    const Info& info() const {
        return shader->info;
    }
};

inline u32 CountBallots(const IR::Program& program) {
    u32 count = 0;
    for (const IR::Block* block : program.blocks) {
        count += u32(std::ranges::count_if(*block, [](const IR::Inst& inst) {
            return inst.GetOpcode() == IR::Opcode::Ballot || inst.GetOpcode() == IR::Opcode::ReadLane;
        }));
    }
    return count;
}

// The pass alone: what it replaced is still in the program.
inline Lowered LowerOnly(const Wave64Lowering& passes, Shape shape, const Size& size, u32 subgroup = 32,
                         u32 own_shared_bytes = 12) {
    Lowered out{.shader = std::make_unique<MaskShader>(shape)};
    RuntimeInfo runtime{};
    runtime.Initialize(HwStage::Compute, SwStage::Compute);
    runtime.hw.cs.workgroup_size = size;
    runtime.hw.cs.shared_memory_size = own_shared_bytes;
    Profile profile{};
    profile.subgroup_size = subgroup;
    profile.max_shared_memory_size = 64 * 1024;
    passes.lower(out.shader->program, runtime, profile);
    out.shared_bytes = own_shared_bytes + out.shader->info.shared_memory_scratch_size;
    out.ballots = CountBallots(out.shader->program);
    return out;
}

inline Lowered Lower(const Wave64Lowering& passes, Shape shape, const Size& size, u32 subgroup = 32,
                     u32 own_shared_bytes = 12) {
    Lowered out = LowerOnly(passes, shape, size, subgroup, own_shared_bytes);
    if (const std::string broken = BrokenOperand(out.shader->program); !broken.empty()) {
        throw std::runtime_error(fmt::format("{}: {}", NameOf(shape), broken));
    }
    RunAfterWave64(out.shader->program);
    out.ballots = CountBallots(out.shader->program);
    return out;
}

// One bit per lane of a wave for each field; every further wave gets them turned, so that waves never look alike.
struct Pattern {
    std::string name;
    std::array<u64, Fields> bits{};
};

inline u32 WordOf(const Pattern& pattern, u32 index) {
    const u32 lane = index / Fields;
    const Field field = Field(index % Fields);
    if (field == Number) {
        return u32(std::rotl(pattern.bits[Number], int(lane / 64 * 7)) >> (lane % 64) & 1) + lane % 3;
    }
    return u32(std::rotl(pattern.bits[field], int(lane / 64 * 7)) >> (lane % 64) & 1);
}

inline std::vector<Pattern> Patterns(u32 random_ones) {
    constexpr u64 All = ~u64{0};
    constexpr u64 Low = 0xFFFFFFFF;
    constexpr u64 High = ~Low;
    std::vector<Pattern> patterns{
        {"all lanes", {All, All, All, All}},
        {"no lane's predicate", {0, All, All, 0}},
        {"no lane in the branch", {All, 0, All, 0}},
        {"predicate of the lower half", {Low, All, All, Low}},
        {"predicate of the upper half", {High, All, All, High}},
        {"lanes 0 and 63", {u64{1} | u64{1} << 63, All, All, 1}},
        {"lanes 31 and 32", {u64{3} << 31, All, All, High}},
        {"every other lane", {0x5555555555555555, All, All, All}},
        {"lower half in the branch", {All, Low, All, Low}},
        {"upper half in the branch", {All, High, All, High}},
        {"full lower and part of the upper half", {0x0000A5A5FFFFFFFF, 0x0000FFFFFFFFFFFF, All, 0}},
        {"part of the lower and full upper half", {0xFFFFFFFF00008001, All, 0xFFFFFFFFFFFF0000, 0}},
        {"exclusive halves", {All, Low, High, All}},
    };
    for (const u32 lane : {0u, 1u, 30u, 31u, 32u, 33u, 62u, 63u}) {
        patterns.push_back({fmt::format("lane {} alone", lane), {u64{1} << lane, All, All, 0}});
    }
    for (u32 seed = 1; seed <= random_ones; ++seed) {
        Pattern pattern{fmt::format("random masks, seed {}", seed), {}};
        for (u32 field = 0; field < Fields; ++field) {
            pattern.bits[field] = u64(Garbage(seed, field, 0)) << 32 | Garbage(seed, field, 4);
        }
        patterns.push_back(std::move(pattern));
    }
    return patterns;
}

struct Seen {
    GroupRun run;
    std::string stray{}; ///< a load by a lane outside the branch that guards it
};

inline Seen RunGroup(const IR::Program& program, Shape shape, const Pattern& pattern, Group group) {
    Seen seen;
    RunConfig config;
    config.emitter = [&](u32 index, u32) {
        if (shape == Shape::LoadedInside && index % Fields == Predicate && WordOf(pattern, index + Guard) == 0) {
            seen.stray = fmt::format("lane {} loads outside its branch", index / Fields);
        }
        return WordOf(pattern, index);
    };
    group.fixed_slots = true;
    seen.run = GroupMachine{program, std::move(config), group}.Run();
    return seen;
}

inline const IR::Program& Unlowered(Shape shape) {
    static std::map<Shape, std::unique_ptr<MaskShader>> shaders;
    auto& shader = shaders[shape];
    if (!shader) {
        shader = std::make_unique<MaskShader>(shape);
    }
    return shader->program;
}

} // namespace Wave64
