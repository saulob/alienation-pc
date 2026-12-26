// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <bit>
#include <compare>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/passes/mask_observers.h"
#include "shader_recompiler/ir/program.h"

namespace Shader::Optimization {
namespace {

constexpr size_t MaxPaths = 16384;
constexpr size_t MaxMasks = 64;
constexpr u32 NoBlock = ~0u;

bool IsSelect(IR::Opcode op) {
    return op == IR::Opcode::SelectU1 || op == IR::Opcode::SelectU32 || op == IR::Opcode::SelectF32 ||
           op == IR::Opcode::SelectU64;
}

bool IsBitCast32(IR::Opcode op) {
    return op == IR::Opcode::BitCastU32F32 || op == IR::Opcode::BitCastF32U32;
}

std::optional<bool> Compare(IR::Opcode op, u32 a, u32 b) {
    switch (op) {
    case IR::Opcode::IEqual32:
        return a == b;
    case IR::Opcode::INotEqual32:
        return a != b;
    case IR::Opcode::ULessThan32:
        return a < b;
    case IR::Opcode::ULessThanEqual32:
        return a <= b;
    case IR::Opcode::UGreaterThan32:
        return a > b;
    case IR::Opcode::UGreaterThanEqual32:
        return a >= b;
    case IR::Opcode::SLessThan32:
        return s32(a) < s32(b);
    case IR::Opcode::SLessThanEqual32:
        return s32(a) <= s32(b);
    case IR::Opcode::SGreaterThan32:
        return s32(a) > s32(b);
    case IR::Opcode::SGreaterThanEqual32:
        return s32(a) >= s32(b);
    default:
        return std::nullopt;
    }
}

bool IsCompare(IR::Opcode op) {
    return Compare(op, 0, 0).has_value();
}

// What the walk can evaluate for a branch without knowing memory.
bool IsFollowed(IR::Opcode op) {
    return op == IR::Opcode::ConditionRef || op == IR::Opcode::LogicalNot || op == IR::Opcode::LogicalAnd ||
           op == IR::Opcode::LogicalOr || IsSelect(op) || IsBitCast32(op) || IsCompare(op);
}

// An operation whose operands leave the lane's own registers: memory, a side effect or another lane.
bool Observes(const IR::Inst& inst) {
    switch (inst.GetOpcode()) {
    case IR::Opcode::ConditionRef:
        return false;
    case IR::Opcode::Ballot:
    case IR::Opcode::GroupAny:
    case IR::Opcode::QuadBroadcast:
    case IR::Opcode::Shuffle:
    case IR::Opcode::ShuffleXor:
    case IR::Opcode::ReadFirstLane:
    case IR::Opcode::ReadLane:
    case IR::Opcode::WriteLane:
    case IR::Opcode::DataAppend:
    case IR::Opcode::DataConsume:
        return true;
    default:
        break;
    }
    const std::string_view name = IR::NameOf(inst.GetOpcode());
    return inst.MayHaveSideEffects() || name.starts_with("Load") || name.starts_with("ReadConst") ||
           name.starts_with("Image") || name.starts_with("Set");
}

// Walks every path one lane can take through the structured program. Of a path it keeps what the branches taken say
// about later conditions, and which phis hold a value computed from a mask.
class LaneWalk {
public:
    LaneWalk(const IR::Program& program_, std::span<IR::Inst* const> masks) : program{program_} {
        for (size_t i = 0; i < masks.size(); ++i) {
            mask_bits.emplace(masks[i], u64{1} << i);
        }
        all = masks.size() == MaxMasks ? ~u64{0} : (u64{1} << masks.size()) - 1;
    }

    u64 Run() {
        if (!Prepare()) {
            return all;
        }
        std::set<Path> seen;
        std::vector<Path> work{Path{}};
        while (!work.empty() && observed != all) {
            const Path path = std::move(work.back());
            work.pop_back();
            if (path.node >= program.syntax_list.size() || !seen.insert(path).second) {
                continue;
            }
            if (seen.size() > MaxPaths || !Follow(path, work)) {
                return all;
            }
        }
        return observed;
    }

private:
    using Node = IR::AbstractSyntaxNode;

    struct Known {
        enum class Kind : u32 { Nothing, Bool, Word, SameAs };
        Kind kind{};
        u32 value{};

        explicit operator bool() const {
            return kind == Kind::Bool || kind == Kind::Word;
        }
        auto operator<=>(const Known&) const = default;
    };
    struct Fact {
        Known is{};
        u64 marks{};
        auto operator<=>(const Fact&) const = default;
    };
    struct Path {
        size_t node{};
        u32 from{NoBlock};
        std::vector<std::pair<u32, Fact>> facts{};
        auto operator<=>(const Path&) const = default;
    };
    // An instruction's last reader in program order, or the end of the outermost loop around it.
    struct Reach {
        size_t marks{};
        size_t decides{};
    };

    using Reader = std::pair<size_t, const IR::Inst*>;

    static Known Bool(bool value) {
        return {Known::Kind::Bool, value};
    }

    const IR::Inst* InstOf(const IR::Value& value) const {
        return value.IsImmediate() ? nullptr : value.Inst();
    }

    bool Prepare() {
        const auto& list = program.syntax_list;
        for (size_t i = 0; i < list.size(); ++i) {
            if (list[i].type != Node::Type::Block) {
                continue;
            }
            node_of.emplace(list[i].data.block, i);
            for (const IR::Inst& inst : *list[i].data.block) {
                ids.emplace(&inst, u32(insts.size()));
                insts.push_back(&inst);
            }
        }
        memo.resize(insts.size());
        reach.resize(insts.size());
        loop_end.resize(list.size());
        for (size_t i = 0; i < list.size(); ++i) {
            loop_end[i] = i;
        }
        std::vector<size_t> open;
        for (size_t i = 0; i < list.size(); ++i) {
            if (list[i].type == Node::Type::Loop) {
                open.push_back(i);
            } else if (list[i].type == Node::Type::Repeat) {
                const auto header = node_of.find(list[i].data.repeat.loop_header);
                if (open.empty() || header == node_of.end()) {
                    return false;
                }
                const size_t begin = std::min(open.back(), header->second);
                open.pop_back();
                std::fill(loop_end.begin() + begin, loop_end.begin() + i + 1, i);
                looped.emplace_back(begin, i);
            }
        }
        std::vector<Reader> readers;
        std::vector<Reader> deciders;
        for (size_t i = 0; i < list.size(); ++i) {
            if (list[i].type == Node::Type::Block) {
                for (const IR::Inst& inst : *list[i].data.block) {
                    if (mask_bits.contains(&inst)) {
                        marked_until = std::max(marked_until, loop_end[i]);
                    }
                    for (size_t arg = 0; arg < inst.NumArgs(); ++arg) {
                        readers.emplace_back(loop_end[i], InstOf(inst.Arg(arg)));
                    }
                    if (IsSelect(inst.GetOpcode())) {
                        deciders.emplace_back(loop_end[i], InstOf(inst.Arg(0)));
                    }
                }
            } else if (const auto condition = ConditionOf(list[i])) {
                readers.emplace_back(loop_end[i], InstOf(*condition));
                deciders.emplace_back(loop_end[i], InstOf(*condition));
            }
        }
        if (!open.empty() || !NoteReaders(std::move(readers))) {
            return false;
        }
        NoteDeciders(std::move(deciders));
        return true;
    }

    static std::optional<IR::Value> ConditionOf(const Node& node) {
        switch (node.type) {
        case Node::Type::If:
            return IR::Value{node.data.if_node.cond};
        case Node::Type::Repeat:
            return IR::Value{node.data.repeat.cond};
        case Node::Type::Break:
            return IR::Value{node.data.break_node.cond};
        default:
            return std::nullopt;
        }
    }

    // A value is read where an operand of the reader leads back to it. Phis copy theirs, so a mask is read directly
    // only up to the first phi. The last reader comes first, so the first visit of a value has its reach.
    bool NoteReaders(std::vector<Reader> readers) {
        std::ranges::stable_sort(readers, std::ranges::greater{}, &Reader::first);
        std::unordered_set<const IR::Inst*> direct_seen;
        std::unordered_set<const IR::Inst*> copied_seen;
        std::vector<std::pair<const IR::Inst*, bool>> stack;
        for (const auto& [until, value] : readers) {
            stack.emplace_back(value, true);
            while (!stack.empty()) {
                const auto [inst, direct] = stack.back();
                stack.pop_back();
                if (!inst || !(direct ? direct_seen : copied_seen).insert(inst).second) {
                    continue;
                }
                const auto id = ids.find(inst);
                if (id == ids.end()) {
                    return false;
                }
                if (direct && mask_bits.contains(inst)) {
                    marked_until = std::max(marked_until, until);
                }
                reach[id->second].marks = std::max(reach[id->second].marks, until);
                const bool phi = inst->GetOpcode() == IR::Opcode::Phi;
                for (size_t arg = 0; arg < inst->NumArgs(); ++arg) {
                    stack.emplace_back(InstOf(inst->Arg(arg)), direct && !phi);
                }
            }
        }
        return true;
    }

    void NoteDeciders(std::vector<Reader> deciders) {
        std::ranges::stable_sort(deciders, std::ranges::greater{}, &Reader::first);
        std::unordered_set<const IR::Inst*> seen;
        std::vector<const IR::Inst*> stack;
        for (const auto& [until, value] : deciders) {
            stack.push_back(value);
            while (!stack.empty()) {
                const IR::Inst* inst = stack.back();
                stack.pop_back();
                if (!inst || !seen.insert(inst).second) {
                    continue;
                }
                reach[ids.at(inst)].decides = until;
                if (inst->GetOpcode() == IR::Opcode::Phi || IsFollowed(inst->GetOpcode())) {
                    for (size_t arg = 0; arg < inst->NumArgs(); ++arg) {
                        stack.push_back(InstOf(inst->Arg(arg)));
                    }
                }
            }
        }
    }

    void Set(u32 id, const Fact& fact) {
        facts[id] = fact;
        ++epoch;
    }

    Known Evaluate(const IR::Value& value) {
        if (value.IsImmediate()) {
            switch (value.Type()) {
            case IR::Type::U1:
                return Bool(value.U1());
            case IR::Type::U32:
                return {Known::Kind::Word, value.U32()};
            case IR::Type::F32:
                return {Known::Kind::Word, std::bit_cast<u32>(value.F32())};
            default:
                return {};
            }
        }
        const u32 id = ids.at(value.Inst());
        Memo& entry = memo[id];
        if (entry.known_epoch != epoch) {
            const Known known = EvaluateInst(id);
            memo[id].known = known;
            memo[id].known_epoch = epoch;
        }
        return memo[id].known;
    }

    Known EvaluateInst(u32 id) {
        const IR::Inst& inst = *insts[id];
        if (const auto fact = facts.find(id); fact != facts.end()) {
            if (fact->second.is) {
                return fact->second.is;
            }
            if (fact->second.is.kind == Known::Kind::SameAs) {
                return Evaluate(IR::Value{const_cast<IR::Inst*>(insts[fact->second.is.value])});
            }
        }
        const IR::Opcode op = inst.GetOpcode();
        switch (op) {
        case IR::Opcode::ConditionRef:
        case IR::Opcode::BitCastU32F32:
        case IR::Opcode::BitCastF32U32:
            return Evaluate(inst.Arg(0));
        case IR::Opcode::LogicalNot: {
            const Known known = Evaluate(inst.Arg(0));
            return known ? Bool(!known.value) : Known{};
        }
        case IR::Opcode::LogicalAnd:
        case IR::Opcode::LogicalOr: {
            const Known decisive = Bool(op == IR::Opcode::LogicalOr);
            const Known a = Evaluate(inst.Arg(0));
            const Known b = Evaluate(inst.Arg(1));
            if (a == decisive || b == decisive) {
                return decisive;
            }
            return a && b ? Bool(!decisive.value) : Known{};
        }
        default:
            break;
        }
        if (IsSelect(op)) {
            if (const Known condition = Evaluate(inst.Arg(0))) {
                return Evaluate(inst.Arg(condition.value ? 1 : 2));
            }
            const Known a = Evaluate(inst.Arg(1));
            return a && a == Evaluate(inst.Arg(2)) ? a : Known{};
        }
        if (IsCompare(op)) {
            const Known a = Evaluate(inst.Arg(0));
            const Known b = Evaluate(inst.Arg(1));
            if (a && b) {
                return Bool(*Compare(op, a.value, b.value));
            }
            if (const auto choice = ChoiceOf(inst); choice && choice->if_true == choice->if_false) {
                return Bool(choice->if_true);
            }
        }
        return {};
    }

    // A comparison of a constant with one of two constants is decided by what chose between them.
    struct Choice {
        IR::Value condition;
        bool if_true;
        bool if_false;
    };

    std::optional<Choice> ChoiceOf(const IR::Inst& compare) {
        for (const size_t side : {size_t{0}, size_t{1}}) {
            const Known other = Evaluate(compare.Arg(1 - side));
            const IR::Inst* inst = InstOf(compare.Arg(side));
            while (inst) {
                if (IsBitCast32(inst->GetOpcode())) {
                    inst = InstOf(inst->Arg(0));
                    continue;
                }
                const auto fact = facts.find(ids.at(inst));
                if (inst->GetOpcode() != IR::Opcode::Phi || fact == facts.end() ||
                    fact->second.is.kind != Known::Kind::SameAs) {
                    break;
                }
                inst = insts[fact->second.is.value];
            }
            if (!inst || !IsSelect(inst->GetOpcode()) || !other) {
                continue;
            }
            const Known a = Evaluate(inst->Arg(1));
            const Known b = Evaluate(inst->Arg(2));
            if (!a || !b) {
                continue;
            }
            const auto test = [&](u32 value) {
                return side == 0 ? *Compare(compare.GetOpcode(), value, other.value)
                                 : *Compare(compare.GetOpcode(), other.value, value);
            };
            return Choice{inst->Arg(0), test(a.value), test(b.value)};
        }
        return std::nullopt;
    }

    void Assume(const IR::Value& value, bool holds) {
        if (value.IsImmediate() || Evaluate(value)) {
            return;
        }
        const IR::Inst& inst = *value.Inst();
        const u32 id = ids.at(&inst);
        const auto fact = facts.find(id);
        if (fact != facts.end() && fact->second.is.kind == Known::Kind::SameAs) {
            Assume(IR::Value{const_cast<IR::Inst*>(insts[fact->second.is.value])}, holds);
            return;
        }
        switch (const IR::Opcode op = inst.GetOpcode()) {
        case IR::Opcode::ConditionRef:
            Assume(inst.Arg(0), holds);
            break;
        case IR::Opcode::LogicalNot:
            Assume(inst.Arg(0), !holds);
            break;
        case IR::Opcode::LogicalAnd:
        case IR::Opcode::LogicalOr: {
            const bool decisive = op == IR::Opcode::LogicalOr;
            if (holds != decisive) {
                Assume(inst.Arg(0), holds);
                Assume(inst.Arg(1), holds);
            } else if (Evaluate(inst.Arg(0)) == Bool(!decisive)) {
                Assume(inst.Arg(1), holds);
            } else if (Evaluate(inst.Arg(1)) == Bool(!decisive)) {
                Assume(inst.Arg(0), holds);
            }
            break;
        }
        default:
            if (IsCompare(op)) {
                if (const auto choice = ChoiceOf(inst); choice && choice->if_true != choice->if_false) {
                    Assume(choice->condition, holds == choice->if_true);
                }
            }
            break;
        }
        const auto kept = facts.find(id);
        Set(id, Fact{Bool(holds), kept == facts.end() ? 0 : kept->second.marks});
    }

    // The masks a value was computed from on this path.
    u64 Marks(const IR::Value& value) {
        const IR::Inst* inst = InstOf(value);
        if (!inst) {
            return 0;
        }
        if (const auto mask = mask_bits.find(inst); mask != mask_bits.end()) {
            return mask->second;
        }
        const u32 id = ids.at(inst);
        if (inst->GetOpcode() == IR::Opcode::Phi) {
            const auto fact = facts.find(id);
            return fact == facts.end() ? 0 : fact->second.marks;
        }
        if (memo[id].marks_epoch == epoch) {
            return memo[id].marks;
        }
        u64 marks = 0;
        const Known condition = IsSelect(inst->GetOpcode()) ? Evaluate(inst->Arg(0)) : Known{};
        for (size_t arg = 0; arg < inst->NumArgs(); ++arg) {
            if (condition && arg == (condition.value ? 2u : 1u)) {
                continue;
            }
            marks |= Marks(inst->Arg(arg));
        }
        memo[id].marks = marks;
        memo[id].marks_epoch = epoch;
        return marks;
    }

    bool ReadsBlock(u32 id, const IR::Block* block) const {
        std::unordered_set<const IR::Inst*> seen;
        std::vector<const IR::Inst*> stack{insts[id]};
        while (!stack.empty()) {
            const IR::Inst* inst = stack.back();
            stack.pop_back();
            if (!inst || !seen.insert(inst).second) {
                continue;
            }
            if (inst->GetParent() == block) {
                return true;
            }
            if (inst->GetOpcode() == IR::Opcode::Phi) {
                continue;
            }
            for (size_t arg = 0; arg < inst->NumArgs(); ++arg) {
                stack.push_back(InstOf(inst->Arg(arg)));
            }
        }
        return false;
    }

    Known KnownOfPhi(const IR::Value& value) {
        if (const Known known = Evaluate(value)) {
            return known;
        }
        const IR::Inst* inst = InstOf(value);
        while (inst && inst->GetOpcode() == IR::Opcode::Phi) {
            const auto fact = facts.find(ids.at(inst));
            if (fact == facts.end() || fact->second.is.kind != Known::Kind::SameAs) {
                return {};
            }
            inst = insts[fact->second.is.value];
        }
        if (inst && (inst->Type() == IR::Type::U1 || IsFollowed(inst->GetOpcode()))) {
            return {Known::Kind::SameAs, ids.at(inst)};
        }
        return {};
    }

    bool EnterBlock(size_t node, u32 from) {
        const IR::Block* block = program.syntax_list[node].data.block;
        std::vector<std::pair<u32, Fact>> phis;
        for (const IR::Inst& inst : *block) {
            if (inst.GetOpcode() != IR::Opcode::Phi) {
                continue;
            }
            size_t arg = 0;
            while (arg < inst.NumArgs() &&
                   (from == NoBlock || inst.PhiBlock(arg) != program.syntax_list[from].data.block)) {
                ++arg;
            }
            if (arg == inst.NumArgs()) {
                return false;
            }
            phis.emplace_back(ids.at(&inst), Fact{KnownOfPhi(inst.Arg(arg)), Marks(inst.Arg(arg))});
        }
        // In a loop the block gives its values anew: nothing known of the last ones holds.
        if (std::ranges::any_of(looped, [&](const auto& loop) {
                return node >= loop.first && node <= loop.second;
            })) {
            const auto forget = [&](Fact& fact) {
                if (fact.is.kind == Known::Kind::SameAs && ReadsBlock(fact.is.value, block)) {
                    fact.is = {};
                }
            };
            for (auto it = facts.begin(); it != facts.end();) {
                if (insts[it->first]->GetParent() == block) {
                    it = facts.erase(it);
                    continue;
                }
                forget(it->second);
                ++it;
            }
            for (auto& phi : phis) {
                forget(phi.second);
            }
        }
        for (const auto& [id, fact] : phis) {
            facts[id] = fact;
        }
        ++epoch;
        for (const IR::Inst& inst : *block) {
            if (inst.GetOpcode() == IR::Opcode::Phi || !Observes(inst)) {
                continue;
            }
            for (size_t arg = 0; arg < inst.NumArgs(); ++arg) {
                observed |= Marks(inst.Arg(arg));
            }
        }
        return true;
    }

    // Keeps only what a node from `node` on can still use, so that paths that agree on it are walked once.
    void Leave(size_t node, u32 from, std::vector<Path>& work) {
        Path path{.node = node, .from = from};
        u64 marks = 0;
        for (const auto& [id, fact] : facts) {
            Fact kept;
            if (reach[id].decides >= node) {
                kept.is = fact.is;
            }
            if (reach[id].marks >= node) {
                kept.marks = fact.marks;
            }
            if (kept != Fact{}) {
                marks |= kept.marks;
                path.facts.emplace_back(id, kept);
            }
        }
        if (marks != 0 || marked_until >= node) {
            work.push_back(std::move(path));
        }
    }

    // Until the next branch or merge.
    bool Follow(const Path& path, std::vector<Path>& work) {
        facts = std::map<u32, Fact>(path.facts.begin(), path.facts.end());
        ++epoch;
        const auto& list = program.syntax_list;
        u32 from = path.from;
        for (size_t node = path.node; node < list.size(); ++node) {
            size_t taken{};
            switch (list[node].type) {
            case Node::Type::Block:
                if (!EnterBlock(node, from)) {
                    return false;
                }
                from = u32(node);
                continue;
            case Node::Type::Loop:
                continue;
            case Node::Type::EndIf:
                Leave(node + 1, from, work);
                return true;
            case Node::Type::Return:
            case Node::Type::Unreachable:
                return true;
            case Node::Type::If:
                if (!node_of.contains(list[node].data.if_node.merge)) {
                    return false;
                }
                taken = node + 1;
                break;
            case Node::Type::Repeat:
                taken = node_of.at(list[node].data.repeat.loop_header);
                break;
            case Node::Type::Break:
                if (!node_of.contains(list[node].data.break_node.merge)) {
                    return false;
                }
                taken = node_of.at(list[node].data.break_node.merge);
                break;
            }
            const size_t passed =
                list[node].type == Node::Type::If ? node_of.at(list[node].data.if_node.merge) : node + 1;
            const IR::Value condition = *ConditionOf(list[node]);
            observed |= Marks(condition);
            const Known known = Evaluate(condition);
            const auto before = facts;
            for (const bool holds : {true, false}) {
                if (known && bool(known.value) != holds) {
                    continue;
                }
                facts = before;
                ++epoch;
                Assume(condition, holds);
                Leave(holds ? taken : passed, from, work);
            }
            return true;
        }
        return true;
    }

    struct Memo {
        Known known{};
        u64 known_epoch{};
        u64 marks{};
        u64 marks_epoch{};
    };

    const IR::Program& program;
    std::unordered_map<const IR::Inst*, u64> mask_bits;
    std::unordered_map<const IR::Inst*, u32> ids;
    std::unordered_map<const IR::Block*, size_t> node_of;
    std::vector<const IR::Inst*> insts;
    std::vector<Reach> reach;
    std::vector<Memo> memo;
    std::vector<size_t> loop_end;
    std::vector<std::pair<size_t, size_t>> looped;
    std::map<u32, Fact> facts;
    size_t marked_until{};
    u64 epoch{1};
    u64 observed{};
    u64 all{};
};

} // namespace

std::vector<bool> FindObservedMasks(const IR::Program& program, std::span<IR::Inst* const> masks) {
    std::vector<bool> result(masks.size(), true);
    if (masks.empty() || masks.size() > MaxMasks) {
        return result;
    }
    const u64 observed = LaneWalk{program, masks}.Run();
    for (size_t i = 0; i < masks.size(); ++i) {
        result[i] = (observed >> i & 1) != 0;
    }
    return result;
}

} // namespace Shader::Optimization
