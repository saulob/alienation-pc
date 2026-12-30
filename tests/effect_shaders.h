// The game's own particle shaders run frame after frame on the lists they leave, as its effect manager dispatches them.
// Reads the prepared builds only.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "issue26_check.h"
#include "real_shader_harness.h"

namespace EffectShaders {

using namespace RealShader;

/// CUSA00062-1.00 holds the same code as the later builds under other hashes.
struct ShaderName {
    u32 hash;
    u32 hash_100;
};

struct ParticleEffect {
    const char* name;
    ShaderName update;
    ShaderName list_end;
    u32 capacity;
    u32 record_words;
    u32 life_word;
    u32 lifetime_word;
    u32 alive_word;
};

// Every one keeps a particle while life + frame time does not exceed its lifetime.
inline constexpr ParticleEffect BloodDrop{
    "blood", {0x8f454411, 0x72ab4c31}, {0x005eab51, 0x574666fc}, 40064, 12, 7, 6, 11};
inline constexpr ParticleEffect Smoke{
    "smoke", {0xf7fa3ade, 0x3f4db0ea}, {0xc0d9475f, 0x07c9bb07}, 8192, 15, 7, 3, 14};
inline constexpr ParticleEffect ExplosionSmoke{
    "explosion smoke", {0xb170c138, 0x84c7c159}, {0x827de250, 0xd9f36081}, 17216, 15, 3, 4, 14};
inline constexpr ParticleEffect DeathGore{
    "death gore", {0xe14791fc, 0xb8bb9022}, {0xbc064c52, 0x0738c64c}, 64, 9, 3, 4, 8};
inline constexpr ParticleEffect HitSparks{
    "hit sparks", {0x97d57760, 0x7317775b}, {0x9a17b0bf, 0x7959b4bb}, 4160, 16, 3, 4, 15};
inline constexpr ParticleEffect AlienAlarmed{
    "alarmed alien marker", {0xfed1ee35, 0x5e09b436}, {0x77342200, 0x52b26238}, 10048, 14, 3, 4, 13};
inline constexpr ParticleEffect AlienHit{
    "alien hit", {0x75e46378, 0xc1421d89}, {0x12771ae9, 0xddb712ec}, 5184, 15, 3, 4, 14};
inline constexpr ParticleEffect TokenTrail{
    "token trail", {0xfd50f8af, 0xd055f266}, {0x77aeb1ae, 0x46deeda8}, 6016, 11, 3, 4, 10};
inline constexpr ParticleEffect Money{
    "money", {0xf0d1e92e, 0xd38d30ac}, {0x2b5be161, 0x023e1d06}, 64, 14, 3, 4, 13};
inline constexpr ParticleEffect BulletShell{
    "bullet shell", {0x7f5bec6c, 0x5ab3ec75}, {0x8ee377f6, 0xe5b73594}, 2048, 16, 3, 4, 15};
inline constexpr ParticleEffect BloomGlow{
    "bloom glow", {0xac5cc9fe, 0x7f5a03b6}, {0xc61fca4a, 0xa8d3d1c7}, 1088, 11, 3, 4, 10};
inline constexpr ParticleEffect BloomStreak{
    "bloom streak", {0x39c500bd, 0x08d03c7a}, {0xcd2d7e36, 0x2c770239}, 1088, 12, 3, 4, 11};
inline constexpr ParticleEffect FlareGlow{
    "flare glow", {0xe98bd886, 0xbc63d218}, {0x4d9266a5, 0x24e6a2c3}, 1088, 11, 3, 4, 10};
inline constexpr ParticleEffect BulletTrail{
    "alien bullet trail", {0x39496bff, 0x94bfee2e}, {0xf6cb90e1, 0xc9c48a93}, 15040, 12, 3, 4, 11};

/// Effects whose records live one frame: their spawner writes them again while its own record lasts.
inline constexpr ParticleEffect SideMuzzleFlash{
    "side muzzle flash", {0x33edd759, 0x0323d351}, {0x1481aa95, 0x67796448}, 1088, 9, 0, 0, 8};
inline constexpr ParticleEffect LootBackground{
    "loot background", {0xc221ffa9, 0x856e31b8}, {0x9b475fb2, 0x722d9b5a}, 512, 5, 0, 0, 4};
/// Emitters that read one record per 64 threads.
inline constexpr ShaderName LootGlow{0x0fbce462, 0xd6a41805};
inline constexpr ShaderName BloodEmitter{0xe223c94d, 0x29007cdc};

constexpr u32 GroupThreads = 64;
constexpr u32 ParentBase = 0x1000; // the parent's records, apart from any list index
constexpr u32 ConstantBase = 0x10000;

using Record = std::vector<u32>;
using Records = std::vector<Record>;
using Codes = std::map<u64, std::vector<u32>>;

inline constexpr std::array Builds = {"CUSA00062-1.06", "CUSA04430-1.00", "CUSA00062-1.00"};

inline u32 HashIn(std::string_view build, ShaderName name) {
    return build == "CUSA00062-1.00" ? name.hash_100 : name.hash;
}

/// Runs `check(build, codes)` for every prepared build. A shader the build should hold and does not is a failure.
inline void ForEachBuild(const std::vector<ShaderName>& wanted,
                         const std::function<void(const std::string&, const Codes&)>& check) {
    for (const char* build : Builds) {
        const auto stream = std::filesystem::path{ALN_SOURCE_DIR} / "game" / "prepared" / build / "stream.dat";
        if (!std::filesystem::exists(stream)) {
            std::printf("  SKIPPED %s: no prepared stream.dat\n", build);
            continue;
        }
        std::set<u64> missing;
        for (const ShaderName& name : wanted) {
            missing.insert(HashIn(build, name));
        }
        const size_t count = missing.size();
        Codes codes;
        ForEachBlock(stream, [&](const std::vector<u8>& block) {
            CodesInBlock(block, [&](u64 hash, std::vector<u32> code) {
                if (missing.erase(hash) != 0) {
                    codes.emplace(hash, std::move(code));
                }
            });
            return !missing.empty();
        });
        for (const u64 hash : missing) {
            CHECK_SEEN(false, fmt::format("{} cs {:#010x}: ABSENT", build, hash));
        }
        std::printf("  %s: %zu of %zu shaders present\n", build, codes.size(), count);
        const CheckedInput input(build);
        try {
            check(build, codes);
        } catch (const std::exception& error) {
            CHECK_SEEN(false, std::string{"NOT ANALYSED: "} + error.what());
        }
    }
}

inline std::string ErrorOf(const RunResult& result) {
    if (!result.error.empty()) {
        return result.error;
    }
    for (const LaneSummary& lane : result.lanes) {
        if (!lane.error.empty()) {
            return lane.error;
        }
        if (lane.capped) {
            return "a lane never left its loop";
        }
    }
    return {};
}

/// User data nobody bound reads 0, but for the buffer sizes the stores compare their index with.
inline u32 UnboundUserData(const IR::Inst& undef) {
    const auto compared = [](const auto& self, const IR::Inst& value, int depth) -> bool {
        return std::ranges::any_of(value.Uses(), [&](const auto& use) {
            return (use.user->GetOpcode() == IR::Opcode::UGreaterThan32 && use.operand == 0) ||
                   (use.user->GetOpcode() == IR::Opcode::Phi && depth < 4 && self(self, *use.user, depth + 1));
        });
    };
    return compared(compared, undef, 0) ? 1u << 20 : 0u;
}

/// By store: how many appends come before it in the program. The first list a shader appends to is its own pool, unless
/// it only draws.
inline std::map<const IR::Inst*, u32> AppendsBefore(const IR::Program& program) {
    std::map<const IR::Inst*, u32> appends;
    u32 seen = 0;
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            if (inst.GetOpcode() == IR::Opcode::BufferAtomicIAdd32) {
                ++seen;
            } else if (std::string_view{IR::NameOf(inst.GetOpcode())}.starts_with("StoreBuffer")) {
                appends.emplace(&inst, seen);
            }
        }
    }
    return appends;
}

inline void PutStore(Records& list, u32 capacity, size_t record_words, const StoreEvent& store, u32& past_the_end) {
    if (store.index >= capacity) {
        ++past_the_end;
        return;
    }
    if (store.index >= list.size()) {
        list.resize(store.index + 1, Record(record_words));
    }
    Record& record = list[store.index];
    record.resize(std::max<size_t>(record.size(), store.offset / 4 + store.count));
    std::copy_n(store.data.begin(), store.count, record.begin() + store.offset / 4);
}

inline RunConfig ListConfig(float dt, const Records& old, u32 group, const std::map<u32, Record>& parents,
                            u32 subgroup) {
    RunConfig config;
    config.emitter = [&old, &parents, group, dt](u32 index, u32 offset) {
        if (index >= ConstantBase) {
            return std::bit_cast<u32>(offset == 0 ? dt : 0.5f);
        }
        const auto word = [offset](const Record& record) {
            return offset / 4 < record.size() ? record[offset / 4] : 0u;
        };
        if (index >= ParentBase) {
            const auto parent = parents.find(index);
            return parent == parents.end() ? 0u : word(parent->second);
        }
        const u32 slot = group * GroupThreads + index;
        return slot < old.size() ? word(old[slot]) : 0u;
    };
    config.image_sample.fill(std::bit_cast<u32>(2.0f)); // the scene lies behind every particle
    config.undefined = UnboundUserData;
    config.separate_counters = true;
    config.subgroup_size = subgroup;
    return config;
}

struct FrameResult {
    Records pool;    // what the next frame reads, dead records included
    Records render;  // what the draw reads
    u32 groups{};    // of the next dispatch
    u32 instances{}; // of the draw
    u32 past_the_end{}; // stores outside a list
    std::string error;
};

inline u32 AliveIn(const ParticleEffect& effect, const Records& records) {
    return u32(std::ranges::count_if(records, [&](const Record& record) { return record[effect.alive_word] != 0; }));
}

class EffectRun {
public:
    EffectRun(const std::string& build, const ParticleEffect& effect_, const Codes& codes, u32 subgroup_)
        : effect{effect_}, subgroup{subgroup_},
          update{Load(build, effect_.update, codes, GroupThreads)},
          list_end{Load(build, effect_.list_end, codes, GroupThreads - 1)} {
        if (update) {
            update_appends = AppendsBefore(*update->program);
        }
    }

    [[nodiscard]] bool Loaded() const {
        return update && list_end;
    }

    /// One frame over `groups` thread groups of `old`. `spawned` are records another effect put in the new pool first.
    FrameResult Frame(const Records& old, u32 groups, float dt, const Records& spawned = {},
                      const std::map<u32, Record>& parents = {}) const {
        FrameResult out;
        out.pool = spawned;
        u32 records = u32(spawned.size());
        u32 drawn = 0;
        const bool only_draws = effect.lifetime_word == 0;
        for (u32 group = 0; group < groups && out.error.empty(); ++group) {
            RunConfig config = ListConfig(dt, old, group, parents, subgroup);
            config.counter_starts = only_draws ? std::map<u32, u32>{{0, drawn}}
                                               : std::map<u32, u32>{{0, records}, {1, drawn}};
            const RunResult result = Interpreter{*update->program, config}.Run();
            out.error = ErrorOf(result);
            for (const StoreEvent& store : result.stores) {
                const bool to_pool = !only_draws && update_appends.at(store.site) == 1;
                PutStore(to_pool ? out.pool : out.render, effect.capacity, to_pool ? effect.record_words : 0, store,
                         out.past_the_end);
            }
            const auto counter = [&](u32 address, u32 before) {
                const auto it = result.counters.find(address);
                return it == result.counters.end() ? before : it->second;
            };
            drawn = counter(only_draws ? 0 : 1, drawn);
            records = only_draws ? records : counter(0, records);
        }
        if (!out.error.empty()) {
            return out;
        }

        const Records nothing;
        const std::map<u32, Record> no_parents;
        RunConfig config = ListConfig(dt, nothing, 0, no_parents, subgroup);
        config.lanes = GroupThreads - 1;
        config.order = Order::Subgroups;
        config.counter_starts = {{1, records}, {2, drawn}};
        const RunResult result = Interpreter{*list_end->program, config}.Run();
        u32 padding = 0;
        out.error = ErrorOf(result);
        for (const StoreEvent& store : result.stores) {
            if (store.site->GetOpcode() != IR::Opcode::StoreBufferFormatF32) {
                PutStore(out.pool, effect.capacity, effect.record_words, store, padding);
            } else if (store.index == 0) {
                out.groups = store.data[0];
            } else if (store.index == 5) {
                out.instances = store.data[0];
            }
        }
        out.past_the_end += padding;
        out.render.resize(std::min(out.instances, effect.capacity));
        return out;
    }

private:
    std::unique_ptr<Translated> Load(const std::string& build, ShaderName name, const Codes& codes, u32 threads) const {
        const auto code = codes.find(HashIn(build, name));
        return code == codes.end() ? nullptr : Translate(code->second, code->first, true, false, subgroup, threads);
    }

    const ParticleEffect& effect;
    u32 subgroup;
    std::unique_ptr<Translated> update;
    std::unique_ptr<Translated> list_end;
    std::map<const IR::Inst*, u32> update_appends;
};

struct Emitted {
    u32 count{};
    Records particles{}; // of the last list it appends to
    std::string error;
};

/// One wave of an emitter on its record.
inline Emitted RunEmitter(const std::string& build, ShaderName name, const Codes& codes, const Record& record,
                          const std::map<u32, Record>& parents, float dt, u32 subgroup) {
    const auto code = codes.find(HashIn(build, name));
    if (code == codes.end()) {
        return {.error = "absent"};
    }
    const auto shader = Translate(code->second, code->first, true, false, subgroup, GroupThreads * 16);
    const Records list{record};
    const RunResult result = Interpreter{*shader->program, ListConfig(dt, list, 0, parents, subgroup)}.Run();
    Emitted out{.error = ErrorOf(result)};
    for (const auto& [address, count] : result.counters) {
        out.count = count;
    }
    u32 past_the_end = 0;
    for (const StoreEvent& store : result.stores) {
        PutStore(out.particles, out.count, 0, store, past_the_end);
    }
    if (past_the_end != 0 && out.error.empty()) {
        out.error = fmt::format("{} stores to slots nobody took", past_the_end);
    }
    return out;
}

/// Life and lifetime of the living records, sorted: the lifetimes the tests give out tell the particles apart.
inline std::vector<std::pair<u32, u32>> Ages(const ParticleEffect& effect, const Records& records) {
    std::vector<std::pair<u32, u32>> ages;
    for (const Record& record : records) {
        if (record[effect.alive_word] != 0) {
            ages.emplace_back(record[effect.lifetime_word], record[effect.life_word]);
        }
    }
    std::ranges::sort(ages);
    return ages;
}

inline std::string DescribeAges(const std::vector<std::pair<u32, u32>>& ages) {
    std::string text = fmt::format("{} particles", ages.size());
    for (size_t i = 0; i < std::min<size_t>(ages.size(), 3); ++i) {
        text += fmt::format(", life {} of {}", std::bit_cast<float>(ages[i].second), std::bit_cast<float>(ages[i].first));
    }
    return text;
}

/// A list of `count` particles whose lifetimes end one after the other, some exactly on a frame, with holes a dead
/// record leaves.
inline Records AgingList(const ParticleEffect& effect, u32 count, float dt) {
    Records records;
    for (u32 i = 0; i < count; ++i) {
        Record record(effect.record_words, std::bit_cast<u32>(0.25f));
        float frame_end = 0.0f;
        for (u32 n = 0; n < 1 + i % 5; ++n) {
            frame_end = dt + frame_end;
        }
        const float lifetime = i % 2 == 0 ? frame_end + dt * 0.001f * float(i / 10)
                                          : frame_end + dt * (0.2f + 0.001f * float(i));
        record[effect.life_word] = 0;
        record[effect.lifetime_word] = std::bit_cast<u32>(lifetime);
        record[effect.alive_word] = i % 11 == 7 ? 0 : 1;
        records.push_back(std::move(record));
    }
    return records;
}

inline u32 GroupsFor(u32 records) {
    return (records + GroupThreads - 1) / GroupThreads;
}

/// Runs `list` frame after frame until it is empty, against the rule alone: a particle ages by the frame time and is kept,
/// drawn and counted while its life does not exceed its lifetime. Returns the frames it took.
inline u32 CheckAging(const EffectRun& run, const ParticleEffect& effect, Records list, float dt) {
    std::vector<std::pair<u32, u32>> expected = Ages(effect, list);
    CHECK(!expected.empty());
    u32 groups = GroupsFor(u32(list.size()));
    u32 frames = 0;
    while (groups != 0 && frames < 128) {
        FrameResult frame = run.Frame(list, groups, dt);
        ++frames;
        for (auto& [lifetime, life] : expected) {
            life = std::bit_cast<u32>(dt + std::bit_cast<float>(life));
        }
        std::erase_if(expected, [](const auto& age) {
            return std::bit_cast<float>(age.second) > std::bit_cast<float>(age.first);
        });
        const std::vector<std::pair<u32, u32>> seen = Ages(effect, frame.pool);
        const std::string state = fmt::format("frame {}: {} instead of {}, {} drawn, {} groups{}{}", frames,
                                              DescribeAges(seen), DescribeAges(expected), frame.instances, frame.groups,
                                              frame.error.empty() ? "" : ", ", frame.error);
        CHECK_SEEN(frame.error.empty(), state);
        CHECK_SEEN(frame.past_the_end == 0, state);
        CHECK_SEEN(seen == expected, state);
        CHECK_SEEN(frame.instances == expected.size(), state);
        CHECK_SEEN(frame.groups == GroupsFor(u32(expected.size())), state);
        if (!frame.error.empty() || seen != expected) {
            return frames;
        }
        list = std::move(frame.pool);
        groups = frame.groups;
    }
    CHECK_SEEN(expected.empty() && groups == 0, fmt::format("{} left after {} frames", expected.size(), frames));
    return frames;
}

inline void CheckLives(const std::string& build, const ParticleEffect& effect, const Codes& codes, u32 count, float dt,
                       u32 subgroup) {
    const CheckedInput input(fmt::format("{} cs {:#010x}, {} particles, {:.0f} Hz, {}-lane subgroups", effect.name,
                                         HashIn(build, effect.update), count, 1.0f / dt, subgroup));
    const EffectRun run(build, effect, codes, subgroup);
    CHECK(run.Loaded());
    if (run.Loaded()) {
        CheckAging(run, effect, AgingList(effect, count, dt), dt);
    }
}

/// Fewer particles than a thread group, a list that ends inside its second and third one, both rates, both widths.
inline void CheckLives(const std::string& build, const ParticleEffect& effect, const Codes& codes) {
    const u32 limit = effect.capacity;
    CheckLives(build, effect, codes, 1, 1.0f / 30.0f, 64);
    CheckLives(build, effect, codes, std::min(65u, limit), 1.0f / 30.0f, 32);
    CheckLives(build, effect, codes, std::min(130u, limit), 1.0f / 60.0f, 64);
}

/// `alive` particles survive the frame while `spawned` new ones already took their slots: nothing is written past the
/// pool, and the free slots go to particles.
inline void CheckPoolLimit(const std::string& build, const ParticleEffect& effect, const Codes& codes, u32 alive,
                           u32 spawned, u32 subgroup) {
    const CheckedInput input(fmt::format("{} cs {:#010x}, {} alive and {} new of {}, {}-lane subgroups", effect.name,
                                         HashIn(build, effect.update), alive, spawned, effect.capacity, subgroup));
    const EffectRun run(build, effect, codes, subgroup);
    CHECK(run.Loaded());
    if (!run.Loaded()) {
        return;
    }
    Record particle(effect.record_words, std::bit_cast<u32>(0.25f));
    particle[effect.life_word] = 0;
    particle[effect.lifetime_word] = std::bit_cast<u32>(1.0f);
    particle[effect.alive_word] = 1;
    const FrameResult frame =
        run.Frame(Records(alive, particle), GroupsFor(alive), 1.0f / 30.0f, Records(spawned, particle));
    const u32 kept = std::min(alive + spawned, effect.capacity);
    const std::string state = fmt::format("{} in the pool, {} drawn, {} groups, {} stores past the end{}{}",
                                          AliveIn(effect, frame.pool), frame.instances, frame.groups, frame.past_the_end,
                                          frame.error.empty() ? "" : ", ", frame.error);
    CHECK_SEEN(frame.error.empty() && frame.past_the_end == 0, state);
    CHECK_SEEN(AliveIn(effect, frame.pool) == kept, state);
    CHECK_SEEN(frame.instances == std::min(alive, effect.capacity), state);
    CHECK_SEEN(frame.groups == GroupsFor(kept), state);
}

inline std::vector<ShaderName> ShadersOf(const std::vector<const ParticleEffect*>& effects) {
    std::vector<ShaderName> names;
    for (const ParticleEffect* effect : effects) {
        names.push_back(effect->update);
        names.push_back(effect->list_end);
    }
    return names;
}

/// Empty when the record holds the expected values.
inline std::string Different(const Record& seen, const std::vector<float>& expected) {
    for (size_t i = 0; i < expected.size(); ++i) {
        const float value = i < seen.size() ? std::bit_cast<float>(seen[i]) : 0.0f;
        if (i >= seen.size() || !(std::abs(value - expected[i]) <= 1e-5f * std::max(1.0f, std::abs(expected[i])))) {
            return fmt::format("word {} is {} instead of {}", i, value, expected[i]);
        }
    }
    return {};
}

inline Record Words(std::initializer_list<float> values, std::initializer_list<u32> last) {
    Record record;
    for (const float value : values) {
        record.push_back(std::bit_cast<u32>(value));
    }
    record.insert(record.end(), last);
    return record;
}

} // namespace EffectShaders
