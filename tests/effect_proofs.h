// Properties of the effect scenes, each checked on the production classes and then on copies of them with one change
// (particle_effects_mutants.cmake).
#pragma once

#include <array>
#include <map>
#include <span>
#include <string>
#include <string_view>

#include "effect_scenes.h"
#include "issue26_check.h"

namespace Effects {

struct Variant {
    const char* id;
    PlayScene play;
};

struct Proof : CounterProof {
    std::string (*check)(PlayScene);
};

inline void CheckProofs(std::span<const Proof> proofs, std::span<const Variant> mutants) {
    std::map<std::string_view, std::string> baselines;
    for (const Proof& proof : proofs) {
        if (!baselines.contains(proof.property)) {
            baselines[proof.property] = CheckProperty(proof.property, [&] { return proof.check(Production); });
        }
    }
    CHECK(mutants.size() == proofs.size());
    for (const Proof& proof : proofs) {
        const auto mutant = std::ranges::find(mutants, std::string_view{proof.mutant}, &Variant::id);
        CHECK_SEEN(mutant != mutants.end(), proof.mutant);
        if (mutant != mutants.end()) {
            CheckMutant(proof, baselines[proof.property], [&] { return proof.check(mutant->play); });
        }
    }
}

inline std::string Describe(const Outcome& out) {
    std::string text = out.missing;
    if (!out.extra.empty()) {
        text += (text.empty() ? "" : "; ") + out.extra;
    }
    if (out.left_behind != 0) {
        text += (text.empty() ? "" : "; ") + std::to_string(out.left_behind) + " effect(s) left behind";
    }
    return text;
}

/// The scene at every timing draws what the console draws and keeps no buffers longer.
inline void CheckLikeConsole(const std::string& name, const Scene& scene) {
    for (const Timing& timing : Timings) {
        const CheckedInput input(name + ", " + timing.name);
        const Outcome out = Production(At(timing, scene));
        CHECK_SEEN(out.most_drawn != 0, "the scene draws nothing");
        CHECK_SEEN(Describe(out).empty(), Describe(out));
    }
}

/// The console's frames against the rule alone: a particle shows from the frame after its birth, in every frame, until its
/// age would exceed its lifetime.
inline void CheckLivesOnConsole(const std::string& name, const Scene& scene) {
    const CheckedInput input(name);
    std::map<std::array<u32, 3>, std::vector<u32>> shown;
    const auto frames = ConsoleFrames(scene);
    for (u32 frame = 0; frame < frames.size(); ++frame) {
        for (const Drawn& particle : frames[frame]) {
            if (scene.effects[particle.effect].lifetime > 0.0f) {
                shown[{particle.effect, particle.id, particle.born}].push_back(frame);
            }
        }
    }
    CHECK(!shown.empty());
    u32 wrong = 0;
    for (const auto& [particle, in] : shown) {
        const u32 first = particle[2] + 1 + scene.delay;
        u32 lasts = 0;
        for (float age = scene.dt; age <= scene.effects[particle[0]].lifetime && first + lasts < scene.frames;
             age += scene.dt) {
            ++lasts;
        }
        wrong += in.size() != lasts || in.front() != first || in.back() != first + lasts - 1;
    }
    CHECK_SEEN(wrong == 0, std::to_string(wrong) + " of " + std::to_string(shown.size()) + " particles");
}

inline Scene AtRate(u32 rate, Scene scene) {
    scene.dt = 1.0f / float(rate);
    return scene;
}

constexpr u32 SessionRate = 30;
constexpr u32 SessionCycle = 600; // frames after which the session repeats itself

inline std::vector<u32> SessionCheckpoints() {
    std::vector<u32> frames;
    for (const u32 minutes : {5u, 15u, 30u, 60u, 120u}) {
        frames.push_back(minutes * 60 * SessionRate - 1);
    }
    return frames;
}

/// Two hours of the same activity: at every checkpoint, always the idle end of a cycle, nothing may be left of it and the
/// memory in use may not have grown.
inline Outcome CheckLongSession(const std::string& name, Scene scene, std::vector<u32> checkpoints = SessionCheckpoints()) {
    scene.dt = 1.0f / SessionRate;
    scene.frames = 120 * 60 * SessionRate;
    scene.first_position = (u64{1} << 32) - 100'000;
    scene.checkpoints = std::move(checkpoints);
    const Outcome out = Production(scene);
    const CheckedInput input(name + ", two hours");
    CHECK(out.particles_drawn > scene.frames / SessionCycle);
    CHECK_SEEN(Describe(out).empty(), Describe(out));
    CHECK(out.checkpoints.size() == scene.checkpoints.size());
    for (const Checkpoint& at : out.checkpoints) {
        const CheckedInput time(std::to_string(scene.checkpoints[&at - out.checkpoints.data()] / (60 * SessionRate) + 1) +
                                " minutes");
        CHECK_SEEN(at.console_kept == 0, std::to_string(at.console_kept) + " effects on the console");
        CHECK_SEEN(at.effects_kept == 0, std::to_string(at.effects_kept) + " effects still hold buffers");
        CHECK_SEEN(at.memory_bytes == out.checkpoints.front().memory_bytes,
                   std::to_string(at.memory_bytes) + " bytes instead of " +
                       std::to_string(out.checkpoints.front().memory_bytes));
    }
    return out;
}

} // namespace Effects

extern const Effects::Variant EffectMutants[];
extern const u32 EffectMutantCount;
