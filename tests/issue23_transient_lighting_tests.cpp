// Issue #23: flashes, shells and sparks of a shot end when the game ends them. A later shot does not bring the light of an
// earlier one back.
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

constexpr u32 MuzzleFlashes = 0;
constexpr u32 SideFlashes = 1;

/// The flash shows while its record lasts, the side flashes only in its second frame.
void TestFramesOfAShot() {
    const std::vector<u32> fired = {4, 10, 13, 40};
    const Scene scene = Shots(fired, {6, 41}, 90);
    CheckLivesOnConsole("shells and sparks", scene);
    std::set<u32> flash;
    std::set<u32> side;
    const auto frames = ConsoleFrames(scene);
    for (u32 frame = 0; frame < frames.size(); ++frame) {
        for (const Drawn& particle : frames[frame]) {
            if (particle.effect == MuzzleFlashes) {
                flash.insert(frame - scene.delay);
            } else if (particle.effect == SideFlashes) {
                side.insert(frame - scene.delay);
            }
        }
    }
    CHECK(flash == (std::set<u32>{4, 5, 10, 11, 13, 14, 40, 41}));
    CHECK(side == (std::set<u32>{5, 11, 14, 41}));
}

std::vector<u32> Automatic(u32 first, u32 shots, u32 apart) {
    std::vector<u32> fired;
    for (u32 i = 0; i < shots; ++i) {
        fired.push_back(first + i * apart);
    }
    return fired;
}

void TestShooting() {
    CheckLikeConsole("one shot", Shots({4}, {}, 60));
    CheckLikeConsole("one shot that hits", Shots({4}, {5}, 60));
    CheckLikeConsole("an impact alone", Shots({}, {4}, 40));
    CheckLikeConsole("two shots, one after the other", Shots({4, 6}, {5, 7}, 60));
    CheckLikeConsole("two shots at once", Shots({4, 4}, {5}, 60));
    CheckLikeConsole("a burst of three", Shots({4, 7, 10}, {5, 8, 11}, 70));
    for (const u32 apart : {1u, 2u, 3u, 5u}) {
        const Scene automatic = Shots(Automatic(4, 40, apart), {6, 9, 30, 31, 32}, 90 + 40 * apart);
        CheckLikeConsole("automatic fire, a shot every " + std::to_string(apart) + " frames", automatic);
        CheckLikeConsole("automatic fire at 60 Hz, a shot every " + std::to_string(apart) + " frames",
                         AtRate(60, automatic));
    }
    for (u32 gap = 1; gap <= 30; ++gap) {
        CheckLikeConsole("a shot " + std::to_string(gap) + " frames after the last one",
                         Shots({2, 2 + gap}, {3, 3 + gap}, gap + 50));
    }
    for (u32 seed = 1; seed <= 6; ++seed) {
        const std::vector<u32> fired = Bursts(seed, 240);
        CheckLikeConsole("bursts " + std::to_string(seed), Shots(fired, Frames(fired.begin(), fired.end()), 240));
    }
}

/// More shells than their pool holds: the ones that find no slot are lost on the console too, and none stay behind.
void TestFullPool() {
    for (const u32 capacity : {64u, 128u}) {
        Scene scene = Shots(Automatic(4, 60, 1), {10}, 110);
        scene.effects[0].emits[1].count = 6;
        scene.effects[2].capacity = capacity;
        CheckLikeConsole("60 shots into " + std::to_string(capacity) + " slots", scene);
    }
}

void TestLongSession() {
    Scene scene = Shots({}, {}, 0);
    scene.records = [](u32 effect, u32 frame) {
        const u32 at = frame % SessionCycle;
        std::vector<CpuRecord> records;
        if (effect == 0) {
            records = LivingAt({{5, 7}, {8, 10}, {11, 13}, {30, 32}, {43, 45}}, at);
            for (CpuRecord& record : records) {
                record.id += frame / SessionCycle % 1024 * 8;
            }
        } else if (at == 6 || at == 12 || at == 44) {
            records = {{frame % (1u << 20), true}};
        }
        return records;
    };
    CheckLongSession("shooting", At(Timings[0], scene));
    CheckLongSession("shooting, two submissions a frame", At(Timings[3], scene));
}

namespace Shaders {

using namespace EffectShaders;

/// Words of a side flash: colour 0-2, stretch 3-5, size 6, its shot 7. It shows at the shot's position while the slot still
/// holds that shot.
void CheckSideFlashes(const std::string& build, const Codes& codes, u32 subgroup) {
    const CheckedInput input(fmt::format("side flashes, {}-lane subgroups", subgroup));
    std::map<u32, Record> shots;
    for (u32 i = 0; i < 3; ++i) {
        Record shot = Words({float(i), 2.0f, 3.0f}, {});
        shot.resize(14);
        shot.push_back(ParentBase + (i == 2 ? 50 : i));
        shots[ParentBase + i] = shot;
    }
    Records list;
    for (u32 i = 0; i < 4; ++i) {
        list.push_back(Words({0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f}, {ParentBase + i, 1}));
    }
    const EffectRun run(build, SideMuzzleFlash, codes, subgroup);
    CHECK(run.Loaded());
    if (!run.Loaded()) {
        return;
    }
    const FrameResult frame = run.Frame(list, 1, 1.0f / 30.0f, {}, shots);
    CHECK_SEEN(frame.error.empty() && frame.past_the_end == 0, frame.error);
    CHECK_SEEN(frame.instances == 2, fmt::format("{} drawn", frame.instances));
    CHECK_SEEN(frame.groups == 0, fmt::format("{} groups go on without their shot", frame.groups));
    for (u32 i = 0; i < frame.render.size(); ++i) {
        const Record& flash = frame.render[i];
        const std::vector<float> expected = {float(i), 2.0f, 3.0f, 0.0f, 4.0f, 5.0f, 6.0f, 0.7f};
        CHECK_SEEN(Different(flash, expected).empty(), Different(flash, expected));
        const float light = flash.size() > 8 ? std::bit_cast<float>(flash[8]) / 0.125f : 0.0f;
        CHECK_SEEN(light >= 0.349f && light <= 0.751f, fmt::format("brightness {}", light));
    }
}

void Test() {
    const std::vector<const ParticleEffect*> lasting = {&BulletShell, &BloomGlow, &BloomStreak, &FlareGlow, &BulletTrail};
    std::vector<ShaderName> wanted = ShadersOf(lasting);
    wanted.push_back(SideMuzzleFlash.update);
    wanted.push_back(SideMuzzleFlash.list_end);
    ForEachBuild(wanted, [&](const std::string& build, const Codes& codes) {
        for (const ParticleEffect* effect : lasting) {
            CheckLives(build, *effect, codes);
        }
        CheckSideFlashes(build, codes, 64);
        CheckSideFlashes(build, codes, 32);
        for (const u32 spawned : {FlareGlow.capacity - 64, FlareGlow.capacity - 63, FlareGlow.capacity}) {
            CheckPoolLimit(build, FlareGlow, codes, 64, spawned, 64);
        }
    });
}

} // namespace Shaders

template <typename Look>
std::string OverRepeatedShots(PlayScene play, Look&& look) {
    for (u32 gap = 1; gap <= 30; ++gap) {
        const Scene scene = Shots({2, 2 + gap}, {}, gap + 47);
        for (const u32 timing : {0u, 1u, 3u}) {
            const std::string seen = look(play(At(Timings[timing], scene)));
            if (!seen.empty()) {
                return seen;
            }
        }
    }
    return {};
}

std::string FinishedShotsStayGone(PlayScene play) {
    return OverRepeatedShots(play, [](const Outcome& out) { return out.extra; });
}

std::string PoolsAreReleased(PlayScene play) {
    return OverRepeatedShots(play, [](const Outcome& out) {
        return out.left_behind > 0 ? std::to_string(out.left_behind) + " effects of finished shots still hold buffers"
                                   : std::string{};
    });
}

constexpr Proof Proofs[] = {
    {{"last-arguments-of-a-batch-lost", "a finished shot is not drawn again", "bullet shells the console does not draw"},
     FinishedShotsStayGone},
    {{"wider-write-not-seen", "every pool is released after the last shot", "still hold buffers"}, PoolsAreReleased},
};

} // namespace

int main() {
    TestFramesOfAShot();
    TestShooting();
    TestFullPool();
    TestLongSession();
    Shaders::Test();
    CheckProofs(Proofs, {EffectMutants, EffectMutantCount});
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
