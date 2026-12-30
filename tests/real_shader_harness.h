// Real guest compute shaders for tests: finds a shader by hash in a prepared stream.dat, translates it with the
// production front end and passes (resource discovery needs live guest memory and is skipped; GDS appends become the
// per-lane atomics the pipeline emits), and interprets the structured IR lane by lane. Reads the game file only.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <miniz.h>

#include "common/object_pool.h"
#include "game_build_run.h"
#include "shader_recompiler/frontend/control_flow_graph.h"
#include "shader_recompiler/frontend/decode.h"
#include "shader_recompiler/frontend/structured_control_flow.h"
#include "shader_recompiler/frontend/translate/translate.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/gds_lane_offset.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/passes/spawn_loop_bound.h"
#include "shader_recompiler/ir/post_order.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "spawn_passes.h"

namespace Shader {
IR::BlockList GenerateBlocks(const IR::AbstractSyntaxList& syntax_list);
void EmitControlFlowGraph(IR::Program& program, Pools& pools, Gcn::CFG& cfg, RuntimeInfo& runtime_info,
                          const Profile& profile);
} // namespace Shader

namespace RealShader {

using namespace Shader;

inline u32 Read32(const std::vector<u8>& data, size_t at) {
    u32 value;
    std::memcpy(&value, data.data() + at, 4);
    return value;
}

// The shader footer "OrbShdr" names the hash at +16; the code starts at the 0xBEEB03FF token whose size in its
// second dword ends exactly at the footer.
inline std::optional<std::vector<u32>> CodeInBlock(const std::vector<u8>& data, u64 hash) {
    for (size_t at = 0; at + 24 <= data.size(); ++at) {
        if (data[at] != 'O' || std::memcmp(data.data() + at, "OrbShdr", 7) != 0) {
            continue;
        }
        u64 found;
        std::memcpy(&found, data.data() + at + 16, 8);
        if (found != hash) {
            continue;
        }
        for (size_t start = at & ~size_t{3}; start >= 8 && at - start <= (1u << 20); start -= 4) {
            if (Read32(data, start) != 0xBEEB03FFu) {
                continue;
            }
            const size_t length = (size_t(Read32(data, start + 4)) + 1) * 8;
            if (start + length == at) {
                const size_t code_bytes = std::min<size_t>(length, size_t(Read32(data, at + 8) >> 8) & ~size_t{3});
                std::vector<u32> code(code_bytes / 4);
                std::memcpy(code.data(), data.data() + start, code_bytes);
                return code;
            }
        }
    }
    return std::nullopt;
}

// Every compute shader of one decompressed block.
inline void CodesInBlock(const std::vector<u8>& data, const std::function<void(u64, std::vector<u32>)>& visit) {
    for (size_t at = 0; at + 24 <= data.size(); ++at) {
        if (data[at] != 'O' || std::memcmp(data.data() + at, "OrbShdr", 7) != 0) {
            continue;
        }
        u64 hash;
        std::memcpy(&hash, data.data() + at + 16, 8);
        if (((Read32(data, at + 8) >> 2) & 15) != 4) {
            continue;
        }
        if (auto code = CodeInBlock(data, hash)) {
            visit(hash, std::move(*code));
        }
    }
}

// stream.dat blocks start on 64-byte units: <id, zsize, dsize, units, id, kind> with the kind "DHSC" for compute
// shaders and "RDHS" for the others and a zlib payload at +0x28 plus four bytes per fixup. The file is read in chunks.
inline void ForEachBlock(const std::filesystem::path& stream, const std::function<bool(const std::vector<u8>&)>& visit);

inline std::optional<std::vector<u32>> FindComputeShader(const std::filesystem::path& stream, u64 hash) {
    std::optional<std::vector<u32>> found;
    ForEachBlock(stream, [&](const std::vector<u8>& block) {
        found = CodeInBlock(block, hash);
        return !found;
    });
    return found;
}

inline void ForEachBlock(const std::filesystem::path& stream, const std::function<bool(const std::vector<u8>&)>& visit) {
    std::ifstream file(stream, std::ios::binary);
    if (!file) {
        return;
    }
    GameBuildFileRead(stream);
    file.seekg(0, std::ios::end);
    const u64 size = file.tellg();
    constexpr size_t Chunk = 16u << 20;
    std::vector<u8> buffer(Chunk);
    for (u64 base = 0; base < size; base += Chunk) {
        const size_t count = size_t(std::min<u64>(Chunk, size - base));
        file.clear();
        file.seekg(base);
        file.read(reinterpret_cast<char*>(buffer.data()), count);
        for (size_t at = 0; at + 64 <= count; at += 64) {
            if (std::memcmp(buffer.data() + at + 20, "DHSC", 4) != 0 &&
                std::memcmp(buffer.data() + at + 20, "RDHS", 4) != 0) {
                continue;
            }
            const u32 zsize = Read32(buffer, at + 4);
            const u32 dsize = Read32(buffer, at + 8);
            const u32 fixups = Read32(buffer, at + 0x1C);
            if (dsize == 0 || dsize > (64u << 20) || zsize > dsize + 64 || fixups > 4096) {
                continue;
            }
            std::vector<u8> packed(zsize);
            file.clear();
            file.seekg(base + at + 0x28 + 4ull * fixups);
            file.read(reinterpret_cast<char*>(packed.data()), zsize);
            std::vector<u8> out(dsize);
            if (zsize == dsize) {
                out = packed;
            } else {
                mz_ulong got = dsize;
                if (mz_uncompress(out.data(), &got, packed.data(), zsize) != MZ_OK) {
                    continue;
                }
                out.resize(got);
            }
            if (!visit(out)) {
                return;
            }
        }
    }
}

// The fourth word of a shader goes with its hash. CUSA00062 1.00 holds the shaders of 1.06 with other words there, so
// none of them under the hash 1.06 has.
inline std::vector<u32> WithoutOwnWord(std::vector<u32> code) {
    if (code.size() > 3) {
        code[3] = 0;
    }
    return code;
}

// The shaders of `stream` whose code is that of one in `reference`, under the hashes `reference` has.
inline std::map<u64, std::vector<u32>> CollectSameShaders(const std::filesystem::path& stream,
                                                          const std::map<u64, std::vector<u32>>& reference) {
    std::map<std::vector<u32>, u64> wanted;
    for (const auto& [hash, code] : reference) {
        wanted.try_emplace(WithoutOwnWord(code), hash);
    }
    std::map<u64, std::vector<u32>> found;
    ForEachBlock(stream, [&](const std::vector<u8>& block) {
        CodesInBlock(block, [&](u64, std::vector<u32> code) {
            if (const auto it = wanted.find(WithoutOwnWord(code)); it != wanted.end()) {
                found.try_emplace(it->second, std::move(code));
            }
        });
        return found.size() < wanted.size();
    });
    return found;
}

// What the recompiler runs behind the wave64 lowering, in its order (recompiler.cpp).
inline constexpr const char* AfterWave64[] = {"LowerHardwareIntrinsics", "ConstantPropagationPass",
                                              "DeadCodeEliminationPass"};
inline void RunAfterWave64(IR::Program& program) {
    Optimization::LowerHardwareIntrinsics(program);
    Optimization::ConstantPropagationPass(program.post_order_blocks);
    Optimization::DeadCodeEliminationPass(program);
}

struct Translated {
    Pools pools;
    Info info{};
    std::unique_ptr<IR::Program> program;
    u32 loops_bounded{};
    u32 barriers_placed{};
};

// TranslateProgram without resource discovery and patching: those read the live guest's user data. The GDS
// appends take the form ResourcePatchingPass gives them.
inline std::unique_ptr<Translated> Translate(const std::vector<u32>& code, u64 hash, bool bound, bool flatten = true,
                                               u32 subgroup_size = 64, u32 workgroup_size = 1024,
                                               const SpawnPasses& passes = SpawnPasses{}) {
    auto out = std::make_unique<Translated>();
    Info& info = out->info;
    info.pgm_hash = hash;
    info.hw_stage = HwStage::Compute;
    info.sw_stage = SwStage::Compute;
    RuntimeInfo runtime_info{};
    runtime_info.Initialize(HwStage::Compute, SwStage::Compute);
    runtime_info.hw.cs.workgroup_size = {workgroup_size, 1, 1};
    Profile profile{};
    profile.subgroup_size = subgroup_size;
    profile.max_shared_memory_size = 64u * 1024u;
    profile.support_int8 = profile.support_int16 = profile.support_int64 = true;

    out->program = std::make_unique<IR::Program>(info);
    IR::Program& program = *out->program;
    Gcn::GcnCodeSlice slice(code.data(), code.data() + code.size());
    Gcn::GcnDecodeContext decoder;
    while (!slice.atEnd()) {
        program.ins_list.emplace_back(decoder.decodeInstruction(slice));
    }
    out->pools.ReleaseContents();
    Common::ObjectPool<Gcn::Block> gcn_blocks{64};
    Gcn::CFG cfg{gcn_blocks, program.ins_list};
    EmitControlFlowGraph(program, out->pools, cfg, runtime_info, profile);
    Optimization::LowerFp64ToFp32(program);
    Optimization::SsaRewritePass(program);
    Optimization::ConstantPropagationPass(program.post_order_blocks);
    Optimization::ReadLaneEliminationPass(program);
    Optimization::RingAccessElimination(program, runtime_info);
    if (flatten) {
        Optimization::FlattenExtendedUserdataPass(program);
    }

    const u32 gds = u32(info.buffers.size());
    info.buffers.push_back(
        BufferResource{.used_types = IR::Type::U32, .buffer_type = BufferType::GdsBuffer, .is_written = true});
    for (IR::Block* block : program.blocks) {
        for (auto it = block->begin(); it != block->end();) {
            IR::Inst& inst = *it++;
            if (inst.GetOpcode() != IR::Opcode::DataAppend) {
                continue;
            }
            IR::IREmitter ir{*block, IR::Block::InstructionList::s_iterator_to(inst)};
            Optimization::RemoveAppendBufferLaneOffset(inst);
            inst.ReplaceUsesWithAndRemove(ir.BufferAtomicIAdd(ir.Imm32(gds), inst.Arg(0), ir.Imm32(1u), {}));
        }
    }
    Optimization::PhiSimplificationPass(program);
    Optimization::InverseBallotEliminationPass(program);
    for (auto* block : program.blocks) {
        block->imm_predecessors.clear();
        block->imm_successors.clear();
        block->ssa_state.Reset();
    }
    Optimization::LowerPhisToRegsPass(program);
    program.syntax_list = Gcn::BuildASL(out->pools, cfg, info);
    program.blocks = GenerateBlocks(program.syntax_list);
    program.post_order_blocks = IR::PostOrder(program.syntax_list.front().data.block);
    Optimization::SsaRepairPass(program);
    Optimization::SsaRewritePass(program);
    Optimization::DeadCodeEliminationPass(program);
    if (passes.wave64) {
        passes.wave64(program, runtime_info, profile);
    }
    RunAfterWave64(program);
    if (bound) {
        out->loops_bounded = passes.bound(program);
        out->barriers_placed = passes.order(program, runtime_info, profile);
    }
    return out;
}

struct Vec {
    std::array<u32, 4> a{};
};

struct StoreEvent {
    const IR::Inst* site;
    u32 lane;
    u32 index;
    u32 offset;
    u32 count;
    std::array<u32, 4> data;
    u32 ordinal; // how many times this lane ran this store before
};

// RoundRobin runs one atomic per lane in turn, as a 64-lane wave does; Subgroups does so inside one subgroup and only
// then lets the next one run, which a group of narrower subgroups may. Keyed is random too, but the lanes keep their
// relative order when one of them does fewer atomics; the draws of Random then go to other lanes.
enum class Order { Serial, RoundRobin, Random, Subgroups, Keyed };

struct LaneSummary {
    bool ran{};
    bool capped{};
    std::string error;
    u64 atomics{};
    u64 iterations{};
    std::optional<s32> init;
    std::optional<s32> bound;
    bool active{};
};

struct RunConfig {
    std::function<u32(u32 index, u32 byte_offset)> emitter;
    u32 counter_start{};
    u64 lane_mask{~0ull};
    u32 lanes{64};
    u32 first_lane{}; ///< of the workgroup, for the waves after its first one
    Order order{Order::Serial};
    u64 seed{1};
    bool atomics_return_zero{};
    bool undefined_from_emitter{};
    std::function<u32(const IR::Inst&)> undefined; ///< the value of an UndefU32, such as user data nobody bound
    // Lanes per subgroup the ballots see: 64 is native wave64, 32 a subgroup-local ballot (what the lowering leaves
    // where it cannot rendezvous). `ballot_predicates` holds, per ballot, the predicate of every lane from a first run.
    u32 subgroup_size{64};
    const std::map<const IR::Inst*, std::vector<u8>>* ballot_predicates{};
    std::array<u32, 4> image_sample{};
    u64 iteration_cap{1u << 20};
    // One counter per GDS address instead of a single one; `counter_starts` overrides `counter_start` by address.
    bool separate_counters{};
    std::map<u32, u32> counter_starts;
};

struct RunResult {
    u32 counter{};
    std::map<u32, u32> counters;
    u64 atomics{};
    std::vector<StoreEvent> stores;
    std::vector<LaneSummary> lanes;
    std::map<const IR::Inst*, std::vector<u8>> ballots; ///< predicate of each lane at each ballot of this run
    u64 unset_reads{}; ///< operands no instruction the lane ran had written
    std::string error;
};

class Interpreter {
public:
    Interpreter(const IR::Program& program, const RunConfig& config) : program_{program}, config_{config} {
        FindRange();
        for (const IR::Block* block : program.blocks) {
            for (const IR::Inst& inst : *block) {
                if (inst.GetOpcode() == IR::Opcode::UndefU32) {
                    undefined_.emplace(&inst, u32(undefined_.size()));
                }
            }
        }
    }

    RunResult Run() {
        RunResult result;
        result.lanes.resize(config_.lanes);
        counter_ = config_.counter_start;
        std::vector<u32> lanes;
        for (u32 lane = 0; lane < config_.lanes; ++lane) {
            if (config_.lane_mask >> lane & 1) {
                lanes.push_back(lane);
            }
        }
        alive_.assign(config_.lanes, 0);
        waiting_.assign(config_.lanes, 0);
        counters_ = config_.counter_starts;
        cvs_.clear();
        for (u32 lane = 0; lane < config_.lanes; ++lane) {
            cvs_.push_back(std::make_unique<std::condition_variable>());
        }
        for (const u32 lane : lanes) {
            alive_[lane] = 1;
        }
        rng_.seed(config_.seed);
        turn_ = lanes.empty() ? 0 : lanes.front();
        results_ = &result;
        if (config_.atomics_return_zero || config_.order == Order::Serial) {
            serial_ = true;
            for (const u32 lane : lanes) {
                RunLane(lane);
            }
        } else {
            std::vector<std::thread> threads;
            for (const u32 lane : lanes) {
                threads.emplace_back([this, lane] { RunLane(lane); });
            }
            for (auto& thread : threads) {
                thread.join();
            }
        }
        result.counter = counter_;
        result.counters = std::move(counters_);
        result.error = std::move(error_);
        result.ballots = std::move(ballots_);
        result.atomics = atomics_;
        result.unset_reads = unset_reads_;
        result.stores = std::move(stores_);
        return result;
    }

protected:
    struct LaneState {
        std::unordered_map<const IR::Inst*, Vec> values;
        std::unordered_map<const IR::Inst*, u32> store_counts;
        const IR::Block* pred{};
        bool entered{};
        u32 lane{};
        LaneSummary* summary{};
    };

    void FindRange() {
        const auto& list = program_.syntax_list;
        for (size_t n = 0; n < list.size(); ++n) {
            if (list[n].type != IR::AbstractSyntaxNode::Type::Break) {
                continue;
            }
            const IR::Inst* cond = list[n].data.break_node.cond.TryInst();
            const IR::Inst* negated = cond ? cond->Arg(0).TryInst() : nullptr;
            const IR::Inst* both = negated ? negated->Arg(0).TryInst() : nullptr;
            if (!both || both->GetOpcode() != IR::Opcode::LogicalAnd) {
                continue;
            }
            const IR::Inst* range = both->Arg(1).TryInst();
            const IR::Inst* active = both->Arg(0).TryInst();
            if (range && range->GetOpcode() == IR::Opcode::SLessThan32) {
                range_ = range;
                active_phi_ = active;
                return;
            }
        }
    }

    static float F(u32 bits) {
        return std::bit_cast<float>(bits);
    }
    static u32 U(float value) {
        return std::bit_cast<u32>(value);
    }
    static u32 ToS32(float value) {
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

    Vec Get(const LaneState& s, const IR::Value& v) const {
        Vec out;
        if (v.IsImmediate()) {
            switch (v.Type()) {
            case IR::Type::U1:
                out.a[0] = v.U1() ? 1 : 0;
                break;
            case IR::Type::U32:
                out.a[0] = v.U32();
                break;
            case IR::Type::F32:
                out.a[0] = U(v.F32());
                break;
            case IR::Type::U64:
                out.a[0] = u32(v.U64());
                out.a[1] = u32(v.U64() >> 32);
                break;
            default:
                break;
            }
            return out;
        }
        const auto it = s.values.find(v.Inst());
        return it == s.values.end() ? out : it->second;
    }

    Vec Read(const LaneState& s, const IR::Value& v) {
        if (v.IsImmediate()) {
            return Get(s, v);
        }
        const auto it = s.values.find(v.Inst());
        unset_reads_ += it == s.values.end();
        return it == s.values.end() ? Vec{} : it->second;
    }

    bool Fail(LaneState& s, const std::string& what) {
        if (s.summary->error.empty()) {
            s.summary->error = what;
        }
        return false;
    }

    u64 KeyOf(u32 lane) const {
        u64 x = config_.seed * 0x9E3779B97F4A7C15ull + (u64(lane) << 32 | results_->lanes[lane].atomics);
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
        x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
        return x ^ (x >> 31);
    }

    // The next lane to run once `me` has done an atomic (or finished).
    void Pass(u32 me) {
        std::vector<u32> alive;
        for (u32 lane = 0; lane < config_.lanes; ++lane) {
            if (alive_[lane] && !waiting_[lane]) {
                alive.push_back(lane);
            }
        }
        if (config_.order == Order::Subgroups) {
            const u32 first = me / config_.subgroup_size * config_.subgroup_size;
            const auto outside = [&](u32 lane) { return lane < first || lane - first >= config_.subgroup_size; };
            if (!std::ranges::all_of(alive, outside)) {
                std::erase_if(alive, outside);
            }
        }
        if (alive.empty()) {
            turn_ = ~0u;
        } else if (config_.order == Order::Random) {
            turn_ = alive[rng_() % alive.size()];
        } else if (config_.order == Order::Keyed) {
            turn_ = *std::ranges::min_element(alive, {}, [&](u32 lane) { return KeyOf(lane); });
        } else if (config_.order == Order::RoundRobin || config_.order == Order::Subgroups) {
            turn_ = alive.front();
            for (const u32 lane : alive) {
                if (lane > me) {
                    turn_ = lane;
                    break;
                }
            }
        } else {
            turn_ = alive.front();
        }
        if (turn_ < cvs_.size()) {
            cvs_[turn_]->notify_one();
        }
    }

    void WaitTurn(u32 me) {
        if (serial_) {
            return;
        }
        std::unique_lock lock{mutex_};
        cvs_[me]->wait(lock, [&] { return turn_ == me; });
    }

    void YieldAfterAtomic(u32 me) {
        if (serial_ || config_.order == Order::Serial) {
            return;
        }
        {
            std::scoped_lock lock{mutex_};
            Pass(me);
        }
        WaitTurn(me);
    }

    void FinishLane(u32 me) {
        if (serial_) {
            return;
        }
        std::scoped_lock lock{mutex_};
        alive_[me] = 0;
        finished_ = true;
        ReleaseBarrier();
        Pass(me);
    }

    // The barrier opens once every lane of the group waits at it; one that ended without reaching it hangs the group.
    void ReleaseBarrier() {
        bool any = false;
        for (u32 lane = 0; lane < config_.lanes; ++lane) {
            if (alive_[lane] && !waiting_[lane]) {
                return;
            }
            any |= waiting_[lane] != 0;
        }
        if (any && finished_) {
            error_ = "a lane ended without reaching the barrier";
        }
        std::ranges::fill(waiting_, char{0});
    }

    bool MeetAtBarrier(LaneState& s) {
        if (serial_) {
            return Fail(s, "a barrier needs interleaved lanes");
        }
        {
            std::scoped_lock lock{mutex_};
            waiting_[s.lane] = 1;
            ReleaseBarrier();
            Pass(s.lane);
        }
        WaitTurn(s.lane);
        return true;
    }

    bool Exec(LaneState& s, const IR::Block* block) {
        std::vector<std::pair<const IR::Inst*, Vec>> phis;
        for (const IR::Inst& inst : *block) {
            if (inst.GetOpcode() != IR::Opcode::Phi) {
                continue;
            }
            bool found = false;
            for (size_t k = 0; k < inst.NumArgs(); ++k) {
                if (inst.PhiBlock(k) == s.pred) {
                    phis.emplace_back(&inst, Read(s, inst.Arg(k)));
                    found = true;
                }
            }
            if (!found) {
                return Fail(s, "phi without the executed predecessor");
            }
        }
        for (const auto& [phi, value] : phis) {
            s.values[phi] = value;
        }
        if (range_ && !s.entered && block == range_->Arg(0).TryInst()->GetParent()) {
            s.entered = true;
            s.summary->init = s32(Get(s, range_->Arg(0)).a[0]);
            s.summary->active = active_phi_ ? Get(s, IR::Value{const_cast<IR::Inst*>(active_phi_)}).a[0] != 0 : true;
        }
        for (const IR::Inst& inst : *block) {
            if (!Step(s, inst)) {
                return false;
            }
        }
        return true;
    }

    bool Step(LaneState& s, const IR::Inst& inst) {
        const auto a = [&](size_t i) { return Read(s, inst.Arg(i)); };
        const auto x = [&](size_t i) { return a(i).a[0]; };
        const auto f = [&](size_t i) { return F(x(i)); };
        Vec out;
        u32& r = out.a[0];
        switch (inst.GetOpcode()) {
        case IR::Opcode::Phi:
        case IR::Opcode::Prologue:
        case IR::Opcode::Epilogue:
            return true;
        case IR::Opcode::UndefU32:
            if (config_.undefined) {
                r = config_.undefined(inst);
            } else if (config_.undefined_from_emitter) {
                r = config_.emitter(0xFFFFFFFFu, undefined_.at(&inst));
            }
            break;
        case IR::Opcode::GetAttributeU32:
            if (inst.Arg(0).Attribute() == IR::Attribute::SubgroupLtMask) {
                const u32 size = config_.subgroup_size;
                const u32 local = s.lane % size;
                const u64 below = local == 0 ? 0 : (~0ull >> (64 - local));
                r = inst.Arg(1).U32() == 0 ? u32(below) : u32(below >> 32);
            } else {
                r = config_.first_lane + s.lane;
            }
            break;
        case IR::Opcode::Ballot: {
            const bool pred = x(0) != 0;
            auto& seen = ballots_[&inst];
            seen.resize(config_.lanes);
            seen[s.lane] = pred;
            u64 mask = 0;
            if (config_.ballot_predicates) {
                const auto it = config_.ballot_predicates->find(&inst);
                if (it != config_.ballot_predicates->end()) {
                    const u32 size = config_.subgroup_size;
                    const u32 first = s.lane / size * size;
                    for (u32 k = 0; k < size && first + k < it->second.size(); ++k) {
                        mask |= u64(it->second[first + k] != 0) << k;
                    }
                }
            }
            out.a[0] = u32(mask);
            out.a[1] = u32(mask >> 32);
            break;
        }
        case IR::Opcode::PackUint2x32:
        case IR::Opcode::UnpackUint2x32:
            out = a(0);
            break;
        case IR::Opcode::BitCastU32F32:
        case IR::Opcode::BitCastF32U32:
        case IR::Opcode::ConditionRef:
            r = x(0);
            break;
        case IR::Opcode::FPSub32:
            r = U(f(0) - f(1));
            break;
        case IR::Opcode::UMulHi:
            r = u32((u64(x(0)) * u64(x(1))) >> 32);
            break;
        case IR::Opcode::FPMul32:
            r = U(f(0) * f(1));
            break;
        case IR::Opcode::FPAdd32:
            r = U(f(0) + f(1));
            break;
        case IR::Opcode::FPFma32:
            r = U(std::fma(f(0), f(1), f(2)));
            break;
        case IR::Opcode::FPNeg32:
            r = U(-f(0));
            break;
        case IR::Opcode::FPAbs32:
            r = U(std::fabs(f(0)));
            break;
        case IR::Opcode::FPFract32:
            r = U(f(0) - std::floor(f(0)));
            break;
        case IR::Opcode::FPCos:
            r = U(std::cos(f(0)));
            break;
        case IR::Opcode::FPSin:
            r = U(std::sin(f(0)));
            break;
        case IR::Opcode::FPSqrt:
            r = U(std::sqrt(f(0)));
            break;
        case IR::Opcode::FPRecip32:
            r = U(1.0f / f(0));
            break;
        case IR::Opcode::FPLog2:
            r = U(std::log2(f(0)));
            break;
        case IR::Opcode::FPExp2:
            r = U(std::exp2(f(0)));
            break;
        case IR::Opcode::FPOrdGreaterThan32:
            r = f(0) > f(1);
            break;
        case IR::Opcode::FPOrdGreaterThanEqual32:
            r = f(0) >= f(1);
            break;
        case IR::Opcode::FPOrdLessThan32:
            r = f(0) < f(1);
            break;
        case IR::Opcode::FPRecipSqrt32:
            r = U(1.0f / std::sqrt(f(0)));
            break;
        case IR::Opcode::ReadConst:
        case IR::Opcode::ReadConstBuffer:
            r = config_.emitter(x(0) ^ 0x5A5A0000u, x(1));
            break;
        case IR::Opcode::FPOrdEqual32:
            r = f(0) == f(1);
            break;
        case IR::Opcode::FPUnordEqual32:
            r = f(0) == f(1) || std::isnan(f(0)) || std::isnan(f(1));
            break;
        case IR::Opcode::FPOrdNotEqual32:
            r = f(0) != f(1) && !std::isnan(f(0)) && !std::isnan(f(1));
            break;
        case IR::Opcode::FPUnordNotEqual32:
            r = f(0) != f(1);
            break;
        case IR::Opcode::FPOrdLessThanEqual32:
            r = f(0) <= f(1);
            break;
        case IR::Opcode::FPUnordLessThan32:
            r = f(0) < f(1) || std::isnan(f(0)) || std::isnan(f(1));
            break;
        case IR::Opcode::FPUnordGreaterThan32:
            r = f(0) > f(1) || std::isnan(f(0)) || std::isnan(f(1));
            break;
        case IR::Opcode::FPUnordLessThanEqual32:
            r = f(0) <= f(1) || std::isnan(f(0)) || std::isnan(f(1));
            break;
        case IR::Opcode::FPUnordGreaterThanEqual32:
            r = f(0) >= f(1) || std::isnan(f(0)) || std::isnan(f(1));
            break;
        case IR::Opcode::FPMax32:
            r = U(std::isnan(f(0)) ? f(1) : std::isnan(f(1)) ? f(0) : std::max(f(0), f(1)));
            break;
        case IR::Opcode::FPMin32:
            r = U(std::isnan(f(0)) ? f(1) : std::isnan(f(1)) ? f(0) : std::min(f(0), f(1)));
            break;
        case IR::Opcode::FPMedTri32: {
            const float low = std::fmin(f(0), f(1));
            r = U(std::isnan(f(0)) || std::isnan(f(1)) || std::isnan(f(2))
                      ? std::fmin(low, f(2))
                      : std::max(low, std::min(std::max(f(0), f(1)), f(2))));
            break;
        }
        case IR::Opcode::FPSaturate32:
            r = U(std::isnan(f(0)) ? 0.0f : std::min(std::max(f(0), 0.0f), 1.0f));
            break;
        case IR::Opcode::FPClamp32:
            r = U(std::min(std::max(f(0), f(1)), f(2)));
            break;
        case IR::Opcode::FPFloor32:
            r = U(std::floor(f(0)));
            break;
        case IR::Opcode::FPCeil32:
            r = U(std::ceil(f(0)));
            break;
        case IR::Opcode::FPTrunc32:
            r = U(std::trunc(f(0)));
            break;
        case IR::Opcode::FPRoundEven32:
            r = U(std::nearbyint(f(0)));
            break;
        case IR::Opcode::FPIsNan32:
            r = std::isnan(f(0));
            break;
        case IR::Opcode::FPIsInf32:
            r = std::isinf(f(0));
            break;
        case IR::Opcode::ConvertU32F32:
            r = std::isnan(f(0)) || f(0) <= 0.0f ? 0u : f(0) >= 4294967296.0f ? 0xFFFFFFFFu : u32(f(0));
            break;
        case IR::Opcode::ConvertF32U32:
            r = U(float(x(0)));
            break;
        case IR::Opcode::IEqual32:
            r = x(0) == x(1);
            break;
        case IR::Opcode::INotEqual32:
            r = x(0) != x(1);
            break;
        case IR::Opcode::ULessThan32:
            r = x(0) < x(1);
            break;
        case IR::Opcode::ULessThanEqual32:
            r = x(0) <= x(1);
            break;
        case IR::Opcode::SGreaterThan32:
            r = s32(x(0)) > s32(x(1));
            break;
        case IR::Opcode::SGreaterThanEqual32:
            r = s32(x(0)) >= s32(x(1));
            break;
        case IR::Opcode::LogicalOr:
            r = x(0) || x(1);
            break;
        case IR::Opcode::LogicalXor:
            r = (x(0) != 0) != (x(1) != 0);
            break;
        case IR::Opcode::BitwiseXor32:
            r = x(0) ^ x(1);
            break;
        case IR::Opcode::BitwiseNot32:
            r = ~x(0);
            break;
        case IR::Opcode::ShiftLeftLogical32:
            r = x(0) << (x(1) & 31);
            break;
        case IR::Opcode::ShiftRightArithmetic32:
            r = u32(s32(x(0)) >> (x(1) & 31));
            break;
        case IR::Opcode::INeg32:
            r = 0u - x(0);
            break;
        case IR::Opcode::IAbs32:
            r = s32(x(0)) < 0 ? 0u - x(0) : x(0);
            break;
        case IR::Opcode::SMax32:
            r = u32(std::max(s32(x(0)), s32(x(1))));
            break;
        case IR::Opcode::UMin32:
            r = std::min(x(0), x(1));
            break;
        case IR::Opcode::UMax32:
            r = std::max(x(0), x(1));
            break;
        case IR::Opcode::BitCount32:
            r = u32(std::popcount(x(0)));
            break;
        case IR::Opcode::UDiv32:
            r = x(1) ? x(0) / x(1) : 0xFFFFFFFFu;
            break;
        case IR::Opcode::UMod32:
            r = x(1) ? x(0) % x(1) : x(0);
            break;
        case IR::Opcode::SelectF32:
        case IR::Opcode::SelectU32:
            r = x(0) ? x(1) : x(2);
            break;
        case IR::Opcode::SelectU64:
            out = x(0) ? a(1) : a(2);
            break;
        case IR::Opcode::ShiftLeftLogical64: {
            const u64 value = u64(x(0)) | (u64(a(0).a[1]) << 32);
            const u64 shifted = value << (x(1) & 63);
            out.a[0] = u32(shifted);
            out.a[1] = u32(shifted >> 32);
            break;
        }
        case IR::Opcode::ShiftRightLogical64: {
            const u64 value = u64(x(0)) | (u64(a(0).a[1]) << 32);
            const u64 shifted = value >> (x(1) & 63);
            out.a[0] = u32(shifted);
            out.a[1] = u32(shifted >> 32);
            break;
        }
        case IR::Opcode::ConvertF32S32:
            r = U(float(s32(x(0))));
            break;
        case IR::Opcode::ConvertS32F32:
            r = ToS32(f(0));
            break;
        case IR::Opcode::IAdd32:
            r = x(0) + x(1);
            break;
        case IR::Opcode::ISub32:
            r = x(0) - x(1);
            break;
        case IR::Opcode::IAdd64:
        case IR::Opcode::ISub64:
        case IR::Opcode::IMul64:
        case IR::Opcode::BitwiseAnd64:
        case IR::Opcode::BitwiseOr64:
        case IR::Opcode::BitwiseXor64: {
            const u64 lhs = u64(a(0).a[0]) | (u64(a(0).a[1]) << 32);
            const u64 rhs = u64(a(1).a[0]) | (u64(a(1).a[1]) << 32);
            u64 result{};
            switch (inst.GetOpcode()) {
            case IR::Opcode::IAdd64: result = lhs + rhs; break;
            case IR::Opcode::ISub64: result = lhs - rhs; break;
            case IR::Opcode::IMul64: result = lhs * rhs; break;
            case IR::Opcode::BitwiseAnd64: result = lhs & rhs; break;
            case IR::Opcode::BitwiseOr64: result = lhs | rhs; break;
            case IR::Opcode::BitwiseXor64: result = lhs ^ rhs; break;
            default: break;
            }
            out.a[0] = u32(result);
            out.a[1] = u32(result >> 32);
            break;
        }
        case IR::Opcode::IMul32:
            r = x(0) * x(1);
            break;
        case IR::Opcode::ShiftRightLogical32:
            r = x(0) >> (x(1) & 31);
            break;
        case IR::Opcode::BitwiseAnd32:
            r = x(0) & x(1);
            break;
        case IR::Opcode::BitwiseOr32:
            r = x(0) | x(1);
            break;
        case IR::Opcode::BitFieldUExtract: {
            const u32 offset = x(1) & 31;
            const u32 count = x(2);
            r = count >= 32 ? x(0) >> offset : (x(0) >> offset) & ((1u << count) - 1);
            break;
        }
        case IR::Opcode::BitFieldSExtract: {
            const u32 count = std::min(x(2), 32 - (x(1) & 31));
            r = count == 0 ? 0 : u32(s32(x(0) << (32 - (x(1) & 31) - count)) >> (32 - count));
            break;
        }
        case IR::Opcode::SMin32:
            r = u32(std::min(s32(x(0)), s32(x(1))));
            break;
        case IR::Opcode::SMedTri32:
            r = u32(std::max(std::min(s32(x(0)), s32(x(1))),
                             std::min(std::max(s32(x(0)), s32(x(1))), s32(x(2)))));
            break;
        case IR::Opcode::SLessThan32:
            r = s32(x(0)) < s32(x(1));
            break;
        case IR::Opcode::SLessThanEqual32:
            r = s32(x(0)) <= s32(x(1));
            break;
        case IR::Opcode::UGreaterThan32:
            r = x(0) > x(1);
            break;
        case IR::Opcode::UGreaterThanEqual32:
            r = x(0) >= x(1);
            break;
        case IR::Opcode::LogicalAnd:
            r = x(0) && x(1);
            break;
        case IR::Opcode::LogicalNot:
            r = !x(0);
            break;
        case IR::Opcode::CompositeConstructU32x2:
        case IR::Opcode::CompositeConstructU32x3:
        case IR::Opcode::CompositeConstructU32x4:
            for (size_t i = 0; i < inst.NumArgs(); ++i) {
                out.a[i] = x(i);
            }
            break;
        case IR::Opcode::CompositeConstructF32x2:
        case IR::Opcode::CompositeConstructF32x3:
        case IR::Opcode::CompositeConstructF32x4:
            for (size_t i = 0; i < inst.NumArgs(); ++i) {
                out.a[i] = x(i);
            }
            break;
        case IR::Opcode::CompositeExtractU32x2:
        case IR::Opcode::CompositeExtractU32x3:
        case IR::Opcode::CompositeExtractU32x4:
        case IR::Opcode::CompositeExtractF32x2:
        case IR::Opcode::CompositeExtractF32x3:
        case IR::Opcode::CompositeExtractF32x4:
            r = a(0).a[inst.Arg(1).U32()];
            break;
        case IR::Opcode::ImageHandle:
            break;
        case IR::Opcode::ImageSampleRaw:
            out = Vec{config_.image_sample};
            break;
        case IR::Opcode::LoadBufferU32:
        case IR::Opcode::LoadBufferU32x2:
        case IR::Opcode::LoadBufferU32x3:
        case IR::Opcode::LoadBufferU32x4: {
            const Vec address = a(1);
            const u32 count = inst.GetOpcode() == IR::Opcode::LoadBufferU32     ? 1
                              : inst.GetOpcode() == IR::Opcode::LoadBufferU32x2 ? 2
                              : inst.GetOpcode() == IR::Opcode::LoadBufferU32x3 ? 3
                                                                                : 4;
            const u32 offset = u32(inst.Flags<IR::BufferInstInfo>().inst_offset.Value()) + address.a[1] + address.a[2];
            for (u32 i = 0; i < count; ++i) {
                out.a[i] = config_.emitter(address.a[0], offset + 4 * i);
            }
            break;
        }
        case IR::Opcode::StoreBufferU32:
        case IR::Opcode::StoreBufferU32x2:
        case IR::Opcode::StoreBufferU32x3:
        case IR::Opcode::StoreBufferU32x4:
        case IR::Opcode::StoreBufferFormatF32: {
            const Vec address = a(1);
            const Vec data = a(2);
            StoreEvent event{};
            event.site = &inst;
            event.lane = s.lane;
            event.index = address.a[0];
            event.offset = u32(inst.Flags<IR::BufferInstInfo>().inst_offset.Value()) + address.a[1] + address.a[2];
            event.count = inst.GetOpcode() == IR::Opcode::StoreBufferU32     ? 1
                          : inst.GetOpcode() == IR::Opcode::StoreBufferU32x2 ? 2
                          : inst.GetOpcode() == IR::Opcode::StoreBufferU32x3 ? 3
                                                                             : 4;
            event.data = data.a;
            event.ordinal = s.store_counts[&inst]++;
            stores_.push_back(event);
            return true;
        }
        case IR::Opcode::BufferAtomicIAdd32:
            ++atomics_;
            ++s.summary->atomics;
            if (config_.atomics_return_zero) {
                r = 0;
            } else {
                u32& counter = config_.separate_counters
                                   ? counters_.try_emplace(x(1), config_.counter_start).first->second
                                   : counter_;
                r = counter;
                counter += x(2);
                YieldAfterAtomic(s.lane);
            }
            break;
        case IR::Opcode::WorkgroupMemoryBarrier:
            return true;
        case IR::Opcode::Barrier:
            return MeetAtBarrier(s);
        default:
            return Fail(s, std::string{"unsupported opcode "} + std::string{IR::NameOf(inst.GetOpcode())});
        }
        s.values[&inst] = out;
        return true;
    }

    size_t Find(IR::AbstractSyntaxNode::Type type, const IR::Block* block, size_t from = 0) const {
        const auto& list = program_.syntax_list;
        for (size_t n = from; n < list.size(); ++n) {
            if (list[n].type != type) {
                continue;
            }
            if (type == IR::AbstractSyntaxNode::Type::Block && list[n].data.block == block) {
                return n;
            }
            if (type == IR::AbstractSyntaxNode::Type::EndIf && list[n].data.end_if.merge == block) {
                return n;
            }
        }
        return list.size();
    }

    void RunLane(u32 lane) {
        LaneSummary& summary = results_->lanes[lane];
        summary.ran = true;
        WaitTurn(lane);
        LaneState s;
        s.lane = lane;
        s.summary = &summary;
        using T = IR::AbstractSyntaxNode::Type;
        const auto& list = program_.syntax_list;
        for (size_t pc = 0; pc < list.size();) {
            const auto& node = list[pc];
            switch (node.type) {
            case T::Block:
                if (!Exec(s, node.data.block)) {
                    goto done;
                }
                s.pred = node.data.block;
                ++pc;
                break;
            case T::If:
                pc = Read(s, node.data.if_node.cond).a[0] ? pc + 1 : Find(T::EndIf, node.data.if_node.merge, pc) + 1;
                break;
            case T::Break:
                if (range_ && !summary.bound) {
                    summary.bound = s32(Get(s, range_->Arg(1)).a[0]);
                }
                pc = Read(s, node.data.break_node.cond).a[0] ? Find(T::Block, node.data.break_node.merge) : pc + 1;
                break;
            case T::Repeat:
                if (++summary.iterations > config_.iteration_cap) {
                    summary.capped = true;
                    goto done;
                }
                pc = Read(s, node.data.repeat.cond).a[0] ? Find(T::Block, node.data.repeat.loop_header) : pc + 1;
                break;
            default:
                ++pc;
                break;
            }
        }
    done:
        FinishLane(lane);
    }

    const IR::Program& program_;
    const RunConfig& config_;
    const IR::Inst* range_{};
    std::unordered_map<const IR::Inst*, u32> undefined_;
    const IR::Inst* active_phi_{};
    std::mutex mutex_;
    std::vector<std::unique_ptr<std::condition_variable>> cvs_;
    std::vector<char> alive_;
    std::vector<char> waiting_;
    bool finished_{};
    std::string error_;
    std::map<u32, u32> counters_;
    u32 turn_{};
    bool serial_{};
    std::mt19937_64 rng_;
    u32 counter_{};
    u64 atomics_{};
    u64 unset_reads_{};
    std::vector<StoreEvent> stores_;
    std::map<const IR::Inst*, std::vector<u8>> ballots_;
    RunResult* results_{};
};

} // namespace RealShader
