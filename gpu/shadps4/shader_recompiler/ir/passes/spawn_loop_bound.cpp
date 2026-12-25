// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <optional>
#include <string_view>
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

// What the append asks of a value no iteration changes. Draws are fractions in [0, top].
struct Requirement {
    enum class Kind { True, BelowTop, AboveZero };
    Kind kind{};
    IR::Value value;
    f32 top{};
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

enum class Visit { Refuse, Stop, Follow };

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

void FindRequirements(Candidate& c, const Loop& loop) {
    using Kind = Requirement::Kind;
    std::vector<IR::Value> pending;
    for (const Condition& condition : c.conditions) {
        pending.push_back(condition.cond);
    }
    while (!pending.empty()) {
        const IR::Value value = pending.back();
        pending.pop_back();
        const IR::Inst* inst = InstOf(value);
        if (!inst) {
            continue;
        }
        if (IsFixed(value, loop)) {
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
        if (IsFixed(greater, loop) && IsFixed(lesser, loop)) {
            if (inst->GetParent() == c.conditions.back().before) {
                c.requirements.push_back({Kind::True, value});
            }
        } else if (const auto top = LargestDraw(greater); top && InstOf(lesser) && IsFixed(lesser, loop)) {
            c.requirements.push_back({Kind::BelowTop, lesser, *top});
        } else if (LargestDraw(lesser) && InstOf(greater) && IsFixed(greater, loop)) {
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

// Matches: header Phi i; break unless (... && i < bound); GDS appends to one counter per iteration,
// or one append under a condition; every other side effect guarded by `idx < budget`; i += 1;
// nothing but the lane's random state leaves the loop.
std::optional<Candidate> Match(const IR::Program& program, const Loop& loop) {
    const auto& list = program.syntax_list;
    const auto in_loop = [&](const IR::Inst* inst) {
        return loop.blocks.contains(inst->GetParent());
    };

    Candidate c{};
    for (IR::Inst& phi : *loop.header) {
        if (phi.GetOpcode() != IR::Opcode::Phi || phi.NumArgs() != 2) {
            continue;
        }
        for (size_t k = 0; k < 2; ++k) {
            IR::Inst* inc = InstOf(phi.Arg(k));
            const IR::Inst* init = InstOf(phi.Arg(1 - k));
            if (inc && inc->GetOpcode() == IR::Opcode::IAdd32 && inc->Arg(0) == IR::Value{&phi} &&
                IsImm32(inc->Arg(1), 1) && in_loop(inc) && (!init || !in_loop(init))) {
                c.counter = &phi;
                c.increment = inc;
            }
        }
    }
    if (!c.counter) {
        return std::nullopt;
    }

    // The first control node of the body must be the range check.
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
    const IR::Inst* cond = InstOf(list[first_break].data.break_node.cond);
    if (!cond || cond->GetOpcode() != IR::Opcode::ConditionRef) {
        return std::nullopt;
    }
    const IR::Inst* negated = InstOf(cond->Arg(0));
    if (!negated || negated->GetOpcode() != IR::Opcode::LogicalNot) {
        return std::nullopt;
    }
    IR::Inst* range = InstOf(negated->Arg(0));
    c.range_check = range;
    if (range && range->GetOpcode() == IR::Opcode::LogicalAnd) {
        range = InstOf(range->Arg(1));
    }
    if (!range || range->GetOpcode() != IR::Opcode::SLessThan32 ||
        range->Arg(0) != IR::Value{c.counter}) {
        return std::nullopt;
    }
    c.bound = range->Arg(1);
    if (const IR::Inst* bound = InstOf(c.bound); bound && in_loop(bound)) {
        return std::nullopt;
    }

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

    // Every other side effect must sit under the budget test, so skipped iterations do nothing.
    guards.clear();
    for (size_t n = loop.begin + 1; n < loop.end; ++n) {
        const auto& node = list[n];
        if (node.type == Node::Type::If) {
            guards.push_back(node.data.if_node.cond);
        } else if (node.type == Node::Type::EndIf) {
            guards.pop_back();
        } else if (node.type == Node::Type::Block) {
            const bool guarded = std::ranges::any_of(guards, [&](const IR::Value& g) {
                return std::ranges::any_of(c.budget_tests,
                                           [&](IR::Inst* test) { return Requires(g, test); });
            });
            for (IR::Inst& inst : *node.data.block) {
                if (std::ranges::find(c.appends, &inst) != c.appends.end() ||
                    inst.GetOpcode() == IR::Opcode::ConditionRef ||
                    !inst.MayHaveSideEffects()) {
                    continue;
                }
                if (!guarded) {
                    return std::nullopt;
                }
            }
        }
    }

    // Skipped iterations must not feed anything after the loop but the lane's next random draws.
    for (const IR::Block* block : loop.blocks) {
        for (const IR::Inst& inst : *block) {
            for (const auto& use : inst.Uses()) {
                if (in_loop(use.user)) {
                    continue;
                }
                if (!IsRandomState(&inst, loop)) {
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
        FindRequirements(c, loop);
        FindDecidingState(c, loop);
    }
    return c;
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

void EndConditionalAppends(const Candidate& c) {
    const IR::Value index =
        AfterConditions(c, IR::Type::U32, IR::Value{c.appends.front()}, IR::Value{0u});
    const IR::Value appended =
        c.state ? AfterConditions(c, IR::Type::U1, IR::Value{true}, IR::Value{false}) : IR::Value{};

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
    }
    const IR::U32 rest = ir.ISub(IR::U32{c.bound}, next);
    const IR::U1 ends = WantsMoreThanThePool(ir, c, idle, rest);
    const IR::Value resumed = ir.Select(ends, IR::U32{c.bound}, next);
    for (size_t k = 0; k < c.counter->NumArgs(); ++k) {
        if (c.counter->Arg(k) == IR::Value{c.increment}) {
            c.counter->SetArg(k, resumed);
        }
    }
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
    for (size_t n = 0; n < program.syntax_list.size(); ++n) {
        if (program.syntax_list[n].type != Node::Type::Repeat) {
            continue;
        }
        if (const auto loop = LoopEndingAt(program, n)) {
            if (auto c = Match(program, *loop)) {
                candidates.push_back(*c);
            }
        }
    }
    for (const auto& c : candidates) {
        if (c.conditions.empty()) {
            Bound(c);
        } else {
            EndConditionalAppends(c);
        }
    }
    return u32(candidates.size());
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
