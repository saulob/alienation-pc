// Wave64 ballot lowering on a 32-wide host: a ballot is completed across both native subgroups at a
// converged block, while unsupported divergent cases keep subgroup-local results. Hand-built IR, the
// production pass: no Vulkan, no window, no game files.
#include <algorithm>
#include <bit>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <spirv/unified1/spirv.hpp11>

#include "aln_toggles.h"
#include "common/object_pool.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/breadth_first_search.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/gds_lane_offset.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/passes/wave64_revision.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"

std::uint64_t runtime_disabled_optimizations = 0;

namespace {

using namespace Shader;
using Node = IR::AbstractSyntaxNode;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ++g_failures;                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
        }                                                                                                      \
    } while (0)

constexpr u32 ReadOnlyBuffer = 0;
constexpr u32 WrittenBuffer = 1;

struct ComputeShader {
    Common::ObjectPool<IR::Inst> insts{1024};
    Common::ObjectPool<IR::Block> block_pool{16};
    Info info{};
    RuntimeInfo runtime{};
    Profile profile{};
    IR::Program program{info};

    ComputeShader() {
        info.pgm_hash = 0xFFFF1000; // no shader of the game has it
        info.hw_stage = HwStage::Compute;
        info.sw_stage = SwStage::Compute;
        info.buffers.push_back(BufferResource{.is_written = false});
        info.buffers.push_back(BufferResource{.is_written = true});
        runtime.Initialize(HwStage::Compute, SwStage::Compute);
        runtime.hw.cs.workgroup_size = {64, 1, 1};
        profile.subgroup_size = 32;
        profile.max_shared_memory_size = 64 * 1024;
    }

    IR::Block* Block() {
        IR::Block* block = block_pool.Create(insts);
        program.blocks.push_back(block);
        program.syntax_list.push_back(Node{.data = {.block = block}, .type = Node::Type::Block});
        return block;
    }

    // `cond` is built in `from`; the body runs `body` and returns the body block.
    IR::Block* If(IR::Block* from, const std::function<IR::U1(IR::IREmitter&)>& cond,
                  const std::function<void(IR::Block*)>& body) {
        IR::IREmitter ir{*from};
        const IR::U1 condition = cond(ir);
        IR::Block* merge = block_pool.Create(insts);
        Node if_node{.type = Node::Type::If};
        const size_t header = program.syntax_list.size();
        program.syntax_list.push_back(if_node);
        IR::Block* inner = Block();
        program.syntax_list[header].data.if_node = {condition, inner, merge};
        body(inner);
        Node end{.type = Node::Type::EndIf};
        end.data.end_if.merge = merge;
        program.syntax_list.push_back(end);
        program.blocks.push_back(merge);
        program.syntax_list.push_back(Node{.data = {.block = merge}, .type = Node::Type::Block});
        return inner;
    }

    // A counter-bounded loop around `body`; the counter is tested at the end of each iteration.
    IR::Block* Loop(const std::function<void(IR::Block*)>& body) {
        IR::Block* merge = block_pool.Create(insts);
        Node loop{.type = Node::Type::Loop};
        loop.data.loop.merge = merge;
        program.syntax_list.push_back(loop);
        IR::Block* inner = Block();
        body(inner);
        IR::IREmitter ir{*inner};
        const IR::U1 again = ir.ILessThan(ir.GetAttributeU32(IR::Attribute::WorkgroupId), ir.Imm32(4u), false);
        Node repeat{.type = Node::Type::Repeat};
        repeat.data.repeat = {again, inner, merge};
        program.syntax_list.push_back(repeat);
        program.blocks.push_back(merge);
        program.syntax_list.push_back(Node{.data = {.block = merge}, .type = Node::Type::Block});
        return inner;
    }

    static IR::Inst* Ballot(IR::Block* block) {
        IR::IREmitter ir{*block};
        const IR::U64 mask = ir.Ballot(ir.IEqual(ir.GetAttributeU32(IR::Attribute::LocalInvocationId), ir.Imm32(0u)));
        const IR::Value unpacked = ir.UnpackUint2x32(mask);
        ir.WriteShared(32, ir.CompositeExtract(unpacked, 1), ir.Imm32(0u));
        return mask.Inst();
    }

    void Lower() {
        Optimization::LowerWave64BallotPass(program, runtime, profile);
        Optimization::LowerHardwareIntrinsics(program);
    }

    std::vector<u32> Emit() {
        program.syntax_list.push_back(Node{.type = Node::Type::Return});
        program.post_order_blocks.assign(program.blocks.rbegin(), program.blocks.rend());
        info.buffers.clear();
        profile.supported_spirv = 0x00010500;
        profile.support_int64 = true;
        profile.supports_workgroup_explicit_memory_layout = true;
        profile.support_fp32_signed_zero_inf_nan_preserve = true;
        profile.support_fp32_denorm_flush = true;
        Optimization::CollectShaderInfoPass(program, profile);
        Backend::Bindings bindings{};
        return Backend::SPIRV::EmitSPIRV(profile, runtime, program, bindings);
    }

    std::vector<u32> EmitProbe() {
        program.syntax_list.push_back(Node{.type = Node::Type::Return});
        program.post_order_blocks.assign(program.blocks.rbegin(), program.blocks.rend());
        info.buffers = {BufferResource{
            .used_types = IR::Type::U32, .buffer_type = BufferType::Guest, .is_written = true}};
        profile.supported_spirv = 0x00010500;
        profile.support_int64 = true;
        profile.supports_workgroup_explicit_memory_layout = true;
        profile.support_fp32_signed_zero_inf_nan_preserve = true;
        profile.support_fp32_denorm_flush = true;
        Optimization::CollectShaderInfoPass(program, profile);
        Backend::Bindings bindings{};
        return Backend::SPIRV::EmitSPIRV(profile, runtime, program, bindings);
    }
};

size_t Barriers(const IR::Block* block) {
    size_t count = 0;
    for (const IR::Inst& inst : *block) {
        count += inst.GetOpcode() == IR::Opcode::Barrier;
    }
    return count;
}

size_t Barriers(const ComputeShader& shader) {
    size_t count = 0;
    for (const IR::Block* block : shader.program.blocks) {
        count += Barriers(block);
    }
    return count;
}

size_t Ballots(const IR::Block* block) {
    size_t count = 0;
    for (const IR::Inst& inst : *block) {
        count += inst.GetOpcode() == IR::Opcode::Ballot;
    }
    return count;
}

using Condition = std::function<IR::U1(IR::IREmitter&)>;

void MovesOutsideDivergentBranch(const char* name, const Condition& cond) {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    IR::Block* body = shader.If(entry, cond, [](IR::Block* inner) { ComputeShader::Ballot(inner); });
    shader.Lower();
    const bool ok = Barriers(entry) == 3 && Barriers(body) == 0 && Ballots(body) == 0;
    if (!ok) {
        std::printf("  %s: %zu barriers, %zu Ballot in the branch\n", name, Barriers(shader), Ballots(body));
    }
    CHECK(ok);
}

void SubgroupLtMaskIsLowered() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    IR::IREmitter ir{*entry};
    const IR::U32 low = ir.GetAttributeU32(IR::Attribute::SubgroupLtMask, 0);
    const IR::U32 high = ir.GetAttributeU32(IR::Attribute::SubgroupLtMask, 1);
    ir.WriteShared(32, low, ir.Imm32(0u));
    ir.WriteShared(32, high, ir.Imm32(4u));
    shader.Lower();
    size_t masks = 0, selects = 0, shifts = 0, compares = 0;
    for (const IR::Block* block : shader.program.blocks) {
        for (const IR::Inst& inst : *block) {
            if (inst.GetOpcode() == IR::Opcode::GetAttributeU32 &&
                inst.Arg(0).Attribute() == IR::Attribute::SubgroupLtMask) {
                ++masks;
            }
            selects += inst.GetOpcode() == IR::Opcode::SelectU32;
            shifts += inst.GetOpcode() == IR::Opcode::ShiftLeftLogical32;
            compares += inst.GetOpcode() == IR::Opcode::UGreaterThanEqual32;
        }
    }
    CHECK(masks == 0);
    if (!(selects == 2 && shifts == 2 && compares == 2)) {
        std::printf("  SubgroupLtMask lowering: masks=%zu selects=%zu shifts=%zu compares=%zu\n", masks, selects,
                    shifts, compares);
    }
    CHECK(selects == 2 && shifts == 2 && compares == 2);
    CHECK(shader.info.wave64_subgroup_lt_mask);
    CHECK(Optimization::Wave64BinaryRevision(shader.info) == Optimization::Wave64LoweringRevision);
    // The two selects split a 64-lane mask: below the lane within its half, and all ones below the
    // upper half, exactly what SubgroupLtMask means for a GCN wave.
    for (u32 lane = 0; lane < 64; ++lane) {
        const u32 below = (u32{1} << (lane & 31)) - 1;
        const bool upper = lane >= 32;
        const u32 low_mask = upper ? ~0u : below;
        const u32 high_mask = upper ? below : 0u;
        const u64 mask = u64(low_mask) | (u64(high_mask) << 32);
        CHECK(mask == (u64{1} << lane) - 1);
    }
}

void FallbackBallotKeepsItsGuestHalf() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    IR::Block* loop_body = shader.Loop([](IR::Block* body) { ComputeShader::Ballot(body); });
    shader.Lower();
    size_t placed = 0;
    for (const IR::Inst& inst : *loop_body) {
        if (inst.GetOpcode() != IR::Opcode::SelectU64) {
            continue;
        }
        const IR::Value shifted = inst.Arg(1);
        const IR::Value host = inst.Arg(2);
        CHECK(!shifted.IsImmediate() && shifted.Inst()->GetOpcode() == IR::Opcode::ShiftLeftLogical64);
        CHECK(!host.IsImmediate() && host.Inst()->GetOpcode() == IR::Opcode::Ballot);
        ++placed;
    }
    CHECK(placed == 1);
    CHECK(Ballots(loop_body) == 1);
    CHECK(Barriers(loop_body) == 0);
    CHECK(shader.info.wave64_fallback_ballot);
    CHECK(Optimization::Wave64BinaryRevision(shader.info) == Optimization::Wave64LoweringRevision);
}

// InverseBallot and BallotFindLsb read a mask by subgroup-local lane: a placed mask would hide the upper half's
// own bits from them, so only the integer user sees the placed ballot.
void FallbackBallotKeepsSubgroupReadersOnTheHostMask() {
    ComputeShader shader;
    IR::Block* loop_body = shader.Loop([](IR::Block* body) {
        IR::IREmitter ir{*body};
        const IR::U1 lane0 =
            ir.IEqual(ir.GetAttributeU32(IR::Attribute::LocalInvocationId), ir.Imm32(0u));
        const IR::U64 mask = ir.Ballot(lane0);
        ir.WriteShared(32, ir.CompositeExtract(ir.UnpackUint2x32(mask), 0), ir.Imm32(0u));
        ir.WriteShared(32, ir.Select(ir.InverseBallot(mask), ir.Imm32(1u), ir.Imm32(0u)), ir.Imm32(4u));
        ir.WriteShared(32, ir.BallotFindLsb(mask), ir.Imm32(8u));
    });
    shader.Lower();
    size_t host_readers = 0, placed_readers = 0;
    for (const IR::Inst& inst : *loop_body) {
        const IR::Opcode op = inst.GetOpcode();
        if (op != IR::Opcode::InverseBallot && op != IR::Opcode::BallotFindLsb &&
            op != IR::Opcode::UnpackUint2x32) {
            continue;
        }
        CHECK(!inst.Arg(0).IsImmediate());
        if (inst.Arg(0).IsImmediate()) {
            continue;
        }
        const IR::Opcode source = inst.Arg(0).Inst()->GetOpcode();
        if (op == IR::Opcode::UnpackUint2x32) {
            placed_readers += source == IR::Opcode::SelectU64;
        } else {
            host_readers += source == IR::Opcode::Ballot;
        }
    }
    CHECK(host_readers == 2 && placed_readers == 1);
    CHECK(Ballots(loop_body) == 1);
    CHECK(shader.info.wave64_fallback_ballot);
}

void MaskedBitCountSeesThePlacedBallot() {
    ComputeShader shader;
    IR::Block* loop_body = shader.Loop([](IR::Block* body) {
        IR::IREmitter ir{*body};
        const IR::U1 exec =
            ir.IEqual(ir.GetAttributeU32(IR::Attribute::LocalInvocationId), ir.Imm32(0u));
        const IR::U64 mask = ir.Ballot(exec);
        const IR::Value parts = ir.UnpackUint2x32(mask);
        const IR::U32 high{
            ir.MaskedBitCount(IR::U32{ir.CompositeExtract(parts, 1)}, ir.Imm32(0u), true)};
        const IR::U32 low{ir.MaskedBitCount(IR::U32{ir.CompositeExtract(parts, 0)}, high, false)};
        ir.WriteShared(32, low, ir.Imm32(0u));
    });
    shader.Lower();
    size_t placed = 0;
    for (const IR::Inst& inst : *loop_body) {
        if (inst.GetOpcode() != IR::Opcode::BitCount32 || inst.Arg(0).IsImmediate()) {
            continue;
        }
        const IR::Inst* value = inst.Arg(0).Inst();
        if (value->GetOpcode() == IR::Opcode::BitwiseAnd32 && !value->Arg(0).IsImmediate()) {
            value = value->Arg(0).Inst();
        }
        if (value->GetOpcode() == IR::Opcode::CompositeExtractU32x2 && !value->Arg(0).IsImmediate()) {
            value = value->Arg(0).Inst();
        }
        if (value->GetOpcode() == IR::Opcode::UnpackUint2x32 && !value->Arg(0).IsImmediate()) {
            value = value->Arg(0).Inst();
        }
        placed += value->GetOpcode() == IR::Opcode::SelectU64;
    }
    CHECK(placed == 2);
    CHECK(shader.info.wave64_masked_bit_count);
    CHECK(Optimization::Wave64BinaryRevision(shader.info) != 0);
}

void UniformBallotIsLowered() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    ComputeShader::Ballot(entry);
    shader.Lower();
    CHECK(Barriers(entry) == 3);
    CHECK(Ballots(entry) == 0);
    CHECK(std::ranges::count_if(*entry, [](const IR::Inst& inst) {
        return inst.GetOpcode() == IR::Opcode::SharedAtomicOr32;
    }) == 1);
}

void LoweredShadersGetANewBinaryRevision() {
    ComputeShader lowered;
    IR::Block* entry = lowered.Block();
    ComputeShader::Ballot(entry);
    CHECK(Optimization::Wave64BinaryRevision(lowered.info) == 0);
    lowered.Lower();
    CHECK(!lowered.info.wave64_divergent_ballot);
    CHECK(Optimization::Wave64BinaryRevision(lowered.info) == Optimization::Wave64LoweringRevision);

    ComputeShader partial;
    partial.runtime.hw.cs.workgroup_size = {96, 1, 1};
    IR::Block* partial_entry = partial.Block();
    ComputeShader::Ballot(partial_entry);
    partial.Lower();
    CHECK(Optimization::Wave64BinaryRevision(partial.info) ==
          Optimization::Wave64LoweringRevision);

    ComputeShader plain;
    plain.Block();
    plain.Lower();
    CHECK(Optimization::Wave64BinaryRevision(plain.info) == 0);
}

u32 EvaluateScratchAddress(IR::Value value, u32 invocation) {
    if (value.IsImmediate()) {
        return value.U32();
    }
    const IR::Inst& inst = *value.Inst();
    if (inst.GetOpcode() == IR::Opcode::GetAttributeU32) {
        CHECK(inst.Arg(0).Attribute() == IR::Attribute::LocalInvocationIndex);
        return invocation;
    }
    const u32 lhs = EvaluateScratchAddress(inst.Arg(0), invocation);
    const u32 rhs = EvaluateScratchAddress(inst.Arg(1), invocation);
    switch (inst.GetOpcode()) {
    case IR::Opcode::IAdd32:
        return lhs + rhs;
    case IR::Opcode::BitwiseAnd32:
        return lhs & rhs;
    case IR::Opcode::ShiftLeftLogical32:
        return lhs << rhs;
    case IR::Opcode::ShiftRightLogical32:
        return lhs >> rhs;
    default:
        CHECK(false);
        return 0;
    }
}

void MultipleWavePairsAndPartialWorkgroups() {
    constexpr u32 shared_bytes = 12;
    constexpr u32 scratch_base = 16;
    for (u32 threads : {33u, 64u, 65u, 96u, 128u, 1024u}) {
        ComputeShader shader;
        shader.runtime.hw.cs.workgroup_size = {threads, 1, 1};
        shader.runtime.hw.cs.shared_memory_size = shared_bytes;
        IR::Block* entry = shader.Block();
        ComputeShader::Ballot(entry);
        ComputeShader::Ballot(entry);
        shader.Lower();
        CHECK(Barriers(entry) == 6);
        const u32 scratch_end = shared_bytes + shader.info.shared_memory_scratch_size;
        CHECK(scratch_end == scratch_base + ((threads + 63) / 64) * 8);
        u32 loads = 0;
        for (const IR::Inst& inst : *entry) {
            if (inst.GetOpcode() != IR::Opcode::LoadSharedU32) {
                continue;
            }
            for (u32 invocation = 0; invocation < threads; ++invocation) {
                const u32 address = EvaluateScratchAddress(inst.Arg(0), invocation);
                CHECK(address == scratch_base + (invocation / 64) * 8 + (loads % 2) * 4);
                CHECK(address + 4 <= scratch_end);
            }
            ++loads;
        }
        CHECK(loads == 4);
    }
}

void BallotSpirv() {
    for (u32 subgroup : {32u, 64u}) {
        for (bool divergent : {false, true}) {
            ComputeShader shader;
            shader.profile.subgroup_size = subgroup;
            shader.runtime.hw.cs.shared_memory_size = 8;
            IR::Block* entry = shader.Block();
            if (divergent) {
                shader.If(entry, [](IR::IREmitter& ir) {
                    const auto lane = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
                    return ir.ILessThan(lane, ir.Imm32(48u), false);
                }, [](IR::Block* inner) { ComputeShader::Ballot(inner); });
            } else {
                ComputeShader::Ballot(entry);
            }
            shader.Lower();
            const auto spirv = shader.Emit();
            CHECK(spirv.size() > 5 && spirv[0] == spv::MagicNumber);
            size_t ballots = 0;
            size_t barriers = 0;
            std::vector<u32> true_targets;
            u32 block = 0;
            u32 ballot_block = 0;
            for (size_t i = 5; i < spirv.size();) {
                const size_t words = spirv[i] >> 16;
                if (words == 0 || words > spirv.size() - i) {
                    CHECK(false);
                    break;
                }
                const auto opcode = spv::Op(spirv[i] & 0xffff);
                if (opcode == spv::Op::OpGroupNonUniformBallot) {
                    ++ballots;
                    ballot_block = block;
                } else if (opcode == spv::Op::OpControlBarrier) {
                    ++barriers;
                } else if (opcode == spv::Op::OpBranchConditional) {
                    true_targets.push_back(spirv[i + 2]);
                } else if (opcode == spv::Op::OpLabel) {
                    block = spirv[i + 1];
                }
                i += words;
            }
            CHECK(ballots == (subgroup == 64 ? 1 : 0));
            CHECK(barriers == (subgroup == 32 ? 3 : 0));
            CHECK((std::ranges::find(true_targets, ballot_block) != true_targets.end()) ==
                  (subgroup == 64 && divergent));
            CHECK(Optimization::LegacyWave64SpirvNeedsRecompile(spirv) == (subgroup == 64));
        }
    }
}

void DivergentMaskAndLaneRankReference() {
    struct Case {
        u64 exec;
        u64 predicate;
        u64 expected;
    };
    for (const auto& [exec, predicate, expected] : {
             Case{0, ~u64{0}, 0},
             Case{1, 1, 1},
             Case{0x00000000ffffffff, ~u64{0}, 0x00000000ffffffff},
             Case{0xffffffff00000000, ~u64{0}, 0xffffffff00000000},
             Case{0x0000ffffffffffff, 0x5555555555555555, 0x0000555555555555},
         }) {
        u64 gcn = 0;
        for (u32 lane = 0; lane < 64; ++lane) {
            const u64 bit = u64{1} << lane;
            if ((exec & bit) && (predicate & bit)) {
                gcn |= bit;
            }
        }
        CHECK(gcn == expected);
        for (u32 lane = 0; lane < 64; ++lane) {
            if ((gcn & (u64{1} << lane)) == 0) {
                continue;
            }
            const u32 subgroup_ballot = u32(gcn >> (lane & 32));
            const auto subgroup_rank = std::popcount(subgroup_ballot & ((u32{1} << (lane & 31)) - 1));
            const auto wave_rank = std::popcount(gcn & ((u64{1} << lane) - 1));
            const auto missing = lane < 32 ? 0 : std::popcount(u32(gcn));
            CHECK(wave_rank - subgroup_rank == missing);
            CHECK((subgroup_rank != wave_rank) == (missing != 0));
        }
    }
}

void UniformConditionsStillLower() {
    const Condition workgroup = [](IR::IREmitter& ir) {
        return ir.IEqual(ir.GetAttributeU32(IR::Attribute::WorkgroupId), ir.Imm32(0u));
    };
    const Condition read_only_load = [](IR::IREmitter& ir) {
        return ir.IEqual(IR::U32{ir.LoadBufferU32(1, ir.Imm32(ReadOnlyBuffer), ir.Imm32(0u), {})}, ir.Imm32(1u));
    };
    for (const Condition* cond : {&workgroup, &read_only_load}) {
        ComputeShader shader;
        IR::Block* entry = shader.Block();
        IR::Block* body = shader.If(entry, *cond, [](IR::Block* inner) { ComputeShader::Ballot(inner); });
        shader.Lower();
        CHECK(Barriers(body) == 3);
    }
}

// ALN-XXJJ7R: conditions that differ between the invocations of one workgroup. Before, only lane and invocation ids
// counted, so a Ballot under any of these got a workgroup barrier only part of the workgroup reaches (a GPU hang).
void DivergentConditionsKeepBarriersOut() {
    MovesOutsideDivergentBranch("local invocation id", [](IR::IREmitter& ir) {
        return ir.IEqual(ir.GetAttributeU32(IR::Attribute::LocalInvocationId), ir.Imm32(3u));
    });
    MovesOutsideDivergentBranch("per-lane buffer atomic", [](IR::IREmitter& ir) {
        const IR::U32 slot{ir.BufferAtomicIAdd(ir.Imm32(WrittenBuffer), ir.Imm32(0u), ir.Imm32(1u), {})};
        return ir.ILessThan(slot, ir.Imm32(256u), false);
    });
    MovesOutsideDivergentBranch("GDS append index", [](IR::IREmitter& ir) {
        const IR::U32 index = ir.DataAppend(ir.Imm32(0u));
        index.Inst()->SetArg(1, ir.Imm1(true));
        return ir.ILessThan(index, ir.Imm32(512u), false);
    });
    MovesOutsideDivergentBranch("shared atomic", [](IR::IREmitter& ir) {
        const IR::U32 count{ir.SharedAtomicIAdd(ir.Imm32(0u), ir.Imm32(1u), false)};
        return ir.IEqual(count, ir.Imm32(0u));
    });
    MovesOutsideDivergentBranch("shared memory read", [](IR::IREmitter& ir) {
        return ir.IEqual(IR::U32{ir.LoadShared(32, false, ir.Imm32(0u))}, ir.Imm32(0u));
    });
    MovesOutsideDivergentBranch("masked bit count", [](IR::IREmitter& ir) {
        const IR::U32 rank{ir.MaskedBitCount(ir.Imm32(0xffffffffu), ir.Imm32(0u), false)};
        return ir.IEqual(rank, ir.Imm32(0u));
    });
    MovesOutsideDivergentBranch("wave-uniform value", [](IR::IREmitter& ir) {
        return ir.IEqual(ir.ReadFirstLane(ir.Imm32(7u)), ir.Imm32(7u));
    });
    MovesOutsideDivergentBranch("load from a written buffer", [](IR::IREmitter& ir) {
        return ir.IEqual(IR::U32{ir.LoadBufferU32(1, ir.Imm32(WrittenBuffer), ir.Imm32(0u), {})}, ir.Imm32(1u));
    });
}

// A uniform branch around a divergent one: only the Ballot outside the divergent branch is lowered.
void NestedDivergence() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    IR::Block* inner = nullptr;
    IR::Block* outer = shader.If(
        entry,
        [](IR::IREmitter& ir) { return ir.IEqual(ir.GetAttributeU32(IR::Attribute::WorkgroupId), ir.Imm32(0u)); },
        [&](IR::Block* outer_body) {
            ComputeShader::Ballot(outer_body);
            inner = shader.If(
                outer_body,
                [](IR::IREmitter& ir) {
                    const IR::U32 slot{ir.BufferAtomicIAdd(ir.Imm32(WrittenBuffer), ir.Imm32(0u), ir.Imm32(1u), {})};
                    return ir.ILessThan(slot, ir.Imm32(64u), false);
                },
                [](IR::Block* inner_body) { ComputeShader::Ballot(inner_body); });
        });
    shader.Lower();
    CHECK(Barriers(outer) == 3);
    CHECK(inner && Barriers(inner) == 0 && Ballots(inner) == 1);
    CHECK(Barriers(shader) == 3);
}

void BallotAfterReconvergenceIsHoisted() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    IR::IREmitter pre{*entry};
    const IR::U1 predicate =
        pre.ILessThan(pre.GetAttributeU32(IR::Attribute::LocalInvocationId), pre.Imm32(16u), false);
    IR::Block* body = shader.If(
        entry,
        [](IR::IREmitter& ir) {
            return ir.ILessThan(ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex),
                                ir.Imm32(48u), false);
        },
        [&](IR::Block* inner) {
            IR::IREmitter ir{*inner};
            const IR::U64 mask = ir.Ballot(predicate);
            ir.WriteShared(32, IR::U32{ir.CompositeExtract(ir.UnpackUint2x32(mask), 0)},
                           ir.Imm32(0u));
        });
    shader.Lower();
    CHECK(Ballots(entry) == 0);
    CHECK(Ballots(body) == 0);
    CHECK(Barriers(entry) == 3);
    CHECK(Barriers(shader) == 3);
    CHECK(shader.info.wave64_divergent_ballot);
    CHECK(shader.info.shared_memory_scratch_size == 8);
    CHECK(Optimization::Wave64BinaryRevision(shader.info) ==
          Optimization::Wave64LoweringRevision);
}

void NestedDivergentBallotsShareTheRendezvous() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    IR::IREmitter pre{*entry};
    const IR::U1 outer_cond =
        pre.ILessThan(pre.GetAttributeU32(IR::Attribute::LocalInvocationIndex), pre.Imm32(48u), false);
    const IR::U1 inner_cond =
        pre.ILessThan(pre.GetAttributeU32(IR::Attribute::LocalInvocationId), pre.Imm32(4u), false);
    const IR::U1 predicate =
        pre.ILessThan(pre.GetAttributeU32(IR::Attribute::LocalInvocationId), pre.Imm32(2u), false);
    IR::Block* outer_body = nullptr;
    IR::Block* inner_body = nullptr;
    shader.If(entry, [&](IR::IREmitter&) { return outer_cond; }, [&](IR::Block* body) {
        outer_body = body;
        shader.If(body, [&](IR::IREmitter&) { return inner_cond; }, [&](IR::Block* inner) {
            inner_body = inner;
            IR::IREmitter ir{*inner};
            const IR::U64 mask = ir.Ballot(predicate);
            ir.WriteShared(32, IR::U32{ir.CompositeExtract(ir.UnpackUint2x32(mask), 0)},
                           ir.Imm32(0u));
        });
    });
    shader.Lower();
    CHECK(Ballots(entry) == 0);
    CHECK(outer_body && Ballots(outer_body) == 0);
    CHECK(inner_body && Ballots(inner_body) == 0);
    CHECK(Barriers(entry) == 3);
    CHECK(Barriers(shader) == 3);
}

void BallotInsideLoopStaysSubgroupWide() {
    for (u32 subgroup : {32u, 64u}) {
        ComputeShader shader;
        shader.profile.subgroup_size = subgroup;
        shader.Block();
        IR::Block* loop_body = shader.Loop(
            [](IR::Block* body) { ComputeShader::Ballot(body); });
        shader.Lower();
        CHECK(Barriers(shader) == 0);
        CHECK(Ballots(loop_body) == 1);
        CHECK(!shader.info.wave64_divergent_ballot);
    }
}

void GuardedLoadStaysInItsBranch() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    IR::Block* body = shader.If(
        entry,
        [](IR::IREmitter& ir) {
            return ir.ILessThan(ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex),
                                ir.Imm32(48u), false);
        },
        [](IR::Block* inner) {
            IR::IREmitter ir{*inner};
            const IR::U32 index = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
            const IR::U32 loaded{ir.LoadBufferU32(1, ir.Imm32(ReadOnlyBuffer), index, {})};
            const IR::U64 mask = ir.Ballot(ir.INotEqual(loaded, ir.Imm32(0u)));
            ir.WriteShared(32, ir.CompositeExtract(ir.UnpackUint2x32(mask), 0), ir.Imm32(0u));
        });
    shader.Lower();
    CHECK(Barriers(shader) == 0 && Ballots(body) == 1);
    CHECK(std::ranges::none_of(*entry, [](const IR::Inst& inst) {
        return inst.GetOpcode() == IR::Opcode::LoadBufferU32;
    }));
}

void SharedMemoryLimitPreventsExchange() {
    ComputeShader shader;
    shader.runtime.hw.cs.shared_memory_size = shader.profile.max_shared_memory_size - 4;
    IR::Block* entry = shader.Block();
    ComputeShader::Ballot(entry);
    shader.Lower();
    CHECK(Barriers(shader) == 0 && Ballots(entry) == 1);
    CHECK(shader.info.shared_memory_scratch_size == 0);
    CHECK(shader.info.wave64_fallback_ballot);
    CHECK(Optimization::Wave64BinaryRevision(shader.info) == Optimization::Wave64LoweringRevision);
}

void BallotAfterLoopIsHoisted() {
    ComputeShader shader;
    shader.Block();
    IR::Block* loop_body = shader.Loop([](IR::Block* body) { ComputeShader::Ballot(body); });
    IR::Block* merge = shader.program.blocks.back();
    IR::IREmitter pre{*merge};
    const IR::U1 predicate =
        pre.ILessThan(pre.GetAttributeU32(IR::Attribute::LocalInvocationId), pre.Imm32(3u), false);
    IR::Block* body = shader.If(
        merge,
        [](IR::IREmitter& ir) {
            return ir.ILessThan(ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex),
                                ir.Imm32(48u), false);
        },
        [&](IR::Block* inner) {
            IR::IREmitter ir{*inner};
            const IR::U64 mask = ir.Ballot(predicate);
            ir.WriteShared(32, IR::U32{ir.CompositeExtract(ir.UnpackUint2x32(mask), 0)},
                           ir.Imm32(0u));
        });
    shader.Lower();
    CHECK(Ballots(loop_body) == 1);
    CHECK(Ballots(merge) == 0);
    CHECK(Ballots(body) == 0);
    CHECK(Barriers(merge) == 3);
    CHECK(Barriers(shader) == 3);
}

void UnsupportedSubgroupsAreNotLowered() {
    for (u32 subgroup : {8u, 16u}) {
        ComputeShader shader;
        shader.profile.subgroup_size = subgroup;
        IR::Block* entry = shader.Block();
        ComputeShader::Ballot(entry);
        shader.Lower();
        CHECK(Barriers(shader) == 0);
        CHECK(Ballots(entry) == 1);
        CHECK(shader.info.shared_memory_scratch_size == 0);
        CHECK(!shader.info.wave64_divergent_ballot);
        CHECK(Optimization::Wave64BinaryRevision(shader.info) == 0);
    }
}

void DivergentBallotSpirvKeepsTheBallotConverged() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    IR::IREmitter pre{*entry};
    const IR::U1 predicate =
        pre.ILessThan(pre.GetAttributeU32(IR::Attribute::LocalInvocationId), pre.Imm32(16u), false);
    shader.If(entry,
              [](IR::IREmitter& ir) {
                  return ir.ILessThan(ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex),
                                      ir.Imm32(48u), false);
              },
              [&](IR::Block* inner) {
                  IR::IREmitter ir{*inner};
                  const IR::U64 mask = ir.Ballot(predicate);
                  ir.WriteShared(32, IR::U32{ir.CompositeExtract(ir.UnpackUint2x32(mask), 0)},
                                 ir.Imm32(0u));
              });
    shader.Lower();
    const auto spirv = shader.Emit();
    CHECK(spirv.size() > 5 && spirv[0] == spv::MagicNumber);
    size_t atomics = 0;
    std::vector<u32> barrier_blocks;
    std::vector<u32> true_targets;
    u32 block = 0;
    for (size_t i = 5; i < spirv.size();) {
        const size_t words = spirv[i] >> 16;
        if (words == 0 || words > spirv.size() - i) {
            CHECK(false);
            break;
        }
        const auto opcode = spv::Op(spirv[i] & 0xffff);
        if (opcode == spv::Op::OpAtomicOr) {
            ++atomics;
        } else if (opcode == spv::Op::OpControlBarrier) {
            barrier_blocks.push_back(block);
        } else if (opcode == spv::Op::OpBranchConditional) {
            true_targets.push_back(spirv[i + 2]);
        } else if (opcode == spv::Op::OpLabel) {
            block = spirv[i + 1];
        }
        i += words;
    }
    CHECK(atomics == 1);
    CHECK(barrier_blocks.size() == 3);
    for (u32 barrier_block : barrier_blocks) {
        CHECK(std::ranges::find(true_targets, barrier_block) == true_targets.end());
    }
}

void BallotAndReadLaneAfterReconvergence() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    const auto lane = [](IR::IREmitter& ir) {
        return ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
    };
    shader.If(entry, [&](IR::IREmitter& ir) {
        return ir.ILessThan(lane(ir), ir.Imm32(33u), false);
    }, [](IR::Block* inner) { ComputeShader::Ballot(inner); });
    IR::Block* merge = shader.program.blocks.back();
    ComputeShader::Ballot(merge);
    IR::IREmitter ir{*merge};
    const IR::U32 read = ir.ReadLane(lane(ir), ir.Imm32(47u));
    ir.WriteShared(32, read, ir.Imm32(0u));
    shader.Lower();
    CHECK(Barriers(merge) == 5);
    CHECK(Barriers(shader) == 8);
    const auto read_lane = std::ranges::find_if(merge->rbegin(), merge->rend(), [](const IR::Inst& inst) {
        return inst.GetOpcode() == IR::Opcode::LoadSharedU32;
    });
    CHECK(read_lane != merge->rend() && EvaluateScratchAddress(read_lane->Arg(0), 47) == 0);
}

struct AppendIdiom {
    IR::Inst* append;
    IR::Inst* index;
};

AppendIdiom EmitAppendIdiom(IR::Block* block) {
    IR::IREmitter ir{*block};
    const IR::U1 exec = ir.ILessThan(ir.GetAttributeU32(IR::Attribute::LocalInvocationId), ir.Imm32(48u), false);
    const IR::U64 mask{ir.Ballot(exec)};
    const IR::Value parts{ir.UnpackUint2x32(mask)};
    const IR::U32 high{ir.MaskedBitCount(IR::U32{ir.CompositeExtract(parts, 1)}, ir.Imm32(0u), true)};
    const IR::U32 append{ir.DataAppend(ir.Imm32(4u))};
    append.Inst()->SetArg(1, exec);
    const IR::U32 rank{ir.MaskedBitCount(IR::U32{ir.CompositeExtract(parts, 0)}, high, false)};
    const IR::U32 index{ir.IAdd(append, rank)};
    ir.WriteShared(32, index, ir.Imm32(0u));
    ir.WriteShared(32, ir.IMul(rank, ir.Imm32(0x19660du)), ir.Imm32(4u));
    return {append.Inst(), index.Inst()};
}

bool DependsOnBallot(const IR::Value& value) {
    return !value.IsImmediate() &&
           IR::BreadthFirstSearch(value.Inst(), [](const IR::Inst* inst) -> std::optional<bool> {
               if (inst->GetOpcode() == IR::Opcode::Ballot) {
                   return true;
               }
               return std::nullopt;
           }).value_or(false);
}

// The GDS append index stays independent of the ballot used for the particle seed.
void ReportAppendIdiomStaysSafe() {
    ComputeShader shader;
    const auto lane_branch = [](IR::IREmitter& ir) {
        return ir.ILessThan(ir.GetAttributeU32(IR::Attribute::LocalInvocationId), ir.Imm32(60u), false);
    };
    std::vector<AppendIdiom> idioms;
    std::vector<IR::Block*> bodies;
    IR::Block* entry = shader.Block();
    shader.If(entry, lane_branch, [&](IR::Block* outer) {
        shader.If(outer, lane_branch, [&](IR::Block* inner) {
            idioms.push_back(EmitAppendIdiom(inner));
            bodies.push_back(inner);
            bodies.push_back(shader.Loop([&](IR::Block* loop_body) { idioms.push_back(EmitAppendIdiom(loop_body)); }));
        });
    });

    for (const AppendIdiom& idiom : idioms) {
        Optimization::RemoveAppendBufferLaneOffset(*idiom.append);
    }
    shader.Lower();

    CHECK(idioms.size() == 2);
    CHECK(Barriers(shader) == 3);
    for (const AppendIdiom& idiom : idioms) {
        CHECK(!DependsOnBallot(IR::Value{idiom.index}));
        CHECK(idiom.index->Arg(0) == IR::Value{idiom.append});
    }
    CHECK(Barriers(bodies[0]) == 0 && Ballots(bodies[0]) == 0);
    CHECK(Barriers(bodies[1]) == 0 && Ballots(bodies[1]) == 1);
    const auto repeat = std::ranges::find_if(shader.program.syntax_list,
                                             [](const Node& node) { return node.type == Node::Type::Repeat; });
    CHECK(repeat != shader.program.syntax_list.end() && !DependsOnBallot(repeat->data.repeat.cond));
}

// Dumps production SPIR-V for a physical-GPU probe. The probe is external and headless; the suite
// itself never needs a GPU.
enum class ProbeGuard { None, Lower48, Upper16, Lower32, Upper32, Nested };
enum class ProbePred { All, Lower48, Upper48, Even, LaneZero, InBody };
enum class ProbeKind { Ballot, ReadLane };

IR::U1 ProbePredicate(IR::IREmitter& ir, const IR::U32& lane, ProbePred pred) {
    switch (pred) {
    case ProbePred::All:
        return ir.ILessThan(lane, ir.Imm32(64u), false);
    case ProbePred::Lower48:
        return ir.ILessThan(lane, ir.Imm32(48u), false);
    case ProbePred::Upper48:
        return ir.ILessThan(ir.Imm32(47u), lane, false);
    case ProbePred::Even:
        return ir.IEqual(ir.BitwiseAnd(lane, ir.Imm32(1u)), ir.Imm32(0u));
    case ProbePred::LaneZero:
        return ir.IEqual(lane, ir.Imm32(0u));
    case ProbePred::InBody:
        break;
    }
    return ir.ILessThan(lane, ir.Imm32(64u), false);
}

IR::U1 ProbeGuardCondition(IR::IREmitter& ir, const IR::U32& lane, ProbeGuard guard) {
    switch (guard) {
    case ProbeGuard::None:
    case ProbeGuard::Nested:
        return ir.ILessThan(lane, ir.Imm32(48u), false);
    case ProbeGuard::Lower48:
        return ir.ILessThan(lane, ir.Imm32(48u), false);
    case ProbeGuard::Upper16:
        return ir.ILessThan(ir.Imm32(15u), lane, false);
    case ProbeGuard::Lower32:
        return ir.ILessThan(lane, ir.Imm32(32u), false);
    case ProbeGuard::Upper32:
        return ir.ILessThan(ir.Imm32(31u), lane, false);
    }
    return ir.ILessThan(lane, ir.Imm32(48u), false);
}

void EmitProbeBody(IR::Block* block, const IR::Value& index, const IR::U32& lane,
                   const IR::U1& predicate, bool predicate_in_body) {
    IR::IREmitter ir{*block};
    const IR::U1 pred =
        predicate_in_body ? ir.ILessThan(lane, ir.Imm32(48u), false) : predicate;
    const IR::U64 mask = ir.Ballot(pred);
    const IR::Value parts = ir.UnpackUint2x32(mask);
    const IR::U32 low{ir.CompositeExtract(parts, 0)};
    const IR::U32 high{ir.CompositeExtract(parts, 1)};
    const IR::U32 high_rank = ir.MaskedBitCount(high, ir.Imm32(0u), true);
    const IR::U32 rank = ir.MaskedBitCount(low, high_rank, false);
    const IR::U32 base = ir.IMul(IR::U32{index}, ir.Imm32(4u));
    const IR::Value handle{ir.Imm32(0u)};
    ir.StoreBufferU32(1, handle, ir.IAdd(base, ir.Imm32(0u)), low, {});
    ir.StoreBufferU32(1, handle, ir.IAdd(base, ir.Imm32(1u)), high, {});
    ir.StoreBufferU32(1, handle, ir.IAdd(base, ir.Imm32(2u)), rank, {});
    ir.StoreBufferU32(1, handle, ir.IAdd(base, ir.Imm32(3u)),
                      IR::U32{ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex)}, {});
}

void EmitProbeReadLane(IR::Block* block, const IR::Value& index) {
    IR::IREmitter ir{*block};
    const IR::U32 value = ir.ReadLane(IR::U32{index}, ir.Imm32(47u));
    ir.StoreBufferU32(1, ir.Imm32(0u), ir.IMul(IR::U32{index}, ir.Imm32(4u)), value, {});
}

void DumpProbeShaders(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory);
    struct Case {
        const char* name;
        u32 threads;
        ProbeGuard guard;
        ProbePred pred;
        ProbeKind kind;
    };
    const Case cases[] = {
        {"both-halves-64", 64, ProbeGuard::Lower48, ProbePred::All, ProbeKind::Ballot},
        {"lower-half-64", 64, ProbeGuard::Lower32, ProbePred::All, ProbeKind::Ballot},
        {"upper-half-64", 64, ProbeGuard::Upper32, ProbePred::All, ProbeKind::Ballot},
        {"upper-range-64", 64, ProbeGuard::Upper16, ProbePred::All, ProbeKind::Ballot},
        {"no-guard-even-64", 64, ProbeGuard::None, ProbePred::Even, ProbeKind::Ballot},
        {"lane-zero-64", 64, ProbeGuard::None, ProbePred::LaneZero, ProbeKind::Ballot},
        {"no-active-lanes-64", 64, ProbeGuard::Lower32, ProbePred::Upper48, ProbeKind::Ballot},
        {"lower-pred-64", 64, ProbeGuard::None, ProbePred::Lower48, ProbeKind::Ballot},
        {"upper-pred-64", 64, ProbeGuard::None, ProbePred::Upper48, ProbeKind::Ballot},
        {"both-halves-128", 128, ProbeGuard::Lower48, ProbePred::All, ProbeKind::Ballot},
        {"upper-half-128", 128, ProbeGuard::Upper16, ProbePred::All, ProbeKind::Ballot},
        {"partial-33", 33, ProbeGuard::Lower48, ProbePred::All, ProbeKind::Ballot},
        {"partial-96", 96, ProbeGuard::Lower48, ProbePred::All, ProbeKind::Ballot},
        {"nested-64", 64, ProbeGuard::Nested, ProbePred::All, ProbeKind::Ballot},
        {"readlane-64", 64, ProbeGuard::None, ProbePred::All, ProbeKind::ReadLane},
        {"readlane-128", 128, ProbeGuard::None, ProbePred::All, ProbeKind::ReadLane},
        {"readlane-96", 96, ProbeGuard::None, ProbePred::All, ProbeKind::ReadLane},
        {"unsupported-predicate-64", 64, ProbeGuard::Lower48, ProbePred::InBody, ProbeKind::Ballot},
        {"unsupported-predicate-1024", 1024, ProbeGuard::Lower48, ProbePred::InBody, ProbeKind::Ballot},
    };
    std::ofstream manifest{directory / "cases.txt"};
    for (const Case& c : cases) {
        ComputeShader shader;
        shader.runtime.hw.cs.workgroup_size = {c.threads, 1, 1};
        IR::Block* entry = shader.Block();
        IR::IREmitter pre{*entry};
        const IR::U32 index = pre.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
        const IR::U32 lane = pre.BitwiseAnd(index, pre.Imm32(63u));
        if (c.kind == ProbeKind::ReadLane) {
            EmitProbeReadLane(entry, index);
            shader.Lower();
            const std::vector<u32> spirv = shader.EmitProbe();
            std::ofstream file{directory / (std::string(c.name) + ".spv"), std::ios::binary};
            file.write(reinterpret_cast<const char*>(spirv.data()),
                       static_cast<std::streamsize>(spirv.size() * sizeof(u32)));
            manifest << c.name << ' ' << c.threads << ' ' << static_cast<int>(c.guard) << ' '
                     << static_cast<int>(c.pred) << " 1 " << static_cast<int>(c.kind) << '\n';
            continue;
        }
        const bool predicate_in_body = c.pred == ProbePred::InBody;
        const IR::U1 predicate =
            predicate_in_body ? IR::U1{} : ProbePredicate(pre, lane, c.pred);
        const IR::U1 guard = ProbeGuardCondition(pre, lane, c.guard);
        const IR::U1 inner = pre.ILessThan(pre.Imm32(15u), lane, false);
        const auto body = [&](IR::Block* block) {
            EmitProbeBody(block, index, lane, predicate, predicate_in_body);
        };
        if (c.guard == ProbeGuard::None) {
            body(entry);
        } else if (c.guard == ProbeGuard::Nested) {
            shader.If(entry, [&](IR::IREmitter&) { return guard; }, [&](IR::Block* outer) {
                shader.If(outer, [&](IR::IREmitter&) { return inner; }, body);
            });
        } else {
            shader.If(entry, [&](IR::IREmitter&) { return guard; }, body);
        }
        shader.Lower();
        const std::vector<u32> spirv = shader.EmitProbe();
        std::ofstream file{directory / (std::string(c.name) + ".spv"), std::ios::binary};
        file.write(reinterpret_cast<const char*>(spirv.data()),
                   static_cast<std::streamsize>(spirv.size() * sizeof(u32)));
        manifest << c.name << ' ' << c.threads << ' ' << static_cast<int>(c.guard) << ' '
                 << static_cast<int>(c.pred) << ' ' << (shader.info.shared_memory_scratch_size != 0) << ' '
                 << static_cast<int>(c.kind) << '\n';
    }
}

void MaskedBitCountIsLoweredWithoutAWave64Ballot() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    IR::Block* body = shader.If(
        entry,
        [](IR::IREmitter& ir) {
            return ir.ILessThan(ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex),
                                ir.Imm32(48u), false);
        },
        [](IR::Block* inner) { EmitAppendIdiom(inner); });
    shader.Lower();
    CHECK(shader.info.wave64_divergent_ballot);
    CHECK(Barriers(shader) == 3);
    CHECK(Ballots(body) == 0);
    size_t mbcnt = 0;
    for (const IR::Block* block : shader.program.blocks) {
        for (const IR::Inst& inst : *block) {
            mbcnt += inst.GetOpcode() == IR::Opcode::MaskedBitCount32;
        }
    }
    CHECK(mbcnt == 0);
}

void NativeSubgroup64LowersMaskedBitCountWithoutBarriers() {
    ComputeShader shader;
    shader.profile.subgroup_size = 64;
    IR::Block* entry = shader.Block();
    IR::IREmitter ir{*entry};
    const IR::U64 mask = ir.Ballot(ir.ILessThan(ir.GetAttributeU32(IR::Attribute::LocalInvocationId),
                                                ir.Imm32(4u), false));
    const IR::Value parts = ir.UnpackUint2x32(mask);
    (void)ir.MaskedBitCount(IR::U32{ir.CompositeExtract(parts, 0)}, ir.Imm32(0u), false);
    shader.Lower();
    CHECK(Barriers(shader) == 0);
    CHECK(Ballots(entry) == 1);
    size_t mbcnt = 0;
    for (const IR::Inst& inst : *entry) {
        mbcnt += inst.GetOpcode() == IR::Opcode::MaskedBitCount32;
    }
    CHECK(mbcnt == 0);
    CHECK(Optimization::Wave64BinaryRevision(shader.info) == 0);
}

} // namespace

static void PhiSelectingConstantsKeepsReadLaneSubgroupLocal() {
    ComputeShader shader;
    IR::Block* entry = shader.Block();
    const auto lane_predicate = [](IR::IREmitter& ir) {
        return ir.ILessThan(ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex), ir.Imm32(32u), false);
    };
    IR::Block* first_body = shader.If(entry, lane_predicate, [](IR::Block*) {});
    IR::Block* merge = shader.program.blocks.back();
    auto& selected = *merge->PrependNewInst(merge->begin(), IR::Opcode::Phi);
    selected.SetFlags(IR::Type::U32);
    selected.AddPhiOperand(entry, IR::Value{0u});
    selected.AddPhiOperand(first_body, IR::Value{1u});
    const auto phi_predicate = [&](IR::IREmitter& ir) {
        return ir.IEqual(IR::U32{IR::Value{&selected}}, ir.Imm32(1u));
    };
    IR::Block* body = shader.If(merge, phi_predicate, [](IR::Block* block) {
        IR::IREmitter ir{*block};
        const auto index = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
        ir.WriteShared(32, ir.ReadLane(index, ir.Imm32(47u)), ir.Imm32(0u));
    });
    shader.Lower();
    CHECK(Barriers(shader) == 0);
    CHECK(std::ranges::any_of(*body, [](const auto& inst) { return inst.GetOpcode() == IR::Opcode::ReadLane; }));
}

// The rank of an append under a loaded condition reaches the merge; what is read there is the branch that has one, or
// the one that has none.
void RankAfterTheBranch(ComputeShader& shader, u32 subgroup, bool read) {
    shader.profile.subgroup_size = subgroup;
    IR::Block* entry = shader.Block();
    IR::IREmitter pre{*entry};
    const IR::U32 lane = pre.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
    const IR::U1 taken =
        pre.INotEqual(IR::U32{pre.LoadBufferU32(1, pre.Imm32(ReadOnlyBuffer), lane, {})}, pre.Imm32(0u));
    IR::U32 rank;
    IR::Block* body = shader.If(entry, [&](IR::IREmitter&) { return taken; }, [&](IR::Block* inner) {
        IR::IREmitter ir{*inner};
        const IR::U32 loaded{ir.LoadBufferU32(1, ir.Imm32(ReadOnlyBuffer), lane, {})};
        const IR::Value parts = ir.UnpackUint2x32(ir.Ballot(ir.INotEqual(loaded, ir.Imm32(1u))));
        const IR::U32 high = ir.MaskedBitCount(IR::U32{ir.CompositeExtract(parts, 1)}, ir.Imm32(0u), true);
        rank = ir.MaskedBitCount(IR::U32{ir.CompositeExtract(parts, 0)}, high, false);
    });
    IR::Block* merge = shader.program.blocks.back();
    auto& kept = *merge->PrependNewInst(merge->begin(), IR::Opcode::Phi);
    kept.SetFlags(IR::Type::U32);
    kept.AddPhiOperand(entry, IR::Value{7u});
    kept.AddPhiOperand(body, rank);
    shader.If(merge, [&](IR::IREmitter& ir) { return read ? taken : ir.LogicalNot(taken); }, [&](IR::Block* reader) {
        IR::IREmitter{*reader}.WriteShared(32, IR::U32{IR::Value{&kept}}, lane);
    });
}

size_t AllBallots(const ComputeShader& shader) {
    size_t count = 0;
    for (const IR::Block* block : shader.program.blocks) {
        count += Ballots(block);
    }
    return count;
}

// tools/test.ps1 -Filter Wave64Ballot: which translation each subgroup width gets, the same on every platform.
void StrategyOfEachSubgroupWidth() {
    using Common::LaneMasks;
    for (const u32 subgroup : {8u, 16u, 32u, 64u, 128u}) {
        const bool native = subgroup >= 64;
        ComputeShader unread;
        RankAfterTheBranch(unread, subgroup, false);
        unread.Lower();
        CHECK(unread.info.lane_masks == (native ? LaneMasks::None : LaneMasks::Unread));
        CHECK(AllBallots(unread) == (native ? 1 : 0));
        CHECK(Barriers(unread) == 0 && unread.info.shared_memory_scratch_size == 0);
        CHECK(!unread.info.wave64_fallback_ballot);
        CHECK(Optimization::Wave64BinaryRevision(unread.info) == (native ? 0 : Optimization::Wave64LoweringRevision));

        ComputeShader read;
        RankAfterTheBranch(read, subgroup, true);
        read.Lower();
        CHECK(read.info.lane_masks == (native           ? LaneMasks::None
                                       : subgroup == 32 ? LaneMasks::Divergent
                                                        : LaneMasks::SubgroupWidth));
        CHECK(AllBallots(read) == 1);
        CHECK(Barriers(read) == 0 && read.info.shared_memory_scratch_size == 0);
        CHECK(!read.info.wave64_unread_mask);
    }
}

// The report names the worst strategy of a shader, whichever mask comes first.
void WorstStrategyIsKept() {
    ComputeShader shader;
    RankAfterTheBranch(shader, 32, true);
    ComputeShader::Ballot(shader.program.blocks.front());
    shader.Lower();
    CHECK(shader.info.lane_masks == Common::LaneMasks::Divergent);
    CHECK(Barriers(shader.program.blocks.front()) == 3 && Barriers(shader) == 3);
}

void ReadLaneOfAnUnreadValueIsDropped() {
    for (const bool stored : {false, true}) {
        ComputeShader shader;
        IR::Block* entry = shader.Block();
        IR::IREmitter ir{*entry};
        const IR::U32 value = ir.ReadLane(ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex), ir.Imm32(47u));
        ir.WriteShared(32, stored ? value : ir.Imm32(0u), ir.Imm32(0u));
        shader.Lower();
        CHECK(shader.info.lane_masks == (stored ? Common::LaneMasks::Completed : Common::LaneMasks::Unread));
        CHECK(Barriers(entry) == (stored ? 2 : 0));
        CHECK(std::ranges::none_of(*entry, [](const IR::Inst& inst) { return inst.GetOpcode() == IR::Opcode::ReadLane; }));
    }
}

void LaneMaskStrategies() {
    StrategyOfEachSubgroupWidth();
    WorstStrategyIsKept();
    ReadLaneOfAnUnreadValueIsDropped();
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view{argv[1]} == "--wave64-ballot") {
        LaneMaskStrategies();
        std::printf("%d checks, %d failures\n", g_checks, g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    if (argc == 3 && std::string_view{argv[1]} == "--dump-spirv") {
        DumpProbeShaders(argv[2]);
        std::printf("dumped probe shaders\n");
        return 0;
    }
    UniformBallotIsLowered();
    SubgroupLtMaskIsLowered();
    FallbackBallotKeepsItsGuestHalf();
    FallbackBallotKeepsSubgroupReadersOnTheHostMask();
    MaskedBitCountSeesThePlacedBallot();
    LoweredShadersGetANewBinaryRevision();
    MultipleWavePairsAndPartialWorkgroups();
    BallotSpirv();
    DivergentMaskAndLaneRankReference();
    UniformConditionsStillLower();
    DivergentConditionsKeepBarriersOut();
    NestedDivergence();
    BallotAfterReconvergenceIsHoisted();
    NestedDivergentBallotsShareTheRendezvous();
    BallotInsideLoopStaysSubgroupWide();
    GuardedLoadStaysInItsBranch();
    SharedMemoryLimitPreventsExchange();
    BallotAfterLoopIsHoisted();
    UnsupportedSubgroupsAreNotLowered();
    DivergentBallotSpirvKeepsTheBallotConverged();
    MaskedBitCountIsLoweredWithoutAWave64Ballot();
    NativeSubgroup64LowersMaskedBitCountWithoutBarriers();
    BallotAndReadLaneAfterReconvergence();
    PhiSelectingConstantsKeepsReadLaneSubgroupLocal();
    ReportAppendIdiomStaysSafe();
    LaneMaskStrategies();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
