// Scenes of the game's effects with the capacities, record sizes and group sizes their definitions have.
#pragma once

#include <array>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "effect_world.h"

namespace Effects {

/// How far the threads and the GPU run behind each other. The port presents at most three frames late.
struct Timing {
    const char* name;
    u32 latency;
    u32 delay;
    u32 submits;
    u32 lag;
    u32 seed;
};

inline constexpr std::array Timings = {
    Timing{"copies 3 submissions late", 3, 1, 1, 3, 1},
    Timing{"two submissions a frame", 1, 1, 2, 3, 2},
    Timing{"GPU 2 frames behind", 2, 2, 1, 4, 3},
    Timing{"two submissions a frame, copies 4 late", 4, 1, 2, 1, 4},
    Timing{"copies 4 submissions late", 4, 1, 1, 2, 5},
};

inline Scene At(const Timing& timing, Scene scene) {
    scene.latency = timing.latency;
    scene.delay = timing.delay;
    scene.submits = timing.submits;
    scene.lag = timing.lag;
    scene.seed = timing.seed;
    return scene;
}

using Frames = std::set<u32>;
using Life = std::pair<u32, u32>; // first frame, first frame without it

struct BloodShape {
    u32 spawned = 3;
    u32 drops = 40;
    float lifetime = 1.2f;
};

/// Each death spawns emitters that live one frame and throw the drops.
inline Scene Blood(Frames deaths, u32 frames, BloodShape shape = {}) {
    return Scene{
        .effects = {{.name = "blood spawner", .fed = Fed::Cpu, .capacity = 64, .threads = 1, .emits = {{1, 1, false}}},
                    {.name = "blood emitter",
                     .fed = Fed::Gpu,
                     .capacity = 1088,
                     .threads = 16,
                     .record_bytes = 56,
                     .one_frame = true,
                     .emits = {{2, shape.drops, true}}},
                    {.name = "blood drops",
                     .fed = Fed::Gpu,
                     .capacity = 40064,
                     .threads = 64,
                     .record_bytes = 48,
                     .render_bytes = 112,
                     .lifetime = shape.lifetime}},
        .records =
            [deaths = std::move(deaths), shape](u32, u32 frame) {
                std::vector<CpuRecord> records;
                for (u32 i = 0; deaths.contains(frame) && i < shape.spawned; ++i) {
                    records.push_back({frame * 64 + i, true});
                }
                return records;
            },
        .frames = frames,
    };
}

/// The spawner draws its own flash; the smoke lasts three seconds.
inline Scene ArtillerySmoke(Frames strikes, u32 frames) {
    return Scene{
        .effects = {{.name = "artillery strikes",
                     .fed = Fed::Cpu,
                     .capacity = 64,
                     .threads = 1,
                     .render_bytes = 32,
                     .emits = {{1, 12, false}, {2, 30, false}}},
                    {.name = "strike sparks",
                     .fed = Fed::Gpu,
                     .capacity = 4160,
                     .threads = 64,
                     .record_bytes = 64,
                     .render_bytes = 64,
                     .lifetime = 0.4f},
                    {.name = "explosion smoke",
                     .fed = Fed::Gpu,
                     .capacity = 17216,
                     .threads = 64,
                     .record_bytes = 60,
                     .render_bytes = 64,
                     .lifetime = 3.0f}},
        .records =
            [strikes = std::move(strikes)](u32, u32 frame) {
                return strikes.contains(frame) ? std::vector<CpuRecord>{{frame, true}} : std::vector<CpuRecord>{};
            },
        .frames = frames,
    };
}

inline std::vector<CpuRecord> LivingAt(const std::vector<Life>& lives, u32 frame) {
    std::vector<CpuRecord> records;
    for (u32 i = 0; i < lives.size(); ++i) {
        if (lives[i].first <= frame && frame < lives[i].second) {
            records.push_back({i + 1, lives[i].first == frame});
        }
    }
    return records;
}

/// Loot lies in the scene with a glow its spawner renews every frame; ammo tokens spin and leave a trail.
inline Scene Pickups(std::vector<Life> loot, std::vector<Life> tokens, u32 frames) {
    return Scene{
        .effects = {{.name = "loot spawner",
                     .fed = Fed::Tracked,
                     .capacity = 64,
                     .threads = 64,
                     .emits = {{1, 1, true}, {2, 1, true}}},
                    {.name = "loot glows",
                     .fed = Fed::Gpu,
                     .capacity = 512,
                     .threads = 16,
                     .record_bytes = 20,
                     .render_bytes = 32,
                     .one_frame = true,
                     .parent = 0},
                    {.name = "loot backgrounds",
                     .fed = Fed::Gpu,
                     .capacity = 512,
                     .threads = 64,
                     .record_bytes = 20,
                     .render_bytes = 64,
                     .one_frame = true,
                     .parent = 0},
                    {.name = "ammo token spawner",
                     .fed = Fed::Tracked,
                     .capacity = 64,
                     .threads = 64,
                     .emits = {{4, 1, false}, {5, 1, false}}},
                    {.name = "token spin emitter",
                     .fed = Fed::Gpu,
                     .capacity = 64,
                     .threads = 16,
                     .record_bytes = 60,
                     .parent = 3,
                     .emits = {{6, 3, true}}},
                    {.name = "token trail emitter",
                     .fed = Fed::Gpu,
                     .capacity = 64,
                     .threads = 16,
                     .record_bytes = 20,
                     .parent = 3,
                     .emits = {{7, 2, true}}},
                    {.name = "token spin lights",
                     .fed = Fed::Gpu,
                     .capacity = 6400,
                     .threads = 64,
                     .record_bytes = 36,
                     .render_bytes = 32,
                     .one_frame = true},
                    {.name = "token trail lights",
                     .fed = Fed::Gpu,
                     .capacity = 6016,
                     .threads = 64,
                     .record_bytes = 44,
                     .render_bytes = 32,
                     .lifetime = 0.5f}},
        .records = [loot = std::move(loot), tokens = std::move(tokens)](
                       u32 effect, u32 frame) { return LivingAt(effect == 0 ? loot : tokens, frame); },
        .frames = frames,
    };
}

constexpr u32 ShotFrames = 2; // the muzzle flash of a shot
constexpr float ShellLifetime = 0.8f;

/// Every shot shows a flash with its two side flashes and throws a shell; impacts throw sparks.
inline Scene Shots(std::vector<u32> fired, Frames impacts, u32 frames) {
    std::vector<Life> flashes;
    for (const u32 frame : fired) {
        flashes.emplace_back(frame, frame + ShotFrames);
    }
    return Scene{
        .effects = {{.name = "muzzle flashes",
                     .fed = Fed::Tracked,
                     .capacity = 1088,
                     .threads = 64,
                     .render_bytes = 64,
                     .emits = {{1, 2, true}, {2, 1, false}}},
                    {.name = "side flashes",
                     .fed = Fed::Gpu,
                     .capacity = 1088,
                     .threads = 64,
                     .record_bytes = 36,
                     .render_bytes = 64,
                     .one_frame = true,
                     .parent = 0},
                    {.name = "bullet shells",
                     .fed = Fed::Gpu,
                     .capacity = 2048,
                     .threads = 64,
                     .record_bytes = 64,
                     .render_bytes = 112,
                     .lifetime = ShellLifetime},
                    {.name = "impact spawner", .fed = Fed::Cpu, .capacity = 64, .threads = 1, .emits = {{4, 3, false}}},
                    {.name = "impact sparks",
                     .fed = Fed::Gpu,
                     .capacity = 64,
                     .threads = 64,
                     .record_bytes = 60,
                     .render_bytes = 64,
                     .lifetime = 0.3f}},
        .records =
            [flashes = std::move(flashes), impacts = std::move(impacts)](u32 effect, u32 frame) {
                if (effect == 0) {
                    return LivingAt(flashes, frame);
                }
                return impacts.contains(frame) ? std::vector<CpuRecord>{{frame, true}} : std::vector<CpuRecord>{};
            },
        .frames = frames,
    };
}

class Dice {
public:
    explicit Dice(u32 seed) : state{seed} {}

    u32 operator()(u32 below) {
        state = state * 1664525u + 1013904223u;
        return (state >> 16) % below;
    }

private:
    u32 state;
};

/// Pickups that appear and are collected one after the other or a few at a time.
inline std::vector<Life> Walk(u32 seed, u32 frames) {
    Dice dice{seed};
    std::vector<Life> lives;
    for (u32 at = 2; at + 40 < frames; at += 1 + dice(28)) {
        lives.emplace_back(at, at + 1 + dice(24));
    }
    return lives;
}

/// Bursts of one to five shots with pauses of up to 40 frames.
inline std::vector<u32> Bursts(u32 seed, u32 frames) {
    Dice dice{seed};
    std::vector<u32> fired;
    for (u32 at = 2; at + 60 < frames; at += 1 + dice(39)) {
        for (u32 left = 1 + dice(5); left > 0; --left) {
            fired.push_back(at);
            at += 1 + dice(2);
        }
    }
    return fired;
}

} // namespace Effects
