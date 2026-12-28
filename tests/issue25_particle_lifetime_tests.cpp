// Issue #25: blood, gore and smoke stay for the whole lifetime the game gives them, and not a frame longer.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "effect_proofs.h"
#include "effect_shaders.h"
#include "mutant_switch.h"

extern "C" std::uint64_t runtime_disabled_optimizations = 0;

namespace {

using namespace Effects;

constexpr BloodShape CombustorBlood{.spawned = 64, .drops = 300, .lifetime = 1.2f};

void TestBloodAndSmoke() {
    CheckLivesOnConsole("blood, 30 Hz", Blood({4}, 60));
    CheckLivesOnConsole("artillery smoke, 60 Hz", AtRate(60, ArtillerySmoke({4}, 200)));

    CheckLikeConsole("blood, 30 Hz", Blood({4}, 60));
    CheckLikeConsole("blood, 60 Hz", AtRate(60, Blood({4}, 100)));
    CheckLikeConsole("a COMBUSTOR's blood", Blood({4}, 60, CombustorBlood));
    CheckLikeConsole("artillery smoke, 30 Hz", ArtillerySmoke({4, 40}, 150));
    CheckLikeConsole("artillery smoke, 60 Hz", AtRate(60, ArtillerySmoke({4, 40}, 260)));
}

// The game keeps the buffers of an effect that starts again, at whatever point of its end it is.
void TestStartingAgain() {
    constexpr BloodShape Short{.spawned = 2, .drops = 10, .lifetime = 0.3f};
    for (u32 gap = 1; gap <= 24; ++gap) {
        CheckLikeConsole("blood again after " + std::to_string(gap) + " frames", Blood({4, 4 + gap}, 50 + gap, Short));
    }
    CheckLikeConsole("a fight", Blood({4, 5, 9, 20, 21, 22, 48, 70}, 130));
}

void TestPoolFillLevels() {
    for (const u32 drops : {1u, 63u, 64u, 65u, 127u, 128u, 129u, 300u}) {
        Scene scene = Blood({4, 12}, 60, {.spawned = 1, .drops = drops, .lifetime = 0.5f});
        scene.effects[2].capacity = 128;
        CheckLikeConsole(std::to_string(drops) + " drops twice in a pool of 128", scene);
    }
}

void TestLongSession() {
    Scene scene = Blood({}, 0, {.spawned = 2, .drops = 12, .lifetime = 1.2f});
    scene.records = [](u32, u32 frame) {
        const u32 at = frame % SessionCycle;
        return at == 5 || at == 6 || at == 70 ? std::vector<CpuRecord>{{frame, true}} : std::vector<CpuRecord>{};
    };
    CheckLongSession("blood", At(Timings[0], scene));
}

namespace Shaders {

using namespace EffectShaders;

constexpr const ParticleEffect* Lasting[] = {&BloodDrop, &Smoke,        &ExplosionSmoke, &DeathGore,
                                             &HitSparks, &AlienAlarmed, &AlienHit};

// Words of a blood drop: position 0-2, speed 3-5, lifetime 6, life 7, size 8, picture 9, width 10, alive 11.
void CheckBloodFields(const std::string& build, const Codes& codes, float dt, u32 subgroup) {
    const CheckedInput input(fmt::format("blood fields, {:.0f} Hz, {}-lane subgroups", 1.0f / dt, subgroup));
    Records list;
    std::vector<std::vector<float>> kept;
    std::vector<std::vector<float>> drawn;
    for (const float size : {-0.5f, 0.25f, 0.9f, 1.5f}) {
        for (const float life : {0.3f, 0.65f, 0.9f}) {
            const float i = float(list.size());
            const float lifetime = 1.0f + i * 0.001f;
            const float width = 0.5f + i * 0.125f;
            const float picture = float(list.size() % 8);
            const std::array position{0.5f * i, 2.0f, -1.0f * i};
            const std::array speed{3.0f - i, 4.0f, 0.25f * i};
            list.push_back(Words({position[0], position[1], position[2], speed[0], speed[1], speed[2], lifetime, life, size,
                                  picture, width},
                                 {1}));

            const float now = life + dt;
            const float part = now / lifetime;
            const float drag = size < 0.0f ? 0.95f : size >= 1.0f ? 0.9f : 0.95f - 0.05f * size * size;
            const float fade = part < 0.6f ? 1.0f : part < 1.0f ? 2.5f - 2.5f * part : 0.0f;
            const std::array moved{position[0] + speed[0] * dt, position[1] + (speed[1] - 6.86f * now) * dt,
                                   position[2] + speed[2] * dt};
            const std::array slowed{speed[0] * drag, speed[1] * drag, speed[2] * drag};
            const float sheet = (picture + 1.0f) / 8.0f;
            kept.push_back({moved[0], moved[1], moved[2], slowed[0], slowed[1], slowed[2], lifetime, now, size,
                            picture + 1.0f, width});
            drawn.push_back({moved[0], moved[1], moved[2], 0.0f, 0.1f, 0.01f, 0.01f, 1.0f, sheet - std::floor(sheet),
                             std::floor(sheet) / 8.0f, 0.125f, 0.125f, 0.33f * dt * slowed[0], 0.33f * dt * slowed[1],
                             0.33f * dt * slowed[2], 0.1f * width * fade, 6.0f * dt * slowed[0], 6.0f * dt * slowed[1],
                             6.0f * dt * slowed[2]});
        }
    }
    const EffectRun run(build, BloodDrop, codes, subgroup);
    CHECK(run.Loaded());
    if (!run.Loaded()) {
        return;
    }
    const FrameResult frame = run.Frame(list, 1, dt);
    CHECK_SEEN(frame.error.empty() && frame.instances == list.size(), frame.error);
    for (size_t i = 0; i < list.size() && i < frame.render.size(); ++i) {
        const CheckedInput drop(fmt::format("drop {}", i));
        CHECK_SEEN(Different(frame.pool[i], kept[i]).empty(), Different(frame.pool[i], kept[i]));
        CHECK_SEEN(Different(frame.render[i], drawn[i]).empty(), Different(frame.render[i], drawn[i]));
    }
}

/// A death as the game runs it: the emitter throws 300 drops per part, and each lives until its own end.
void CheckDeath(const std::string& build, const Codes& codes, u32 parts, float dt) {
    const CheckedInput input(fmt::format("a death that throws {} drops, {:.0f} Hz", 300 * parts, 1.0f / dt));
    constexpr float Lifetime = 1.2f;
    Record emitter(14);
    emitter[4] = emitter[13] = std::bit_cast<u32>(1.0f);
    emitter[6] = parts;
    emitter[8] = std::bit_cast<u32>(4.0f);
    emitter[9] = std::bit_cast<u32>(0.5f);
    emitter[11] = std::bit_cast<u32>(0.2f);
    emitter[12] = std::bit_cast<u32>(Lifetime);
    const Emitted emitted = RunEmitter(build, BloodEmitter, codes, emitter, {}, dt, 64);
    CHECK_SEEN(emitted.error.empty(), emitted.error);
    CHECK_SEEN(emitted.count == 300 * parts, fmt::format("{} drops", emitted.count));
    if (!emitted.error.empty() || emitted.particles.size() != 300 * parts) {
        return;
    }
    u32 wrong = 0;
    for (const Record& drop : emitted.particles) {
        const float life = std::bit_cast<float>(drop[BloodDrop.life_word]);
        const float lifetime = std::bit_cast<float>(drop[BloodDrop.lifetime_word]);
        wrong += drop[BloodDrop.alive_word] == 0 || !(life >= 0.0f && life < dt) ||
                 !(lifetime >= 0.799f * Lifetime && lifetime <= 1.201f * Lifetime);
    }
    CHECK_SEEN(wrong == 0, fmt::format("{} drops start wrong", wrong));

    const EffectRun run(build, BloodDrop, codes, 64);
    CHECK(run.Loaded());
    if (run.Loaded()) {
        const u32 frames = CheckAging(run, BloodDrop, emitted.particles, dt);
        CHECK_SEEN(float(frames) * dt >= Lifetime, fmt::format("the last drop goes after {} frames", frames));
    }
}

void Test() {
    std::vector<ShaderName> wanted = ShadersOf({std::begin(Lasting), std::end(Lasting)});
    wanted.push_back(BloodEmitter);
    ForEachBuild(wanted, [](const std::string& build, const Codes& codes) {
        for (const ParticleEffect* effect : Lasting) {
            CheckLives(build, *effect, codes);
        }
        CheckBloodFields(build, codes, 1.0f / 30.0f, 64);
        CheckBloodFields(build, codes, 1.0f / 60.0f, 32);
        CheckDeath(build, codes, 1, 1.0f / 60.0f);
        CheckDeath(build, codes, 3, 1.0f / 30.0f);
        for (const u32 spawned : {0u, 1u, 63u, 64u}) {
            CheckPoolLimit(build, DeathGore, codes, 64, spawned, 64);
        }
        const u32 room = BloodDrop.capacity - 64;
        for (const u32 spawned : {room - 1, room, room + 1, room + 64}) {
            CheckPoolLimit(build, BloodDrop, codes, 64, spawned, 32);
        }
    });
}

} // namespace Shaders

std::string DrawnUntilTheEnd(PlayScene play) {
    for (const Scene& scene : {Blood({4}, 60), ArtillerySmoke({4}, 110)}) {
        for (const Timing& timing : Timings) {
            const Outcome out = play(At(timing, scene));
            if (!out.missing.empty()) {
                return out.missing;
            }
        }
    }
    return {};
}

constexpr const char* WholeLife = "particles are drawn until their lifetime ends";

constexpr Proof Proofs[] = {
    {{"group-counts-never-reach-the-guest", WholeLife, "blood drops missing"}, DrawnUntilTheEnd},
    {{"write-at-the-arguments-missed", WholeLife, "blood drops missing"}, DrawnUntilTheEnd},
    {{"only-the-newest-copy-lands", WholeLife, "blood drops missing"}, DrawnUntilTheEnd},
    {{"arguments-forgotten-at-once", WholeLife, "blood drops missing"}, DrawnUntilTheEnd},
};

/// ALN-M6M8EG: a frame that recovers steps shows what all of them started, and ages it by the whole frame.
Scene Grouped(u32 rate, u32 steps, std::set<u32> deaths, BloodShape shape) {
    constexpr u32 Seconds = 3;
    Scene scene = Blood({}, Seconds * rate / steps, shape);
    scene.dt = float(MutantOn("effects-aged-by-one-step") ? 1 : steps) / float(rate);
    scene.records = [steps, deaths = std::move(deaths), shape](u32, u32 frame) {
        std::vector<CpuRecord> records;
        for (u32 step = frame * steps; step < (frame + 1) * steps; ++step) {
            if (step != frame * steps && MutantOn("emission-of-an-extra-step-lost")) {
                continue;
            }
            for (u32 i = 0; deaths.contains(step) && i < shape.spawned; ++i) {
                records.push_back({step * 64 + i, true});
            }
        }
        return records;
    };
    return scene;
}

constexpr BloodShape GroupedBlood{.spawned = 2, .drops = 10, .lifetime = 0.6f};

std::string GroupedEmissions(PlayScene) {
    for (const u32 rate : {60u, 30u}) {
        const std::set<u32> deaths = rate == 60 ? std::set<u32>{12, 13, 14, 15, 29, 47, 60} : std::set<u32>{12, 13, 14, 15, 29, 31};
        size_t born = 0;
        for (const u32 steps : {1u, 2u, 3u, 4u}) {
            const Scene scene = Grouped(rate, steps, deaths, GroupedBlood);
            const std::string when = std::to_string(steps) + " steps a frame at " + std::to_string(rate);
            std::map<std::pair<u32, u32>, u32> shown;
            for (const auto& frame : ConsoleFrames(scene)) {
                for (const Drawn& particle : frame) {
                    shown[{particle.id, particle.born}] += particle.effect == 2;
                }
            }
            if (steps == 1) {
                born = shown.size();
            }
            if (shown.empty() || shown.size() != born) {
                return std::to_string(shown.size()) + " particles instead of " + std::to_string(born) + ", " + when;
            }
            for (const auto& [particle, frames] : shown) {
                const float seconds = float(frames * steps) / float(rate);
                if (std::abs(seconds - GroupedBlood.lifetime) > float(steps) / float(rate) + 1e-3f) {
                    return "particles last " + std::to_string(seconds) + " s, " + when;
                }
            }
        }
    }
    return {};
}

std::string GroupedDrawn(PlayScene play) {
    std::string left;
    for (const u32 steps : {2u, 3u, 4u}) {
        for (const Timing& timing : Timings) {
            const Outcome out = play(At(timing, Grouped(60, steps, {12, 13}, {})));
            if (!out.missing.empty() || out.most_drawn == 0) {
                return out.missing.empty() ? "nothing is drawn" : out.missing;
            }
            if (left.empty()) {
                left = Describe(out);
            }
        }
    }
    return left;
}

constexpr const char* GroupedLife = "the effects of several steps in one frame are drawn for their whole lifetime";
constexpr Proof GroupedProofs[] = {
    {{"group-counts-never-reach-the-guest", GroupedLife, "blood drops missing"}, GroupedDrawn},
    {{"write-at-the-arguments-missed", GroupedLife, "blood drops missing"}, GroupedDrawn},
    {{"only-the-newest-copy-lands", GroupedLife, "blood drops missing"}, GroupedDrawn},
    {{"arguments-forgotten-at-once", GroupedLife, "blood drops missing"}, GroupedDrawn},
};

int SeveralStepsMain() {
    constexpr const char* Emissions = "every step's emission shows once and ends with its own lifetime";
    CheckProofs(GroupedProofs, {EffectMutants, EffectMutantCount});
    const std::string seen = CheckProperty(Emissions, [] { return GroupedEmissions(Production); });
    for (const CounterProof& proof : {CounterProof{"emission-of-an-extra-step-lost", Emissions, " particles instead of "},
                                      CounterProof{"effects-aged-by-one-step", Emissions, "particles last "}}) {
        CheckMutant(proof, seen, [&] {
            const ActiveMutant mutant{proof.mutant};
            return GroupedEmissions(Production);
        });
    }
    std::vector<Shaders::ShaderName> wanted = Shaders::ShadersOf({&Shaders::BloodDrop});
    wanted.push_back(Shaders::BloodEmitter);
    Shaders::ForEachBuild(wanted, [](const std::string& build, const Shaders::Codes& codes) {
        for (const float frame : {2.0f / 60.0f, 3.0f / 60.0f, 4.0f / 60.0f, 3.0f / 30.0f}) {
            Shaders::CheckBloodFields(build, codes, frame, 64);
            Shaders::CheckDeath(build, codes, 1, frame);
        }
    });
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string_view{argv[1]} == "--bugreports06") {
        return SeveralStepsMain();
    }
    TestBloodAndSmoke();
    TestStartingAgain();
    TestPoolFillLevels();
    TestLongSession();
    Shaders::Test();
    CheckProofs(Proofs, {EffectMutants, EffectMutantCount});
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
