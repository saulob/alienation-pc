// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <fmt/format.h>
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/spawn_loop_bound.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"

namespace Shader::Optimization {
namespace {

using Node = IR::AbstractSyntaxNode;

bool IsImm32(const IR::Value& value, u32 imm) {
    return value.IsImmediate() && value.Type() == IR::Type::U32 && value.U32() == imm;
}

IR::Inst* InstOf(const IR::Value& value) {
    return value.IsImmediate() ? nullptr : value.Inst();
}

// `condition` cannot hold unless `test` does.
bool Requires(const IR::Value& condition, const IR::Inst* test) {
    const IR::Inst* inst = InstOf(condition);
    if (!inst || inst == test) {
        return inst != nullptr;
    }
    switch (inst->GetOpcode()) {
    case IR::Opcode::ConditionRef:
        return Requires(inst->Arg(0), test);
    case IR::Opcode::LogicalAnd:
        return Requires(inst->Arg(0), test) || Requires(inst->Arg(1), test);
    default:
        return false;
    }
}

struct Loop {
    size_t begin{};  // Loop node
    size_t end{};    // Repeat node
    IR::Block* header{};
    std::unordered_set<const IR::Block*> blocks;
    const IR::Block* never_exits{}; // the last block, when the Repeat always goes back
};

std::optional<Loop> LoopEndingAt(const IR::Program& program, size_t repeat) {
    const auto& list = program.syntax_list;
    int depth = 0;
    for (size_t i = repeat; i-- > 0;) {
        if (list[i].type == Node::Type::Repeat) {
            ++depth;
        } else if (list[i].type == Node::Type::Loop) {
            if (depth-- != 0) {
                continue;
            }
            Loop loop{.begin = i, .end = repeat, .header = list[repeat].data.repeat.loop_header};
            loop.blocks.insert(loop.header);
            for (size_t n = i + 1; n < repeat; ++n) {
                if (list[n].type == Node::Type::Block) {
                    loop.blocks.insert(list[n].data.block);
                }
            }
            const IR::Inst* again = InstOf(list[repeat].data.repeat.cond);
            const IR::Value repeats = again && again->GetOpcode() == IR::Opcode::ConditionRef
                                          ? again->Arg(0)
                                          : IR::Value{list[repeat].data.repeat.cond};
            if (repeats.IsImmediate() && repeats.U1() && list[repeat - 1].type == Node::Type::Block) {
                loop.never_exits = list[repeat - 1].data.block;
            }
            return loop;
        }
    }
    return std::nullopt;
}

constexpr size_t MaxAppendsPerIteration = 4;

// An If of the loop body and the two blocks that reach its merge block.
struct Condition {
    IR::Value cond;
    IR::Block* before{};
    IR::Block* last{};
    IR::Block* merge{};
    size_t begin{};  // If node
    size_t end{};    // EndIf node
};

// How the blocks of one iteration are reached; those of an inner loop are in neither map.
struct Body {
    std::vector<Condition> ifs;
    std::unordered_set<const IR::Block*> every_iteration;
    std::unordered_map<const IR::Block*, IR::Value> entered_if; // the outermost condition around a block
};

// What the append asks of a value no iteration changes. Draws are fractions in [0, top].
struct Requirement {
    enum class Kind { True, BelowTop, AboveZero };
    Kind kind{};
    IR::Value value;
    f32 top{};
};

// Something the index alone moves and the conditions read.
struct IndexCause {
    IR::Inst* value{};    // a comparison, or an F32
    IR::Inst* compared{}; // the side of a comparison that moves
    IR::Value reached;    // without this condition the value is not read
};

struct Candidate {
    IR::Inst* counter{};    // header Phi of the iteration index
    IR::Inst* increment{};  // IAdd32(counter, 1)
    IR::Value bound;        // loop-invariant end of the lane's range
    std::vector<IR::Inst*> appends;  // GDS BufferAtomicIAdd32 adding 1, in program order, one counter
    std::vector<IR::Inst*> budget_tests;
    u32 budget{};
    IR::Inst* last{};       // the later of the last append and increment: the bound goes after it
    std::vector<Condition> conditions;  // around a conditional append, innermost first
    bool keeps_random_state{};          // the lane's random state is read after the loop
    const IR::Inst* range_check{};
    std::vector<Requirement> requirements;  // of the conditions
    IR::Inst* state{};       // header Phi of the random state that alone decides the conditions
    IR::Value next_state;
    std::vector<IndexCause> causes; // all that decides the conditions, when the index alone does
    Loop loop;
    Body body;
};

// A loop with several counters, an inner loop or an index that may stand still.
struct WideLoop {
    Candidate range;
    size_t from_body{}; // the counter's operand that comes from the end of an iteration
    bool may_stand_still{};
    std::vector<Candidate> pools; // one append each; empty when more than full pools ends the loop
};

// The append index compared against an immediate budget, as `budget > idx` or `idx < budget`.
std::optional<std::pair<IR::Inst*, u32>> BudgetTest(IR::Inst* append) {
    std::vector<IR::Inst*> values{append};
    for (const auto& use : append->Uses()) {
        if (use.user->GetOpcode() == IR::Opcode::IAdd32 && IsImm32(use.user->Arg(1), 0)) {
            values.push_back(use.user);
        }
    }
    for (IR::Inst* value : values) {
        for (const auto& use : value->Uses()) {
            IR::Inst* test = use.user;
            if (test->GetOpcode() == IR::Opcode::UGreaterThan32 && use.operand == 1 &&
                test->Arg(0).IsImmediate()) {
                return std::pair{test, test->Arg(0).U32()};
            }
            if (test->GetOpcode() == IR::Opcode::ULessThan32 && use.operand == 0 &&
                test->Arg(1).IsImmediate()) {
                return std::pair{test, test->Arg(1).U32()};
            }
        }
    }
    return std::nullopt;
}

// The same address computed twice from user data and constants.
bool SameAddress(const IR::Value& a, const IR::Value& b, int depth = 0) {
    if (a.IsImmediate() || b.IsImmediate()) {
        return a.IsImmediate() && b.IsImmediate() && a == b;
    }
    const IR::Inst* x = a.Inst();
    const IR::Inst* y = b.Inst();
    if (x == y) {
        return true;
    }
    if (depth > 6 || x->GetOpcode() != y->GetOpcode() || x->NumArgs() != y->NumArgs()) {
        return false;
    }
    switch (x->GetOpcode()) {
    case IR::Opcode::GetUserData:
    case IR::Opcode::IAdd32:
    case IR::Opcode::ShiftLeftLogical32:
    case IR::Opcode::ShiftRightLogical32:
    case IR::Opcode::BitFieldUExtract:
    case IR::Opcode::BitwiseAnd32:
        break;
    default:
        return false;
    }
    for (size_t k = 0; k < x->NumArgs(); ++k) {
        if (!SameAddress(x->Arg(k), y->Arg(k), depth + 1)) {
            return false;
        }
    }
    return true;
}

// A trip count a constant already caps cannot spin.
bool CappedByConstant(const IR::Value& bound) {
    const IR::Inst* inst = InstOf(bound);
    if (inst && inst->GetOpcode() == IR::Opcode::BitCastU32F32) {
        inst = InstOf(inst->Arg(0));
    }
    if (!inst) {
        return true;
    }
    if (inst->GetOpcode() == IR::Opcode::SelectU32 || inst->GetOpcode() == IR::Opcode::SelectF32) {
        return inst->Arg(1).IsImmediate() && inst->Arg(2).IsImmediate();
    }
    return (inst->GetOpcode() == IR::Opcode::SMin32 || inst->GetOpcode() == IR::Opcode::UMin32) &&
           (inst->Arg(0).IsImmediate() || inst->Arg(1).IsImmediate());
}

bool IsGdsHandle(const IR::Program& program, const IR::Value& handle) {
    return handle.IsImmediate() && handle.Type() == IR::Type::U32 &&
           handle.U32() < program.info.buffers.size() &&
           program.info.buffers[handle.U32()].buffer_type == BufferType::GdsBuffer;
}

bool IsGdsAppend(const IR::Program& program, const IR::Inst& inst) {
    return inst.GetOpcode() == IR::Opcode::BufferAtomicIAdd32 && IsGdsHandle(program, inst.Arg(0)) &&
           IsImm32(inst.Arg(2), 1);
}

// A spent budget stays spent only while nothing in the dispatch lowers or overwrites a counter.
// Other dispatches are ordered against this one: they all write the one GDS buffer.
bool GdsCountersOnlyGrow(const IR::Program& program) {
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            if (inst.NumArgs() == 0 || !IsGdsHandle(program, inst.Arg(0)) ||
                std::string_view{IR::NameOf(inst.GetOpcode())}.find("Buffer") == std::string_view::npos) {
                continue;
            }
            if (!IsGdsAppend(program, inst)) {
                return false;
            }
        }
    }
    return true;
}

bool IsFixed(const IR::Value& value, const Loop& loop) {
    const IR::Inst* inst = InstOf(value);
    return !inst || !loop.blocks.contains(inst->GetParent());
}

enum class Visit { Refuse, Stop, Skip, Follow };

// Walks back from `value` over the instructions of the loop; false once `visit` refuses one.
template <typename Func>
bool VisitSources(const IR::Inst* value, const Loop& loop, Func&& visit) {
    std::unordered_set<const IR::Inst*> seen{value};
    std::vector<const IR::Inst*> pending{value};
    while (!pending.empty()) {
        const IR::Inst* inst = pending.back();
        pending.pop_back();
        const Visit next = visit(*inst);
        if (next == Visit::Refuse) {
            return false;
        }
        for (size_t k = 0; next == Visit::Follow && k < inst->NumArgs(); ++k) {
            if (!IsFixed(inst->Arg(k), loop) && seen.insert(inst->Arg(k).Inst()).second) {
                pending.push_back(inst->Arg(k).Inst());
            }
        }
    }
    return true;
}

// A multiplicative hash of the lane's own previous state and constants.
bool IsRandomState(const IR::Inst* value, const Loop& loop) {
    bool multiplied = false;
    const bool hashed = VisitSources(value, loop, [&](const IR::Inst& inst) {
        switch (inst.GetOpcode()) {
        case IR::Opcode::Phi:
        case IR::Opcode::BitwiseXor32:
            return Visit::Follow;
        case IR::Opcode::IMul32:
        case IR::Opcode::IAdd32:
        case IR::Opcode::ShiftLeftLogical32:
        case IR::Opcode::ShiftRightLogical32:
            multiplied |= inst.GetOpcode() == IR::Opcode::IMul32;
            return inst.Arg(0).IsImmediate() || inst.Arg(1).IsImmediate() ? Visit::Follow
                                                                          : Visit::Refuse;
        default:
            return Visit::Refuse;
        }
    });
    return hashed && multiplied;
}

// Read only as the state the next random draw multiplies.
bool FeedsOnlyDraws(const IR::Inst* value) {
    constexpr u32 LargestStride = 0xFFFF;
    std::unordered_set<const IR::Inst*> seen{value};
    std::vector<const IR::Inst*> pending{value};
    while (!pending.empty()) {
        const IR::Inst* inst = pending.back();
        pending.pop_back();
        for (const auto& use : inst->Uses()) {
            if (use.user->GetOpcode() == IR::Opcode::Phi) {
                if (seen.insert(use.user).second) {
                    pending.push_back(use.user);
                }
                continue;
            }
            if (use.user->GetOpcode() != IR::Opcode::IMul32) {
                return false;
            }
            const IR::Value factor = use.user->Arg(1 - use.operand);
            if (!factor.IsImmediate() || factor.U32() <= LargestStride || factor.U32() % 2 == 0) {
                return false;
            }
        }
    }
    return true;
}

bool IsArithmetic(IR::Opcode op) {
    return op == IR::Opcode::ConditionRef ||
           (op >= IR::Opcode::SelectU1 && op <= IR::Opcode::ConvertS32S16);
}

// The If whose two ends meet in this Phi.
const Condition* JoinedBy(const IR::Inst& phi, const Body& body) {
    for (const Condition& condition : body.ifs) {
        if (condition.merge == phi.GetParent() && phi.NumArgs() == 2 &&
            ((phi.PhiBlock(0) == condition.before && phi.PhiBlock(1) == condition.last) ||
             (phi.PhiBlock(1) == condition.before && phi.PhiBlock(0) == condition.last))) {
            return &condition;
        }
    }
    return nullptr;
}

// Like VisitSources over arithmetic only, and through a join also what chose the path to it. `visit` answers Skip
// for a join whose If is known not to be entered.
template <typename Func>
bool VisitCauses(std::vector<IR::Value> pending, const Loop& loop, const Body& body, Func&& visit) {
    std::unordered_set<const IR::Inst*> seen;
    while (!pending.empty()) {
        const IR::Value value = pending.back();
        pending.pop_back();
        if (IsFixed(value, loop) || !seen.insert(value.Inst()).second) {
            continue;
        }
        const IR::Inst& inst = *value.Inst();
        const Visit next = visit(inst);
        if (next == Visit::Refuse) {
            return false;
        }
        if (next == Visit::Stop) {
            continue;
        }
        const Condition* joined = nullptr;
        if (inst.GetOpcode() == IR::Opcode::Phi) {
            joined = JoinedBy(inst, body);
            if (!joined) {
                return false;
            }
            if (next == Visit::Follow) {
                pending.push_back(joined->cond);
            }
        } else if (!IsArithmetic(inst.GetOpcode())) {
            return false;
        }
        for (size_t k = 0; k < inst.NumArgs(); ++k) {
            if (next == Visit::Follow || (joined && inst.PhiBlock(k) == joined->before)) {
                pending.push_back(inst.Arg(k));
            }
        }
    }
    return true;
}

// The same in every iteration.
bool IsSteady(const IR::Value& value, const Candidate& c) {
    return VisitCauses({value}, c.loop, c.body, [&](const IR::Inst& inst) {
        return &inst == c.range_check ? Visit::Stop : Visit::Follow;
    });
}

// A steady value the end of an iteration can read.
bool IsSteadyAtTheEnd(const IR::Value& value, const Candidate& c) {
    return IsFixed(value, c.loop) ||
           (c.body.every_iteration.contains(value.Inst()->GetParent()) && IsSteady(value, c));
}

// The largest `f32(random) * scale`.
std::optional<f32> LargestDraw(const IR::Value& value) {
    const IR::Inst* inst = InstOf(value);
    if (!inst || inst->GetOpcode() != IR::Opcode::FPMul32) {
        return std::nullopt;
    }
    for (size_t k = 0; k < 2; ++k) {
        const IR::Value& scale = inst->Arg(k);
        const IR::Inst* random = InstOf(inst->Arg(1 - k));
        if (scale.IsImmediate() && scale.F32() > 0.0f && random &&
            random->GetOpcode() == IR::Opcode::ConvertF32U32) {
            return scale.F32() * 4294967296.0f;
        }
    }
    return std::nullopt;
}

void FindRequirements(Candidate& c) {
    using Kind = Requirement::Kind;
    std::vector<IR::Value> pending;
    for (const Condition& condition : c.conditions) {
        pending.push_back(condition.cond);
    }
    while (!pending.empty()) {
        const IR::Value value = pending.back();
        pending.pop_back();
        const IR::Inst* inst = InstOf(value);
        if (!inst || inst == c.range_check) {
            continue;
        }
        if (IsSteadyAtTheEnd(value, c)) {
            c.requirements.push_back({Kind::True, value});
            continue;
        }
        const IR::Opcode op = inst->GetOpcode();
        if (op == IR::Opcode::ConditionRef || op == IR::Opcode::LogicalAnd) {
            for (size_t k = 0; k < inst->NumArgs(); ++k) {
                pending.push_back(inst->Arg(k));
            }
            continue;
        }
        if (op != IR::Opcode::FPOrdGreaterThan32 && op != IR::Opcode::FPOrdLessThan32) {
            continue;
        }
        const size_t greater_arg = op == IR::Opcode::FPOrdGreaterThan32 ? 0 : 1;
        const IR::Value greater = inst->Arg(greater_arg);
        const IR::Value lesser = inst->Arg(1 - greater_arg);
        if (const auto top = LargestDraw(greater); top && InstOf(lesser) && IsSteadyAtTheEnd(lesser, c)) {
            c.requirements.push_back({Kind::BelowTop, lesser, *top});
        } else if (LargestDraw(lesser) && InstOf(greater) && IsSteadyAtTheEnd(greater, c)) {
            c.requirements.push_back({Kind::AboveZero, greater});
        }
    }
}

bool DependsOnlyOn(const IR::Inst* value, const IR::Inst* state, const Candidate& c, const Loop& loop) {
    return value && VisitSources(value, loop, [&](const IR::Inst& inst) {
        if (&inst == state || &inst == c.range_check) {
            return Visit::Stop;
        }
        switch (inst.GetOpcode()) {
        case IR::Opcode::ConditionRef:
        case IR::Opcode::LogicalAnd:
        case IR::Opcode::LogicalNot:
        case IR::Opcode::FPOrdGreaterThan32:
        case IR::Opcode::FPOrdLessThan32:
        case IR::Opcode::UGreaterThan32:
        case IR::Opcode::ULessThan32:
        case IR::Opcode::FPMul32:
        case IR::Opcode::ConvertF32U32:
        case IR::Opcode::BitCastF32U32:
        case IR::Opcode::IMul32:
        case IR::Opcode::IAdd32:
        case IR::Opcode::BitwiseXor32:
        case IR::Opcode::ShiftLeftLogical32:
        case IR::Opcode::ShiftRightLogical32:
            return Visit::Follow;
        default:
            return Visit::Refuse;
        }
    });
}

// Iterations that do not append only step this state, so once it repeats without an append none follows.
void FindDecidingState(Candidate& c, const Loop& loop) {
    const Condition& outer = c.conditions.back();
    for (IR::Inst& phi : *loop.header) {
        if (phi.GetOpcode() != IR::Opcode::Phi || phi.NumArgs() != 2 || &phi == c.counter) {
            continue;
        }
        const IR::Value value = phi.Arg(IsFixed(phi.Arg(0), loop) ? 1 : 0);
        if (IsFixed(value, loop)) {
            continue;
        }
        const IR::Inst* next = value.Inst();
        const bool reaches_end = next->GetParent() == outer.before ||
                                 (next->GetParent() == outer.merge && next->GetOpcode() == IR::Opcode::Phi);
        const bool steps_itself = VisitSources(next, loop, [&](const IR::Inst& inst) {
            if (inst.GetOpcode() != IR::Opcode::Phi) {
                return Visit::Follow;
            }
            const bool joins = std::ranges::any_of(c.conditions, [&](const Condition& condition) {
                return condition.merge == inst.GetParent();
            });
            return &inst == &phi ? Visit::Stop : joins ? Visit::Follow : Visit::Refuse;
        });
        if (reaches_end && steps_itself && IsRandomState(next, loop) &&
            std::ranges::all_of(c.conditions, [&](const Condition& condition) {
                return DependsOnlyOn(InstOf(condition.cond), &phi, c, loop);
            })) {
            c.state = &phi;
            c.next_state = value;
            return;
        }
    }
}

// How an F32 moves with the index between two indices of one sign. Rounding keeps every step below monotone.
enum class Trend { None, Fixed, Odd, Grows, Monotone };

bool IsComparison(IR::Opcode op) {
    switch (op) {
    case IR::Opcode::FPOrdLessThan32:
    case IR::Opcode::FPOrdGreaterThan32:
    case IR::Opcode::FPOrdLessThanEqual32:
    case IR::Opcode::FPOrdGreaterThanEqual32:
    case IR::Opcode::FPUnordLessThan32:
    case IR::Opcode::FPUnordGreaterThan32:
    case IR::Opcode::FPUnordLessThanEqual32:
    case IR::Opcode::FPUnordGreaterThanEqual32:
        return true;
    default:
        return false;
    }
}

Trend TrendOf(const IR::Value& value, const Candidate& c, std::vector<IR::Inst*>& switches);

// The side of a comparison that moves with the index while the other one stays.
IR::Inst* MovingSide(const IR::Inst& comparison, const Candidate& c, std::vector<IR::Inst*>& switches) {
    if (!IsComparison(comparison.GetOpcode())) {
        return nullptr;
    }
    const Trend left = TrendOf(comparison.Arg(0), c, switches);
    const Trend right = TrendOf(comparison.Arg(1), c, switches);
    if (left == Trend::None || right == Trend::None || (left == Trend::Fixed) == (right == Trend::Fixed)) {
        return nullptr;
    }
    return comparison.Arg(left == Trend::Fixed ? 1 : 0).Inst();
}

// `switches` collects the comparisons that pick another formula.
Trend TrendOf(const IR::Value& value, const Candidate& c, std::vector<IR::Inst*>& switches) {
    if (IsSteady(value, c)) {
        return Trend::Fixed;
    }
    const IR::Inst* inst = value.Inst();
    const auto trend = [&](size_t k) { return TrendOf(inst->Arg(k), c, switches); };
    const auto shifted = [](Trend a, Trend b) {
        return a != Trend::None && b != Trend::None && (a == Trend::Fixed || b == Trend::Fixed) ? Trend::Monotone
                                                                                                : Trend::None;
    };
    switch (inst->GetOpcode()) {
    case IR::Opcode::ConvertF32S32:
        return inst->Arg(0) == IR::Value{c.counter} ? Trend::Odd : Trend::None;
    case IR::Opcode::FPNeg32: {
        const Trend a = trend(0);
        return a == Trend::Grows ? Trend::Monotone : a;
    }
    case IR::Opcode::FPSqrt: {
        const Trend a = trend(0);
        return a == Trend::Odd ? Trend::Monotone : a;
    }
    case IR::Opcode::FPMul32: {
        const Trend a = trend(0);
        const Trend b = trend(1);
        if (a == Trend::Odd && inst->Arg(0) == inst->Arg(1)) {
            return Trend::Grows;
        }
        const bool scaled_odd = (a == Trend::Odd && b == Trend::Fixed) || (a == Trend::Fixed && b == Trend::Odd);
        return scaled_odd ? Trend::Odd : shifted(a, b);
    }
    case IR::Opcode::FPAdd32:
    case IR::Opcode::FPSub32: {
        const Trend a = trend(0);
        const Trend b = trend(1);
        const bool sum = inst->GetOpcode() == IR::Opcode::FPAdd32;
        return sum && a == Trend::Grows && b == Trend::Grows ? Trend::Grows : shifted(a, b);
    }
    case IR::Opcode::SelectF32: {
        IR::Inst* choice = InstOf(inst->Arg(0));
        if (!choice || !MovingSide(*choice, c, switches) || trend(1) == Trend::None || trend(2) == Trend::None) {
            return Trend::None;
        }
        switches.push_back(choice);
        return Trend::Monotone;
    }
    default:
        return Trend::None;
    }
}

// Whether the end of an iteration can compute the value for another index.
bool CanReplay(const IR::Value& value, const Candidate& c) {
    if (value == IR::Value{c.counter} || IsSteadyAtTheEnd(value, c)) {
        return true;
    }
    const IR::Inst* inst = value.Inst();
    if (!IsArithmetic(inst->GetOpcode())) {
        return false;
    }
    for (size_t k = 0; k < inst->NumArgs(); ++k) {
        if (!CanReplay(inst->Arg(k), c)) {
            return false;
        }
    }
    return true;
}

// Whether a cause follows from others that are the same.
bool FollowsFrom(const IR::Value& value, const std::vector<IndexCause>& causes, const Candidate& c) {
    if (value == IR::Value{c.counter}) {
        return false;
    }
    if (IsSteady(value, c) ||
        std::ranges::any_of(causes, [&](const IndexCause& cause) { return IR::Value{cause.value} == value; })) {
        return true;
    }
    const IR::Inst* inst = value.Inst();
    for (size_t k = 0; k < inst->NumArgs(); ++k) {
        if (!FollowsFrom(inst->Arg(k), causes, c)) {
            return false;
        }
    }
    return true;
}

// When the index alone decides the conditions: every comparison and value through which it does.
void FindIndexCauses(Candidate& c) {
    std::vector<IndexCause> causes;
    std::vector<IR::Inst*> switches;
    const auto add = [&](IR::Inst* value, IR::Inst* compared) {
        const auto entered = c.body.entered_if.find(value->GetParent());
        if (std::ranges::none_of(causes, [&](const IndexCause& cause) { return cause.value == value; })) {
            causes.push_back({value, compared, entered == c.body.entered_if.end() ? IR::Value{} : entered->second});
        }
    };
    std::vector<IR::Value> pending;
    for (const Condition& condition : c.conditions) {
        pending.push_back(condition.cond);
    }
    const bool known = VisitCauses(std::move(pending), c.loop, c.body, [&](const IR::Inst& inst) {
        IR::Inst* value = const_cast<IR::Inst*>(&inst);
        if (&inst == c.range_check || IsSteady(IR::Value{value}, c)) {
            return Visit::Stop;
        }
        if (c.body.every_iteration.contains(inst.GetParent())) {
            if (IR::Inst* moving = MovingSide(inst, c, switches)) {
                add(value, moving);
                return Visit::Stop;
            }
        }
        if (TrendOf(IR::Value{value}, c, switches) != Trend::None) {
            add(value, nullptr);
            return Visit::Stop;
        }
        return Visit::Follow;
    });
    if (!known) {
        return;
    }
    for (size_t k = 0; k < switches.size(); ++k) {
        add(switches[k], MovingSide(*switches[k], c, switches));
    }
    for (size_t k = causes.size(); k-- > 0;) {
        const IndexCause cause = causes[k];
        if (cause.compared) {
            continue;
        }
        causes.erase(causes.begin() + k);
        if (!FollowsFrom(IR::Value{cause.value}, causes, c)) {
            causes.insert(causes.begin() + k, cause);
        }
    }
    if (std::ranges::all_of(causes, [&](const IndexCause& cause) { return CanReplay(IR::Value{cause.value}, c); })) {
        c.causes = std::move(causes);
    }
}

std::optional<Condition> ConditionBetween(const IR::AbstractSyntaxList& list, size_t begin,
                                          size_t end) {
    const auto block_at = [&](size_t n) {
        return list[n].type == Node::Type::Block ? list[n].data.block : nullptr;
    };
    if (begin == 0 || end + 1 >= list.size()) {
        return std::nullopt;
    }
    const Condition c{list[begin].data.if_node.cond, block_at(begin - 1), block_at(end - 1),
                      list[end].data.end_if.merge, begin, end};
    if (!c.before || !c.last || block_at(end + 1) != c.merge) {
        return std::nullopt;
    }
    return c;
}

Body BodyOf(const IR::AbstractSyntaxList& list, const Loop& loop) {
    Body body;
    body.every_iteration.insert(loop.header);
    std::vector<size_t> open_ifs;
    int nested_loops = 0;
    for (size_t n = loop.begin + 1; n < loop.end; ++n) {
        switch (list[n].type) {
        case Node::Type::If:
            open_ifs.push_back(n);
            break;
        case Node::Type::EndIf:
            if (open_ifs.empty()) {
                return body;
            }
            if (const auto condition = ConditionBetween(list, open_ifs.back(), n); condition && nested_loops == 0) {
                body.ifs.push_back(*condition);
            }
            open_ifs.pop_back();
            break;
        case Node::Type::Loop:
            ++nested_loops;
            break;
        case Node::Type::Repeat:
            --nested_loops;
            break;
        case Node::Type::Block:
            if (nested_loops == 0 && open_ifs.empty()) {
                body.every_iteration.insert(list[n].data.block);
            } else if (nested_loops == 0) {
                body.entered_if.emplace(list[n].data.block, list[open_ifs.front()].data.if_node.cond);
            }
            break;
        default:
            break;
        }
    }
    return body;
}

struct Range {
    IR::Inst* counter{};
    size_t from_body{};
    IR::Value bound;
    const IR::Inst* check{};
    size_t first_break{};
    std::vector<const IR::Block*> exit_blocks; // up to the check: they also run as the loop ends
};

// Header Phi i; break unless (... && i < bound), signed or not, before anything else.
std::optional<Range> RangeOf(const IR::Program& program, const Loop& loop) {
    const auto& list = program.syntax_list;
    Range r{};
    size_t first_break = 0;
    for (size_t n = loop.begin + 1; n < loop.end && !first_break; ++n) {
        if (list[n].type == Node::Type::Break) {
            first_break = n;
        } else if (list[n].type != Node::Type::Block) {
            return std::nullopt;
        }
    }
    if (!first_break) {
        return std::nullopt;
    }
    r.first_break = first_break;
    r.exit_blocks.push_back(loop.header);
    for (size_t n = loop.begin + 1; n < first_break; ++n) {
        r.exit_blocks.push_back(list[n].data.block);
    }
    const IR::Inst* cond = InstOf(list[first_break].data.break_node.cond);
    if (!cond || cond->GetOpcode() != IR::Opcode::ConditionRef) {
        return std::nullopt;
    }
    const IR::Inst* negated = InstOf(cond->Arg(0));
    if (!negated || negated->GetOpcode() != IR::Opcode::LogicalNot) {
        return std::nullopt;
    }
    IR::Inst* range = InstOf(negated->Arg(0));
    r.check = range;
    if (range && range->GetOpcode() == IR::Opcode::LogicalAnd) {
        range = InstOf(range->Arg(1));
    }
    if (!range || (range->GetOpcode() != IR::Opcode::SLessThan32 && range->GetOpcode() != IR::Opcode::ULessThan32)) {
        return std::nullopt;
    }
    r.counter = InstOf(range->Arg(0));
    r.bound = range->Arg(1);
    if (!r.counter || r.counter->GetOpcode() != IR::Opcode::Phi || r.counter->NumArgs() != 2 ||
        r.counter->GetParent() != loop.header || !IsFixed(r.bound, loop) ||
        IsFixed(r.counter->Arg(0), loop) == IsFixed(r.counter->Arg(1), loop)) {
        return std::nullopt;
    }
    r.from_body = IsFixed(r.counter->Arg(0), loop) ? 1 : 0;
    return r;
}

bool AddsOne(const IR::Value& next, const IR::Inst* counter) {
    const IR::Inst* inst = InstOf(next);
    return inst && inst->GetOpcode() == IR::Opcode::IAdd32 && inst->Arg(0) == IR::Value{const_cast<IR::Inst*>(counter)} &&
           IsImm32(inst->Arg(1), 1);
}

bool Leaves(const IR::Inst& inst, const Loop& loop) {
    return std::ranges::any_of(inst.Uses(), [&](const IR::Use& use) {
        return !loop.blocks.contains(use.user->GetParent()) &&
               (use.user->GetOpcode() != IR::Opcode::Phi || !loop.never_exits ||
                use.user->PhiBlock(use.operand) != loop.never_exits);
    });
}

// Computed from values no iteration changes, in a loop only its first check ends: skipped iterations do not change it.
bool IsSameAtTheEnd(const IR::Inst& inst, const Loop& loop) {
    return loop.never_exits && VisitSources(&inst, loop, [](const IR::Inst& source) {
        return IsArithmetic(source.GetOpcode()) ? Visit::Follow : Visit::Refuse;
    });
}

// Iterations whose appends find no slot do nothing: every other side effect sits under one of the budget tests.
bool OnlyAppendsWithoutSlot(const IR::Program& program, const Loop& loop, const std::vector<IR::Inst*>& appends,
                            const std::vector<IR::Inst*>& budget_tests) {
    std::vector<IR::Value> guards;
    for (size_t n = loop.begin + 1; n < loop.end; ++n) {
        const auto& node = program.syntax_list[n];
        if (node.type == Node::Type::If) {
            guards.push_back(node.data.if_node.cond);
        } else if (node.type == Node::Type::EndIf) {
            guards.pop_back();
        } else if (node.type == Node::Type::Block) {
            const bool guarded = std::ranges::any_of(guards, [&](const IR::Value& g) {
                return std::ranges::any_of(budget_tests, [&](IR::Inst* test) { return Requires(g, test); });
            });
            for (IR::Inst& inst : *node.data.block) {
                if (std::ranges::find(appends, &inst) != appends.end() ||
                    inst.GetOpcode() == IR::Opcode::ConditionRef || !inst.MayHaveSideEffects()) {
                    continue;
                }
                if (!guarded) {
                    return false;
                }
            }
        }
    }
    return true;
}

// Matches: a range loop with GDS appends to one counter per iteration, or one append under a condition;
// every other side effect guarded by `idx < budget`; i += 1; nothing but the lane's random state leaves
// the loop.
std::optional<Candidate> Match(const IR::Program& program, const Loop& loop, const Range& range, const Body& body) {
    const auto& list = program.syntax_list;
    const size_t first_break = range.first_break;
    Candidate c{};
    c.counter = range.counter;
    c.bound = range.bound;
    c.range_check = range.check;
    c.loop = loop;
    c.body = body;
    if (!AddsOne(range.counter->Arg(range.from_body), range.counter)) {
        return std::nullopt;
    }
    c.increment = range.counter->Arg(range.from_body).Inst();

    // Appends at loop level, outside any If or inner loop, run once per iteration each. Without
    // any, the first append under a condition is the one that counts.
    std::vector<IR::Value> guards;
    std::vector<size_t> open_ifs;
    std::vector<size_t> append_ifs;
    IR::Inst* conditional_append = nullptr;
    bool conditions_known = true;
    int nested_loops = 0;
    using Position = std::pair<size_t, size_t>;
    std::vector<Position> append_positions;
    Position increment_position{};
    bool increment_found = false;
    for (size_t n = loop.begin + 1; n < loop.end; ++n) {
        const auto& node = list[n];
        switch (node.type) {
        case Node::Type::If:
            guards.push_back(node.data.if_node.cond);
            open_ifs.push_back(n);
            break;
        case Node::Type::EndIf:
            if (guards.empty()) {
                return std::nullopt;
            }
            if (!append_ifs.empty() && append_ifs.back() == open_ifs.back()) {
                const auto condition = ConditionBetween(list, append_ifs.back(), n);
                conditions_known &= condition.has_value();
                c.conditions.push_back(condition.value_or(Condition{}));
                append_ifs.pop_back();
            }
            guards.pop_back();
            open_ifs.pop_back();
            break;
        case Node::Type::Loop:
            ++nested_loops;
            break;
        case Node::Type::Repeat:
            --nested_loops;
            break;
        case Node::Type::Break:
            if (n != first_break) {
                return std::nullopt;
            }
            break;
        case Node::Type::Block:
            if (guards.empty() && nested_loops == 0) {
                size_t index = 0;
                for (IR::Inst& inst : *node.data.block) {
                    if (&inst == c.increment) {
                        increment_position = {n, index};
                        increment_found = true;
                    } else if (IsGdsAppend(program, inst)) {
                        if (c.appends.size() == MaxAppendsPerIteration) {
                            return std::nullopt;
                        }
                        c.appends.push_back(&inst);
                        append_positions.emplace_back(n, index);
                    }
                    ++index;
                }
            } else if (nested_loops == 0 && !conditional_append) {
                for (IR::Inst& inst : *node.data.block) {
                    if (IsGdsAppend(program, inst)) {
                        conditional_append = &inst;
                        append_ifs = open_ifs;
                        break;
                    }
                }
            }
            break;
        default:
            return std::nullopt;
        }
    }
    if (!increment_found || (c.appends.size() > 1 && CappedByConstant(c.bound))) {
        return std::nullopt;
    }
    if (!c.appends.empty()) {
        c.conditions.clear();
        c.last = increment_position > append_positions.back() ? c.increment : c.appends.back();
    } else if (conditional_append && conditions_known && !c.conditions.empty()) {
        c.appends.push_back(conditional_append);
        c.last = increment_position.first > c.conditions.back().end ? c.increment : nullptr;
    } else {
        return std::nullopt;
    }

    // One counter and one budget: once the last append of an iteration is past the budget, every
    // append of every later iteration is as well.
    for (IR::Inst* append : c.appends) {
        if (append->Arg(0) != c.appends.front()->Arg(0) ||
            !SameAddress(append->Arg(1), c.appends.front()->Arg(1))) {
            return std::nullopt;
        }
        const auto test = BudgetTest(append);
        if (!test || test->second == 0 || (c.budget != 0 && test->second != c.budget)) {
            return std::nullopt;
        }
        c.budget = test->second;
        c.budget_tests.push_back(test->first);
    }
    if (!c.conditions.empty()) {
        const Condition& inner = c.conditions.front();
        const IR::Block* tested = c.budget_tests.front()->GetParent();
        if (std::none_of(list.begin() + inner.begin, list.begin() + inner.end, [&](const Node& node) {
                return node.type == Node::Type::Block && node.data.block == tested;
            })) {
            return std::nullopt;
        }
    }

    if (!OnlyAppendsWithoutSlot(program, loop, c.appends, c.budget_tests)) {
        return std::nullopt;
    }

    // Skipped iterations must not feed anything after the loop but the lane's next random draws.
    for (const IR::Block* block : loop.blocks) {
        for (const IR::Inst& inst : *block) {
            for (const auto& use : inst.Uses()) {
                if (loop.blocks.contains(use.user->GetParent())) {
                    continue;
                }
                if (!IsRandomState(&inst, loop)) {
                    if (IsSameAtTheEnd(inst, loop)) {
                        continue;
                    }
                    if (!Leaves(inst, loop)) {
                        continue;
                    }
                    return std::nullopt;
                }
                c.keeps_random_state = true;
            }
        }
    }
    if ((c.keeps_random_state || !c.conditions.empty()) && CappedByConstant(c.bound)) {
        return std::nullopt;
    }
    if (!c.conditions.empty()) {
        FindRequirements(c);
        FindDecidingState(c, loop);
        if (!c.state) {
            FindIndexCauses(c);
        }
    }
    return c;
}

// The appends of a loop with several counters or a run-once inner loop, each with the conditions around it.
std::vector<Candidate> PoolsOf(const IR::Program& program, const Candidate& range) {
    const auto& list = program.syntax_list;
    const Loop& loop = range.loop;
    std::vector<Candidate> pools;
    std::vector<size_t> open_ifs;
    std::vector<bool> may_skip; // per open inner loop: a Break may come before what follows
    for (size_t n = loop.begin + 1; n < loop.end; ++n) {
        const auto& node = list[n];
        if (node.type == Node::Type::If) {
            open_ifs.push_back(n);
        } else if (node.type == Node::Type::EndIf) {
            open_ifs.pop_back();
        } else if (node.type == Node::Type::Loop) {
            may_skip.push_back(false);
        } else if (node.type == Node::Type::Repeat) {
            may_skip.pop_back();
        } else if (node.type == Node::Type::Break && !may_skip.empty()) {
            may_skip.back() = true;
        }
        if (node.type != Node::Type::Block) {
            continue;
        }
        for (IR::Inst& inst : *node.data.block) {
            if (!IsGdsAppend(program, inst)) {
                continue;
            }
            const auto test = BudgetTest(&inst);
            const bool skipped = std::ranges::find(may_skip, true) != may_skip.end();
            if (!test || test->second == 0 || pools.size() == MaxAppendsPerIteration || skipped ||
                (!may_skip.empty() && !open_ifs.empty())) {
                return {};
            }
            Candidate& pool = pools.emplace_back(range);
            pool.appends = {&inst};
            pool.budget_tests = {test->first};
            pool.budget = test->second;
            for (size_t k = open_ifs.size(); k-- > 0;) {
                const auto around = std::ranges::find(range.body.ifs, open_ifs[k], &Condition::begin);
                if (around == range.body.ifs.end()) {
                    return {};
                }
                pool.conditions.push_back(*around);
            }
        }
    }
    return pools;
}

// The value a Phi after the loop takes when only a Break gets there.
const IR::Inst* LeftWith(const IR::Value& value, const Loop& loop) {
    const IR::Inst* inst = InstOf(value);
    if (!inst || inst->GetOpcode() != IR::Opcode::Phi || loop.blocks.contains(inst->GetParent()) ||
        inst->NumArgs() != 2 || !loop.never_exits) {
        return inst;
    }
    for (size_t k = 0; k < 2; ++k) {
        if (inst->PhiBlock(k) == loop.never_exits) {
            return InstOf(inst->Arg(1 - k));
        }
    }
    return inst;
}

// Computed again as the loop ends, when the index is the bound whether iterations were skipped or not.
bool IsFinalIndex(const IR::Inst& inst, const Range& range) {
    return std::ranges::find(range.exit_blocks, inst.GetParent()) != range.exit_blocks.end() &&
           AddsOne(IR::Value{const_cast<IR::Inst*>(&inst)}, range.counter) &&
           AddsOne(range.counter->Arg(range.from_body), range.counter);
}

// An outer loop goes on from the index this one ends with.
bool HandsIndexOn(const Range& range, const Loop& loop) {
    return std::ranges::any_of(range.exit_blocks, [&](const IR::Block* block) {
        return std::ranges::any_of(
            *block, [&](const IR::Inst& inst) { return IsFinalIndex(inst, range) && Leaves(inst, loop); });
    });
}

bool OnlyDrawsLeave(const Range& range, const Loop& loop) {
    return std::ranges::all_of(loop.blocks, [&](const IR::Block* block) {
        return std::ranges::all_of(*block, [&](const IR::Inst& inst) {
            return !Leaves(inst, loop) || IsRandomState(&inst, loop) || FeedsOnlyDraws(&inst) ||
                   IsFinalIndex(inst, range);
        });
    });
}

// Nothing but the range check ends the loop: the lane's mask is the check of the iteration before.
bool LeavesByIndexOnly(const Range& range) {
    if (range.check->GetOpcode() != IR::Opcode::LogicalAnd) {
        return true;
    }
    const IR::Inst* active = InstOf(range.check->Arg(0));
    const size_t from_body = range.from_body;
    return active && active->GetOpcode() == IR::Opcode::Phi && active->GetParent() == range.counter->GetParent() &&
           active->NumArgs() == 2 && active->PhiBlock(from_body) == range.counter->PhiBlock(from_body) &&
           InstOf(active->Arg(from_body)) == range.check;
}

// The next index is where an inner loop ends, and that one starts and ends at the same index every time.
bool MayStandStill(const IR::Program& program, const Loop& loop, const Range& range) {
    for (size_t n = loop.begin + 1; n < loop.end; ++n) {
        const auto inner = program.syntax_list[n].type == Node::Type::Repeat ? LoopEndingAt(program, n) : std::nullopt;
        const auto steps = inner ? RangeOf(program, *inner) : std::nullopt;
        const IR::Inst* next = steps ? LeftWith(range.counter->Arg(range.from_body), *inner) : nullptr;
        if (!next || !IsFinalIndex(*next, *steps)) {
            continue;
        }
        const size_t entry = 1 - steps->from_body;
        const IR::Inst* active = InstOf(steps->check->Arg(0));
        const bool entered = steps->check->GetOpcode() != IR::Opcode::LogicalAnd ||
                             (active && active->NumArgs() == 2 && InstOf(active->Arg(entry)) == range.check);
        return entered && LeavesByIndexOnly(range) && LeavesByIndexOnly(*steps) && IsFixed(steps->bound, loop) &&
               IsFixed(steps->counter->Arg(entry), loop);
    }
    return false;
}

// The one header Phi that decides what an iteration without a slot does, budget tests being false there.
void FindSharedState(WideLoop& w) {
    Candidate& c = w.range;
    const auto is_test = [&](const IR::Inst* inst) {
        return std::ranges::any_of(w.pools, [&](const Candidate& pool) { return pool.budget_tests.front() == inst; });
    };
    IR::Inst* state = nullptr;
    const auto visit = [&](const IR::Inst& inst) {
        if (&inst == c.range_check || is_test(&inst)) {
            return Visit::Stop;
        }
        if (inst.GetOpcode() != IR::Opcode::Phi) {
            return Visit::Follow;
        }
        if (inst.GetParent() == c.loop.header) {
            if (&inst == c.counter || (state && state != &inst)) {
                return Visit::Refuse;
            }
            state = const_cast<IR::Inst*>(&inst);
            return Visit::Stop;
        }
        const Condition* joined = JoinedBy(inst, c.body);
        const bool needs_slot = joined && std::ranges::any_of(w.pools, [&](const Candidate& pool) {
            return Requires(joined->cond, pool.budget_tests.front());
        });
        return needs_slot ? Visit::Skip : Visit::Follow;
    };
    std::vector<IR::Value> conditions;
    for (const Candidate& pool : w.pools) {
        for (const Condition& condition : pool.conditions) {
            conditions.push_back(condition.cond);
        }
    }
    if (!VisitCauses(std::move(conditions), c.loop, c.body, visit) || !state || state->NumArgs() != 2 ||
        state->Type() != IR::Type::U32) {
        return;
    }
    const size_t from_body = state->PhiBlock(0) == c.counter->PhiBlock(w.from_body) ? 0 : 1;
    if (VisitCauses({state->Arg(from_body)}, c.loop, c.body, visit)) {
        c.state = state;
        c.next_state = state->Arg(from_body);
    }
}

std::optional<WideLoop> MatchWide(const IR::Program& program, const Loop& loop, const Range& range, const Body& body) {
    const auto& list = program.syntax_list;
    WideLoop w{};
    w.from_body = range.from_body;
    w.range.counter = range.counter;
    w.range.bound = range.bound;
    w.range.range_check = range.check;
    w.range.loop = loop;
    w.range.body = body;

    int nested_loops = 0;
    bool has_append = false;
    bool wide = false;
    for (size_t n = loop.begin + 1; n < loop.end; ++n) {
        switch (list[n].type) {
        case Node::Type::Block:
            if (std::ranges::any_of(*list[n].data.block, [&](const IR::Inst& inst) { return IsGdsAppend(program, inst); })) {
                has_append = true;
                wide |= nested_loops != 0;
            }
            break;
        case Node::Type::If:
        case Node::Type::EndIf:
            break;
        case Node::Type::Loop:
            ++nested_loops;
            break;
        case Node::Type::Repeat:
            --nested_loops;
            break;
        case Node::Type::Break:
            if (nested_loops == 0 && n != range.first_break) {
                return std::nullopt;
            }
            break;
        default:
            return std::nullopt;
        }
    }

    w.may_stand_still = has_append && MayStandStill(program, loop, range);
    if (!CappedByConstant(range.bound)) {
        w.pools = PoolsOf(program, w.range);
    }
    std::vector<IR::Inst*> appends;
    std::vector<IR::Inst*> budget_tests;
    for (const Candidate& pool : w.pools) {
        appends.push_back(pool.appends.front());
        budget_tests.push_back(pool.budget_tests.front());
    }
    wide |= w.pools.size() > 1 || HandsIndexOn(range, loop);
    if (!wide || !OnlyAppendsWithoutSlot(program, loop, appends, budget_tests) ||
        !OnlyDrawsLeave(range, loop)) {
        w.pools.clear();
    }
    for (Candidate& pool : w.pools) {
        FindRequirements(pool);
    }
    if (!w.pools.empty()) {
        FindSharedState(w);
    }
    return w.pools.empty() && !w.may_stand_still ? std::nullopt : std::optional{std::move(w)};
}

// Skipped iterations change the lane's later random draws, so only a lane that alone still asks for
// more than the whole budget skips any.
IR::U1 WantsMoreThanThePool(IR::IREmitter& ir, const Candidate& c, const IR::U1& idle,
                            const IR::U32& rest) {
    return ir.LogicalAnd(idle, ir.IGreaterThan(rest, ir.Imm32(c.budget), false));
}

// `inside` where the append ran, `outside` where a condition skipped it.
IR::Value AfterConditions(const Candidate& c, IR::Type type, IR::Value inside, const IR::Value& outside) {
    for (const Condition& condition : c.conditions) {
        IR::Block* merge = condition.merge;
        IR::Inst* joined = &*merge->PrependNewInst(merge->begin(), IR::Opcode::Phi);
        joined->SetFlags(type);
        joined->AddPhiOperand(condition.before, outside);
        joined->AddPhiOperand(condition.last, inside);
        inside = IR::Value{joined};
    }
    return inside;
}

IR::U1 CanHold(IR::IREmitter& ir, const Requirement& requirement) {
    switch (requirement.kind) {
    case Requirement::Kind::BelowTop:
        return ir.FPLessThan(IR::F32{requirement.value}, ir.Imm32(requirement.top));
    case Requirement::Kind::AboveZero:
        return ir.FPGreaterThan(IR::F32{requirement.value}, ir.Imm32(0.0f));
    default:
        return IR::U1{requirement.value};
    }
}

// Keeps the state of the last append or power of two iteration: any cycle is closed before the next one.
IR::U1 StateRepeats(IR::IREmitter& ir, const Candidate& c, const IR::U1& appended, const IR::U32& next) {
    IR::Block* header = c.state->GetParent();
    IR::Inst* anchor = &*header->PrependNewInst(header->begin(), IR::Opcode::Phi);
    anchor->SetFlags(IR::Type::U32);
    const IR::U32 kept{IR::Value{anchor}};
    const IR::U32 state{c.next_state};
    const IR::U1 power_of_two =
        ir.IEqual(IR::U32{ir.BitwiseAnd(next, IR::U32{IR::Value{c.counter}})}, ir.Imm32(0u));
    const IR::Value anchor_next = ir.Select(ir.LogicalOr(appended, power_of_two), state, kept);
    for (size_t k = 0; k < c.state->NumArgs(); ++k) {
        const bool from_body = c.state->Arg(k) == c.next_state;
        anchor->AddPhiOperand(c.state->PhiBlock(k), from_body ? anchor_next : c.state->Arg(k));
    }
    return ir.LogicalAnd(ir.LogicalNot(appended), ir.IEqual(state, kept));
}

// Computes a value for another index at the end of the iteration.
struct Replay {
    const Candidate& c;
    IR::Block* block;
    IR::Block::iterator at;
    IR::Value index;
    std::unordered_map<const IR::Inst*, IR::Value> copies{};

    IR::Value operator()(const IR::Value& value) {
        if (value == IR::Value{c.counter}) {
            return index;
        }
        if (IsSteadyAtTheEnd(value, c) || (index == IR::Value{c.counter} &&
                                           c.body.every_iteration.contains(value.Inst()->GetParent()))) {
            return value;
        }
        IR::Inst* inst = value.Inst();
        if (const auto copy = copies.find(inst); copy != copies.end()) {
            return copy->second;
        }
        std::vector<IR::Value> args;
        for (size_t k = 0; k < inst->NumArgs(); ++k) {
            args.push_back((*this)(inst->Arg(k)));
        }
        IR::Inst* copy = &*block->PrependNewInst(at, *inst);
        for (size_t k = 0; k < args.size(); ++k) {
            copy->SetArg(k, args[k]);
        }
        return copies.emplace(inst, IR::Value{copy}).first->second;
    }
};

// Between two indices of one sign that give every cause the same outcome, each iteration does what this one did. The
// reach doubles while that holds and halves where it does not, so a lane crosses any gap in a few iterations.
IR::U32 SkipAlike(const Candidate& c, IR::Block* block, IR::Block::iterator at, const IR::U1& appended,
                  const IR::U32& next) {
    IR::Block* header = c.counter->GetParent();
    IR::Inst* kept = &*header->PrependNewInst(header->begin(), IR::Opcode::Phi);
    kept->SetFlags(IR::Type::U32);
    IR::IREmitter ir{*block, at};
    const IR::U32 reach{IR::Value{kept}};
    const IR::U32 index{IR::Value{c.counter}};
    const IR::U32 rest = ir.ISub(IR::U32{c.bound}, next);
    const IR::U32 far = ir.IAdd(index, ir.UMin(reach, rest));
    Replay here{c, block, at, index};
    Replay there{c, block, at, far};
    IR::U1 alike = ir.LogicalAnd(ir.LogicalNot(appended),
                                 ir.IGreaterThanEqual(IR::U32{ir.BitwiseXor(index, far)}, ir.Imm32(0u), true));
    for (const IndexCause& cause : c.causes) {
        const IR::Value value{cause.value};
        IR::U1 same;
        if (cause.compared) {
            const IR::Value side{cause.compared};
            const IR::U1 turns_nan =
                ir.LogicalXor(ir.FPIsNan(IR::F32{here(side)}), ir.FPIsNan(IR::F32{there(side)}));
            same = ir.LogicalNot(ir.LogicalOr(ir.LogicalXor(IR::U1{here(value)}, IR::U1{there(value)}), turns_nan));
        } else {
            same = ir.IEqual(ir.BitCast<IR::U32>(IR::F32{here(value)}), ir.BitCast<IR::U32>(IR::F32{there(value)}));
        }
        if (!cause.reached.IsEmpty()) {
            same = ir.LogicalOr(same, ir.LogicalNot(IR::U1{cause.reached}));
        }
        alike = ir.LogicalAnd(alike, same);
    }
    const IR::U1 skips = WantsMoreThanThePool(ir, c, alike, rest);
    const IR::U32 doubled{ir.IAdd(ir.ShiftLeftLogical(reach, ir.Imm32(1u)), ir.Imm32(1u))};
    const IR::Value reach_next = ir.Select(skips, doubled, ir.ShiftRightLogical(reach, ir.Imm32(1u)));
    for (size_t k = 0; k < c.counter->NumArgs(); ++k) {
        const bool from_body = c.counter->Arg(k) == IR::Value{c.increment};
        kept->AddPhiOperand(c.counter->PhiBlock(k), from_body ? reach_next : IR::Value{0u});
    }
    return IR::U32{ir.Select(skips, ir.IAdd(far, ir.Imm32(1u)), next)};
}

// Without a rule that tells which later iterations append: a lane that still wants more than the pool gives up after
// as many iterations in a row without an append as the pool has slots.
IR::U1 FindsNothing(IR::IREmitter& ir, const Candidate& c, const IR::U1& appended) {
    IR::Block* header = c.counter->GetParent();
    IR::Inst* kept = &*header->PrependNewInst(header->begin(), IR::Opcode::Phi);
    kept->SetFlags(IR::Type::U32);
    const IR::U32 missed{ir.IAdd(IR::U32{IR::Value{kept}}, ir.Imm32(1u))};
    const IR::U32 misses{ir.Select(appended, ir.Imm32(0u), missed)};
    for (size_t k = 0; k < c.counter->NumArgs(); ++k) {
        const bool from_body = c.counter->Arg(k) == IR::Value{c.increment};
        kept->AddPhiOperand(c.counter->PhiBlock(k), from_body ? IR::Value{misses} : IR::Value{0u});
    }
    return ir.IGreaterThanEqual(misses, ir.Imm32(c.budget), false);
}

void EndConditionalAppends(const Candidate& c) {
    const IR::Value index =
        AfterConditions(c, IR::Type::U32, IR::Value{c.appends.front()}, IR::Value{0u});
    const IR::Value appended = AfterConditions(c, IR::Type::U1, IR::Value{true}, IR::Value{false});

    IR::Block* block = c.last ? c.last->GetParent() : c.conditions.back().merge;
    auto at = c.last ? std::next(IR::Block::InstructionList::s_iterator_to(*c.last))
                     : block->begin();
    while (at != block->end() && at->GetOpcode() == IR::Opcode::Phi) {
        ++at;
    }
    IR::IREmitter ir{*block, at};
    const IR::U32 next{IR::Value{c.increment}};
    const IR::U1 spent = ir.IGreaterThanEqual(IR::U32{index}, ir.Imm32(c.budget), false);
    IR::U1 idle = spent;
    for (const Requirement& requirement : c.requirements) {
        idle = ir.LogicalOr(idle, ir.LogicalNot(CanHold(ir, requirement)));
    }
    if (c.state) {
        idle = ir.LogicalOr(idle, StateRepeats(ir, c, IR::U1{appended}, next));
    } else {
        idle = ir.LogicalOr(idle, FindsNothing(ir, c, IR::U1{appended}));
    }
    const IR::U32 rest = ir.ISub(IR::U32{c.bound}, next);
    const IR::U1 ends = WantsMoreThanThePool(ir, c, idle, rest);
    const IR::U32 ahead = c.causes.empty() ? next : SkipAlike(c, block, at, IR::U1{appended}, next);
    const IR::Value resumed = ir.Select(ends, IR::U32{c.bound}, ahead);
    for (size_t k = 0; k < c.counter->NumArgs(); ++k) {
        if (c.counter->Arg(k) == IR::Value{c.increment}) {
            c.counter->SetArg(k, resumed);
        }
    }
}

// Ends the lane once no pool can take anything more from it, or once its index stands still: with the same index the
// loop would never end.
void EndWide(WideLoop& w) {
    Candidate& c = w.range;
    IR::Block* header = c.counter->GetParent();
    IR::Block* latch = c.counter->PhiBlock(w.from_body);
    const IR::U32 bound{c.bound};
    const IR::U32 next{c.counter->Arg(w.from_body)};
    IR::Value resumed = next;
    IR::IREmitter ir{*latch};
    if (w.may_stand_still) {
        resumed = ir.Select(ir.IEqual(next, IR::U32{IR::Value{c.counter}}), bound, next);
    }
    if (!w.pools.empty()) {
        IR::U1 all_closed = ir.Imm1(true);
        IR::U1 took_slot = ir.Imm1(false);
        c.budget = 0;
        for (const Candidate& pool : w.pools) {
            const IR::U32 slot{AfterConditions(pool, IR::Type::U32, IR::Value{pool.appends.front()}, IR::Value{0u})};
            const IR::U1 past = ir.IGreaterThanEqual(slot, ir.Imm32(pool.budget), false);
            if (c.state) {
                const IR::U1 appended{AfterConditions(pool, IR::Type::U1, IR::Value{true}, IR::Value{false})};
                took_slot = ir.LogicalOr(took_slot, ir.LogicalAnd(appended, ir.LogicalNot(past)));
            }
            IR::U1 closed = past;
            if (w.pools.size() > 1 && !pool.conditions.empty()) {
                IR::Inst* before = &*header->PrependNewInst(header->begin(), IR::Opcode::Phi);
                before->SetFlags(IR::Type::U1);
                closed = ir.LogicalOr(IR::U1{IR::Value{before}}, past);
                for (size_t k = 0; k < c.counter->NumArgs(); ++k) {
                    before->AddPhiOperand(c.counter->PhiBlock(k), k == w.from_body ? closed : IR::Value{false});
                }
            }
            for (const Requirement& requirement : pool.requirements) {
                closed = ir.LogicalOr(closed, ir.LogicalNot(CanHold(ir, requirement)));
            }
            all_closed = ir.LogicalAnd(all_closed, closed);
            c.budget += pool.budget;
        }
        if (c.state) {
            all_closed = ir.LogicalOr(all_closed, StateRepeats(ir, c, took_slot, next));
        }
        const IR::U1 ends = WantsMoreThanThePool(ir, c, all_closed, ir.ISub(bound, next));
        resumed = ir.Select(ends, bound, IR::U32{resumed});
    }
    c.counter->SetArg(w.from_body, resumed);
}

void Bound(const Candidate& c) {
    IR::Block* header = c.counter->GetParent();
    IR::Inst* step = &*header->PrependNewInst(header->begin(), IR::Opcode::Phi);
    step->SetFlags(IR::Type::U32);

    for (IR::Inst* append : c.appends) {
        append->SetArg(2, IR::Value{step});
    }
    c.increment->SetArg(1, IR::Value{step});

    auto after = IR::Block::InstructionList::s_iterator_to(*c.last);
    IR::IREmitter ir{*c.last->GetParent(), ++after};
    const IR::U32 next{IR::Value{c.increment}};
    const IR::U1 spent = ir.IGreaterThanEqual(IR::U32{IR::Value{c.appends.back()}}, ir.Imm32(c.budget), false);
    const IR::U32 rest = ir.ISub(IR::U32{c.bound}, next);
    const IR::U1 ends = c.keeps_random_state ? WantsMoreThanThePool(ir, c, spent, rest) : spent;
    const IR::Value step_next = ir.Select(ends, rest, ir.Imm32(1u));

    for (size_t k = 0; k < c.counter->NumArgs(); ++k) {
        const bool from_body = c.counter->Arg(k) == IR::Value{c.increment};
        step->AddPhiOperand(c.counter->PhiBlock(k), from_body ? step_next : IR::Value{1u});
    }
}

} // namespace

std::string SpawnLoopBoundNotice(u64 pgm_hash, u32 loops) {
    return fmt::format("Particle spawn loop bounded: cs {:#010x}, {} loop(s)", pgm_hash, loops);
}

u32 SpawnLoopBoundRevision(const Info& info) {
    const bool uses_gds = std::ranges::any_of(info.buffers, [](const BufferResource& buffer) {
        return buffer.buffer_type == BufferType::GdsBuffer;
    });
    return info.hw_stage == HwStage::Compute && uses_gds ? SpawnLoopShaderRevision : 0u;
}

u32 BoundSpawnAppendLoops(IR::Program& program) {
    if (program.info.hw_stage != HwStage::Compute || SpawnLoopBoundRevision(program.info) == 0 ||
        !GdsCountersOnlyGrow(program)) {
        return 0;
    }
    std::vector<Candidate> candidates;
    std::vector<WideLoop> wide;
    for (size_t n = 0; n < program.syntax_list.size(); ++n) {
        if (program.syntax_list[n].type != Node::Type::Repeat) {
            continue;
        }
        const auto loop = LoopEndingAt(program, n);
        const auto range = loop ? RangeOf(program, *loop) : std::nullopt;
        if (!range) {
            continue;
        }
        const Body body = BodyOf(program.syntax_list, *loop);
        if (auto c = Match(program, *loop, *range, body)) {
            candidates.push_back(std::move(*c));
        } else if (auto w = MatchWide(program, *loop, *range, body)) {
            wide.push_back(std::move(*w));
        }
    }
    for (const auto& c : candidates) {
        if (c.conditions.empty()) {
            Bound(c);
        } else {
            EndConditionalAppends(c);
        }
    }
    for (WideLoop& w : wide) {
        EndWide(w);
    }
    return u32(candidates.size() + wide.size());
}

u32 OrderWaveAppends(IR::Program& program, const RuntimeInfo& runtime_info, const Profile& profile) {
    if (SpawnLoopBoundRevision(program.info) == 0 || profile.subgroup_size >= 64) {
        return 0;
    }
    const auto [size_x, size_y, size_z] = runtime_info.hw.cs.workgroup_size;
    const u32 num_threads = size_x * size_y * size_z;
    if (num_threads < 2 || num_threads > 64) {
        return 0;
    }
    u32 placed = 0;
    u32 conditions = 0;
    u32 loops = 0;
    IR::Block* shared_block = nullptr;  // the last block every lane runs once
    std::vector<IR::Value> appended;    // counters every lane appended to since the last barrier
    for (const Node& node : program.syntax_list) {
        switch (node.type) {
        case Node::Type::If:
            ++conditions;
            break;
        case Node::Type::EndIf:
            --conditions;
            break;
        case Node::Type::Loop:
            ++loops;
            appended.clear();
            break;
        case Node::Type::Repeat:
            --loops;
            break;
        case Node::Type::Return:
        case Node::Type::Unreachable:
            if (conditions != 0 || loops != 0) {
                return placed;
            }
            break;
        case Node::Type::Block:
            if (loops != 0) {
                break;
            }
            for (IR::Inst& inst : *node.data.block) {
                if (conditions == 0 && inst.GetOpcode() == IR::Opcode::Barrier) {
                    appended.clear();
                } else if (conditions == 0 && IsGdsAppend(program, inst)) {
                    appended.push_back(inst.Arg(1));
                } else if (conditions != 0 && IsGdsAppend(program, inst) &&
                           std::ranges::any_of(appended, [&](const IR::Value& counter) {
                               return SameAddress(counter, inst.Arg(1));
                           })) {
                    IR::IREmitter ir{*shared_block};
                    // The barrier itself only orders shared memory; GDS is a storage buffer.
                    ir.WorkgroupMemoryBarrier();
                    ir.Barrier();
                    ir.WorkgroupMemoryBarrier();
                    appended.clear();
                    ++placed;
                }
            }
            if (conditions == 0) {
                shared_block = node.data.block;
            }
            break;
        default:
            break;
        }
    }
    return placed;
}

} // namespace Shader::Optimization
