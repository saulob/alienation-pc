// GCN float and shared memory semantics the shader recompiler must keep: legacy multiplies, NaN in compares,
// min3/max3/med3 and clamps, and LDS ordering. Hand-encoded instructions through the production decoder and
// translator, hand-built IR through the production passes and SPIR-V backend: no Vulkan, no window, no game files.
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <limits>
#include <span>
#include <functional>
#include <vector>

#include "common/object_pool.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/control_flow_graph.h"
#include "shader_recompiler/frontend/decode.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"

std::uint64_t runtime_disabled_optimizations = 0;

namespace Shader {
void EmitControlFlowGraph(IR::Program& program, Pools& pools, Gcn::CFG& cfg, RuntimeInfo& runtime_info,
                          const Profile& profile);
} // namespace Shader

namespace {

using namespace Shader;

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

constexpr u32 kEndPgm = 0xBF810000u;

constexpr u32 Vgpr(u32 index) {
    return 256 + index;
}

constexpr u32 Vop2(u32 op, u32 vdst, u32 src0, u32 vsrc1) {
    return op << 25 | vdst << 17 | vsrc1 << 9 | src0;
}

constexpr u32 Vopc(u32 op, u32 src0, u32 vsrc1) {
    return 0x3Eu << 25 | op << 17 | vsrc1 << 9 | src0;
}

std::vector<u32> Vop3(u32 op, u32 vdst, u32 src0, u32 src1, u32 src2) {
    return {0x34u << 26 | op << 17 | vdst, src2 << 18 | src1 << 9 | src0};
}

// The translator's own IR, before any pass: dead code elimination would drop the unused results.
struct Translated {
    Pools pools;
    Info info{};
    std::unique_ptr<IR::Program> program;

    explicit Translated(std::vector<u32> code, bool dx10_clamp = true) {
        code.push_back(kEndPgm);
        info.hw_stage = HwStage::Compute;
        info.sw_stage = SwStage::Compute;
        RuntimeInfo runtime_info{};
        runtime_info.Initialize(HwStage::Compute, SwStage::Compute);
        runtime_info.hw.cs.workgroup_size = {64, 1, 1};
        runtime_info.props.dx10_clamp = dx10_clamp;
        Profile profile{};
        profile.subgroup_size = 64;
        program = std::make_unique<IR::Program>(info);
        Gcn::GcnCodeSlice slice(code.data(), code.data() + code.size());
        Gcn::GcnDecodeContext decoder;
        while (!slice.atEnd()) {
            program->ins_list.emplace_back(decoder.decodeInstruction(slice));
        }
        Common::ObjectPool<Gcn::Block> gcn_blocks{64};
        Gcn::CFG cfg{gcn_blocks, program->ins_list};
        EmitControlFlowGraph(*program, pools, cfg, runtime_info, profile);
    }

    void ForEach(const std::function<void(const IR::Inst&)>& visit) const {
        for (const IR::Block* block : program->blocks) {
            for (const IR::Inst& inst : *block) {
                visit(inst);
            }
        }
    }

    int Count(IR::Opcode opcode) const {
        int count = 0;
        ForEach([&](const IR::Inst& inst) { count += inst.GetOpcode() == opcode; });
        return count;
    }

    // FPAdd32(Select(Or(a == 0, b == 0), 0, a * b), addend): the legacy multiply feeding the add.
    bool AddsLegacyProduct() const {
        bool found = false;
        ForEach([&](const IR::Inst& inst) {
            if (inst.GetOpcode() != IR::Opcode::FPAdd32 || inst.Arg(0).IsImmediate()) {
                return;
            }
            const IR::Inst* select = inst.Arg(0).Inst();
            if (select->GetOpcode() != IR::Opcode::SelectF32 || select->Arg(0).IsImmediate() ||
                select->Arg(2).IsImmediate()) {
                return;
            }
            const IR::Inst* condition = select->Arg(0).Inst();
            const IR::Inst* product = select->Arg(2).Inst();
            found |= condition->GetOpcode() == IR::Opcode::LogicalOr &&
                     product->GetOpcode() == IR::Opcode::FPMul32 && select->Arg(1).IsImmediate() &&
                     select->Arg(1).F32() == 0.0f;
        });
        return found;
    }

    // Runs the translator's IR for one lane with v0..v3 = `vgpr`. Values are 32-bit patterns.
    u32 Eval(const IR::Value& value, const std::array<f32, 4>& vgpr) const {
        if (value.IsImmediate()) {
            if (value.Type() == IR::Type::F32) {
                return std::bit_cast<u32>(value.F32());
            }
            return value.Type() == IR::Type::U1 ? u32(value.U1()) : value.U32();
        }
        const IR::Inst& inst = *value.Inst();
        const auto f = [&](size_t i) { return std::bit_cast<f32>(Eval(inst.Arg(i), vgpr)); };
        const auto bits = [](f32 x) { return std::bit_cast<u32>(x); };
        const auto unordered = [&] { return std::isnan(f(0)) || std::isnan(f(1)); };
        using Op = IR::Opcode;
        switch (inst.GetOpcode()) {
        case Op::GetVectorRegister:
            return std::bit_cast<u32>(vgpr.at(static_cast<u32>(inst.Arg(0).VectorReg())));
        case Op::BitCastF32U32:
        case Op::BitCastU32F32:
            return Eval(inst.Arg(0), vgpr);
        case Op::FPMul32:
            return bits(f(0) * f(1));
        case Op::FPAdd32:
            return bits(f(0) + f(1));
        case Op::SelectF32:
        case Op::SelectU1:
            return Eval(inst.Arg(0), vgpr) ? Eval(inst.Arg(1), vgpr) : Eval(inst.Arg(2), vgpr);
        case Op::LogicalOr:
            return Eval(inst.Arg(0), vgpr) | Eval(inst.Arg(1), vgpr);
        case Op::FPOrdEqual32:
            return f(0) == f(1);
        case Op::FPUnordEqual32:
            return unordered() || f(0) == f(1);
        case Op::FPOrdNotEqual32:
            return !unordered() && f(0) != f(1);
        case Op::FPUnordNotEqual32:
            return f(0) != f(1);
        case Op::FPOrdLessThan32:
            return f(0) < f(1);
        case Op::FPUnordLessThan32:
            return unordered() || f(0) < f(1);
        case Op::FPOrdGreaterThanEqual32:
            return f(0) >= f(1);
        case Op::FPUnordGreaterThanEqual32:
            return unordered() || f(0) >= f(1);
        default: {
            const auto name = IR::NameOf(inst.GetOpcode());
            std::printf("  unevaluated opcode %.*s\n", int(name.size()), name.data());
            ++g_failures;
            return 0;
        }
        }
    }

    // The value the instruction leaves in v0.
    f32 V0(const std::array<f32, 4>& vgpr) const {
        const IR::Inst* store = nullptr;
        ForEach([&](const IR::Inst& inst) {
            if (inst.GetOpcode() == IR::Opcode::SetVectorRegister &&
                inst.Arg(0).VectorReg() == IR::VectorReg::V0) {
                store = &inst;
            }
        });
        return store ? std::bit_cast<f32>(Eval(store->Arg(1), vgpr)) : -12345.0f;
    }

    // The per-lane condition of the compare (before its ballot).
    bool Condition(const std::array<f32, 4>& vgpr) const {
        const IR::Inst* ballot = nullptr;
        ForEach([&](const IR::Inst& inst) {
            if (inst.GetOpcode() == IR::Opcode::Ballot) {
                ballot = &inst;
            }
        });
        return ballot && Eval(ballot->Arg(0), vgpr) != 0;
    }
};

constexpr f32 kInf = std::numeric_limits<f32>::infinity();
constexpr f32 kNaN = std::numeric_limits<f32>::quiet_NaN();

bool Same(f32 a, f32 b) {
    return std::bit_cast<u32>(a) == std::bit_cast<u32>(b) || (std::isnan(a) && std::isnan(b));
}

void LegacyMultiplyAdd() {
    const Translated mac{{Vop2(6, 0, Vgpr(1), 2)}}; // v_mac_legacy_f32 v0, v1, v2
    CHECK(mac.AddsLegacyProduct());
    CHECK(mac.Count(IR::Opcode::FPOrdEqual32) == 2);

    const Translated mad{Vop3(320, 0, Vgpr(1), Vgpr(2), Vgpr(3))}; // v_mad_legacy_f32 v0, v1, v2, v3
    CHECK(mad.AddsLegacyProduct());
    CHECK(mad.Count(IR::Opcode::FPOrdEqual32) == 2);

    const Translated mul{{Vop2(7, 0, Vgpr(1), 2)}}; // v_mul_legacy_f32 keeps the same rule
    CHECK(mul.Count(IR::Opcode::SelectF32) == 1);
    CHECK(mul.Count(IR::Opcode::FPMul32) == 1);
}

void IeeeMultiplyAddUnchanged() {
    const Translated mac{{Vop2(31, 0, Vgpr(1), 2)}}; // v_mac_f32
    CHECK(!mac.AddsLegacyProduct());
    CHECK(mac.Count(IR::Opcode::SelectF32) == 0);

    const Translated mad{Vop3(321, 0, Vgpr(1), Vgpr(2), Vgpr(3))}; // v_mad_f32
    CHECK(!mad.AddsLegacyProduct());
    CHECK(mad.Count(IR::Opcode::SelectF32) == 0);
}

void NegatedComparesAreUnordered() {
    struct Case {
        u32 op;
        IR::Opcode unordered;
        IR::Opcode ordered;
    };
    const Case cases[] = {
        {9, IR::Opcode::FPUnordLessThan32, IR::Opcode::FPOrdLessThan32},            // v_cmp_nge_f32
        {11, IR::Opcode::FPUnordLessThanEqual32, IR::Opcode::FPOrdLessThanEqual32}, // v_cmp_ngt_f32
        {12, IR::Opcode::FPUnordGreaterThan32, IR::Opcode::FPOrdGreaterThan32},     // v_cmp_nle_f32
        {13, IR::Opcode::FPUnordNotEqual32, IR::Opcode::FPOrdNotEqual32},           // v_cmp_neq_f32
        {14, IR::Opcode::FPUnordGreaterThanEqual32, IR::Opcode::FPOrdGreaterThanEqual32}, // v_cmp_nlt_f32
        {26, IR::Opcode::FPUnordEqual32, IR::Opcode::FPOrdEqual32},                 // v_cmpx_nlg_f32
        {29, IR::Opcode::FPUnordNotEqual32, IR::Opcode::FPOrdNotEqual32},           // v_cmpx_neq_f32
        {45, IR::Opcode::FPUnordNotEqual64, IR::Opcode::FPOrdNotEqual64},           // v_cmp_neq_f64
    };
    for (const Case& c : cases) {
        const Translated t{{Vopc(c.op, Vgpr(0), 2)}};
        if (t.Count(c.unordered) != 1 || t.Count(c.ordered) != 0) {
            std::printf("  VOPC opcode %u\n", c.op);
        }
        CHECK(t.Count(c.unordered) == 1);
        CHECK(t.Count(c.ordered) == 0);
    }
}

void PlainComparesStayOrdered() {
    struct Case {
        u32 op;
        IR::Opcode ordered;
        IR::Opcode unordered;
    };
    const Case cases[] = {
        {1, IR::Opcode::FPOrdLessThan32, IR::Opcode::FPUnordLessThan32},   // v_cmp_lt_f32
        {2, IR::Opcode::FPOrdEqual32, IR::Opcode::FPUnordEqual32},         // v_cmp_eq_f32
        {5, IR::Opcode::FPOrdNotEqual32, IR::Opcode::FPUnordNotEqual32},   // v_cmp_lg_f32
        {6, IR::Opcode::FPOrdGreaterThanEqual32, IR::Opcode::FPUnordGreaterThanEqual32}, // v_cmp_ge_f32
        {37, IR::Opcode::FPOrdNotEqual64, IR::Opcode::FPUnordNotEqual64},  // v_cmp_lg_f64
    };
    for (const Case& c : cases) {
        const Translated t{{Vopc(c.op, Vgpr(0), 2)}};
        if (t.Count(c.ordered) != 1 || t.Count(c.unordered) != 0) {
            std::printf("  VOPC opcode %u\n", c.op);
        }
        CHECK(t.Count(c.ordered) == 1);
        CHECK(t.Count(c.unordered) == 0);
    }
}

void LegacyMultiplyAddValues() {
    const Translated mac{{Vop2(6, 0, Vgpr(1), 2)}};    // v0 = v1 * v2 + v0
    const Translated ieee{{Vop2(31, 0, Vgpr(1), 2)}};  // v_mac_f32
    const Translated mad{Vop3(320, 0, Vgpr(1), Vgpr(2), Vgpr(3))}; // v0 = v1 * v2 + v3
    CHECK(Same(mac.V0({1.0f, 0.0f, kInf, 0}), 1.0f));
    CHECK(Same(mac.V0({1.0f, kInf, 0.0f, 0}), 1.0f));
    CHECK(Same(mac.V0({2.0f, -0.0f, kNaN, 0}), 2.0f));
    CHECK(Same(mac.V0({2.0f, -0.0f, -kInf, 0}), 2.0f));
    CHECK(Same(mac.V0({1.0f, kInf, 2.0f, 0}), kInf));
    CHECK(Same(mac.V0({1.0f, -kInf, 2.0f, 0}), -kInf));
    CHECK(std::isnan(mac.V0({0.0f, kNaN, 1.0f, 0})));
    CHECK(Same(mac.V0({0.5f, 3.0f, 2.0f, 0}), 6.5f));
    CHECK(std::isnan(ieee.V0({1.0f, 0.0f, kInf, 0}))); // IEEE: 0 * Inf is NaN
    CHECK(Same(mad.V0({0, 0.0f, kInf, 4.0f}), 4.0f));
    CHECK(Same(mad.V0({0, kNaN, -0.0f, -3.0f}), -3.0f));
    CHECK(Same(mad.V0({0, 2.0f, -kInf, 1.0f}), -kInf));
}

void CompareValues() {
    struct Case {
        u32 op;
        f32 a, b;
        bool expected;
    };
    const Case cases[] = {
        {13, kNaN, 1.0f, true},    // neq
        {5, kNaN, 1.0f, false},    // lg
        {9, kNaN, 1.0f, true},     // nge
        {1, kNaN, 1.0f, false},    // lt
        {14, 1.0f, kNaN, true},    // nlt
        {6, 1.0f, kNaN, false},    // ge
        {9, kNaN, kNaN, true},     // nge
        {2, kNaN, kNaN, false},    // eq
        {13, kNaN, kNaN, true},    // neq: the x != x NaN test
        {2, 0.0f, -0.0f, true},    // eq: signed zeros are equal
        {13, 0.0f, -0.0f, false},  // neq
        {14, -kInf, kInf, false},  // nlt: -Inf < Inf
        {9, kInf, kInf, false},    // nge: Inf >= Inf
        {1, -kInf, kInf, true},    // lt
        {5, kInf, -kInf, true},    // lg
    };
    for (const Case& c : cases) {
        const Translated t{{Vopc(c.op, Vgpr(0), 1)}};
        const bool result = t.Condition({c.a, c.b, 0, 0});
        if (result != c.expected) {
            std::printf("  VOPC opcode %u (%g, %g) gave %d\n", c.op, c.a, c.b, int(result));
        }
        CHECK(result == c.expected);
    }
}

void MinMaxMedAndClampTranslation() {
    CHECK(Translated{Vop3(337, 0, Vgpr(1), Vgpr(2), Vgpr(3))}.Count(IR::Opcode::FPMinTri32) == 1);
    CHECK(Translated{Vop3(340, 0, Vgpr(1), Vgpr(2), Vgpr(3))}.Count(IR::Opcode::FPMaxTri32) == 1);
    CHECK(Translated{Vop3(343, 0, Vgpr(1), Vgpr(2), Vgpr(3))}.Count(IR::Opcode::FPMedTri32) == 1);

    auto clamped_add = Vop3(259, 0, Vgpr(1), Vgpr(2), 0); // v_add_f32 v0, v1, v2 clamp
    clamped_add[0] |= 1u << 11;
    const Translated dx10{clamped_add, true};
    CHECK(dx10.Count(IR::Opcode::FPSaturate32) == 1); // NaN clamps to 0
    CHECK(dx10.Count(IR::Opcode::FPClamp32) == 0);
    const Translated ieee{clamped_add, false};
    CHECK(ieee.Count(IR::Opcode::FPClamp32) == 1); // NaN propagates
    CHECK(ieee.Count(IR::Opcode::FPSaturate32) == 0);
    const Translated unclamped{Vop3(259, 0, Vgpr(1), Vgpr(2), 0)};
    CHECK(unclamped.Count(IR::Opcode::FPSaturate32) + unclamped.Count(IR::Opcode::FPClamp32) == 0);
}

// Hand-built compute IR for the backend and the shared memory pass.
struct ComputeIr {
    Common::ObjectPool<IR::Inst> insts{64};
    Common::ObjectPool<IR::Block> blocks{16};
    Info info{};
    IR::Program program{info};
    RuntimeInfo runtime{};
    Profile profile{};

    explicit ComputeIr(std::array<u32, 3> workgroup = {64, 1, 1}, u32 shared_memory = 4096) {
        info.hw_stage = HwStage::Compute;
        info.sw_stage = SwStage::Compute;
        program.info.hw_stage = HwStage::Compute;
        program.info.sw_stage = SwStage::Compute;
        runtime.Initialize(HwStage::Compute, SwStage::Compute);
        runtime.hw.cs.workgroup_size = workgroup;
        runtime.hw.cs.shared_memory_size = shared_memory;
        profile.subgroup_size = 32;
        profile.max_shared_memory_size = 64 * 1024;
    }

    IR::Block* Block() {
        IR::Block* block = blocks.Create(insts);
        program.blocks.push_back(block);
        program.syntax_list.push_back(
            IR::AbstractSyntaxNode{.data = {.block = block}, .type = IR::AbstractSyntaxNode::Type::Block});
        return block;
    }

    IR::Block* If(IR::Block* from, u32 local_id_component, const std::function<void(IR::Block*)>& body) {
        IR::IREmitter ir{*from};
        const IR::U1 condition = ir.IEqual(
            ir.GetAttributeU32(IR::Attribute::LocalInvocationId, local_id_component), ir.Imm32(0u));
        IR::Block* merge = blocks.Create(insts);
        const size_t header = program.syntax_list.size();
        program.syntax_list.push_back(IR::AbstractSyntaxNode{.type = IR::AbstractSyntaxNode::Type::If});
        IR::Block* inner = Block();
        program.syntax_list[header].data.if_node = {condition, inner, merge};
        body(inner);
        IR::AbstractSyntaxNode end{.type = IR::AbstractSyntaxNode::Type::EndIf};
        end.data.end_if.merge = merge;
        program.syntax_list.push_back(end);
        program.blocks.push_back(merge);
        program.syntax_list.push_back(
            IR::AbstractSyntaxNode{.data = {.block = merge}, .type = IR::AbstractSyntaxNode::Type::Block});
        return inner;
    }

    static void Exchange(IR::Block* block) {
        IR::IREmitter ir{*block};
        ir.WriteShared(32, ir.GetAttributeU32(IR::Attribute::LocalInvocationId), ir.Imm32(0u));
        static_cast<void>(ir.LoadShared(32, false, ir.Imm32(4u)));
    }

    int Count(IR::Opcode opcode, const IR::Block* only = nullptr) const {
        int count = 0;
        for (const IR::Block* block : program.blocks) {
            if (only && block != only) {
                continue;
            }
            for (const IR::Inst& inst : *block) {
                count += inst.GetOpcode() == opcode;
            }
        }
        return count;
    }

    void BarrierPass(bool needs_lds_barriers) {
        profile.needs_lds_barriers = needs_lds_barriers;
        Optimization::SharedMemoryBarrierPass(program, runtime, profile);
    }

    std::vector<u32> Emit() {
        program.syntax_list.push_back(IR::AbstractSyntaxNode{.type = IR::AbstractSyntaxNode::Type::Return});
        program.post_order_blocks.assign(program.blocks.rbegin(), program.blocks.rend());
        profile.supported_spirv = 0x00010500;
        profile.support_int64 = true;
        profile.supports_workgroup_explicit_memory_layout = true;
        profile.support_fp32_signed_zero_inf_nan_preserve = true;
        profile.support_fp32_denorm_flush = true;
        profile.supports_trinary_minmax = true; // the AMD extension must not be used even when offered
        Optimization::CollectShaderInfoPass(program, profile);
        Backend::Bindings bindings{};
        return Backend::SPIRV::EmitSPIRV(profile, runtime, program, bindings);
    }
};

struct SpirvScan {
    std::array<int, 128> glsl{};
    int is_nan{};
    int subgroup_memory_barriers{};
    bool amd_trinary{};

    explicit SpirvScan(const std::vector<u32>& words) {
        std::vector<u32> constants(words.size() > 3 ? words[3] : 0, ~0u);
        u32 glsl_set = ~0u;
        for (size_t at = 5; at < words.size();) {
            const u32 count = words[at] >> 16;
            const u32 op = words[at] & 0xffff;
            if (count == 0 || at + count > words.size()) {
                break;
            }
            const char* text = op == 11 && count > 2 ? reinterpret_cast<const char*>(&words[at + 2]) : "";
            const std::string_view name{text, op == 11 && count > 2 ? strnlen(text, (count - 2) * 4) : 0};
            if (op == 11 && name == "GLSL.std.450") { // OpExtInstImport
                glsl_set = words[at + 1];
            }
            if (op == 11 && name.find("AMD") != std::string_view::npos) {
                amd_trinary = true;
            }
            if (op == 43 && count == 4 && words[at + 2] < constants.size()) { // OpConstant
                constants[words[at + 2]] = words[at + 3];
            }
            if (op == 12 && words[at + 3] == glsl_set && words[at + 4] < glsl.size()) { // OpExtInst
                ++glsl[words[at + 4]];
            }
            is_nan += op == 156;
            if (op == 225 && words[at + 1] < constants.size() && constants[words[at + 1]] == 3) {
                ++subgroup_memory_barriers; // OpMemoryBarrier at Subgroup scope
            }
            at += count;
        }
    }
};

constexpr u32 GlslFMin = 37, GlslFMax = 40, GlslFClamp = 43, GlslNMin = 79, GlslNMax = 80, GlslNClamp = 81;

void BackendNanRules() {
    ComputeIr shader;
    IR::Block* block = shader.Block();
    IR::IREmitter ir{*block};
    const auto lane = [&](u32 component) {
        return ir.BitCast<IR::F32>(ir.GetAttributeU32(IR::Attribute::LocalInvocationId, component));
    };
    const IR::F32 a = lane(0), b = lane(1), c = lane(2);
    u32 offset = 0;
    const auto keep = [&](const IR::F32F64& value) {
        ir.WriteShared(32, ir.BitCast<IR::U32>(IR::F32{value}), ir.Imm32(offset));
        offset += 4;
    };
    keep(ir.FPMinTri(a, b, c));
    keep(ir.FPMaxTri(a, b, c));
    keep(ir.FPMedTri(a, b, c));
    keep(ir.FPSaturate(a));
    keep(ir.FPClamp(a, ir.Imm32(0.f), ir.Imm32(1.f)));
    ir.SubgroupBarrier();
    const SpirvScan spirv{shader.Emit()};
    CHECK(!spirv.amd_trinary);
    CHECK(spirv.glsl[GlslNMin] == 4); // min3, and med3's NaN fallback to min3
    CHECK(spirv.glsl[GlslNMax] == 2);
    CHECK(spirv.glsl[GlslFMin] == 2 && spirv.glsl[GlslFMax] == 2); // med3 without NaN
    CHECK(spirv.is_nan >= 3);
    CHECK(spirv.glsl[GlslNClamp] == 1); // saturate: NaN gives 0
    CHECK(spirv.glsl[GlslFClamp] == 1); // clamp without DX10_CLAMP keeps the NaN
    CHECK(spirv.subgroup_memory_barriers == 1);
}

void SharedMemoryBarriers() {
    {
        ComputeIr shader{{256, 1, 1}};
        ComputeIr::Exchange(shader.Block());
        shader.BarrierPass(true);
        CHECK(shader.Count(IR::Opcode::SubgroupBarrier) >= 1); // wave-local exchange, no workgroup sync
        CHECK(shader.Count(IR::Opcode::Barrier) == 0);
    }
    {
        ComputeIr shader{{64, 1, 1}};
        ComputeIr::Exchange(shader.Block());
        shader.BarrierPass(false);
        CHECK(shader.Count(IR::Opcode::SubgroupBarrier) >= 1);
        CHECK(shader.Count(IR::Opcode::Barrier) == 0);
    }
    {
        ComputeIr shader{{64, 1, 1}};
        ComputeIr::Exchange(shader.Block());
        shader.BarrierPass(true);
        CHECK(shader.Count(IR::Opcode::Barrier) >= 1); // one 64-lane wave split over subgroups
        CHECK(shader.Count(IR::Opcode::SubgroupBarrier) == 0);
    }
    {
        ComputeIr shader{{256, 1, 1}, 0};
        ComputeIr::Exchange(shader.Block());
        shader.BarrierPass(true);
        CHECK(shader.Count(IR::Opcode::SubgroupBarrier) + shader.Count(IR::Opcode::Barrier) == 0);
    }
    {
        // Testing local id .y of a {64, 1, 1} workgroup is uniform: barriers stay inside the branch.
        ComputeIr shader{{64, 1, 1}};
        IR::Block* entry = shader.Block();
        IR::Block* inner = shader.If(entry, 1, ComputeIr::Exchange);
        shader.BarrierPass(true);
        CHECK(shader.Count(IR::Opcode::Barrier, inner) >= 1);
    }
    {
        ComputeIr shader{{64, 1, 1}};
        IR::Block* entry = shader.Block();
        IR::Block* inner = shader.If(entry, 0, ComputeIr::Exchange);
        shader.BarrierPass(true);
        CHECK(shader.Count(IR::Opcode::Barrier, inner) == 0); // divergent: no barrier inside
        CHECK(shader.Count(IR::Opcode::Barrier) >= 1);         // but at the merge
    }
}

} // namespace

int main() {
    LegacyMultiplyAddValues();
    CompareValues();
    MinMaxMedAndClampTranslation();
    BackendNanRules();
    SharedMemoryBarriers();
    LegacyMultiplyAdd();
    IeeeMultiplyAddUnchanged();
    NegatedComparesAreUnordered();
    PlainComparesStayOrdered();
    std::printf("shader translate tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
