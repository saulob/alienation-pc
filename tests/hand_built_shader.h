// Compute shaders built by hand for the spawn loop passes, and what the suites read from a run of a shader.
#pragma once

#include <algorithm>
#include <array>
#include <compare>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <spirv/unified1/spirv.hpp11>

#include "common/object_pool.h"
#include "real_shader_harness.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "spawn_passes.h"

namespace RealShader {

using Node = IR::AbstractSyntaxNode;

inline constexpr u32 EmitterBuffer = 0;
inline constexpr u32 ParticleBuffer = 1;
inline constexpr u32 GdsBuffer = 2;

inline const SpawnPasses Untouched{[](IR::Program&) { return 0u; },
                                   [](IR::Program&, const RuntimeInfo&, const Profile&) { return 0u; },
                                   Optimization::SpawnLoopBoundRevision};

inline const SpawnPasses* MutantPasses(std::string_view id) {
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
    static IR::U32 Draw(IR::IREmitter& ir, const IR::U32& state) {
        IR::U32 v{ir.IAdd(ir.IMul(state, ir.Imm32(1664525u)), ir.Imm32(1013904223u))};
        v = IR::U32{ir.BitwiseXor(ir.ShiftLeftLogical(v, ir.Imm32(13u)), v)};
        v = IR::U32{ir.BitwiseXor(ir.ShiftRightLogical(v, ir.Imm32(17u)), v)};
        return IR::U32{ir.BitwiseXor(ir.ShiftLeftLogical(v, ir.Imm32(5u)), v)};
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

// One step of the particle shaders' random state.
inline u32 Step(u32 state) {
    state = state * 1664525u + 1013904223u;
    state ^= state << 13;
    state ^= state >> 17;
    return state ^ (state << 5);
}

inline std::string ErrorOf(const RunResult& result) {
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

inline u32 CappedLanes(const RunResult& result) {
    return u32(std::ranges::count_if(result.lanes, [](const LaneSummary& lane) { return lane.capped; }));
}

inline u64 MostIterations(const RunResult& result) {
    u64 most = 0;
    for (const LaneSummary& lane : result.lanes) {
        most = std::max(most, lane.iterations - lane.capped);
    }
    return most;
}

inline std::string Describe(const RunResult& result) {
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

inline const char* NameOf(Order order) {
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

inline std::vector<u32> Emit(HandBuilt& shader, u32 threads) {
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

inline Spirv Parse(const std::vector<u32>& code) {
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

struct Particle {
    u32 lane;
    u32 site;
    u32 index;
    u32 offset;
    u32 count;
    std::array<u32, 4> data;

    auto operator<=>(const Particle&) const = default;
};

inline std::vector<Particle> Particles(const IR::Program& program, const RunResult& result) {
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

inline std::string FirstDifference(const std::vector<Particle>& expected, const std::vector<Particle>& seen) {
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

using Codes = std::map<u64, std::vector<u32>>;
using Records = std::vector<std::vector<u32>>;

inline Codes CollectShaders(const std::filesystem::path& stream, const std::set<u64>& wanted) {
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

inline RunConfig RecordConfig(const Records& records, u32 start) {
    RunConfig config;
    config.emitter = [&records](u32 index, u32 offset) {
        return index < records.size() && offset / 4 < records[index].size() ? records[index][offset / 4] : 0u;
    };
    config.counter_start = start;
    config.separate_counters = true;
    return config;
}

// What a slot nobody wrote may hold: any bits.
inline u32 Garbage(u64 seed, u32 index, u32 offset) {
    u64 x = seed * 0x9E3779B97F4A7C15ull + (u64(index) << 32 | offset);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return u32((x ^ (x >> 31)) >> 32);
}

} // namespace RealShader
