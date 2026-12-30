// Issue #11: what a pickup shows ends with it. Its glows, lights and trails neither stay nor come back, however long the
// session is.
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "effect_proofs.h"
#include "effect_shaders.h"

extern "C" std::uint64_t runtime_disabled_optimizations = 0;

namespace {

using namespace Effects;

constexpr u32 LootGlows = 1;
constexpr u32 LootBackgrounds = 2;
constexpr u32 SpinLights = 6;

std::set<u32> Between(u32 first, u32 last) {
    std::set<u32> frames;
    for (u32 frame = first; frame <= last; ++frame) {
        frames.insert(frame);
    }
    return frames;
}

/// A glow shows from the frame after the pickup appears to the last one it lies there; the lights of a token come from an
/// emitter of their own and take one frame longer at both ends.
void TestFramesOfAPickup() {
    const std::vector<Life> loot = {{4, 30}, {6, 7}, {8, 10}, {30, 40}, {30, 41}};
    const std::vector<Life> tokens = {{5, 25}, {25, 26}, {26, 50}};
    const Scene scene = Pickups(loot, tokens, 80);
    CheckLivesOnConsole("trail of a token", scene);

    std::set<u32> shown[3][8];
    const auto frames = ConsoleFrames(scene);
    for (u32 frame = 0; frame < frames.size(); ++frame) {
        for (const Drawn& particle : frames[frame]) {
            if (particle.effect == LootGlows) {
                shown[0][particle.id].insert(frame - scene.delay);
            } else if (particle.effect == LootBackgrounds) {
                shown[1][particle.id].insert(frame - scene.delay);
            } else if (particle.effect == SpinLights) {
                shown[2][particle.id / 1024].insert(frame - scene.delay);
            }
        }
    }
    for (u32 i = 0; i < loot.size(); ++i) {
        const CheckedInput input("loot " + std::to_string(i));
        CHECK(shown[0][i + 1] == Between(loot[i].first + 1, loot[i].second - 1));
        CHECK(shown[1][i + 1] == Between(loot[i].first + 1, loot[i].second - 1));
    }
    for (u32 i = 0; i < tokens.size(); ++i) {
        const CheckedInput input("token " + std::to_string(i));
        CHECK(shown[2][i + 1] == Between(tokens[i].first + 2, tokens[i].second));
    }
}

void TestCollecting() {
    CheckLikeConsole("one pickup", Pickups({{4, 30}}, {}, 80));
    CheckLikeConsole("one token", Pickups({}, {{4, 30}}, 80));
    CheckLikeConsole("collected in the frame it appears", Pickups({{4, 5}, {8, 11}}, {{12, 13}}, 60));
    CheckLikeConsole("collected before its first glow", Pickups({{4, 6}, {20, 22}}, {{4, 6}}, 70));
    CheckLikeConsole("the next one takes the slot at once", Pickups({{4, 20}, {20, 40}, {40, 60}}, {{4, 20}, {20, 40}}, 110));
    CheckLikeConsole("several at once", Pickups({{4, 30}, {4, 30}, {4, 30}, {4, 50}}, {{4, 30}, {4, 30}}, 100));
    CheckLikeConsole("one after the other, first slot first",
                     Pickups({{4, 30}, {4, 31}, {4, 32}, {4, 33}, {4, 34}}, {{4, 30}, {4, 31}}, 90));
    CheckLikeConsole("mission over, then the next one",
                     Pickups({{4, 50}, {10, 50}, {20, 50}, {60, 90}}, {{8, 50}, {61, 80}}, 140));
    CheckLikeConsole("back to a checkpoint", Pickups({{4, 50}, {52, 90}}, {{4, 50}, {52, 90}}, 140));
    for (u32 gap = 1; gap <= 16; ++gap) {
        CheckLikeConsole("a pickup " + std::to_string(gap) + " frames after the last one",
                         Pickups({{4, 20}, {20 + gap, 30 + gap}}, {{4, 20}, {20 + gap, 30 + gap}}, 80 + gap));
    }
    for (u32 seed = 1; seed <= 6; ++seed) {
        const Scene walk = Pickups(Walk(seed, 240), Walk(seed + 20, 240), 280);
        CheckLikeConsole("walk " + std::to_string(seed) + ", 30 Hz", walk);
        CheckLikeConsole("walk " + std::to_string(seed) + ", 60 Hz", AtRate(60, walk));
    }
}

void TestLongSession() {
    Scene scene = Pickups({}, {}, 0);
    scene.records = [](u32 effect, u32 frame) {
        const u32 cycle = frame / SessionCycle;
        const u32 at = frame % SessionCycle;
        const std::vector<Life> lives = effect == 0 ? std::vector<Life>{{5, 25}, {20, 40}, {40, 47}}
                                                    : std::vector<Life>{{8, 30}, {31, 45}};
        std::vector<CpuRecord> records = LivingAt(lives, at);
        for (CpuRecord& record : records) {
            record.id += (cycle % 1024) * 8;
        }
        return records;
    };
    CheckLongSession("pickups", At(Timings[0], scene));
    CheckLongSession("pickups, two submissions a frame", At(Timings[3], scene));
}

namespace Shaders {

using namespace EffectShaders;

// Words of a trail light: position 0-2, life 3, lifetime 4, size 5, colour 6-9, alive 10.
void CheckTrailFields(const std::string& build, const Codes& codes, float dt, u32 subgroup) {
    const CheckedInput input(fmt::format("token trail fields, {:.0f} Hz, {}-lane subgroups", 1.0f / dt, subgroup));
    Records list;
    std::vector<std::vector<float>> kept;
    std::vector<std::vector<float>> drawn;
    for (const float life : {0.1f, 0.3f, 0.45f}) {
        for (const float size : {0.025f, 0.5f}) {
            const float x = float(list.size());
            const float lifetime = 0.5f + 0.001f * x;
            list.push_back(Words({x, 2.0f, -3.0f, life, lifetime, size, 0.1f, 0.2f, 0.3f, 0.4f}, {1}));
            const float now = life + dt;
            const float part = now / lifetime;
            const float falling = 2.1277f * part - 1.1277f;
            const float fade = part < 0.53f ? 1.0f : part < 1.0f ? 1.0f - falling * falling : 0.0f;
            kept.push_back({x, 2.0f, -3.0f, now, lifetime, size, 0.1f, 0.2f, 0.3f, 0.4f});
            drawn.push_back({x, 2.0f, -3.0f, 1.5f * size * fade, 0.1f, 0.2f, 0.3f, 0.4f});
        }
    }
    const EffectRun run(build, TokenTrail, codes, subgroup);
    CHECK(run.Loaded());
    if (!run.Loaded()) {
        return;
    }
    const FrameResult frame = run.Frame(list, 1, dt);
    CHECK_SEEN(frame.error.empty() && frame.instances == list.size(), frame.error);
    for (size_t i = 0; i < list.size() && i < frame.render.size(); ++i) {
        const CheckedInput light(fmt::format("light {}", i));
        CHECK_SEEN(Different(frame.pool[i], kept[i]).empty(), Different(frame.pool[i], kept[i]));
        CHECK_SEEN(Different(frame.render[i], drawn[i]).empty(), Different(frame.render[i], drawn[i]));
    }
}

/// Words of a pickup: position 0-2, radius 3, size 8, value 9, its id 10. A record points at its slot, and shows only while
/// the slot still holds the pickup it was made for.
std::map<u32, Record> PickupsInSlots() {
    std::map<u32, Record> slots;
    for (u32 i = 0; i < 3; ++i) {
        const float value = float(i) + 0.5f;
        slots[ParentBase + i] = Words({float(i), 2.0f, 3.0f, 0.66f, 0.12f, 0.13f, 1.33f, 0.75f, 1.5f + float(i), value},
                                      {ParentBase + i});
    }
    slots[ParentBase + 3] = Words({9.0f, 9.0f, 9.0f, 9.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f}, {ParentBase + 99});
    return slots;
}

void CheckBackgrounds(const std::string& build, const Codes& codes, u32 subgroup) {
    const CheckedInput input(fmt::format("loot backgrounds, {}-lane subgroups", subgroup));
    Records list;
    for (u32 i = 0; i < 5; ++i) {
        list.push_back(Words({0.0f, 0.0f, 0.0f}, {ParentBase + i, 1}));
    }
    const EffectRun run(build, LootBackground, codes, subgroup);
    CHECK(run.Loaded());
    if (!run.Loaded()) {
        return;
    }
    const FrameResult frame = run.Frame(list, 1, 1.0f / 30.0f, {}, PickupsInSlots());
    CHECK_SEEN(frame.error.empty() && frame.past_the_end == 0, frame.error);
    CHECK_SEEN(frame.instances == 3, fmt::format("{} drawn", frame.instances));
    CHECK_SEEN(frame.groups == 0, fmt::format("{} groups go on without their pickup", frame.groups));
    for (u32 i = 0; i < frame.render.size(); ++i) {
        const std::vector<float> expected = {float(i), 2.0f, 3.0f, 0.0f, 0.01f, 0.01f, 0.01f, 0.75f + 0.5f * float(i),
                                             0.0f, 0.99f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f};
        CHECK_SEEN(Different(frame.render[i], expected).empty(), Different(frame.render[i], expected));
    }
}

void CheckGlows(const std::string& build, const Codes& codes, u32 subgroup) {
    for (u32 i = 0; i < 5; ++i) {
        const CheckedInput input(fmt::format("glows of the pickup in slot {}, {}-lane subgroups", i, subgroup));
        const Emitted glows = RunEmitter(build, LootGlow, codes, Words({0.0f, 0.0f, 0.0f}, {ParentBase + i, 1}),
                                         PickupsInSlots(), 1.0f / 30.0f, subgroup);
        const u32 expected = i < 3 ? 10 + 20 * i : 0;
        CHECK_SEEN(glows.error.empty(), glows.error);
        CHECK_SEEN(glows.count == expected && glows.particles.size() == expected,
                   fmt::format("{} glows, {} written, instead of {}", glows.count, glows.particles.size(), expected));
    }
}

void Test() {
    std::vector<ShaderName> wanted = ShadersOf({&TokenTrail, &Money, &LootBackground});
    wanted.push_back(LootGlow);
    ForEachBuild(wanted, [](const std::string& build, const Codes& codes) {
        CheckLives(build, TokenTrail, codes);
        CheckLives(build, Money, codes);
        CheckTrailFields(build, codes, 1.0f / 30.0f, 64);
        CheckTrailFields(build, codes, 1.0f / 60.0f, 32);
        for (const u32 subgroup : {64u, 32u}) {
            CheckBackgrounds(build, codes, subgroup);
            CheckGlows(build, codes, subgroup);
        }
        for (const u32 spawned : {0u, 1u, 64u}) {
            CheckPoolLimit(build, Money, codes, 64, spawned, 64);
        }
    });
}

} // namespace Shaders

template <typename Look>
std::string OverWalks(PlayScene play, Look&& look) {
    for (u32 seed = 1; seed <= 12; ++seed) {
        const Scene walk = Pickups(Walk(seed, 160), Walk(seed + 20, 160), 200);
        for (const u32 timing : {0u, 2u, 4u}) {
            const std::string seen = look(play(At(Timings[timing], walk)));
            if (!seen.empty()) {
                return seen;
            }
        }
    }
    return {};
}

std::string NothingStaysToSee(PlayScene play) {
    return OverWalks(play, [](const Outcome& out) { return out.extra; });
}

std::string BuffersComeBack(PlayScene play) {
    return OverWalks(play, [](const Outcome& out) {
        return out.left_behind > 0 ? std::to_string(out.left_behind) + " effects of collected pickups still hold buffers"
                                   : std::string{};
    });
}

constexpr const char* NothingStays = "nothing of a collected pickup is drawn";
constexpr const char* GivenBack = "the effects of collected pickups give their buffers back";
constexpr const char* OldGlows = "loot glows the console does not draw";

constexpr Proof Proofs[] = {
    {{"write-noted-before-its-packet", NothingStays, OldGlows}, NothingStaysToSee},
    {{"owner-looked-at-first", NothingStays, OldGlows}, NothingStaysToSee},
    {{"repeated-write-keeps-its-first-position", NothingStays, OldGlows}, NothingStaysToSee},
    {{"one-effect-copied-per-submission", GivenBack, "still hold buffers"}, BuffersComeBack},
};

} // namespace

int main() {
    TestFramesOfAPickup();
    TestCollecting();
    TestLongSession();
    Shaders::Test();
    CheckProofs(Proofs, {EffectMutants, EffectMutantCount});
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
