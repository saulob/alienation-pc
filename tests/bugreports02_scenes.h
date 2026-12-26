// The scenes of BugReports02: the marks over alarmed enemies, and fights in which several effects run at once.
#pragma once

#include <algorithm>
#include <set>
#include <utility>
#include <vector>

#include "effect_scenes.h"

namespace Effects {

constexpr float MarkLifetime = 0.33f * 1.26f; // the longest one the game's emitter gives
constexpr u32 MarksPerAlarm = 64;             // the fewest it throws

/// An enemy that sees a player adds its marks once, where it stands, and has no part in them afterwards.
inline Scene AlarmMarks(std::multiset<u32> alarms, u32 frames) {
    return Scene{
        .effects = {{.name = "alarm spawner", .fed = Fed::Cpu, .capacity = 64, .threads = 1, .emits = {{1, 1, false}}},
                    {.name = "alarm emitter",
                     .fed = Fed::Gpu,
                     .capacity = 64,
                     .threads = 16,
                     .record_bytes = 48,
                     .one_frame = true,
                     .emits = {{2, MarksPerAlarm, true}}},
                    {.name = "alarm marks",
                     .fed = Fed::Gpu,
                     .capacity = 10048,
                     .threads = 64,
                     .record_bytes = 56,
                     .render_bytes = 64,
                     .lifetime = MarkLifetime}},
        .records =
            [alarms = std::move(alarms)](u32, u32 frame) {
                std::vector<CpuRecord> records;
                for (u32 i = 0; i < alarms.count(frame); ++i) {
                    records.push_back({frame * 64 + i, true});
                }
                return records;
            },
        .frames = frames,
    };
}

/// The scenes at the same time as one set of effects, whose argument buffers share their pages.
inline Scene Together(std::vector<Scene> scenes) {
    Scene all{.effects = {}, .records = {}, .frames = 0, .dt = scenes.front().dt};
    std::vector<u32> first;
    for (Scene& scene : scenes) {
        const u32 offset = u32(all.effects.size());
        first.push_back(offset);
        all.frames = std::max(all.frames, scene.frames);
        for (Effect& effect : scene.effects) {
            if (effect.parent >= 0) {
                effect.parent += s32(offset);
            }
            for (Emission& emission : effect.emits) {
                emission.child += offset;
            }
            all.effects.push_back(std::move(effect));
        }
    }
    all.records = [scenes = std::move(scenes), first = std::move(first)](u32 effect, u32 frame) {
        const size_t index = size_t(std::ranges::upper_bound(first, effect) - first.begin()) - 1;
        return scenes[index].records(effect - first[index], frame);
    };
    return all;
}

/// The frames a walk starts something at, only every `step`th one.
inline std::vector<u32> StartsOf(u32 seed, u32 frames, u32 step = 1) {
    std::vector<u32> starts;
    const std::vector<Life> lives = Walk(seed, frames);
    for (size_t i = 0; i < lives.size(); i += step) {
        starts.push_back(lives[i].first);
    }
    return starts;
}

inline Scene ArtilleryFight(u32 seed, u32 frames) {
    const std::vector<u32> alarms = StartsOf(seed, frames - 100);
    const std::vector<u32> deaths = StartsOf(seed + 30, frames - 100, 2);
    const std::vector<u32> strikes = StartsOf(seed + 60, frames - 100, 3);
    return Together({AlarmMarks({alarms.begin(), alarms.end()}, frames),
                     Blood({deaths.begin(), deaths.end()}, frames, {.spawned = 2, .drops = 12}),
                     ArtillerySmoke({strikes.begin(), strikes.end()}, frames)});
}

/// Items and ammo are collected while the players shoot and more enemies are alarmed.
inline Scene CollectingInAFight(u32 seed, u32 frames) {
    const std::vector<u32> alarms = StartsOf(seed + 40, frames - 40);
    return Together({Pickups(Walk(seed, frames - 40), Walk(seed + 20, frames - 40), frames),
                     Shots(Bursts(seed, frames - 20), {}, frames),
                     AlarmMarks({alarms.begin(), alarms.end()}, frames)});
}

constexpr u32 LastFrameBefore = 50;

/// Everything the scene shows ends at once, as at a checkpoint, a restart or the end of a mission, and `gap` frames later
/// the next one starts.
inline Scene StartingOver(u32 gap) {
    const u32 again = LastFrameBefore + gap;
    const u32 frames = again + 140;
    return Together({Pickups({{4, LastFrameBefore}, {10, LastFrameBefore}, {again, again + 30}, {again + 2, again + 9}},
                             {{8, LastFrameBefore}, {again + 1, again + 20}}, frames),
                     AlarmMarks({20, LastFrameBefore - 1, again, again + 3}, frames),
                     Blood({LastFrameBefore - 2, again + 1}, frames, {.spawned = 2, .drops = 12}),
                     ArtillerySmoke({40, again}, frames)});
}

} // namespace Effects
