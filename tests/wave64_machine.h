// A compute workgroup run as subgroups run it: the lanes of one subgroup step together under an execution mask, the
// subgroups in any order between two barriers. With 64 lanes per subgroup it is the console's wave and needs no lowering,
// which makes it the reference for what the lowering emits. It reads the IR and knows nothing of the pass.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <compare>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "real_shader_harness.h"

namespace RealShader {

enum class Schedule { LowerFirst, UpperFirst, Interleaved, FirstDelayed, Random, RandomAhead };

inline constexpr Schedule Schedules[] = {Schedule::LowerFirst, Schedule::UpperFirst, Schedule::Interleaved,
                                         Schedule::FirstDelayed, Schedule::Random};

inline const char* NameOf(Schedule schedule) {
    switch (schedule) {
    case Schedule::LowerFirst:
        return "lower subgroups first";
    case Schedule::UpperFirst:
        return "upper subgroups first";
    case Schedule::Interleaved:
        return "subgroups in turn";
    case Schedule::FirstDelayed:
        return "the first subgroup last";
    case Schedule::Random:
        return "random subgroups";
    case Schedule::RandomAhead:
        return "random subgroups, each up to its barrier";
    }
    return "?";
}

struct Group {
    std::array<u32, 3> size{64, 1, 1};
    u32 subgroup{64};
    Schedule schedule{Schedule::LowerFirst};
    u64 seed{1};
    u32 shared_bytes{};   ///< what the pipeline declares; accesses past it are discarded
    bool fixed_slots{};   ///< every append returns the counter's start: no lane then depends on the order of the others
    std::function<u64(u32 lane, u64 mask)> ballot{}; ///< what a lane gets instead of `mask`
    std::function<bool(u32 lane, u32 compare, u32 nth)> compare{}; ///< decides the comparisons of memory
    u64 steps{1u << 24};

    u32 Threads() const {
        return size[0] * size[1] * size[2];
    }
};

enum class Access : u32 { Reads, Writes, Changes };

/// Two lanes at one shared word with no barrier between them. The schedule decides who comes first, so `one` is just
/// the lower of the two kinds.
struct Race {
    Access one{};
    Access other{};
    bool across_subgroups{};
    auto operator<=>(const Race&) const = default;
};

struct GroupRun {
    RunResult run;
    u32 barriers{};
    u64 ballots{}; ///< lanes that read a mask
    u32 compares{};
    std::map<Race, std::string> races{}; ///< each kind of race the group has, with the lanes of one of them
};

struct HeldConfig {
    RunConfig held;
};

class GroupMachine : private HeldConfig, private Interpreter {
public:
    GroupMachine(const IR::Program& program, RunConfig config, const Group& group)
        : HeldConfig{Sized(std::move(config), group)}, Interpreter{program, held}, group_{group} {
        const auto& list = program_.syntax_list;
        for (size_t n = 0; n < list.size(); ++n) {
            if (list[n].type != T::Block) {
                continue;
            }
            node_of_.emplace(list[n].data.block, n);
            for (const IR::Inst& inst : *list[n].data.block) {
                if (ComparesMemory(inst)) {
                    compares_.emplace(&inst, u32(compares_.size()));
                }
            }
        }
    }

    GroupRun Run() {
        GroupRun out;
        out.compares = u32(compares_.size());
        const u32 threads = group_.Threads();
        out.run.lanes.resize(threads);
        results_ = &out.run;
        serial_ = true;
        counter_ = config_.counter_start;
        counters_ = config_.counter_starts;
        rng_.seed(group_.seed);
        shared_.assign(group_.shared_bytes / 4, StaleWord);
        touched_.clear();
        ahead_.reset();
        lanes_ = std::vector<Lane>(threads);
        for (u32 lane = 0; lane < threads; ++lane) {
            lanes_[lane].state.lane = lane;
            lanes_[lane].state.summary = &out.run.lanes[lane];
            out.run.lanes[lane].ran = true;
        }
        subgroups_.clear();
        for (u32 first = 0; first < threads; first += group_.subgroup) {
            subgroups_.push_back({.first = first, .count = std::min(group_.subgroup, threads - first)});
        }
        u64 steps = 0;
        while (error_.empty()) {
            const auto next = Pick();
            if (!next) {
                if (!OpenBarrier(out)) {
                    break;
                }
                continue;
            }
            last_ = *next;
            if (++steps > group_.steps) {
                error_ = fmt::format("the group does not end within {} steps", group_.steps);
                break;
            }
            Advance(subgroups_[*next], out);
        }
        out.run.counter = counter_;
        out.run.counters = std::move(counters_);
        out.run.error = std::move(error_);
        out.run.atomics = atomics_;
        out.run.unset_reads = unset_reads_;
        out.run.stores = std::move(stores_);
        return out;
    }

private:
    using T = IR::AbstractSyntaxNode::Type;
    using Iterator = IR::Block::const_iterator;
    static constexpr u32 StaleWord = 0xCDCDCDCD;

    struct Lane {
        LaneState state{};
        size_t pc{};
        std::map<const IR::Inst*, u32> compared{};
    };
    struct Subgroup {
        u32 first{};
        u32 count{};
        std::vector<u32> active{};
        size_t pc{};
        const IR::Block* block{};
        Iterator at{};
        const IR::Inst* barrier{};
        bool done{};
    };

    static RunConfig Sized(RunConfig config, const Group& group) {
        config.lanes = group.Threads();
        config.subgroup_size = group.subgroup;
        return config;
    }

    static bool ComparesMemory(const IR::Inst& inst) {
        const std::string_view name = IR::NameOf(inst.GetOpcode());
        return name.starts_with("FPOrd") || name.starts_with("FPUnord") ||
               (inst.GetOpcode() == IR::Opcode::IEqual32 && !inst.Arg(0).IsImmediate() && !inst.Arg(1).IsImmediate());
    }

    std::optional<size_t> Pick() {
        std::vector<size_t> ready;
        for (size_t i = 0; i < subgroups_.size(); ++i) {
            if (!subgroups_[i].done && !subgroups_[i].barrier) {
                ready.push_back(i);
            }
        }
        if (ready.empty()) {
            return std::nullopt;
        }
        switch (group_.schedule) {
        case Schedule::LowerFirst:
            return ready.front();
        case Schedule::UpperFirst:
            return ready.back();
        case Schedule::Random:
            return ready[rng_() % ready.size()];
        case Schedule::RandomAhead:
            if (!ahead_ || !std::ranges::contains(ready, *ahead_)) {
                ahead_ = ready[rng_() % ready.size()];
            }
            return *ahead_;
        case Schedule::FirstDelayed:
            if (ready.size() > 1 && ready.front() == 0) {
                ready.erase(ready.begin());
            }
            break;
        case Schedule::Interleaved:
            break;
        }
        const auto after = std::ranges::upper_bound(ready, last_);
        return after == ready.end() ? ready.front() : *after;
    }

    bool OpenBarrier(GroupRun& out) {
        const auto waits = [](const Subgroup& subgroup) { return subgroup.barrier != nullptr; };
        const auto first = std::ranges::find_if(subgroups_, waits);
        if (first == subgroups_.end()) {
            return false;
        }
        for (const Subgroup& subgroup : subgroups_) {
            if (subgroup.barrier != first->barrier) {
                error_ = subgroup.done ? "a subgroup ended while another waits at a barrier"
                                       : "subgroups wait at different barriers";
                return false;
            }
        }
        for (Subgroup& subgroup : subgroups_) {
            subgroup.barrier = nullptr;
        }
        touched_.clear();
        ahead_.reset();
        ++out.barriers;
        return true;
    }

    void Advance(Subgroup& subgroup, GroupRun& out) {
        if (!subgroup.block) {
            Enter(subgroup);
            return;
        }
        if (subgroup.at == subgroup.block->end()) {
            for (const u32 lane : subgroup.active) {
                lanes_[lane].state.pred = subgroup.block;
                lanes_[lane].pc = subgroup.pc + 1;
            }
            subgroup.block = nullptr;
            return;
        }
        const IR::Inst& inst = *subgroup.at;
        ++subgroup.at;
        Execute(subgroup, inst, out);
    }

    // The lanes at the earliest node go on, the others wait there for them: the merges of structured control flow.
    void Enter(Subgroup& subgroup) {
        const auto& list = program_.syntax_list;
        subgroup.pc = list.size();
        for (u32 lane = subgroup.first; lane < subgroup.first + subgroup.count; ++lane) {
            subgroup.pc = std::min(subgroup.pc, lanes_[lane].pc);
        }
        subgroup.active.clear();
        if (subgroup.pc == list.size()) {
            subgroup.done = true;
            return;
        }
        for (u32 lane = subgroup.first; lane < subgroup.first + subgroup.count; ++lane) {
            if (lanes_[lane].pc == subgroup.pc) {
                subgroup.active.push_back(lane);
            }
        }
        const auto& node = list[subgroup.pc];
        if (node.type == T::Block) {
            subgroup.block = node.data.block;
            subgroup.at = subgroup.block->begin();
            for (const u32 lane : subgroup.active) {
                TakePhis(lanes_[lane].state, *subgroup.block);
            }
            return;
        }
        for (const u32 lane : subgroup.active) {
            lanes_[lane].pc = After(lanes_[lane].state, node, subgroup.pc);
        }
    }

    size_t After(LaneState& state, const IR::AbstractSyntaxNode& node, size_t pc) {
        const size_t end = program_.syntax_list.size();
        switch (node.type) {
        case T::If:
            return Read(state, node.data.if_node.cond).a[0] ? pc + 1 : Find(T::EndIf, node.data.if_node.merge, pc) + 1;
        case T::Break:
            return Read(state, node.data.break_node.cond).a[0] ? node_of_.at(node.data.break_node.merge) : pc + 1;
        case T::Repeat:
            if (++state.summary->iterations > config_.iteration_cap) {
                state.summary->capped = true;
                return end;
            }
            return Read(state, node.data.repeat.cond).a[0] ? node_of_.at(node.data.repeat.loop_header) : pc + 1;
        case T::Return:
        case T::Unreachable:
            return end;
        default:
            return pc + 1;
        }
    }

    void TakePhis(LaneState& state, const IR::Block& block) {
        std::vector<std::pair<const IR::Inst*, Vec>> values;
        for (const IR::Inst& inst : block) {
            if (inst.GetOpcode() != IR::Opcode::Phi) {
                continue;
            }
            size_t arg = 0;
            while (arg < inst.NumArgs() && inst.PhiBlock(arg) != state.pred) {
                ++arg;
            }
            if (arg == inst.NumArgs()) {
                error_ = "phi without the executed predecessor";
                return;
            }
            values.emplace_back(&inst, Read(state, inst.Arg(arg)));
        }
        for (const auto& [phi, value] : values) {
            state.values[phi] = value;
        }
    }

    void Give(u32 lane, const IR::Inst& inst, u64 value) {
        lanes_[lane].state.values[&inst] = Vec{{u32(value), u32(value >> 32)}};
    }

    u32 Operand(u32 lane, const IR::Inst& inst, size_t arg) {
        return Read(lanes_[lane].state, inst.Arg(arg)).a[0];
    }

    u32* Shared(u32 address) {
        return address % 4 == 0 && address / 4 < shared_.size() ? &shared_[address / 4] : nullptr;
    }


    // Every access since the last barrier races with this one in some schedule, whether or not it does in this one.
    void Touch(Access how, u32 lane, u32 address, GroupRun& out) {
        static constexpr const char* Names[] = {"reads", "writes", "changes"};
        if (!Shared(address)) {
            return;
        }
        auto& lanes = touched_[address];
        for (const Access before : {Access::Reads, Access::Writes, Access::Changes}) {
            // Reads leave each other alone, and so do atomics.
            if (before == how && how != Access::Writes) {
                continue;
            }
            for (const u32 other : lanes[u32(before)]) {
                const bool across = other / group_.subgroup != lane / group_.subgroup;
                const Race race{std::min(before, how), std::max(before, how), across};
                if (other != lane && !out.races.contains(race)) {
                    out.races.emplace(race, fmt::format("lane {} {} shared byte {} and lane {} of {} subgroup {} it",
                                                        other, Names[u32(before)], address, lane,
                                                        across ? "another" : "its", Names[u32(how)]));
                }
            }
        }
        lanes[u32(how)].insert(lane);
    }

    void Execute(Subgroup& subgroup, const IR::Inst& inst, GroupRun& out) {
        const auto& active = subgroup.active;
        switch (inst.GetOpcode()) {
        case IR::Opcode::Phi:
            return;
        case IR::Opcode::Ballot: {
            u64 mask = 0;
            for (const u32 lane : active) {
                mask |= u64(Operand(lane, inst, 0) != 0) << (lane - subgroup.first);
            }
            for (const u32 lane : active) {
                Give(lane, inst, group_.ballot ? group_.ballot(lane, mask) : mask);
            }
            out.ballots += active.size();
            return;
        }
        case IR::Opcode::ReadLane:
            for (const u32 lane : active) {
                const u32 from = Operand(lane, inst, 1);
                Give(lane, inst,
                     from < subgroup.count ? Get(lanes_[subgroup.first + from].state, inst.Arg(0)).a[0] : 0u);
            }
            return;
        case IR::Opcode::ReadFirstLane:
            for (const u32 lane : active) {
                Give(lane, inst, Get(lanes_[active.front()].state, inst.Arg(0)).a[0]);
            }
            return;
        case IR::Opcode::MaskedBitCount32:
            for (const u32 lane : active) {
                const u64 below = (u64{1} << (lane - subgroup.first)) - 1;
                const u32 half = u32(inst.Arg(2).U1() ? below >> 32 : below);
                Give(lane, inst, u32(std::popcount(Operand(lane, inst, 0) & half)) + Operand(lane, inst, 1));
            }
            return;
        case IR::Opcode::GetAttributeU32:
            for (const u32 lane : active) {
                if (const auto value = Attribute(lane, inst)) {
                    Give(lane, inst, *value);
                } else {
                    Step(lanes_[lane].state, inst);
                }
            }
            return;
        case IR::Opcode::LoadSharedU32:
            for (const u32 lane : active) {
                const u32 address = Operand(lane, inst, 0);
                const u32* word = Shared(address);
                Touch(Access::Reads, lane, address, out);
                Give(lane, inst, word ? *word : 0u);
            }
            return;
        case IR::Opcode::WriteSharedU32:
            for (const u32 lane : active) {
                const u32 address = Operand(lane, inst, 0);
                Touch(Access::Writes, lane, address, out);
                if (u32* word = Shared(address)) {
                    *word = Operand(lane, inst, 1);
                }
            }
            return;
        case IR::Opcode::SharedAtomicOr32:
        case IR::Opcode::SharedAtomicIAdd32:
            for (const u32 lane : active) {
                const u32 address = Operand(lane, inst, 0);
                Touch(Access::Changes, lane, address, out);
                u32* word = Shared(address);
                const u32 data = Operand(lane, inst, 1);
                Give(lane, inst, word ? *word : 0u);
                if (word) {
                    *word = inst.GetOpcode() == IR::Opcode::SharedAtomicOr32 ? *word | data : *word + data;
                }
            }
            return;
        case IR::Opcode::Barrier: {
            const u32 live = u32(std::ranges::count_if(
                lanes_.begin() + subgroup.first, lanes_.begin() + subgroup.first + subgroup.count,
                [&](const Lane& lane) { return lane.pc != program_.syntax_list.size(); }));
            if (live != active.size()) {
                error_ = fmt::format("a barrier that only {} of the {} lanes of a subgroup reach", active.size(), live);
                return;
            }
            subgroup.barrier = &inst;
            return;
        }
        case IR::Opcode::BufferAtomicIAdd32:
            if (!group_.fixed_slots) {
                break;
            }
            for (const u32 lane : active) {
                counters_.try_emplace(Operand(lane, inst, 1), config_.counter_start).first->second +=
                    Operand(lane, inst, 2);
                ++atomics_;
                Give(lane, inst, config_.counter_start);
            }
            return;
        default:
            break;
        }
        const auto compare = group_.compare ? compares_.find(&inst) : compares_.end();
        for (const u32 lane : active) {
            Lane& at = lanes_[lane];
            if (compare != compares_.end()) {
                Give(lane, inst, group_.compare(lane, compare->second, at.compared[&inst]++));
            } else if (!Step(at.state, inst)) {
                error_ = at.state.summary->error;
                return;
            }
        }
    }

    std::optional<u32> Attribute(u32 lane, const IR::Inst& inst) const {
        switch (inst.Arg(0).Attribute()) {
        case IR::Attribute::LocalInvocationIndex:
            return lane;
        case IR::Attribute::LocalInvocationId: {
            const u32 component = inst.Arg(1).U32();
            return component == 0   ? lane % group_.size[0]
                   : component == 1 ? lane / group_.size[0] % group_.size[1]
                                    : lane / group_.size[0] / group_.size[1];
        }
        case IR::Attribute::SubgroupLtMask:
            return std::nullopt;
        default:
            return 0;
        }
    }

    Group group_;
    std::map<const IR::Block*, size_t> node_of_;
    std::map<const IR::Inst*, u32> compares_;
    std::vector<Lane> lanes_;
    std::vector<Subgroup> subgroups_;
    std::vector<u32> shared_;
    size_t last_{};
    std::optional<size_t> ahead_; ///< who runs until it waits
    std::map<u32, std::array<std::set<u32>, 3>> touched_; ///< lanes of each Access since the last barrier
};

inline u32 CountRemoved(const IR::Program& program) {
    u32 count = 0;
    for (const IR::Block* block : program.blocks) {
        count += u32(std::ranges::count(*block, IR::Opcode::Void, &IR::Inst::GetOpcode));
    }
    return count;
}

// An operand or a branch condition that no longer has an instruction behind it. Removed instructions nobody reads are
// fine until dead code elimination.
inline std::string BrokenOperand(const IR::Program& program) {
    std::unordered_set<const IR::Inst*> placed;
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            placed.insert(&inst);
        }
    }
    const auto wrong = [&](const IR::Value& value) -> const char* {
        return value.IsImmediate()                               ? nullptr
               : value.Inst()->GetOpcode() == IR::Opcode::Void ? "reads a removed instruction"
               : !placed.contains(value.Inst())                 ? "reads an instruction outside the program"
                                                                : nullptr;
    };
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            for (size_t arg = 0; arg < inst.NumArgs(); ++arg) {
                if (const char* what = wrong(inst.Arg(arg))) {
                    return fmt::format("{} {}", IR::NameOf(inst.GetOpcode()), what);
                }
            }
        }
    }
    using T = IR::AbstractSyntaxNode::Type;
    for (const auto& node : program.syntax_list) {
        const char* what = node.type == T::If       ? wrong(IR::Value{node.data.if_node.cond})
                           : node.type == T::Break  ? wrong(IR::Value{node.data.break_node.cond})
                           : node.type == T::Repeat ? wrong(IR::Value{node.data.repeat.cond})
                                                    : nullptr;
        if (what) {
            return fmt::format("a branch {}", what);
        }
    }
    return {};
}

// What each lane stores, in its own order: comparable between programs and schedules.
using Stored = std::array<u32, 7>; // index, offset, count, data

inline std::vector<std::vector<Stored>> StoredByLane(const RunResult& result) {
    std::vector<std::vector<Stored>> lanes(result.lanes.size());
    for (const StoreEvent& event : result.stores) {
        Stored stored{event.index, event.offset, event.count};
        std::copy_n(event.data.begin(), event.count, stored.begin() + 3);
        lanes[event.lane].push_back(stored);
    }
    return lanes;
}

inline std::string FirstDifference(const RunResult& expected, const RunResult& seen) {
    const auto a = StoredByLane(expected);
    const auto b = StoredByLane(seen);
    for (size_t lane = 0; lane < std::max(a.size(), b.size()); ++lane) {
        if (lane >= a.size() || lane >= b.size()) {
            return fmt::format("{} lanes instead of {}", b.size(), a.size());
        }
        for (size_t n = 0; n < std::max(a[lane].size(), b[lane].size()); ++n) {
            if (n >= a[lane].size() || n >= b[lane].size()) {
                return fmt::format("lane {} stores {} times instead of {}", lane, b[lane].size(), a[lane].size());
            }
            if (a[lane][n] != b[lane][n]) {
                return fmt::format("store {} of lane {} is {:#x} {:#x} instead of {:#x} {:#x}", n, lane, b[lane][n][0],
                                   b[lane][n][3], a[lane][n][0], a[lane][n][3]);
            }
        }
    }
    return {};
}

} // namespace RealShader
