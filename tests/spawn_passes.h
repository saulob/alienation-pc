// The passes a test translation runs: the production ones, or a copy of their source with one change made at build time
// (issue26_mutants.cmake).
#pragma once

#include "common/types.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/passes/spawn_loop_bound.h"

struct SpawnPasses {
    u32 (*bound)(Shader::IR::Program&) = Shader::Optimization::BoundSpawnAppendLoops;
    u32 (*order)(Shader::IR::Program&, const Shader::RuntimeInfo&,
                 const Shader::Profile&) = Shader::Optimization::OrderWaveAppends;
    u32 (*revision)(const Shader::Info&) = Shader::Optimization::SpawnLoopBoundRevision;
    void (*wave64)(Shader::IR::Program&, const Shader::RuntimeInfo&,
                   const Shader::Profile&) = Shader::Optimization::LowerWave64BallotPass; ///< none keeps the ballots
};

struct SpawnMutant {
    const char* id;
    SpawnPasses passes;
};

extern const SpawnMutant SpawnMutants[];
extern const u32 SpawnMutantCount;
