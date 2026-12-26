// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include "common/types.h"

namespace Shader {
struct Info;
struct Profile;
struct RuntimeInfo;
}

namespace Shader::IR {
struct Program;
}

namespace Shader::Optimization {

/// Particle spawn loops append to a GDS counter once per particle and write only while the
/// returned index is below a fixed budget, so a huge emitter count keeps a dispatch appending to
/// a spent budget for seconds. Once a lane's append returns an index at or above the budget, its
/// next append adds everything the lane has left and the loop ends: accepted particles and the
/// final counter value are those of the original loop. A loop whose random state is read later, or
/// that appends under a condition, ends early only when its lane alone still wants more than the
/// whole budget: its own particles are the same. One that appends under a condition also ends once
/// no draw can meet the condition or its random state repeats without an append, and where the index
/// alone decides the condition such a lane skips the iterations that decide like the current one;
/// where neither helps it gives up after as many iterations without an append as the budget. A loop
/// with several counters ends once each of them is spent or out of the lane's reach, and one whose
/// index an inner loop always sets to the same value ends instead of standing still. Returns how
/// many loops were bounded.
u32 BoundSpawnAppendLoops(IR::Program& program);

/// A 64-lane wave finishes an append on every lane before the next instruction. On narrower
/// subgroups a lane that reads the counter back could run before the rest of its group appended, so
/// the group meets at a barrier first. Returns how many barriers were placed.
u32 OrderWaveAppends(IR::Program& program, const RuntimeInfo& runtime_info, const Profile& profile);

/// The line a normal log carries for each shader translation that bounded a loop.
std::string SpawnLoopBoundNotice(u64 pgm_hash, u32 loops);

inline constexpr u32 SpawnLoopShaderRevision = 5;

/// Nonzero for shaders these passes may change (compute shaders that use GDS): SPIR-V they cached
/// before the passes must not be reused.
u32 SpawnLoopBoundRevision(const Info& info);

} // namespace Shader::Optimization
