// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <spirv/unified1/spirv.hpp11>
#include "common/gpu_trace.h"
#include "common/logging/classes.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/breadth_first_search.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/mask_observers.h"
#include "shader_recompiler/ir/passes/resource_pass.h"
#include "shader_recompiler/ir/passes/wave64_revision.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"

namespace Shader::Optimization {

u32 Wave64BinaryRevision(const Info& info) {
    if (info.hw_stage != HwStage::Compute) {
        return 0;
    }
    if (info.shared_memory_scratch_size || info.wave64_masked_bit_count ||
        info.wave64_subgroup_lt_mask || info.wave64_fallback_ballot ||
        info.wave64_unread_mask) {
        return Wave64LoweringRevision;
    }
    return 0;
}

bool LegacyWave64SpirvNeedsRecompile(std::span<const u32> spirv) {
    if (spirv.size() < 5 || spirv[0] != spv::MagicNumber) {
        return true;
    }
    for (size_t i = 5; i < spirv.size();) {
        const size_t words = spirv[i] >> 16;
        if (words == 0 || words > spirv.size() - i) {
            return true;
        }
        switch (spv::Op(spirv[i] & 0xffffu)) {
        case spv::Op::OpGroupNonUniformBallot:
        case spv::Op::OpGroupNonUniformBroadcast:
            return true;
        case spv::Op::OpDecorate:
            if (words >= 4 && spirv[i + 2] == u32(spv::Decoration::BuiltIn) &&
                spirv[i + 3] == u32(spv::BuiltIn::SubgroupLtMask)) {
                return true;
            }
            break;
        default:
            break;
        }
        i += words;
    }
    return false;
}

static bool IsWrittenBinding(const IR::Inst& inst, auto&& resources) {
    if (!inst.Arg(0).IsImmediate() || inst.Arg(0).U32() >= resources.size()) {
        return true;
    }
    return resources[inst.Arg(0).U32()].is_written;
}

// A value that can differ between the invocations of one workgroup. The lowering's workgroup barrier
// is only safe under conditions built without one.
static bool VariesInWorkgroup(const IR::Inst& inst, const Info& info) {
    switch (inst.GetOpcode()) {
    case IR::Opcode::Phi:
    case IR::Opcode::LaneId:
    case IR::Opcode::WarpId:
    case IR::Opcode::GetExec:
    case IR::Opcode::Ballot:
    case IR::Opcode::BallotFindLsb:
    case IR::Opcode::InverseBallot:
    case IR::Opcode::GroupAny:
    case IR::Opcode::ReadFirstLane:
    case IR::Opcode::ReadLane:
    case IR::Opcode::WriteLane:
    case IR::Opcode::Shuffle:
    case IR::Opcode::ShuffleXor:
    case IR::Opcode::QuadBroadcast:
    case IR::Opcode::LoadSharedU16:
    case IR::Opcode::LoadSharedU32:
    case IR::Opcode::LoadSharedU64:
    case IR::Opcode::MaskedBitCount32:
        return true;
    case IR::Opcode::GetAttributeU32: {
        const IR::Attribute attribute = inst.Arg(0).Attribute();
        return attribute != IR::Attribute::WorkgroupId &&
               attribute != IR::Attribute::WorkgroupIndex;
    }
    case IR::Opcode::ImageRead:
        return IsWrittenBinding(inst, info.images);
    default:
        break;
    }
    if (IsBufferAtomic(inst) || IsImageAtomicInstruction(inst) || IsDataRingInstruction(inst) ||
        IR::NameOf(inst.GetOpcode()).starts_with("SharedAtomic")) {
        return true;
    }
    if (IR::NameOf(inst.GetOpcode()).starts_with("LoadBuffer")) {
        return IsWrittenBinding(inst, info.buffers);
    }
    return false;
}

static bool IsDivergentCondition(const IR::U1& condition, const Info& info) {
    if (condition.IsImmediate()) {
        return false;
    }
    return IR::BreadthFirstSearch(condition.Inst(),
                                  [&info](const IR::Inst* inst) -> std::optional<bool> {
                                      if (VariesInWorkgroup(*inst, info)) {
                                          return true;
                                      }
                                      return std::nullopt;
                                  })
        .value_or(false);
}

static std::vector<IR::Block*> FindUniformBlocks(const IR::Program& program) {
    using Type = IR::AbstractSyntaxNode::Type;

    struct ConditionalScope {
        const IR::Block* merge;
        bool divergent;
    };

    std::vector<IR::Block*> blocks;
    std::vector<ConditionalScope> conditionals;
    std::vector<const IR::Block*> loops;
    u32 divergence_depth{};
    for (const IR::AbstractSyntaxNode& node : program.syntax_list) {
        switch (node.type) {
        case Type::If: {
            const bool divergent = IsDivergentCondition(node.data.if_node.cond, program.info);
            conditionals.push_back({node.data.if_node.merge, divergent});
            divergence_depth += static_cast<u32>(divergent);
            break;
        }
        case Type::EndIf:
            ASSERT(!conditionals.empty() && conditionals.back().merge == node.data.end_if.merge);
            divergence_depth -= static_cast<u32>(conditionals.back().divergent);
            conditionals.pop_back();
            break;
        case Type::Loop:
            loops.push_back(node.data.loop.merge);
            break;
        case Type::Repeat:
            if (loops.empty() || loops.back() != node.data.repeat.merge) {
                return {};
            }
            loops.pop_back();
            break;
        case Type::Block:
            if (divergence_depth == 0 && loops.empty()) {
                blocks.push_back(node.data.block);
            }
            break;
        case Type::Return:
        case Type::Unreachable:
            return blocks;
        default:
            break;
        }
    }
    if (!conditionals.empty() || !loops.empty()) {
        return {};
    }
    return blocks;
}

struct BallotRendezvous {
    IR::Block* block;
    std::vector<IR::U1> guards;
};

static IR::U1 UnwrapCondition(IR::U1 condition) {
    if (!condition.IsImmediate() &&
        condition.Inst()->GetOpcode() == IR::Opcode::ConditionRef) {
        return IR::U1{condition.Inst()->Arg(0)};
    }
    return condition;
}

// Maps a block inside a conditional to the nearest block executed by every invocation that reaches
// the condition. Loops are skipped: their body runs a varying number of times, but the block after
// a loop is converged again.
static auto FindBallotRendezvous(const IR::Program& program,
                                const std::vector<IR::Block*>& uniform_blocks) {
    using Type = IR::AbstractSyntaxNode::Type;
    std::unordered_map<IR::Block*, BallotRendezvous> rendezvous;
    IR::Block* last_block{};
    IR::Block* header{};
    std::vector<IR::U1> guards;
    u32 loop_depth{};
    for (const auto& node : program.syntax_list) {
        switch (node.type) {
        case Type::Block:
            last_block = node.data.block;
            if (loop_depth == 0 && header) {
                rendezvous.emplace(last_block, BallotRendezvous{header, guards});
            }
            break;
        case Type::If: {
            if (loop_depth != 0) {
                break;
            }
            if (guards.empty()) {
                header = std::ranges::contains(uniform_blocks, last_block) ? last_block : nullptr;
            }
            guards.push_back(UnwrapCondition(node.data.if_node.cond));
            break;
        }
        case Type::EndIf:
            if (loop_depth != 0) {
                break;
            }
            if (guards.empty()) {
                return rendezvous;
            }
            guards.pop_back();
            if (guards.empty()) {
                header = nullptr;
            }
            last_block = nullptr;
            break;
        case Type::Loop:
            ++loop_depth;
            break;
        case Type::Repeat:
            if (loop_depth == 0) {
                return rendezvous;
            }
            --loop_depth;
            last_block = nullptr;
            break;
        case Type::Break:
            if (loop_depth == 0) {
                return rendezvous;
            }
            break;
        case Type::Return:
        case Type::Unreachable:
            return rendezvous;
        }
    }
    return rendezvous;
}

static bool CanSpeculateForBallot(const IR::Inst& inst) {
    using enum IR::Opcode;
    switch (inst.GetOpcode()) {
    case GetAttributeU32:
        switch (inst.Arg(0).Attribute()) {
        case IR::Attribute::LocalInvocationId:
        case IR::Attribute::LocalInvocationIndex:
        case IR::Attribute::WorkgroupId:
        case IR::Attribute::WorkgroupIndex:
            return true;
        default:
            return false;
        }
    case SelectU1:
    case SelectU32:
    case LogicalAnd:
    case LogicalOr:
    case LogicalXor:
    case LogicalNot:
    case IEqual32:
    case INotEqual32:
    case SLessThan32:
    case ULessThan32:
    case SGreaterThan32:
    case UGreaterThan32:
    case SLessThanEqual32:
    case ULessThanEqual32:
    case SGreaterThanEqual32:
    case UGreaterThanEqual32:
    case IAdd32:
    case ISub32:
    case IMul32:
    case BitwiseAnd32:
    case BitwiseOr32:
    case BitwiseXor32:
    case BitwiseNot32:
        return true;
    default:
        return false;
    }
}

struct BallotMove {
    const BallotRendezvous* rendezvous;
    std::vector<const IR::Inst*> copies;
};

static std::optional<BallotMove> PlanBallotMove(const BallotRendezvous& rendezvous,
                                             const IR::U1& predicate) {
    BallotMove move{&rendezvous, {}};
    std::unordered_set<const IR::Inst*> seen;
    const auto collect = [&](this auto&& collect, const IR::Value& value) -> bool {
        if (value.IsImmediate() || value.Inst()->GetParent() == rendezvous.block) {
            return true;
        }
        const IR::Inst* inst = value.Inst();
        if (seen.contains(inst)) {
            return true;
        }
        if (seen.size() >= 64 || !CanSpeculateForBallot(*inst)) {
            return false;
        }
        seen.insert(inst);
        for (size_t arg = 0; arg < inst->NumArgs(); ++arg) {
            if (!collect(inst->Arg(arg))) {
                return false;
            }
        }
        move.copies.push_back(inst);
        return true;
    };
    if (!collect(predicate) || !std::ranges::all_of(rendezvous.guards, collect)) {
        return std::nullopt;
    }
    return move;
}

static IR::U1 CloneBallotPredicate(const BallotMove& move, const IR::U1& predicate) {
    IR::Block& header = *move.rendezvous->block;
    std::unordered_map<const IR::Inst*, IR::Value> values;
    const auto remap = [&](const IR::Value& value) {
        const auto copy = values.find(value.TryInst());
        return copy == values.end() ? value : copy->second;
    };
    for (const IR::Inst* original : move.copies) {
        const auto copy = header.PrependNewInst(header.end(), *original);
        for (size_t arg = 0; arg < original->NumArgs(); ++arg) {
            copy->SetArg(arg, remap(original->Arg(arg)));
        }
        values.emplace(original, IR::Value{&*copy});
    }
    IR::IREmitter ir{header};
    IR::U1 active{remap(predicate)};
    for (const IR::U1& guard : move.rendezvous->guards) {
        active = ir.LogicalAnd(active, IR::U1{remap(guard)});
    }
    return active;
}

static IR::U32 PairAddress(IR::IREmitter& ir, const IR::U32& index, u32 scratch_base) {
    const IR::U32 pair = ir.ShiftLeftLogical(ir.ShiftRightLogical(index, ir.Imm32(6u)),
                                           ir.Imm32(3u));
    return ir.IAdd(ir.Imm32(scratch_base), pair);
}

static IR::U64 EmitWave64Ballot(IR::IREmitter& ir, const IR::U1& predicate, u32 scratch_base) {
    const IR::U32 index = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
    const IR::U32 half_lane = ir.BitwiseAnd(index, ir.Imm32(31u));
    const IR::U32 low_address = PairAddress(ir, index, scratch_base);
    const IR::U32 high_address = ir.IAdd(low_address, ir.Imm32(4u));
    const IR::U1 leader = ir.IEqual(ir.BitwiseAnd(index, ir.Imm32(63u)), ir.Imm32(0u));
    // Shared stores discard out-of-range addresses. One lane clears both words, even in a partial wave.
    for (const IR::U32& address : {low_address, high_address}) {
        const IR::U32 destination{ir.Select(leader, address, ir.Imm32(~0u))};
        ir.WriteShared(32, ir.Imm32(0u), destination);
    }
    ir.Barrier();
    const IR::U1 high_half =
        ir.INotEqual(ir.BitwiseAnd(index, ir.Imm32(32u)), ir.Imm32(0u));
    const IR::U32 word{ir.Select(high_half, high_address, low_address)};
    const IR::U32 bit{ir.Select(predicate, ir.ShiftLeftLogical(ir.Imm32(1u), half_lane),
                               ir.Imm32(0u))};
    (void)ir.SharedAtomicOr(word, bit, false);
    ir.Barrier();
    const IR::U32 low{ir.LoadShared(32, false, low_address)};
    const IR::U32 high{ir.LoadShared(32, false, high_address)};
    ir.Barrier();
    return ir.PackUint2x32(ir.CompositeConstruct(low, high));
}

static IR::U32 EmitWave64ReadLane(IR::IREmitter& ir, const IR::U32& value, u32 lane,
                                u32 scratch_base, u32 num_threads) {
    const IR::U32 index = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
    const IR::U32 address = PairAddress(ir, index, scratch_base);
    const IR::U32 wave = ir.BitwiseAnd(index, ir.Imm32(~63u));
    const IR::U32 source = ir.IAdd(wave, ir.Imm32(lane & 63u));
    const IR::U1 present = ir.ILessThan(source, ir.Imm32(num_threads), false);
    const IR::U32 writer{ir.Select(present, source, wave)};
    const IR::U32 destination{ir.Select(ir.IEqual(index, writer), address, ir.Imm32(~0u))};
    ir.WriteShared(32, IR::U32{ir.Select(present, value, ir.Imm32(0u))}, destination);
    ir.Barrier();
    const IR::U32 selected{ir.LoadShared(32, false, address)};
    ir.Barrier();
    return selected;
}

static void LowerMaskedBitCounts(IR::Program& program) {
    std::vector<IR::Inst*> worklist;
    for (IR::Block* block : program.blocks) {
        for (IR::Inst& inst : *block) {
            if (inst.GetOpcode() == IR::Opcode::MaskedBitCount32) {
                worklist.push_back(&inst);
            }
        }
    }
    for (IR::Inst* inst : worklist) {
        IR::IREmitter ir{*inst->GetParent(), IR::Block::InstructionList::s_iterator_to(*inst)};
        const IR::U32 invocation_index = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
        const IR::U32 lane = ir.BitwiseAnd(invocation_index, ir.Imm32(63));
        const IR::U64 mask =
            ir.ISub(ir.ShiftLeftLogical(ir.Imm64(u64{1}), lane), ir.Imm64(u64{1}));
        const IR::U32 thread_mask{
            ir.CompositeExtract(ir.UnpackUint2x32(mask), inst->Arg(2).U1() ? 1u : 0u)};
        const IR::U32 masked_value{
            ir.BitCount(ir.BitwiseAnd(IR::U32{inst->Arg(0)}, thread_mask))};
        inst->ReplaceUsesWithAndRemove(ir.IAdd(masked_value, IR::U32{inst->Arg(1)}));
    }
    program.info.wave64_masked_bit_count = !worklist.empty();
}

// The host builtin covers only its 32-lane subgroup; a GCN SubgroupLtMask covers the whole 64-lane wave.
static void LowerSubgroupLtMasks(IR::Program& program) {
    bool lowered = false;
    for (IR::Block* block : program.blocks) {
        for (auto it = block->begin(); it != block->end();) {
            IR::Inst& inst = *it++;
            if (inst.GetOpcode() != IR::Opcode::GetAttributeU32 ||
                inst.Arg(0).Attribute() != IR::Attribute::SubgroupLtMask) {
                continue;
            }
            IR::IREmitter ir{*block, IR::Block::InstructionList::s_iterator_to(inst)};
            const IR::U32 index = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
            const IR::U32 lane = ir.BitwiseAnd(index, ir.Imm32(63u));
            const IR::U32 bit =
                ir.ShiftLeftLogical(ir.Imm32(1u), ir.BitwiseAnd(lane, ir.Imm32(31u)));
            const IR::U32 below = ir.ISub(bit, ir.Imm32(1u));
            const IR::U1 upper = ir.IGreaterThanEqual(lane, ir.Imm32(32u), false);
            const u32 component = inst.Arg(1).U32();
            if (component > 1) {
                inst.ReplaceUsesWithAndRemove(IR::Value{ir.Imm32(0u)});
                lowered = true;
                continue;
            }
            const IR::Value value =
                component == 0 ? ir.Select(upper, ir.Imm32(~0u), below)
                               : ir.Select(upper, below, ir.Imm32(0u));
            inst.ReplaceUsesWithAndRemove(value);
            lowered = true;
        }
    }
    program.info.wave64_subgroup_lt_mask |= lowered;
}

// A host ballot carries the guest half's bits in its low word: move them to that half of the guest wave for
// the mask's integer users. InverseBallot and BallotFindLsb read the mask by subgroup-local lane, so they keep
// the host ballot.
static void PlaceFallbackBallots(IR::Program& program) {
    const auto subgroup_relative = [](const IR::Inst* user) {
        return user->GetOpcode() == IR::Opcode::InverseBallot ||
               user->GetOpcode() == IR::Opcode::BallotFindLsb;
    };
    for (IR::Block* block : program.blocks) {
        for (auto it = block->begin(); it != block->end();) {
            IR::Inst& inst = *it++;
            if (inst.GetOpcode() != IR::Opcode::Ballot) {
                continue;
            }
            std::vector<IR::Use> integer_uses;
            for (const IR::Use& use : inst.Uses()) {
                if (!subgroup_relative(use.user)) {
                    integer_uses.push_back(use);
                }
            }
            if (integer_uses.empty()) {
                continue;
            }
            IR::IREmitter ir{*block, it};
            const IR::U64 host_mask{&inst};
            const IR::U32 index = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
            const IR::U1 upper =
                ir.INotEqual(ir.BitwiseAnd(index, ir.Imm32(32u)), ir.Imm32(0u));
            const IR::U64 placed = IR::U64{ir.Select(
                upper, ir.ShiftLeftLogical(host_mask, ir.Imm32(32u)), host_mask)};
            for (const IR::Use& use : integer_uses) {
                use.user->SetArg(use.operand, placed);
            }
            program.info.wave64_fallback_ballot = true;
        }
    }
}

static bool IsReadAsData(const IR::Inst& inst) {
    if (inst.GetOpcode() == IR::Opcode::ReadLane) {
        return inst.Arg(1).IsImmediate();
    }
    return inst.GetOpcode() == IR::Opcode::Ballot &&
           std::ranges::any_of(inst.Uses(), [](const IR::Use& use) {
               return use.user->GetOpcode() == IR::Opcode::UnpackUint2x32;
           });
}

static void NoteLaneMasks(Info& info, Common::LaneMasks masks) {
    info.lane_masks = std::max(info.lane_masks, masks);
}

// The counts and halves of a mask nobody observes are not observed either.
static void DropUnobservedMask(IR::Inst& inst) {
    const auto uses = inst.Uses();
    for (const IR::Use& use : uses) {
        const IR::Opcode op = use.user->GetOpcode();
        if (op == IR::Opcode::UnpackUint2x32 || op == IR::Opcode::CompositeExtractU32x2 ||
            op == IR::Opcode::MaskedBitCount32) {
            DropUnobservedMask(*use.user);
        }
    }
    if (inst.GetOpcode() == IR::Opcode::Ballot) {
        inst.ReplaceUsesWithAndRemove(IR::Value{u64{0}});
    } else if (inst.GetOpcode() != IR::Opcode::UnpackUint2x32 || !inst.HasUses()) {
        inst.ReplaceUsesWithAndRemove(IR::Value{u32{0}});
    }
}

// The GCN append idiom counts the lanes below every appending lane. The count is dead once the append is an atomic
// per lane, but its register may still reach a phi of a path that cannot read it.
static void DropUnobservedMasks(IR::Program& program) {
    std::vector<IR::Inst*> masks;
    for (IR::Block* block : program.blocks) {
        for (IR::Inst& inst : *block) {
            if (IsReadAsData(inst)) {
                masks.push_back(&inst);
            }
        }
    }
    const auto observed = FindObservedMasks(program, masks);
    for (size_t i = 0; i < masks.size(); ++i) {
        if (!observed[i]) {
            DropUnobservedMask(*masks[i]);
            program.info.wave64_unread_mask = true;
            NoteLaneMasks(program.info, Common::LaneMasks::Unread);
        }
    }
}

static void ReportIncompleteMask(const IR::Program& program, const IR::Inst& inst, Common::LaneMasks reason,
                                 u32 num_threads, u32 subgroup_size) {
    LOG_WARNING(Render_Recompiler,
                "Wave64 {} of cs {:#x} is {}: {} threads on {}-lane subgroups, revision {}",
                inst.GetOpcode(), program.info.pgm_hash, Common::LaneMasksText(reason), num_threads,
                subgroup_size, Wave64LoweringRevision);
    Common::GpuTrace::Record(
        Common::GpuTrace::Event::NonUniformSubgroupOp, program.info.pgm_hash,
        Common::GpuTrace::Tag(inst.GetOpcode() == IR::Opcode::Ballot ? "Ballot" : "ReadLane"), u64(reason),
        u64(num_threads) | u64(subgroup_size) << 32);
}

void LowerWave64BallotPass(IR::Program& program, const RuntimeInfo& runtime_info,
                           const Profile& profile) {
    if (program.info.hw_stage != HwStage::Compute) {
        return;
    }
    if (profile.subgroup_size == 64) {
        return;
    }

    const auto [size_x, size_y, size_z] = runtime_info.hw.cs.workgroup_size;
    const u32 num_threads = size_x * size_y * size_z;
    if (profile.subgroup_size != 32) {
        if (num_threads <= profile.subgroup_size) {
            return;
        }
        DropUnobservedMasks(program);
        for (const IR::Block* block : program.blocks) {
            const auto mask = std::ranges::find_if(*block, [](const IR::Inst& inst) {
                return inst.GetOpcode() == IR::Opcode::Ballot ||
                       inst.GetOpcode() == IR::Opcode::ReadLane;
            });
            if (mask != block->end()) {
                NoteLaneMasks(program.info, Common::LaneMasks::SubgroupWidth);
                ReportIncompleteMask(program, *mask, Common::LaneMasks::SubgroupWidth, num_threads,
                                     profile.subgroup_size);
                break;
            }
        }
        return;
    }
    if (num_threads <= 32) {
        return;
    }
    LowerSubgroupLtMasks(program);
    DropUnobservedMasks(program);

    std::vector<IR::Inst*> worklist;
    const auto uniform_blocks = FindUniformBlocks(program);
    const u32 scratch_base = Common::AlignUp(runtime_info.hw.cs.shared_memory_size, sizeof(u64));
    const u32 scratch_size = (Common::AlignUp(num_threads, 64) / 32) * sizeof(u32);
    const bool has_scratch = scratch_base + scratch_size <= profile.max_shared_memory_size;
    const auto rendezvous = FindBallotRendezvous(program, uniform_blocks);
    std::unordered_map<IR::Inst*, BallotMove> moved_ballots;
    for (IR::Block* block : program.blocks) {
        const auto move = rendezvous.find(block);
        if (!has_scratch || move == rendezvous.end() || std::ranges::contains(uniform_blocks, block)) {
            continue;
        }
        for (IR::Inst& inst : *block) {
            if (inst.GetOpcode() == IR::Opcode::Ballot && IsReadAsData(inst)) {
                if (auto plan = PlanBallotMove(move->second, UnwrapCondition(IR::U1{inst.Arg(0)}))) {
                    moved_ballots.emplace(&inst, std::move(*plan));
                }
            }
        }
    }
    bool reported_ballot = false;
    bool reported_read_lane = false;
    for (IR::Block* block : program.blocks) {
        const bool is_uniform = std::ranges::contains(uniform_blocks, block);
        const auto push_worklist = [&](IR::Inst& inst) {
            if (has_scratch && (is_uniform || moved_ballots.contains(&inst))) {
                worklist.push_back(&inst);
                NoteLaneMasks(program.info, is_uniform ? Common::LaneMasks::Completed
                                                       : Common::LaneMasks::CompletedEarlier);
                return;
            }
            const auto reason =
                has_scratch ? Common::LaneMasks::Divergent : Common::LaneMasks::NoSharedMemory;
            NoteLaneMasks(program.info, reason);
            bool& reported =
                inst.GetOpcode() == IR::Opcode::Ballot ? reported_ballot : reported_read_lane;
            if (!std::exchange(reported, true)) {
                ReportIncompleteMask(program, inst, reason, num_threads, profile.subgroup_size);
            }
        };
        for (IR::Inst& inst : block->Instructions()) {
            if (IsReadAsData(inst)) {
                push_worklist(inst);
            }
        }
    }
    if (worklist.empty()) {
        PlaceFallbackBallots(program);
        LowerMaskedBitCounts(program);
        return;
    }

    program.info.shared_memory_scratch_size =
        scratch_base + scratch_size - runtime_info.hw.cs.shared_memory_size;

    for (IR::Inst* inst : worklist) {
        LOG_INFO(Render_Recompiler, "Lowering {} instruction for wave64", inst->GetOpcode());
        if (const auto move = moved_ballots.find(inst); move != moved_ballots.end()) {
            const IR::U1 active =
                CloneBallotPredicate(move->second, UnwrapCondition(IR::U1{inst->Arg(0)}));
            IR::IREmitter ir{*move->second.rendezvous->block};
            inst->ReplaceUsesWithAndRemove(EmitWave64Ballot(ir, active, scratch_base));
            program.info.wave64_divergent_ballot = true;
            continue;
        }
        IR::IREmitter ir{*inst->GetParent(), IR::Block::InstructionList::s_iterator_to(*inst)};
        if (inst->GetOpcode() == IR::Opcode::Ballot) {
            inst->ReplaceUsesWithAndRemove(
                EmitWave64Ballot(ir, UnwrapCondition(IR::U1{inst->Arg(0)}), scratch_base));
        } else if (inst->GetOpcode() == IR::Opcode::ReadLane) {
            inst->ReplaceUsesWithAndRemove(EmitWave64ReadLane(
                ir, IR::U32{inst->Arg(0)}, inst->Arg(1).U32(), scratch_base, num_threads));
        }
    }
    PlaceFallbackBallots(program);
    LowerMaskedBitCounts(program);
}

} // namespace Shader::Optimization
