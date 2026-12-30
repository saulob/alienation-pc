// Issue #10: particle spawn loops (cs 0xe114750a and the 12 spawners in flight in alienation_144's tick 5979) keep
// appending to a spent GDS budget, millions of times per lane when the emitter count saturates. Hand-built IR of
// that loop, the production pass and an interpreter of the structured IR: no Vulkan, no window, no game files.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/object_pool.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/spawn_loop_bound.h"
#include "shader_recompiler/ir/passes/wave64_revision.h"
#include "shader_recompiler/ir/program.h"
#include "real_shader_harness.h"
#include "video_core/pipeline_cache_policy.h"

// The recompiler passes read the runtime toggles.
extern "C" std::uint64_t runtime_disabled_optimizations = 0;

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

constexpr u64 Spawner106 = 0xe114750aULL;
constexpr u64 Spawner100 = 0xb7f2b0b1ULL;
constexpr u32 Budget = 4096;
constexpr u32 Lanes = 64;
constexpr u32 EmitterBuffer = 0;
constexpr u32 ParticleBuffer = 1;
constexpr u32 GdsCounter = 2;
constexpr u64 MaxAtomicsPerEmitter = Budget + 2 * Lanes;

enum class Variant {
    Exact,
    StoreOutsideGuard,
    NoBudgetTest,
    LiveOut,
    AppendInsideIf,
    AppendAddsTwo,
    AppendToGuestBuffer,
    IncrementFirst,
    IncrementBesideAppend,
    CounterConsumedElsewhere,
    VertexStage,
    TwoAppends,
    SecondAppendOtherCounter,
    SecondAppendOtherBudget,
    TwoAppendsConstantCap,
};

constexpr u32 SecondParticleOffset = 0x10000;

// The loop as the recompiler leaves cs 0xe114750a: count = int(18.849556 * r^2 * float(density)), 64 lanes split
// it, each appends once per index and writes a particle while the index is below 4096.
struct Spawner {
    Common::ObjectPool<IR::Inst> insts{1024};
    Common::ObjectPool<IR::Block> block_pool{32};
    Info info{};
    IR::Program program{info};
    IR::Inst* count{};
    IR::Inst* append{};
    IR::Inst* second_append{};
    IR::Inst* increment{};

    explicit Spawner(Variant variant = Variant::Exact) {
        info.hw_stage = variant == Variant::VertexStage ? HwStage::Vertex : HwStage::Compute;
        info.sw_stage = SwStage::Compute;
        info.buffers.push_back(BufferResource{.buffer_type = BufferType::Guest});
        info.buffers.push_back(BufferResource{.buffer_type = BufferType::Guest, .is_written = true});
        info.buffers.push_back(BufferResource{.buffer_type = BufferType::GdsBuffer, .is_written = true});
        Build(variant);
    }

    IR::Block* NewBlock() {
        return block_pool.Create(insts);
    }
    void Place(IR::Block* block) {
        program.blocks.push_back(block);
        program.syntax_list.push_back(Node{.data = {.block = block}, .type = Node::Type::Block});
    }
    static IR::Inst* NewPhi(IR::Block* block, IR::Type type) {
        IR::Inst* phi = &*block->PrependNewInst(block->end(), IR::Opcode::Phi);
        phi->SetFlags(type);
        return phi;
    }

    void Build(Variant variant) {
        IR::Block* pre = NewBlock();
        IR::Block* header = NewBlock();
        IR::Block* range = NewBlock();
        IR::Block* body = NewBlock();
        IR::Block* write = NewBlock();
        IR::Block* latch = NewBlock();
        const bool second = variant == Variant::TwoAppends || variant == Variant::SecondAppendOtherCounter ||
                            variant == Variant::SecondAppendOtherBudget || variant == Variant::TwoAppendsConstantCap;
        IR::Block* mid = second ? NewBlock() : nullptr;
        IR::Block* cont = NewBlock();
        IR::Block* merge = NewBlock();

        IR::IREmitter p{*pre};
        const IR::U32 lane = p.GetAttributeU32(IR::Attribute::LocalInvocationId);
        const IR::F32 radius = p.BitCast<IR::F32, IR::U32>(
            IR::U32{p.LoadBufferU32(1, p.Imm32(EmitterBuffer), p.Imm32(3u), {})});
        const IR::U32 density{p.LoadBufferU32(1, p.Imm32(EmitterBuffer), p.Imm32(4u), {})};
        const IR::F32 area = p.FPMul(radius, radius);
        const IR::F32 scaled = p.FPMul(area, IR::F32{p.ConvertSToF(32, 32, density)});
        const IR::U32 total{p.ConvertFToS(32, p.FPMul(p.Imm32(18.849556f), scaled))};
        count = total.Inst();
        const IR::U32 per_lane{p.ShiftRightLogical(p.IAdd(total, p.Imm32(63u)), p.Imm32(6u))};
        const IR::U32 start{p.IMul(lane, per_lane)};
        const IR::U32 end{p.IAdd(per_lane, start)};
        IR::U32 bound = p.SMin(total, end);
        if (variant == Variant::TwoAppendsConstantCap) {
            bound = p.SMin(p.Imm32(96u), bound);
        }
        if (variant == Variant::CounterConsumedElsewhere) {
            (void)p.BufferAtomicISub(p.Imm32(GdsCounter), p.Imm32(0u), p.Imm32(1u), {});
        }
        Place(pre);

        IR::Inst* index = NewPhi(header, IR::Type::U32);
        IR::Inst* active = NewPhi(header, IR::Type::U1);
        Place(header);

        Node loop{.type = Node::Type::Loop};
        loop.data.loop = {range, cont, merge};
        program.syntax_list.push_back(loop);

        IR::IREmitter r{*range};
        const IR::U1 in_range = r.ILessThan(IR::U32{IR::Value{index}}, bound, true);
        const IR::U1 still = r.LogicalAnd(IR::U1{IR::Value{active}}, in_range);
        const IR::U1 leave = r.ConditionRef(r.LogicalNot(still));
        std::optional<IR::U32> early_next;
        if (variant == Variant::IncrementFirst) {
            early_next = IR::U32{r.IAdd(IR::U32{IR::Value{index}}, r.Imm32(1u))};
        }
        Place(range);
        Node brk{.type = Node::Type::Break};
        brk.data.break_node = {leave, merge, body};
        program.syntax_list.push_back(brk);

        std::optional<IR::IREmitter> b;
        b.emplace(*body);
        IR::U1 guard;
        IR::U32 slot;
        const auto emit_append = [&](IR::IREmitter& ir) {
            const u32 handle = variant == Variant::AppendToGuestBuffer ? ParticleBuffer : GdsCounter;
            const u32 amount = variant == Variant::AppendAddsTwo ? 2u : 1u;
            slot = IR::U32{ir.BufferAtomicIAdd(ir.Imm32(handle), ir.Imm32(0u), ir.Imm32(amount), {})};
            append = slot.Inst();
        };
        if (variant == Variant::AppendInsideIf) {
            const IR::U1 wrap = b->ConditionRef(still);
            Place(body);
            Node open{.type = Node::Type::If};
            IR::Block* inner = NewBlock();
            IR::Block* after = NewBlock();
            open.data.if_node = {wrap, inner, after};
            program.syntax_list.push_back(open);
            IR::IREmitter in{*inner};
            emit_append(in);
            Place(inner);
            Node close{.type = Node::Type::EndIf};
            close.data.end_if.merge = after;
            program.syntax_list.push_back(close);
            Place(after);
            b.emplace(*after);
        } else {
            emit_append(*b);
            if (variant == Variant::IncrementBesideAppend) {
                early_next = IR::U32{b->IAdd(IR::U32{IR::Value{index}}, b->Imm32(1u))};
            }
        }
        const IR::U1 under_budget = variant == Variant::NoBudgetTest
                                        ? b->INotEqual(slot, b->Imm32(0xFFFFFFFFu))
                                        : b->IGreaterThan(b->Imm32(Budget), slot, false);
        guard = b->ConditionRef(b->LogicalAnd(still, under_budget));
        if (variant == Variant::StoreOutsideGuard) {
            b->StoreBufferU32(1, b->Imm32(ParticleBuffer), b->Imm32(0x100000u), IR::Value{index}, {});
        }
        if (variant != Variant::AppendInsideIf) {
            Place(body);
        }

        Node open{.type = Node::Type::If};
        open.data.if_node = {guard, write, second ? mid : latch};
        program.syntax_list.push_back(open);
        IR::IREmitter w{*write};
        w.StoreBufferU32(1, w.Imm32(ParticleBuffer), slot, IR::Value{index}, {});
        Place(write);
        Node close{.type = Node::Type::EndIf};
        close.data.end_if.merge = second ? mid : latch;
        program.syntax_list.push_back(close);

        if (second) {
            IR::IREmitter m2{*mid};
            const u32 address = variant == Variant::SecondAppendOtherCounter ? 1u : 0u;
            const u32 budget = variant == Variant::SecondAppendOtherBudget ? Budget / 2 : Budget;
            const IR::U32 slot2{m2.BufferAtomicIAdd(m2.Imm32(GdsCounter), m2.Imm32(address), m2.Imm32(1u), {})};
            second_append = slot2.Inst();
            const IR::U1 under2 = m2.IGreaterThan(m2.Imm32(budget), slot2, false);
            const IR::U1 guard2 = m2.ConditionRef(m2.LogicalAnd(still, under2));
            Place(mid);
            IR::Block* write2 = NewBlock();
            Node open2{.type = Node::Type::If};
            open2.data.if_node = {guard2, write2, latch};
            program.syntax_list.push_back(open2);
            IR::IREmitter w2{*write2};
            w2.StoreBufferU32(1, w2.Imm32(ParticleBuffer), w2.IAdd(slot2, w2.Imm32(SecondParticleOffset)),
                              IR::Value{index}, {});
            Place(write2);
            Node close2{.type = Node::Type::EndIf};
            close2.data.end_if.merge = latch;
            program.syntax_list.push_back(close2);
        }

        IR::IREmitter l{*latch};
        const IR::U32 next =
            early_next ? *early_next : IR::U32{l.IAdd(IR::U32{IR::Value{index}}, l.Imm32(1u))};
        increment = next.Inst();
        Place(latch);

        IR::IREmitter c{*cont};
        const IR::U1 again = c.ConditionRef(c.Imm1(true));
        Place(cont);
        Node repeat{.type = Node::Type::Repeat};
        repeat.data.repeat = {again, header, merge};
        program.syntax_list.push_back(repeat);

        IR::IREmitter m{*merge};
        if (variant == Variant::LiveOut) {
            m.StoreBufferU32(1, m.Imm32(ParticleBuffer), m.Imm32(0x200000u), IR::Value{index}, {});
        }
        Place(merge);

        index->AddPhiOperand(pre, start);
        index->AddPhiOperand(cont, next);
        active->AddPhiOperand(pre, IR::Value{true});
        active->AddPhiOperand(cont, still);
    }

    size_t InstCount() const {
        size_t n = 0;
        for (const IR::Block* block : program.blocks) {
            n += std::distance(block->begin(), block->end());
        }
        return n;
    }
};

// Executes the structured IR for one invocation. Atomics are executed in program order across the invocations
// run on one Machine, like lanes serialised on the GDS counter.
struct Machine {
    const IR::Program& program;
    std::vector<u32> emitter = std::vector<u32>(16, 0);
    u32 counter = 0;
    u64 atomics = 0;
    u64 lane_atomics = 0;
    u32 last_count = 0;
    std::vector<std::pair<u32, u32>> writes;
    std::vector<std::pair<u32, u32>> other_writes;
    u64 iteration_limit = 1u << 16;
    std::string error;

    explicit Machine(const IR::Program& p) : program{p} {}

    static float F(u32 bits) {
        return std::bit_cast<float>(bits);
    }
    static u32 U(float value) {
        return std::bit_cast<u32>(value);
    }
    // v_cvt_i32_f32: NaN is 0, out-of-range values saturate.
    static u32 CvtI32(float value) {
        if (std::isnan(value)) {
            return 0;
        }
        if (value >= 2147483648.0f) {
            return 0x7FFFFFFFu;
        }
        if (value <= -2147483648.0f) {
            return 0x80000000u;
        }
        return u32(s32(value));
    }

    u32 Get(const std::unordered_map<const IR::Inst*, u32>& values, const IR::Value& v) const {
        if (v.IsImmediate()) {
            switch (v.Type()) {
            case IR::Type::U1:
                return v.U1() ? 1 : 0;
            case IR::Type::U32:
                return v.U32();
            case IR::Type::F32:
                return U(v.F32());
            default:
                return 0;
            }
        }
        const auto it = values.find(v.Inst());
        return it == values.end() ? 0 : it->second;
    }

    bool Exec(const IR::Block* block, const IR::Block* pred, u32 lane,
              std::unordered_map<const IR::Inst*, u32>& values) {
        std::vector<std::pair<const IR::Inst*, u32>> phis;
        for (const IR::Inst& inst : *block) {
            if (inst.GetOpcode() != IR::Opcode::Phi) {
                continue;
            }
            bool found = false;
            for (size_t k = 0; k < inst.NumArgs(); ++k) {
                if (inst.PhiBlock(k) == pred) {
                    phis.emplace_back(&inst, Get(values, inst.Arg(k)));
                    found = true;
                }
            }
            if (!found) {
                error = "phi without predecessor";
                return false;
            }
        }
        for (const auto& [phi, value] : phis) {
            values[phi] = value;
        }
        for (const IR::Inst& inst : *block) {
            const auto a = [&](size_t i) { return Get(values, inst.Arg(i)); };
            u32 out = 0;
            switch (inst.GetOpcode()) {
            case IR::Opcode::Phi:
                continue;
            case IR::Opcode::GetAttributeU32:
                out = lane;
                break;
            case IR::Opcode::LoadBufferU32:
                out = emitter.at(a(1));
                break;
            case IR::Opcode::BitCastF32U32:
            case IR::Opcode::ConditionRef:
                out = a(0);
                break;
            case IR::Opcode::FPMul32:
                out = U(F(a(0)) * F(a(1)));
                break;
            case IR::Opcode::ConvertF32S32:
                out = U(float(s32(a(0))));
                break;
            case IR::Opcode::ConvertS32F32:
                out = CvtI32(F(a(0)));
                last_count = out;
                break;
            case IR::Opcode::IAdd32:
                out = a(0) + a(1);
                break;
            case IR::Opcode::ISub32:
                out = a(0) - a(1);
                break;
            case IR::Opcode::IMul32:
                out = a(0) * a(1);
                break;
            case IR::Opcode::ShiftRightLogical32:
                out = a(0) >> (a(1) & 31);
                break;
            case IR::Opcode::SMin32:
                out = u32(std::min(s32(a(0)), s32(a(1))));
                break;
            case IR::Opcode::SLessThan32:
                out = s32(a(0)) < s32(a(1));
                break;
            case IR::Opcode::UGreaterThan32:
                out = a(0) > a(1);
                break;
            case IR::Opcode::UGreaterThanEqual32:
                out = a(0) >= a(1);
                break;
            case IR::Opcode::INotEqual32:
                out = a(0) != a(1);
                break;
            case IR::Opcode::LogicalAnd:
                out = a(0) && a(1);
                break;
            case IR::Opcode::LogicalNot:
                out = !a(0);
                break;
            case IR::Opcode::SelectU32:
                out = a(0) ? a(1) : a(2);
                break;
            case IR::Opcode::BufferAtomicISub32:
                out = counter;
                counter -= a(2);
                break;
            case IR::Opcode::BufferAtomicIAdd32:
                out = counter;
                counter += a(2);
                ++atomics;
                ++lane_atomics;
                break;
            case IR::Opcode::StoreBufferU32:
                (a(1) < 0x100000u ? writes : other_writes).emplace_back(a(1), a(2));
                continue;
            default:
                error = std::string{"unsupported "} + std::string{IR::NameOf(inst.GetOpcode())};
                return false;
            }
            values[&inst] = out;
        }
        return true;
    }

    size_t Find(Node::Type type, const IR::Block* block, size_t from = 0) const {
        const auto& list = program.syntax_list;
        for (size_t n = from; n < list.size(); ++n) {
            if (list[n].type != type) {
                continue;
            }
            if (type == Node::Type::Block && list[n].data.block == block) {
                return n;
            }
            if (type == Node::Type::EndIf && list[n].data.end_if.merge == block) {
                return n;
            }
        }
        return list.size();
    }

    // False when the invocation does not finish within the iteration limit.
    bool Run(u32 lane) {
        const auto& list = program.syntax_list;
        std::unordered_map<const IR::Inst*, u32> values;
        const IR::Block* pred = nullptr;
        u64 iterations = 0;
        lane_atomics = 0;
        for (size_t pc = 0; pc < list.size();) {
            const Node& node = list[pc];
            switch (node.type) {
            case Node::Type::Block:
                if (!Exec(node.data.block, pred, lane, values)) {
                    return false;
                }
                pred = node.data.block;
                ++pc;
                break;
            case Node::Type::If:
                pc = Get(values, node.data.if_node.cond) ? pc + 1
                                                         : Find(Node::Type::EndIf, node.data.if_node.merge, pc) + 1;
                break;
            case Node::Type::Break:
                pc = Get(values, node.data.break_node.cond) ? Find(Node::Type::Block, node.data.break_node.merge)
                                                            : pc + 1;
                break;
            case Node::Type::Repeat:
                if (++iterations > iteration_limit) {
                    return false;
                }
                pc = Get(values, node.data.repeat.cond) ? Find(Node::Type::Block, node.data.repeat.loop_header)
                                                        : pc + 1;
                break;
            default:
                ++pc;
                break;
            }
        }
        return true;
    }

    // One emitter: its 64 lanes, serialised on the counter. False if any lane does not finish.
    bool RunEmitter(u64* max_lane_atomics = nullptr) {
        bool finished = true;
        for (u32 lane = 0; lane < Lanes; ++lane) {
            finished &= Run(lane);
            if (max_lane_atomics) {
                *max_lane_atomics = std::max(*max_lane_atomics, lane_atomics);
            }
        }
        return finished;
    }
};

void SetEmitter(Machine& m, float radius, s32 density) {
    m.emitter[3] = Machine::U(radius);
    m.emitter[4] = u32(density);
}

// The counter value the original loop leaves: every lane appends once per index of its range.
u32 OriginalIncrements(u32 count) {
    const u32 per_lane = (count + 63u) >> 6;
    u32 total = 0;
    for (u32 lane = 0; lane < Lanes; ++lane) {
        const s32 start = s32(lane * per_lane);
        const s32 end = std::min(s32(count), s32(per_lane + lane * per_lane));
        if (start < end) {
            total += u32(end - start);
        }
    }
    return total;
}

// Inputs whose emitter count is exactly `target` under the shader's float arithmetic.
std::optional<std::pair<float, s32>> InputsFor(u32 target) {
    Spawner probe;
    Machine m{probe.program};
    for (s32 density = 1; density < 200000; ++density) {
        float radius = std::sqrt(float(target) / (18.849556f * float(density)));
        for (int step = 0; step < 64; ++step) {
            SetEmitter(m, radius, density);
            m.iteration_limit = 0;
            m.Run(Lanes);
            if (m.last_count == target) {
                return std::pair{radius, density};
            }
            radius = std::nextafter(radius, m.last_count < target ? 1e30f : 0.0f);
        }
    }
    return std::nullopt;
}

struct Outcome {
    bool finished{};
    u32 counter{};
    u64 atomics{};
    u64 max_lane_atomics{};
    std::vector<std::pair<u32, u32>> writes;
};

Outcome RunOne(bool bounded, float radius, s32 density, u32 counter_start, u64 limit = 1u << 16,
               Variant variant = Variant::Exact) {
    Spawner s{variant};
    if (bounded) {
        Optimization::BoundSpawnAppendLoops(s.program);
    }
    Machine m{s.program};
    m.iteration_limit = limit;
    m.counter = counter_start;
    SetEmitter(m, radius, density);
    Outcome o;
    o.finished = m.RunEmitter(&o.max_lane_atomics);
    o.counter = m.counter;
    o.atomics = m.atomics;
    o.writes = m.writes;
    std::sort(o.writes.begin(), o.writes.end());
    return o;
}

u32 CountOf(float radius, s32 density) {
    Spawner s;
    Machine m{s.program};
    m.iteration_limit = 0;
    SetEmitter(m, radius, density);
    m.Run(Lanes);
    return m.last_count;
}

Info ComputeInfo(bool gds) {
    Info info{};
    info.hw_stage = HwStage::Compute;
    info.sw_stage = SwStage::Compute;
    info.buffers.push_back(BufferResource{.buffer_type = BufferType::Guest});
    if (gds) {
        info.buffers.push_back(BufferResource{.buffer_type = BufferType::GdsBuffer, .is_written = true});
    }
    return info;
}

// Any compute shader using GDS may be rewritten, whatever its hash; nothing else changes.
void TestRevision() {
    CHECK(Optimization::SpawnLoopBoundRevision(ComputeInfo(true)) == 7);
    CHECK(Optimization::SpawnLoopBoundRevision(ComputeInfo(false)) == 0);
    Info vertex = ComputeInfo(true);
    vertex.hw_stage = HwStage::Vertex;
    CHECK(Optimization::SpawnLoopBoundRevision(vertex) == 0);
    for (const u64 hash : std::initializer_list<u64>{Spawner106, Spawner100, 0xc7ba9905ULL, 0x5f5d3b8dULL, 0x12345678ULL}) {
        Spawner s;
        s.info.pgm_hash = hash;
        CHECK(Optimization::BoundSpawnAppendLoops(s.program) == 1);
    }
}

// The normal log names every shader whose loop was bounded.
void TestNotice() {
    CHECK(Optimization::SpawnLoopBoundNotice(Spawner106, 1) == "Particle spawn loop bounded: cs 0xe114750a, 1 loop(s)");
    CHECK(Optimization::SpawnLoopBoundNotice(0x0d17f243, 2) == "Particle spawn loop bounded: cs 0x0d17f243, 2 loop(s)");
}

void TestPatternIsExact() {
    Spawner exact;
    CHECK(Optimization::BoundSpawnAppendLoops(exact.program) == 1);

    for (const Variant v : {Variant::StoreOutsideGuard, Variant::NoBudgetTest, Variant::LiveOut,
                            Variant::AppendInsideIf, Variant::AppendAddsTwo, Variant::AppendToGuestBuffer,
                            Variant::CounterConsumedElsewhere, Variant::VertexStage}) {
        Spawner s{v};
        const size_t before = s.InstCount();
        CHECK(Optimization::BoundSpawnAppendLoops(s.program) == 0);
        CHECK(s.InstCount() == before);
        CHECK(s.append->Arg(2).IsImmediate());
    }
}

// The compiled loop carries the bound: the append adds a header Phi that starts at 1, the index advances by it,
// and the Phi takes what the lane has left once an append index reaches the budget.
void TestBoundInIr() {
    Spawner s;
    CHECK(Optimization::BoundSpawnAppendLoops(s.program) == 1);
    const IR::Value step_value = s.append->Arg(2);
    CHECK(!step_value.IsImmediate());
    if (step_value.IsImmediate()) {
        return;
    }
    IR::Inst* step = step_value.Inst();
    CHECK(step->GetOpcode() == IR::Opcode::Phi);
    CHECK(step->NumArgs() == 2);
    CHECK(s.increment->Arg(1) == IR::Value{step});
    bool from_preheader_one = false;
    IR::Inst* next = nullptr;
    for (size_t k = 0; k < step->NumArgs(); ++k) {
        if (step->Arg(k).IsImmediate()) {
            from_preheader_one = step->Arg(k).U32() == 1;
        } else {
            next = step->Arg(k).Inst();
        }
    }
    CHECK(from_preheader_one);
    CHECK(next && next->GetOpcode() == IR::Opcode::SelectU32);
    if (!next) {
        return;
    }
    const IR::Inst* spent = next->Arg(0).TryInst();
    CHECK(spent && spent->GetOpcode() == IR::Opcode::UGreaterThanEqual32);
    CHECK(spent && spent->Arg(0) == IR::Value{s.append});
    CHECK(spent && spent->Arg(1).IsImmediate() && spent->Arg(1).U32() == Budget);
    const IR::Inst* rest = next->Arg(1).TryInst();
    CHECK(rest && rest->GetOpcode() == IR::Opcode::ISub32 && rest->Arg(1) == IR::Value{s.increment});
    CHECK(next->Arg(2).IsImmediate() && next->Arg(2).U32() == 1);
}

// Normal emitters: identical particles (index and slot), identical counter, nothing bounded.
void TestNormalCountsUnchanged() {
    std::vector<u32> targets{0, 1, 18, 63, 64, 65, 1000, 4095, 4096, 4097, 8192, 16384};
    for (const u32 target : targets) {
        const auto inputs = target == 0 ? std::optional{std::pair{0.0f, 5}} : InputsFor(target);
        CHECK(inputs.has_value());
        if (!inputs) {
            std::printf("  no inputs for count %u\n", target);
            continue;
        }
        CHECK(CountOf(inputs->first, inputs->second) == target);
        for (const u32 start : {0u, 1000u, Budget - target % Budget, Budget - 1, Budget, Budget + 7}) {
            const Outcome original = RunOne(false, inputs->first, inputs->second, start);
            const Outcome bounded = RunOne(true, inputs->first, inputs->second, start);
            CHECK(original.finished && bounded.finished);
            CHECK(bounded.writes == original.writes);
            CHECK(bounded.counter == original.counter);
            CHECK(original.counter == start + OriginalIncrements(target));
            if (start + target <= Budget) {
                CHECK(bounded.atomics == original.atomics);
            }
            CHECK(bounded.atomics <= std::min<u64>(original.atomics, u64(Budget - std::min(start, Budget)) + 2 * Lanes));
            if (bounded.writes != original.writes || bounded.counter != original.counter) {
                std::printf("  count %u start %u: writes %zu/%zu counter %u/%u\n", target, start,
                            bounded.writes.size(), original.writes.size(), bounded.counter, original.counter);
            }
        }
    }
}

// The index may advance in the append's own block (41f570d0) or before the append (71a55369, ef9e164c).
void TestIncrementPlacement(Variant variant) {
    Spawner s{variant};
    CHECK(Optimization::BoundSpawnAppendLoops(s.program) == 1);
    for (const u32 target : {18u, 4097u, 16384u}) {
        const auto inputs = InputsFor(target);
        CHECK(inputs.has_value());
        if (!inputs) {
            continue;
        }
        for (const u32 start : {0u, 4000u}) {
            const Outcome original = RunOne(false, inputs->first, inputs->second, start, 1u << 16,
                                            variant);
            const Outcome bounded = RunOne(true, inputs->first, inputs->second, start, 1u << 16, variant);
            CHECK(original.finished && bounded.finished);
            CHECK(bounded.writes == original.writes);
            CHECK(bounded.counter == original.counter);
        }
    }
    const Outcome saturated =
        RunOne(true, 1.0e6f, 1000, 0, MaxAtomicsPerEmitter, variant);
    CHECK(saturated.finished);
    CHECK(saturated.atomics <= MaxAtomicsPerEmitter);
    CHECK(saturated.counter == OriginalIncrements(0x7FFFFFFFu));
}

// Each particle index of the lane ranges is written once, at the slot its append returned.
void TestRangesAndSlots() {
    const auto inputs = InputsFor(3000);
    CHECK(inputs.has_value());
    if (!inputs) {
        return;
    }
    const Outcome o = RunOne(true, inputs->first, inputs->second, 0);
    CHECK(o.writes.size() == 3000);
    std::vector<u32> indices;
    for (size_t k = 0; k < o.writes.size(); ++k) {
        CHECK(o.writes[k].first == k);
        indices.push_back(o.writes[k].second);
    }
    std::sort(indices.begin(), indices.end());
    for (size_t k = 0; k < indices.size(); ++k) {
        CHECK(indices[k] == k);
    }
}

// Pathological emitters finish after a bounded number of appends, write exactly the budget and leave the counter
// where the original loop would.
void TestPathologicalBounded() {
    struct Case {
        const char* name;
        float radius;
        s32 density;
    };
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const Case cases[] = {
        {"reporter saturation", 1.0e6f, 1000},
        {"near INT_MAX", 1.0f, 113923000},
        {"positive infinity radius", inf, 1},
        {"NaN radius", nan, 3},
        {"negative radius", -2.0e5f, 9},
        {"extreme density", 3.0f, std::numeric_limits<s32>::max()},
        {"negative density", 4.0f, -500},
        {"minimum density", 4.0f, std::numeric_limits<s32>::min()},
        {"zero density", 4.0f, 0},
    };
    for (const auto& c : cases) {
        const u32 count = CountOf(c.radius, c.density);
        const u32 expected_counter = OriginalIncrements(count);
        for (const u32 start : {0u, 4000u, Budget, 1000000u}) {
            const Outcome o = RunOne(true, c.radius, c.density, start, MaxAtomicsPerEmitter);
            CHECK(o.finished);
            CHECK(o.atomics <= MaxAtomicsPerEmitter);
            CHECK(o.max_lane_atomics <= Budget + 2);
            CHECK(o.counter == start + expected_counter);
            const u32 room = start < Budget ? std::min(Budget - start, expected_counter) : 0;
            CHECK(o.writes.size() == room);
            if (!o.finished || o.counter != start + expected_counter || o.writes.size() != room) {
                std::printf("  %s start %u: count %#x finished %d atomics %llu counter %u writes %zu\n", c.name,
                            start, count, o.finished, static_cast<unsigned long long>(o.atomics), o.counter,
                            o.writes.size());
            }
        }
    }
    CHECK(CountOf(1.0e6f, 1000) == 0x7FFFFFFFu);
    CHECK(CountOf(inf, 1) == 0x7FFFFFFFu);
    CHECK(CountOf(nan, 3) == 0);
    CHECK(OriginalIncrements(0x7FFFFFFFu) == 63u * 33554432u);

    // Without the bound the same emitter is still appending far past that limit.
    const Outcome original = RunOne(false, 1.0e6f, 1000, 0, 16 * MaxAtomicsPerEmitter);
    CHECK(!original.finished);
    CHECK(original.atomics > 16 * MaxAtomicsPerEmitter);
}

// A full 1024-lane workgroup of oversized emitters sharing one counter (kept below a counter wrap).
void TestWorkgroupBounded() {
    Spawner s;
    CHECK(Optimization::BoundSpawnAppendLoops(s.program) == 1);
    Machine m{s.program};
    m.iteration_limit = MaxAtomicsPerEmitter;
    bool finished = true;
    u64 expected = 0;
    for (u32 emitter = 0; emitter < 16; ++emitter) {
        const s32 density = 10000000 + s32(emitter);
        SetEmitter(m, 1.0f, density);
        expected += OriginalIncrements(CountOf(1.0f, density));
        finished &= m.RunEmitter();
    }
    CHECK(finished);
    CHECK(expected > 16ull * 100000000);
    CHECK(expected < (1ull << 32));
    CHECK(m.atomics <= Budget + 2ull * 1024);
    CHECK(m.writes.size() == Budget);
    CHECK(m.counter == u32(expected));
}

// 0x8cdf3073 appends twice per particle to one counter, each under the same budget test: both
// appends take the step, and the second tells whether the budget is spent.
void TestTwoAppendsToOneCounter() {
    {
        Spawner s{Variant::TwoAppends};
        CHECK(Optimization::BoundSpawnAppendLoops(s.program) == 1);
        const IR::Value step = s.append->Arg(2);
        CHECK(!step.IsImmediate() && step.Inst()->GetOpcode() == IR::Opcode::Phi);
        CHECK(s.second_append->Arg(2) == step);
        CHECK(s.increment->Arg(1) == step);
        const IR::Inst* next = step.IsImmediate() ? nullptr : step.Inst()->Arg(0).TryInst();
        const IR::Inst* other = step.IsImmediate() ? nullptr : step.Inst()->Arg(1).TryInst();
        const IR::Inst* select = next && next->GetOpcode() == IR::Opcode::SelectU32 ? next : other;
        CHECK(select && select->GetOpcode() == IR::Opcode::SelectU32);
        const IR::Inst* spent = select ? select->Arg(0).TryInst() : nullptr;
        CHECK(spent && spent->GetOpcode() == IR::Opcode::UGreaterThanEqual32);
        CHECK(spent && spent->Arg(0) == IR::Value{s.second_append});
    }
    {
        Spawner s{Variant::TwoAppendsConstantCap};
        const size_t before = s.InstCount();
        CHECK(Optimization::BoundSpawnAppendLoops(s.program) == 0);
        CHECK(s.InstCount() == before);
        CHECK(s.append->Arg(2).IsImmediate() && s.second_append->Arg(2).IsImmediate());
    }

    for (const u32 target : {1u, 63u, 64u, 1000u, 2047u, 2048u, 2049u, 4095u, 4096u, 8192u}) {
        const auto inputs = InputsFor(target);
        CHECK(inputs.has_value());
        if (!inputs) {
            continue;
        }
        for (const u32 start : {0u, 1u, 2000u, Budget - 1, Budget, Budget + 7}) {
            const Outcome original = RunOne(false, inputs->first, inputs->second, start, 1u << 16, Variant::TwoAppends);
            const Outcome bounded = RunOne(true, inputs->first, inputs->second, start, 1u << 16, Variant::TwoAppends);
            CHECK(original.finished && bounded.finished);
            CHECK(bounded.writes == original.writes);
            CHECK(bounded.counter == original.counter);
            CHECK(original.counter == start + 2 * OriginalIncrements(target));
        }
    }

    // The saturated emitter ends within the budget plus two iterations per lane and leaves the counter where the
    // original two appends per index would.
    for (const auto& [radius, density] : {std::pair{1.0e6f, s32{1000}}, std::pair{1.0f, s32{113923000}}}) {
        const u32 count = CountOf(radius, density);
        for (const u32 start : {0u, 3000u, Budget, 1000000u}) {
            const Outcome o = RunOne(true, radius, density, start, MaxAtomicsPerEmitter, Variant::TwoAppends);
            CHECK(o.finished);
            CHECK(o.atomics <= 2 * MaxAtomicsPerEmitter);
            CHECK(o.counter == start + 2 * OriginalIncrements(count));
            const u32 room = start < Budget ? std::min(Budget - start, 2 * OriginalIncrements(count)) : 0;
            CHECK(o.writes.size() == room);
        }
    }
    const Outcome original =
        RunOne(false, 1.0e6f, 1000, 0, 16 * MaxAtomicsPerEmitter, Variant::TwoAppends);
    CHECK(!original.finished);
}

// Two appends that do not share both counter and budget: the lane ends once both pools are spent, and each append
// still adds one particle at a time.
void TestSecondAppendWithItsOwnPool() {
    for (const Variant v : {Variant::SecondAppendOtherCounter, Variant::SecondAppendOtherBudget}) {
        Spawner s{v};
        CHECK(Optimization::BoundSpawnAppendLoops(s.program) == 1);
        CHECK(s.append->Arg(2).IsImmediate() && s.second_append->Arg(2).IsImmediate());
        for (const u32 target : {1u, 64u, 2049u, 8192u}) {
            const auto inputs = InputsFor(target);
            CHECK(inputs.has_value());
            if (!inputs) {
                continue;
            }
            for (const u32 start : {0u, Budget / 2 - 1, Budget, Budget + 7}) {
                const Outcome original = RunOne(false, inputs->first, inputs->second, start, 1u << 16, v);
                const Outcome bounded = RunOne(true, inputs->first, inputs->second, start, 1u << 16, v);
                CHECK(original.finished && bounded.finished);
                CHECK(bounded.writes == original.writes && bounded.counter == original.counter);
            }
        }
        for (const u32 start : {0u, 1000000u}) {
            const Outcome original = RunOne(false, 1.0e6f, 1000, start, MaxAtomicsPerEmitter, v);
            const Outcome bounded = RunOne(true, 1.0e6f, 1000, start, MaxAtomicsPerEmitter, v);
            CHECK(!original.finished && bounded.finished);
            CHECK(bounded.writes == original.writes);
        }
    }
}

// The real cs 0x8cdf3073 (two appends per particle to one GDS counter, 10624 particles), decoded from each prepared
// build's stream.dat and run lane by lane before and after the bound: the counter, the writes, the order of the lanes'
// atomics and partial waves are compared. A build without its stream.dat or without the shader is reported, not run.
namespace RealSpawner {
using namespace RealShader;

constexpr u32 Capacity = 10624;

std::vector<std::vector<u32>> Emitters(const std::vector<float>& scales, float length) {
    std::vector<std::vector<u32>> out;
    for (const float scale : scales) {
        std::vector<u32> record(25, 0);
        record[3] = std::bit_cast<u32>(length);
        record[8] = std::bit_cast<u32>(scale);
        record[15] = std::bit_cast<u32>(0.5f);
        for (u32 i = 16; i < 24; ++i) {
            record[i] = std::bit_cast<u32>(0.25f * float(i - 15));
        }
        out.push_back(record);
    }
    return out;
}

std::map<const IR::Inst*, u32> StoreSites(const IR::Program& program) {
    std::map<const IR::Inst*, u32> sites;
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            const auto op = inst.GetOpcode();
            if (op == IR::Opcode::StoreBufferU32x2 || op == IR::Opcode::StoreBufferU32x3 ||
                op == IR::Opcode::StoreBufferU32x4) {
                sites.emplace(&inst, u32(sites.size()));
            }
        }
    }
    return sites;
}

using Reference = std::map<std::tuple<u32, u32, u32>, std::pair<u32, std::array<u32, 4>>>;

bool HasError(const RunResult& result) {
    for (const auto& lane : result.lanes) {
        if (!lane.error.empty()) {
            std::printf("  interpreter: %s\n", lane.error.c_str());
            return true;
        }
    }
    return false;
}

u64 TotalIterations(const RunResult& result) {
    u64 total = 0;
    for (const auto& lane : result.lanes) {
        if (lane.ran && lane.init && lane.bound && lane.active) {
            total += u64(std::max<s64>(0, s64(*lane.bound) - *lane.init));
        }
    }
    return total;
}

void CheckBuild(const std::string& build, const std::filesystem::path& stream) {
    // CUSA00062 1.00 has the same code under a hash of its own, and none under the other.
    const bool first_release = build == "CUSA00062-1.00";
    const u64 Hash = first_release ? 0x542f648d : 0x8cdf3073;
    const auto code = FindComputeShader(stream, Hash);
    CHECK(code.has_value());
    if (!code) {
        std::printf("  %s: cs %#llx is not in this build\n", build.c_str(), static_cast<unsigned long long>(Hash));
        return;
    }
    CHECK(!first_release || !FindComputeShader(stream, 0x8cdf3073));
    const auto original = Translate(*code, Hash, false);
    const auto bounded = Translate(*code, Hash, true);
    CHECK(original->loops_bounded == 0);
    CHECK(bounded->loops_bounded == 1);
    const auto sites_original = StoreSites(*original->program);
    const auto sites_bounded = StoreSites(*bounded->program);
    CHECK(sites_original.size() == 8 && sites_bounded.size() == 8);

    struct Scenario {
        const char* name;
        std::vector<float> scales;
        float length;
        u64 mask;
        bool interleave;
    };
    const Scenario scenarios[] = {
        {"tiny", {0.0049f}, 1.0f, ~0ull, false},
        {"one wave of 1000", {1.0f}, 0.98f, ~0ull, false},
        {"below capacity", {9.0f}, 1.0f, ~0ull, false},
        {"above capacity", {12.0f}, 1.0f, ~0ull, true},
        {"partial wave", {7.0f}, 1.0f, 0x1FFFFull, true},
        {"two waves", {6.0f, 3.0f}, 1.0f, ~0ull, true},
        {"no particles", {0.0f}, 1.0f, ~0ull, false},
    };
    for (const auto& scenario : scenarios) {
        const auto emitters = Emitters(scenario.scales, scenario.length);
        for (const u32 start : {0u, 10000u, 10623u, 10700u}) {
            RunConfig config;
            config.emitter = [&](u32 index, u32 offset) {
                return index < emitters.size() ? emitters[index][offset / 4] : 0u;
            };
            config.counter_start = start;
            config.lanes = 64 * u32(emitters.size());
            config.lane_mask = scenario.mask;

            RunConfig every_iteration = config;
            every_iteration.atomics_return_zero = true;
            every_iteration.iteration_cap = 4000;
            const RunResult all = Interpreter{*original->program, every_iteration}.Run();
            CHECK(!HasError(all));
            Reference reference;
            for (const auto& e : all.stores) {
                reference[{e.lane, sites_original.at(e.site), e.ordinal}] = {e.offset, e.data};
            }
            const u64 appends = 2 * TotalIterations(all);

            const RunResult before = Interpreter{*original->program, config}.Run();
            const RunResult after = Interpreter{*bounded->program, config}.Run();
            CHECK(!HasError(before) && !HasError(after));
            CHECK(before.counter == u32(start + appends) && after.counter == before.counter);
            bool same = before.stores.size() == after.stores.size();
            for (size_t i = 0; same && i < before.stores.size(); ++i) {
                const auto& x = before.stores[i];
                const auto& y = after.stores[i];
                same = x.lane == y.lane && x.index == y.index && x.offset == y.offset && x.data == y.data &&
                       sites_original.at(x.site) == sites_bounded.at(y.site);
            }
            CHECK(same);
            CHECK(after.atomics <= before.atomics);

            // Every slot below the capacity is written once, by one of the appends; none above it.
            const auto slots_hold = [&](const RunResult& r) {
                std::set<u32> slots;
                for (const auto& e : r.stores) {
                    if (e.index >= Capacity || e.index < start) {
                        return false;
                    }
                    slots.insert(e.index);
                }
                return slots.size() == (start < Capacity ? std::min<u64>(Capacity - start, appends) : 0);
            };
            CHECK(slots_hold(before) && slots_hold(after));

            // Other interleavings: each store is a particle the unbounded run makes, at a slot taken once.
            for (const bool use_bounded : {false, true}) {
                if (!scenario.interleave || (start != 0 && start != 10623)) {
                    break;
                }
                const IR::Program& program = use_bounded ? *bounded->program : *original->program;
                const auto& sites = use_bounded ? sites_bounded : sites_original;
                for (const Order order : {Order::RoundRobin, Order::Random}) {
                    RunConfig interleaved = config;
                    interleaved.order = order;
                    interleaved.seed = 7;
                    const RunResult r = Interpreter{program, interleaved}.Run();
                    CHECK(!HasError(r));
                    CHECK(r.counter == u32(start + appends));
                    CHECK(slots_hold(r));
                    bool made = true;
                    for (const auto& e : r.stores) {
                        const auto it = reference.find({e.lane, sites.at(e.site), e.ordinal});
                        made &= it != reference.end() && it->second.first == e.offset && it->second.second == e.data;
                    }
                    CHECK(made);
                }
            }
        }
    }

    // Emitter counts far past any pool: the bounded loop ends within its budget and leaves the counter where every
    // append of the original would.
    struct Extreme {
        float length;
        float scale;
    };
    for (const Extreme extreme : {Extreme{1.0e6f, 1000.0f}, Extreme{INFINITY, 1.0f}, Extreme{NAN, 1.0f},
                                  Extreme{-5.0e4f, 9.0f}, Extreme{3.0f, 1.0e9f}}) {
        std::vector<u32> record(25, 0);
        record[3] = std::bit_cast<u32>(extreme.length);
        record[8] = std::bit_cast<u32>(extreme.scale);
        record[15] = std::bit_cast<u32>(0.5f);
        for (const u32 start : {0u, 9000u, 10624u, 1000000u}) {
            for (const Order order : {Order::Serial, Order::Random}) {
                RunConfig config;
                config.emitter = [&](u32 index, u32 offset) { return index == 0 ? record[offset / 4] : 0u; };
                config.counter_start = start;
                config.order = order;
                config.seed = 3;
                config.iteration_cap = 100000;
                const RunResult r = Interpreter{*bounded->program, config}.Run();
                bool capped = false;
                for (const auto& lane : r.lanes) {
                    capped |= lane.capped;
                }
                CHECK(!capped && !HasError(r));
                CHECK(r.counter == u32(start + 2 * TotalIterations(r)));
                CHECK(r.atomics <= 2ull * (Capacity + 2 * 64) + 64 * 4);
            }
        }
    }

    // The counter passing 2^32 inside the loop still ends at the original's value.
    const auto emitters = Emitters({5.0f}, 1.0f);
    for (const u32 start : {0xFFFFFF00u, 0xFFFFFFFFu}) {
        RunConfig config;
        config.emitter = [&](u32 index, u32 offset) { return index < 1 ? emitters[0][offset / 4] : 0u; };
        config.counter_start = start;
        config.lanes = 64;
        const RunResult before = Interpreter{*original->program, config}.Run();
        const RunResult after = Interpreter{*bounded->program, config}.Run();
        CHECK(before.counter == after.counter);
    }
    std::printf("  %s: cs %#llx checked against its decoded instructions\n", build.c_str(),
                static_cast<unsigned long long>(Hash));
}

} // namespace RealSpawner

// cs 0x7e147ee8 (a 64-invocation workgroup) and cs 0x1016fb25 (1024) use a wave64 ballot under divergent control
// flow, which the lowering cannot place at a rendezvous on 32-lane subgroups. Both run lane by lane under the native
// 64-lane ballot and under a 32-lane subgroup-local one: nothing a lane stores or counts may differ.
namespace RealWave64 {
using namespace RealShader;

std::map<const IR::Inst*, u32> StoreSites(const IR::Program& program) {
    std::map<const IR::Inst*, u32> sites;
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            const auto op = inst.GetOpcode();
            if (op == IR::Opcode::StoreBufferU32 || op == IR::Opcode::StoreBufferU32x2 ||
                op == IR::Opcode::StoreBufferU32x3 || op == IR::Opcode::StoreBufferU32x4) {
                sites.emplace(&inst, u32(sites.size()));
            }
        }
    }
    return sites;
}

u32 FieldValue(u64 seed, u32 index, u32 offset) {
    u64 x = seed * 7919ull + index * 104729ull + offset * 31ull;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    x ^= x >> 33;
    switch (u32(x >> 20) % 8) {
    case 0:
        return std::bit_cast<u32>(float((x >> 32) % 1000) / 100.0f);
    case 1:
        return u32((x >> 32) % 8);
    case 2:
        return 0;
    case 3:
        return 1;
    case 4:
        return std::bit_cast<u32>(float((x >> 32) % 64));
    case 5:
        return std::bit_cast<u32>(-float((x >> 32) % 8));
    default:
        return u32(x >> 32);
    }
}

void CheckShader(const std::string& build, const std::filesystem::path& stream, u64 hash, u32 lanes) {
    const auto code = FindComputeShader(stream, hash);
    CHECK(code.has_value());
    if (!code) {
        std::printf("  %s: cs %#llx is not in this build\n", build.c_str(), static_cast<unsigned long long>(hash));
        return;
    }
    const auto translated = Translate(*code, hash, false, false);
    const auto sites = StoreSites(*translated->program);
    int active_ballots = 0;
    for (u64 seed = 1; seed <= 40; ++seed) {
        RunConfig config;
        config.emitter = [&](u32 index, u32 offset) { return FieldValue(seed, index, offset); };
        config.lanes = lanes;
        const RunResult first = Interpreter{*translated->program, config}.Run();
        CHECK(!RealSpawner::HasError(first));
        bool any = false;
        for (const auto& [inst, predicates] : first.ballots) {
            for (const u8 predicate : predicates) {
                any |= predicate != 0;
            }
        }
        if (!any) {
            continue;
        }
        ++active_ballots;
        config.ballot_predicates = &first.ballots;
        config.subgroup_size = 64;
        const RunResult wave = Interpreter{*translated->program, config}.Run();
        config.subgroup_size = 32;
        const RunResult subgroup = Interpreter{*translated->program, config}.Run();
        CHECK(!RealSpawner::HasError(wave) && !RealSpawner::HasError(subgroup));
        CHECK(wave.counter == subgroup.counter && wave.stores.size() == subgroup.stores.size());
        bool same = wave.stores.size() == subgroup.stores.size();
        for (size_t i = 0; same && i < wave.stores.size(); ++i) {
            const auto& x = wave.stores[i];
            const auto& y = subgroup.stores[i];
            same = x.lane == y.lane && x.index == y.index && x.offset == y.offset && x.data == y.data &&
                   x.count == y.count && sites.at(x.site) == sites.at(y.site);
        }
        CHECK(same);
    }
    // The spawn-loop bound leaves what the ballots feed alone: bounded and original runs agree under the native ballot.
    const auto bounded = Translate(*code, hash, true, false);
    const auto bounded_sites = StoreSites(*bounded->program);
    for (u64 seed = 1; seed <= 12; ++seed) {
        RunConfig config;
        config.emitter = [&](u32 index, u32 offset) { return FieldValue(seed, index, offset); };
        config.lanes = lanes;
        config.iteration_cap = 3000;
        const RunResult first = Interpreter{*translated->program, config}.Run();
        config.ballot_predicates = &first.ballots;
        const RunResult before = Interpreter{*translated->program, config}.Run();
        bool capped = false;
        for (const auto& lane : before.lanes) {
            capped |= lane.capped;
        }
        if (capped) {
            continue;
        }
        config.ballot_predicates = nullptr;
        const RunResult bounded_first = Interpreter{*bounded->program, config}.Run();
        config.ballot_predicates = &bounded_first.ballots;
        const RunResult after = Interpreter{*bounded->program, config}.Run();
        CHECK(before.counter == after.counter && before.stores.size() == after.stores.size());
        bool same = before.stores.size() == after.stores.size();
        for (size_t i = 0; same && i < before.stores.size(); ++i) {
            same = before.stores[i].lane == after.stores[i].lane && before.stores[i].index == after.stores[i].index &&
                   before.stores[i].data == after.stores[i].data &&
                   sites.at(before.stores[i].site) == bounded_sites.at(after.stores[i].site);
        }
        CHECK(same);
    }
    CHECK(active_ballots > 0);
    std::printf("  %s: cs %#llx ballots under both models give the same stores\n", build.c_str(),
                static_cast<unsigned long long>(hash));
}

} // namespace RealWave64

void TestRealWave64Ballots() {
    const std::filesystem::path prepared = std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared";
    for (const char* build : {"CUSA00062-1.06", "CUSA04430-1.00", "CUSA00062-1.00"}) {
        const auto stream = prepared / build / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            std::printf("  SKIPPED %s: no prepared stream.dat\n", build);
            continue;
        }
        const bool first_release = std::string_view{build} == "CUSA00062-1.00";
        RealWave64::CheckShader(build, stream, first_release ? 0x6179c6fe : 0x7e147ee8, 64);
        RealWave64::CheckShader(build, stream, first_release ? 0x5764af3e : 0x1016fb25, 1024);
    }
}

// ALN-Q57YTZ: the reported spawners stay bounded and the warned shaders' production subgroup-32 translation matches the
// native 64-lane run.
void TestReportedShaders() {
    using namespace RealShader;
    const std::filesystem::path prepared = std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared";
    struct Named {
        u64 hash;
        u64 first_release; // the same code in CUSA00062 1.00
        u64 In(std::string_view build) const { return build == "CUSA00062-1.00" ? first_release : hash; }
    };
    constexpr Named Spawners[] = {{0xb662691bULL, 0x11322aacULL}, {0x31f41dfeULL, 0x90d6a192ULL},
                                  {0xcb3a572eULL, 0x16a9114fULL}, {0x1016fb25ULL, 0x5764af3eULL},
                                  {0x7bdef89eULL, 0x4b3b34aeULL}};
    constexpr Named Wave64[] = {{0xb662691bULL, 0x11322aacULL}, {0x1016fb25ULL, 0x5764af3eULL},
                                {0x7d39f28aULL, 0xd01a721eULL}, {0x8c0c9537ULL, 0x6b17daf4ULL}};
    const auto count = [](const IR::Program& program, IR::Opcode opcode) {
        size_t n = 0;
        for (const IR::Block* block : program.blocks) {
            for (const IR::Inst& inst : *block) {
                n += inst.GetOpcode() == opcode;
            }
        }
        return n;
    };
    const auto subgroup_masks = [](const IR::Program& program) {
        size_t n = 0;
        for (const IR::Block* block : program.blocks) {
            for (const IR::Inst& inst : *block) {
                n += inst.GetOpcode() == IR::Opcode::GetAttributeU32 &&
                     inst.Arg(0).Attribute() == IR::Attribute::SubgroupLtMask;
            }
        }
        return n;
    };
    const auto same_stores = [](const RealSpawner::RunResult& a, const RealSpawner::RunResult& b) {
        if (a.counter != b.counter || a.stores.size() != b.stores.size()) {
            return false;
        }
        for (size_t i = 0; i < a.stores.size(); ++i) {
            const auto& x = a.stores[i];
            const auto& y = b.stores[i];
            if (x.lane != y.lane || x.index != y.index || x.offset != y.offset || x.data != y.data) {
                return false;
            }
        }
        return true;
    };
    const auto no_errors = [](const RealSpawner::RunResult& result) {
        return std::ranges::all_of(result.lanes, [](const auto& lane) { return lane.error.empty(); });
    };
    const auto run_model = [](const IR::Program& program, u32 subgroup, u64 seed, u32 image) {
        RealSpawner::RunConfig config;
        config.emitter = [seed](u32 index, u32 offset) { return RealWave64::FieldValue(seed, index, offset); };
        config.lanes = 64;
        config.iteration_cap = 2000;
        config.subgroup_size = subgroup;
        config.image_sample = {image, image, image, 0};
        const RealSpawner::RunResult probe = RealSpawner::Interpreter{program, config}.Run();
        config.ballot_predicates = &probe.ballots;
        return RealSpawner::Interpreter{program, config}.Run();
    };
    bool any = false;
    for (const char* build : {"CUSA00062-1.06", "CUSA00062-1.00", "CUSA04430-1.00"}) {
        const auto stream = prepared / build / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            std::printf("  SKIPPED %s: no prepared stream.dat\n", build);
            continue;
        }
        for (const Named& named : Spawners) {
            const u64 hash = named.In(build);
            const auto code = FindComputeShader(stream, hash);
            CHECK(code.has_value());
            if (!code) {
                continue;
            }
            any = true;
            const auto original = Translate(*code, hash, false, false);
            const auto bounded = Translate(*code, hash, true, false);
            CHECK(Optimization::SpawnLoopBoundRevision(original->info) != 0);
            CHECK(bounded->loops_bounded > 0);
            std::printf("  %s: cs %#llx spawn loop bounded (%u loop(s))\n", build,
                        static_cast<unsigned long long>(hash), bounded->loops_bounded);
        }
        for (const Named& named : Wave64) {
            const u64 hash = named.In(build);
            const auto code = FindComputeShader(stream, hash);
            CHECK(code.has_value());
            if (!code) {
                continue;
            }
            any = true;
            const auto native = Translate(*code, hash, false, false, 64, 1024);
            const auto lowered = Translate(*code, hash, false, false, 32, 1024);
            CHECK(subgroup_masks(*lowered->program) == 0);
            CHECK(lowered->info.wave64_unread_mask && !lowered->info.wave64_fallback_ballot);
            CHECK(Optimization::Wave64BinaryRevision(lowered->info) != 0);
            CHECK(count(*lowered->program, IR::Opcode::Ballot) == 0);
            bool match = true;
            for (const u64 seed : {1ULL, 7ULL, 17ULL, 23ULL, 31ULL}) {
                for (const u32 image : {0u, 0x3f000000u, 0x3f800000u}) {
                    const auto a = run_model(*native->program, 64, seed, image);
                    const auto b = run_model(*lowered->program, 32, seed, image);
                    CHECK(no_errors(a) && no_errors(b));
                    match &= same_stores(a, b);
                }
            }
            CHECK(match);
            std::printf("  %s: cs %#llx subgroup32 production %s the native 64-lane run\n", build,
                        static_cast<unsigned long long>(hash), match ? "matches" : "differs from");
        }
    }
    if (!any) {
        std::printf("  SKIPPED: no prepared build carries the report's shaders\n");
    }
}

void TestRealSpawner() {
    const std::filesystem::path prepared = std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared";
    bool any = false;
    for (const char* build : {"CUSA00062-1.06", "CUSA00062-1.00", "CUSA04430-1.00"}) {
        const auto stream = prepared / build / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            std::printf("  SKIPPED %s: no prepared stream.dat\n", build);
            continue;
        }
        any = true;
        RealSpawner::CheckBuild(build, stream);
    }
    if (!any) {
        std::printf("  SKIPPED: no prepared game build, the real cs 0x8cdf3073 was not checked\n");
    }
}

std::string ReadSource(const char* relative) {
    std::ifstream stream(std::filesystem::path{ALN_SOURCE_DIR} / relative, std::ios::binary);
    std::ostringstream text;
    text << stream.rdbuf();
    return text.str();
}

size_t Occurrences(const std::string& text, const std::string& needle) {
    size_t n = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
        ++n;
    }
    return n;
}

// SPIR-V cached before the bound has another store name, so neither the preload nor the background warm-up can
// reach it; both take the name from the shader's stored info.
void TestStaleCacheBypassed() {
    using PipelineCachePolicy::ShaderBinaryName;
    const auto gds = Optimization::SpawnLoopBoundRevision(ComputeInfo(true));
    auto wave64_info = ComputeInfo(true);
    wave64_info.shared_memory_scratch_size = 8;
    const u32 combined = gds + Optimization::Wave64BinaryRevision(wave64_info);
    for (const u64 hash : std::initializer_list<u64>{Spawner106, Spawner100, 0xc7ba9905ULL}) {
        for (const size_t perm : {size_t{0}, size_t{1}}) {
            CHECK(ShaderBinaryName(hash, perm, gds) != ShaderBinaryName(hash, perm, 0));
            CHECK(ShaderBinaryName(hash, perm, gds) != ShaderBinaryName(hash, perm, 1));
            CHECK(ShaderBinaryName(hash, perm, combined) != ShaderBinaryName(hash, perm, gds + 100));
            CHECK(ShaderBinaryName(hash, perm, combined) != ShaderBinaryName(hash, perm, gds + 101));
            CHECK(ShaderBinaryName(hash, perm, combined) != ShaderBinaryName(hash, perm, gds));
        }
    }
    CHECK(ShaderBinaryName(Spawner106, 0, 0) == "0x00000000e114750a_0");
    CHECK(ShaderBinaryName(Spawner106, 0, gds) == "0x00000000e114750a_0_r7");
    CHECK(ShaderBinaryName(Spawner106, 0, gds + 100) ==
          "0x00000000e114750a_0_r107");
    CHECK(ShaderBinaryName(Spawner106, 0, combined) == "0x00000000e114750a_0_r114");
    CHECK(ShaderBinaryName(0x03813bb4ULL, 2, Optimization::SpawnLoopBoundRevision(ComputeInfo(false))) ==
          "0x0000000003813bb4_2");

    const std::string serialization =
        ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    CHECK(Occurrences(serialization, "\"{:#018x}_{}\"") == 0);
    const size_t binary_uses = Occurrences(serialization, "BlobType::ShaderBinary");
    CHECK(binary_uses == 2);
    CHECK(Occurrences(serialization, "SpirvBlobName(") == binary_uses + 1);
    for (size_t at = serialization.find("BlobType::ShaderBinary"); at != std::string::npos;
         at = serialization.find("BlobType::ShaderBinary", at + 1)) {
        const size_t end = serialization.find(';', at);
        CHECK(end != std::string::npos);
        if (end != std::string::npos) {
            const auto call = serialization.substr(at, end - at);
            CHECK(call.find("SpirvBlobName(") != std::string::npos);
        }
    }
    // What SpirvRevision answers is checked in aln-gpu-crash-trace-tests, which links it.
    CHECK(serialization.find("ShaderBinaryName(info.pgm_hash, perm_idx, SpirvRevision(info))") != std::string::npos);
    CHECK(serialization.find("SpirvBlobName(info, perm_idx)") != std::string::npos);
    CHECK(serialization.find("LoadShaderSpirv(program->info, spec.runtime_info, perm_idx") != std::string::npos);
    CHECK(serialization.find("LoadShaderSpirv(candidate->info, spec.runtime_info, loaded_idx") != std::string::npos);
    CHECK(serialization.find("LoadShaderSpirv(loaded_info, spec.runtime_info, loaded_idx") != std::string::npos);
    CHECK(serialization.find("LoadShaderSpirv(stage->program->info, stage->spec.runtime_info,") !=
          std::string::npos);

    const std::string cache = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_cache.cpp");
    CHECK(cache.find("RegisterShaderBinary(std::move(build->binary), build->info, build->permutation);") !=
          std::string::npos);
    CHECK(cache.find("RegisterShaderBinary(std::move(spv), info, perm_idx);") != std::string::npos);
}

// ALN-P4LV6G: the five compute shaders recorded in the unfinished Ark Ship ticks are post-process
// passes, not GDS spawners: their guest binaries carry storage-image writes, read-only buffers and no
// GDS append, subgroup ballot or loop the spawn bound may rewrite. The reported dispatch sizes are
// therefore not evidence that the r3 cache invalidation missed them; their cache names stay unversioned.
void CheckArkShipShader(const char* build, const std::filesystem::path& stream, u64 hash, u32 expected_stores) {
    using namespace RealShader;
    const auto code = FindComputeShader(stream, hash);
    CHECK(code.has_value());
    if (!code) {
        std::printf("  ALN-P4LV6G: cs %#llx is not in %s\n", static_cast<unsigned long long>(hash), build);
        return;
    }
    const auto translated = Translate(*code, hash, false, false);
    u32 image_stores = 0, image_loads = 0, buffer_stores = 0, buffer_loads = 0, barriers = 0, shared = 0;
    u32 gds_appends = 0, gds_shared = 0;
    for (const Gcn::GcnInst& inst : translated->program->ins_list) {
        switch (inst.opcode) {
        case Gcn::Opcode::DS_APPEND:
        case Gcn::Opcode::DS_CONSUME:
            ++gds_appends;
            break;
        case Gcn::Opcode::IMAGE_STORE:
        case Gcn::Opcode::IMAGE_STORE_MIP:
        case Gcn::Opcode::IMAGE_STORE_PCK:
        case Gcn::Opcode::IMAGE_STORE_MIP_PCK:
            ++image_stores;
            break;
        case Gcn::Opcode::IMAGE_LOAD:
        case Gcn::Opcode::IMAGE_LOAD_MIP:
        case Gcn::Opcode::IMAGE_LOAD_PCK:
        case Gcn::Opcode::IMAGE_LOAD_MIP_PCK:
        case Gcn::Opcode::IMAGE_LOAD_PCK_SGN:
        case Gcn::Opcode::IMAGE_LOAD_MIP_PCK_SGN:
            ++image_loads;
            break;
        case Gcn::Opcode::BUFFER_STORE_BYTE:
        case Gcn::Opcode::BUFFER_STORE_SHORT:
        case Gcn::Opcode::BUFFER_STORE_DWORD:
        case Gcn::Opcode::BUFFER_STORE_DWORDX2:
        case Gcn::Opcode::BUFFER_STORE_DWORDX3:
        case Gcn::Opcode::BUFFER_STORE_DWORDX4:
        case Gcn::Opcode::BUFFER_STORE_FORMAT_X:
        case Gcn::Opcode::BUFFER_STORE_FORMAT_XY:
        case Gcn::Opcode::BUFFER_STORE_FORMAT_XYZ:
        case Gcn::Opcode::BUFFER_STORE_FORMAT_XYZW:
            ++buffer_stores;
            break;
        case Gcn::Opcode::BUFFER_LOAD_UBYTE:
        case Gcn::Opcode::BUFFER_LOAD_SBYTE:
        case Gcn::Opcode::BUFFER_LOAD_USHORT:
        case Gcn::Opcode::BUFFER_LOAD_SSHORT:
        case Gcn::Opcode::BUFFER_LOAD_DWORD:
        case Gcn::Opcode::BUFFER_LOAD_DWORDX2:
        case Gcn::Opcode::BUFFER_LOAD_DWORDX3:
        case Gcn::Opcode::BUFFER_LOAD_DWORDX4:
        case Gcn::Opcode::BUFFER_LOAD_FORMAT_X:
        case Gcn::Opcode::BUFFER_LOAD_FORMAT_XY:
        case Gcn::Opcode::BUFFER_LOAD_FORMAT_XYZ:
        case Gcn::Opcode::BUFFER_LOAD_FORMAT_XYZW:
            ++buffer_loads;
            break;
        case Gcn::Opcode::S_BARRIER:
            ++barriers;
            break;
        default:
            if (inst.category == Gcn::InstCategory::DataShare) {
                if (inst.control.ds.gds) {
                    ++gds_shared;
                } else {
                    ++shared;
                }
            }
            break;
        }
    }
    CHECK(gds_appends == 0);
    CHECK(gds_shared == 0);
    CHECK(buffer_stores == 0);
    CHECK(image_loads != 0);
    CHECK(image_stores == expected_stores);
    std::printf("  ALN-P4LV6G %s: cs %#llx %zu instructions, %u image loads, %u image stores, "
                "%u buffer loads, %u buffer stores, %u barriers\n",
                build, static_cast<unsigned long long>(hash), translated->program->ins_list.size(), image_loads,
                image_stores, buffer_loads, buffer_stores, barriers);
}

void TestReportedArkShipShaders() {
    struct Pass {
        u64 hash;
        u64 first_release; // the same code in CUSA00062 1.00, 0 when it has none
        u32 image_stores;
    };
    constexpr Pass Passes[] = {{0xe89ed7bbULL, 0, 2},
                               {0x1f90b7c4ULL, 0xe2d4e9d3ULL, 1},
                               {0x7900c557ULL, 0x57cb0aecULL, 2},
                               {0x3f995ebbULL, 0x0698946bULL, 1},
                               {0x8b26ff05ULL, 0xd6587702ULL, 1}};
    for (const char* build : {"CUSA00062-1.06", "CUSA04430-1.00", "CUSA00062-1.00"}) {
        const auto stream = std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared" / build / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            std::printf("  SKIPPED ALN-P4LV6G in %s: no prepared stream.dat\n", build);
            continue;
        }
        for (const Pass& pass : Passes) {
            const u64 hash = std::string_view{build} == "CUSA00062-1.00" ? pass.first_release : pass.hash;
            if (hash != 0) {
                CheckArkShipShader(build, stream, hash, pass.image_stores);
            }
        }
    }
}

// Every translation runs the pass and a bounded loop is printed to the normal log, not a hidden log level.
void TestRecompilerContract() {
    const std::string recompiler = ReadSource("gpu/shadps4/shader_recompiler/recompiler.cpp");
    CHECK(Occurrences(recompiler, "Optimization::BoundSpawnAppendLoops(program)") == 1);
    CHECK(recompiler.find("if (const u32 bounded = Optimization::BoundSpawnAppendLoops(program)) {\n"
                          "        std::printf(\"%s\\n\", Optimization::SpawnLoopBoundNotice(info.pgm_hash, "
                          "bounded).c_str());") != std::string::npos);
    CHECK(recompiler.find("IsBoundedSpawnLoopShader") == std::string::npos);
    const size_t pass = recompiler.find("BoundSpawnAppendLoops(program)");
    const size_t dce = recompiler.rfind("DeadCodeEliminationPass(program)");
    CHECK(pass != std::string::npos && dce != std::string::npos && dce < pass);
}

// Issue #26, through the whole translation: a group appends, then its first lane appends again to read the count. Only
// where subgroups are narrower than the group does one barrier, with GDS memory released and acquired, go in between.
void TestTranslationOrdersAppends() {
    constexpr u32 Code[] = {
        0xBEEB03FF, 0x00000000, // s_mov_b32 vcc_hi, 0
        0xBEFC0380,             // s_mov_b32 m0, 0
        0xD8FA0004, 0x01000000, // ds_append v1, offset 4, gds
        0x7DA40080,             // v_cmpx_eq_u32 vcc, 0, v0
        0xBF880002,             // s_cbranch_execz to the end
        0xD8FA0004, 0x02000000, // ds_append v2, offset 4, gds
        0xBF810000,             // s_endpgm
    };
    using Ops = std::vector<IR::Opcode>;
    const auto ordered_ops = [&](u32 subgroup_size) {
        Pools pools;
        Info info{};
        info.hw_stage = HwStage::Compute;
        info.sw_stage = SwStage::Compute;
        RuntimeInfo runtime_info{};
        runtime_info.Initialize(HwStage::Compute, SwStage::Compute);
        runtime_info.hw.cs.workgroup_size = {64, 1, 1};
        Profile profile{};
        profile.subgroup_size = subgroup_size;
        profile.max_shared_memory_size = 64u * 1024u;
        const IR::Program program = TranslateProgram(Code, pools, info, runtime_info, profile);
        Ops ops;
        for (const IR::Block* block : program.blocks) {
            for (const IR::Inst& inst : *block) {
                const IR::Opcode op = inst.GetOpcode();
                if (op == IR::Opcode::BufferAtomicIAdd32 || op == IR::Opcode::Barrier ||
                    op == IR::Opcode::WorkgroupMemoryBarrier || op == IR::Opcode::DeviceMemoryBarrier ||
                    op == IR::Opcode::SubgroupBarrier) {
                    ops.push_back(op);
                }
            }
        }
        return ops;
    };
    using enum IR::Opcode;
    CHECK(ordered_ops(32) ==
          (Ops{BufferAtomicIAdd32, WorkgroupMemoryBarrier, Barrier, WorkgroupMemoryBarrier, BufferAtomicIAdd32}));
    CHECK(ordered_ops(64) == (Ops{BufferAtomicIAdd32, BufferAtomicIAdd32}));
}

} // namespace

int main(int argc, char** argv) {
    const bool loops_only =
        argc == 2 && (std::string_view{argv[1]} == "--issue26" || std::string_view{argv[1]} == "--bugreports01");
    TestRevision();
    TestNotice();
    TestPatternIsExact();
    TestBoundInIr();
    TestNormalCountsUnchanged();
    TestRangesAndSlots();
    TestIncrementPlacement(Variant::IncrementBesideAppend);
    TestIncrementPlacement(Variant::IncrementFirst);
    TestTwoAppendsToOneCounter();
    TestSecondAppendWithItsOwnPool();
    TestRealSpawner();
    if (!loops_only) { // other reports: ballots and shaders the bound leaves alone
        TestRealWave64Ballots();
        TestReportedShaders();
        TestReportedArkShipShaders();
    }
    TestPathologicalBounded();
    TestWorkgroupBounded();
    TestStaleCacheBypassed();
    TestRecompilerContract();
    TestTranslationOrdersAppends();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
