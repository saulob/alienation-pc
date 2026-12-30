// The loop shapes of the shaders the reports name and issue #26 left without an end, built by hand: two particle pools
// in one loop, an append only the index decides, an inner loop that hands its index on, and a register used again.
#pragma once

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "hand_built_shader.h"

namespace BugReports01 {

using namespace RealShader;

inline constexpr u32 AfterLoop = 0x100000;

// Blocks in program order; `at` is the one being filled.
struct Flow : HandBuilt {
    struct Branch {
        IR::Block* before;
        IR::Block* merge;
    };
    struct Loop {
        IR::Block* pre;
        IR::Block* header;
        IR::Block* range;
        IR::Block* cont;
        IR::Block* merge;
        IR::Inst* index{};
        IR::Inst* active{};
        IR::U1 still{};
        IR::U32 passed{}; // the index after this one, computed before the loop can end
    };

    IR::Block* at{};

    Flow() {
        at = NewBlock();
        Place(at);
    }

    IR::IREmitter Ir() {
        return IR::IREmitter{*at};
    }
    IR::U32 Word(u32 n) {
        IR::IREmitter ir = Ir();
        return IR::U32{ir.LoadBufferU32(1, ir.Imm32(EmitterBuffer), ir.Imm32(n), {})};
    }
    IR::F32 Float(u32 n) {
        const IR::U32 word = Word(n);
        return Ir().BitCast<IR::F32>(word);
    }

    Branch If(const IR::U1& cond) {
        const IR::U1 open = Ir().ConditionRef(cond);
        const Branch branch{at, NewBlock()};
        at = NewBlock();
        Open(open, at, branch.merge);
        Place(at);
        return branch;
    }
    IR::Block* EndIf(const Branch& branch) {
        IR::Block* last = std::exchange(at, branch.merge);
        Close(branch.merge);
        Place(branch.merge);
        return last;
    }
    static IR::U32 Join(IR::Block* merge, IR::Block* a, const IR::Value& from_a, IR::Block* b,
                        const IR::Value& from_b) {
        IR::Inst* phi = NewPhi(merge, IR::Type::U32);
        phi->AddPhiOperand(a, from_a);
        phi->AddPhiOperand(b, from_b);
        return IR::U32{IR::Value{phi}};
    }

    Loop Begin(const IR::U32& first, const IR::U32& bound, const IR::U1& active) {
        Loop loop{.pre = at, .header = NewBlock(), .range = NewBlock(), .cont = NewBlock(), .merge = NewBlock()};
        Place(loop.header);
        loop.index = NewPhi(loop.header, IR::Type::U32);
        loop.index->AddPhiOperand(loop.pre, first);
        loop.active = NewPhi(loop.header, IR::Type::U1);
        loop.active->AddPhiOperand(loop.pre, active);
        Node begin{.type = Node::Type::Loop};
        begin.data.loop = {loop.range, loop.cont, loop.merge};
        program.syntax_list.push_back(begin);

        Place(loop.range);
        IR::IREmitter r{*loop.range};
        const IR::U32 index{IR::Value{loop.index}};
        const IR::U1 in_range = r.ILessThan(index, bound, true);
        loop.still = r.LogicalAnd(IR::U1{IR::Value{loop.active}}, in_range);
        loop.passed = IR::U32{r.IAdd(index, r.Imm32(1u))};
        const IR::U1 leave = r.ConditionRef(r.LogicalNot(loop.still));
        at = NewBlock();
        Node brk{.type = Node::Type::Break};
        brk.data.break_node = {leave, loop.merge, at};
        program.syntax_list.push_back(brk);
        Place(at);
        return loop;
    }
    static IR::Inst* Carry(const Loop& loop, const IR::U32& first) {
        IR::Inst* phi = NewPhi(loop.header, IR::Type::U32);
        phi->AddPhiOperand(loop.pre, first);
        return phi;
    }
    void End(const Loop& loop, const IR::U32& next, const std::vector<std::pair<IR::Inst*, IR::U32>>& carried = {}) {
        Place(loop.cont);
        IR::IREmitter c{*loop.cont};
        Node repeat{.type = Node::Type::Repeat};
        repeat.data.repeat = {c.ConditionRef(c.Imm1(true)), loop.header, loop.merge};
        program.syntax_list.push_back(repeat);
        Place(loop.merge);
        at = loop.merge;
        loop.index->AddPhiOperand(loop.cont, next);
        loop.active->AddPhiOperand(loop.cont, loop.still);
        for (const auto& [phi, value] : carried) {
            phi->AddPhiOperand(loop.cont, value);
        }
    }

    // An append whose record is written where the slot is below the budget.
    IR::U32 Emit(const IR::U1& reached, u32 counter, u32 budget, u32 first_slot, const IR::U32& data) {
        IR::IREmitter ir = Ir();
        const IR::U32 slot = Append(ir, counter);
        const IR::U1 under = ir.IGreaterThan(ir.Imm32(budget), slot, false);
        const Branch write = If(ir.LogicalAnd(reached, under));
        IR::IREmitter w = Ir();
        Store(w, w.IAdd(slot, w.Imm32(first_slot)), data);
        EndIf(write);
        return slot;
    }
    void Keep(const IR::Value& value) {
        IR::IREmitter ir = Ir();
        Store(ir, ir.IAdd(ir.GetAttributeU32(IR::Attribute::LocalInvocationId), ir.Imm32(AfterLoop)), value);
    }
};

// Loop 0 of cs 0x00ef4d71 and cs 0x5c7533ee: one draw picks the pool, or none.
struct TwoPools : Flow {
    static constexpr u32 FirstBudget = 256;
    static constexpr u32 SecondBudget = 64;
    static constexpr u32 SecondCounter = 4;
    static constexpr u32 SecondSlots = 0x1000;
    enum Words : u32 { Trips, Random, FirstBelow, SecondAbove, SecondOn };

    explicit TwoPools(bool keeps_index = false) {
        const IR::U32 trips = Word(Trips);
        const IR::U32 loaded = Word(Random);
        const IR::F32 below = Float(FirstBelow);
        const IR::F32 above = Float(SecondAbove);
        const IR::U32 on = Word(SecondOn);
        IR::IREmitter p = Ir();
        const IR::U32 seed{p.BitwiseXor(loaded, p.GetAttributeU32(IR::Attribute::LocalInvocationId))};
        const IR::U1 enabled = p.INotEqual(on, p.Imm32(0u));

        const Loop loop = Begin(p.Imm32(0u), trips, p.Imm1(true));
        IR::Inst* random = Carry(loop, seed);
        IR::IREmitter b = Ir();
        const IR::U32 drawn = Draw(b, IR::U32{IR::Value{random}});
        const IR::F32 fraction{b.FPMul(b.ConvertUToF(32, 32, drawn), b.Imm32(0x1p-32f))};
        const IR::U1 first = b.LogicalAnd(loop.still, b.FPLessThan(fraction, below));
        const IR::U1 second =
            b.LogicalAnd(b.LogicalAnd(loop.still, enabled), b.FPGreaterThan(fraction, above));

        const IR::U32 after_first = Spawn(first, 0, FirstBudget, 0, drawn);
        const IR::U32 after_second = Spawn(second, SecondCounter, SecondBudget, SecondSlots, after_first);
        End(loop, loop.passed, {{random, after_second}});
        Keep(IR::Value{keeps_index ? loop.index : random});
    }

private:
    IR::U32 Spawn(const IR::U1& chosen, u32 counter, u32 budget, u32 first_slot, const IR::U32& state) {
        const Branch branch = If(chosen);
        IR::IREmitter in = Ir();
        const IR::U32 redrawn = Draw(in, state);
        Emit(chosen, counter, budget, first_slot, redrawn);
        IR::Block* last = EndIf(branch);
        return Join(branch.merge, branch.before, state, last, redrawn);
    }
};

// cs 0x75b5dfe2, cs 0x878fd566, cs 0x262174e9 and cs 0xde5cc361: the index alone says which iterations append.
struct IndexDecides : Flow {
    static constexpr u32 Budget = 256;
    enum class Curve {
        Ring,        ///< low < sqrt(x) < high
        Weighted,    ///< the same of sqrt(x), or of half of it past `extra`
        RunsOut,     ///< sqrt(extra - x) < high: no number once x is past `extra`
        CrossesZero, ///< x * x < high, from a negative index
        ReadInside,  ///< x < extra around x * low > high
        Wave,        ///< sin(x) > high: nothing says what the next index gives
    };
    enum Words : u32 { Trips, First, Scale, Low, High, Extra };

    explicit IndexDecides(Curve curve) {
        const IR::U32 trips = Word(Trips);
        const IR::U32 first = Word(First);
        const IR::F32 scale = Float(Scale);
        const IR::F32 low = Float(Low);
        const IR::F32 high = Float(High);
        const IR::F32 extra = Float(Extra);
        const Loop loop = Begin(first, trips, Ir().Imm1(true));
        IR::IREmitter b = Ir();
        const IR::F32 x{b.FPMul(b.ConvertSToF(32, 32, IR::Value{loop.index}), scale)};
        IR::U1 inside;
        switch (curve) {
        case Curve::Ring:
        case Curve::Weighted: {
            IR::F32 y = b.FPSqrt(x);
            if (curve == Curve::Weighted) {
                y = IR::F32{b.Select(b.FPLessThan(y, extra), y, b.FPMul(y, b.Imm32(0.5f)))};
            }
            inside = b.LogicalAnd(b.FPLessThan(low, y), b.FPLessThan(y, high));
            break;
        }
        case Curve::RunsOut:
            inside = b.FPLessThan(b.FPSqrt(IR::F32{b.FPSub(extra, x)}), high);
            break;
        case Curve::CrossesZero:
            inside = b.FPLessThan(b.FPMul(x, x), high);
            break;
        case Curve::ReadInside:
            inside = b.FPLessThan(x, extra);
            break;
        case Curve::Wave:
            inside = b.FPGreaterThan(b.FPSin(x), high);
            break;
        }
        const IR::U1 reached = b.LogicalAnd(loop.still, inside);
        const Branch branch = If(reached);
        if (curve == Curve::ReadInside) {
            IR::IREmitter in = Ir();
            const IR::U1 past = in.LogicalAnd(reached, in.FPGreaterThan(in.FPMul(x, low), high));
            const Branch inner = If(past);
            Emit(past, 0, Budget, 0, IR::U32{IR::Value{loop.index}});
            EndIf(inner);
        } else {
            Emit(reached, 0, Budget, 0, IR::U32{IR::Value{loop.index}});
        }
        EndIf(branch);
        End(loop, loop.passed);
    }
};

// cs 0x71a55369: the outer loop goes on from the index the inner one ends with.
struct HandsIndexOn : Flow {
    static constexpr u32 Budget = 256;
    enum class Exit { Plain, WithDeadEdge };
    enum class Inner { Fixed, ByRound };
    enum Words : u32 { OuterTrips, InnerTrips, Rounds = 8 };

    HandsIndexOn(Exit exit, Inner kind) {
        const IR::U32 outer_trips = Word(OuterTrips);
        const IR::U32 inner_trips = Word(InnerTrips);
        IR::IREmitter p = Ir();
        const Loop outer = Begin(p.Imm32(0u), outer_trips, p.Imm1(true));
        IR::Inst* round = kind == Inner::ByRound ? Carry(outer, p.Imm32(u32(Rounds))) : nullptr;
        IR::U32 trips = inner_trips;
        IR::U32 next_round;
        if (round) {
            IR::IREmitter b = Ir();
            trips = IR::U32{b.LoadBufferU32(1, b.Imm32(EmitterBuffer), IR::Value{round}, {})};
            next_round = IR::U32{b.IAdd(IR::U32{IR::Value{round}}, b.Imm32(1u))};
        }
        const Loop inner = Begin(Ir().Imm32(0u), trips, outer.still);
        const IR::U32 slot = Emit(inner.still, 0, Budget, 0, IR::U32{IR::Value{inner.index}});
        End(inner, inner.passed);
        const IR::U32 handed = exit == Exit::WithDeadEdge
                                   ? Join(inner.merge, inner.range, inner.passed, inner.cont, slot)
                                   : inner.passed;
        End(outer, handed, round ? std::vector{std::pair{round, next_round}} : std::vector<std::pair<IR::Inst*, IR::U32>>{});
        Keep(IR::Value{outer.index});
    }
};

// A loop that tries an index again until a draw is accepted: it stands still without being stuck.
struct TriesAgain : Flow {
    static constexpr u32 Budget = 256;
    enum Words : u32 { Trips, Random };

    TriesAgain() {
        const IR::U32 trips = Word(Trips);
        const IR::U32 seed = Word(Random);
        const Loop loop = Begin(Ir().Imm32(0u), trips, Ir().Imm1(true));
        IR::Inst* random = Carry(loop, seed);
        IR::IREmitter b = Ir();
        const IR::U32 drawn = Draw(b, IR::U32{IR::Value{random}});
        const IR::U1 accepted = b.IGreaterThan(drawn, b.Imm32(0xC0000000u), false);
        const IR::U32 next{b.Select(accepted, loop.passed, IR::U32{IR::Value{loop.index}})};
        const IR::U1 reached = b.LogicalAnd(loop.still, accepted);
        const Branch branch = If(reached);
        Emit(reached, 0, Budget, 0, drawn);
        EndIf(branch);
        End(loop, next, {{random, drawn}});
        Keep(IR::Value{random});
    }
};

// cs 0x8c0c9537: a register holds the slot in the loop and something else each time the loop can end, so the slot only
// gets past the loop over the edge no lane takes.
struct ReusedRegister : Flow {
    static constexpr u32 Budget = 256;
    enum class Slot { Dropped, ReadLater };
    enum Words : u32 { Trips, Held };

    explicit ReusedRegister(Slot kind) {
        const IR::U32 trips = Word(Trips);
        const IR::U32 held = Word(Held);
        const Loop loop = Begin(Ir().Imm32(0u), trips, Ir().Imm1(true));
        IR::Inst* last_slot = kind == Slot::ReadLater ? Carry(loop, held) : nullptr;
        const IR::U32 slot = Emit(loop.still, 0, Budget, 0, IR::U32{IR::Value{loop.index}});
        std::vector<std::pair<IR::Inst*, IR::U32>> carried;
        if (last_slot) {
            carried.emplace_back(last_slot, slot);
        }
        End(loop, loop.passed, carried);
        const IR::Value at_exit = last_slot ? IR::Value{last_slot} : IR::Value{held};
        Keep(Join(loop.merge, loop.range, at_exit, loop.cont, slot));
    }
};

struct Input {
    std::vector<u32> words;
    std::map<u32, u32> counters{}; // by address, 0 where it is not named
    u32 lanes{1};
    Order order{Order::Serial};
    u64 cap{1u << 14};
    u64 seed{1};
};

struct Outcome {
    std::string error{};
    u32 capped{};
    u64 iterations{};
    std::map<u32, u32> counters;
    std::vector<std::pair<u32, u32>> records{}; // slot and data, by slot
    std::map<u32, u32> kept{};                  // by lane

    bool operator==(const Outcome&) const = default;
};

inline Outcome RunShader(HandBuilt& shader, const Input& in) {
    RunConfig config;
    config.emitter = [&in](u32 index, u32) { return index < in.words.size() ? in.words[index] : 0u; };
    config.separate_counters = true;
    config.counter_starts = in.counters;
    config.lanes = in.lanes;
    config.order = in.order;
    config.seed = in.seed;
    config.iteration_cap = in.cap;
    const RunResult result = Interpreter{shader.program, config}.Run();
    Outcome out{.error = ErrorOf(result), .capped = CappedLanes(result), .iterations = MostIterations(result),
                .counters = result.counters};
    if (out.error.empty() && result.unset_reads != 0) {
        out.error = fmt::format("{} operands read before anything wrote them", result.unset_reads);
    }
    for (const StoreEvent& event : result.stores) {
        if (event.index >= AfterLoop) {
            out.kept[event.index - AfterLoop] = event.data[0];
        } else {
            out.records.emplace_back(event.index, event.data[0]);
        }
    }
    std::ranges::sort(out.records);
    return out;
}

inline std::string Describe(const Outcome& out) {
    std::string text = fmt::format("{} records, at most {} iterations", out.records.size(), out.iterations);
    for (const auto& [address, value] : out.counters) {
        text += fmt::format(", counter {:#x} at {}", address, value);
    }
    text += out.capped ? fmt::format(", {} lane(s) stopped by the iteration limit", out.capped) : "";
    return out.error.empty() ? text : text + ", interpreter: " + out.error;
}

} // namespace BugReports01
