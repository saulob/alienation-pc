// The wave64 lowering and the metadata of its result: the production ones, or copies of their sources with one change
// made at build time (wave64_ballot_mutants.cmake).
#pragma once

#include "common/types.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/passes/wave64_revision.h"
#include "video_core/renderer_vulkan/vk_wave64_meta.h"

struct Wave64Lowering {
    void (*lower)(Shader::IR::Program&, const Shader::RuntimeInfo&,
                  const Shader::Profile&) = Shader::Optimization::LowerWave64BallotPass;
    u32 (*revision)(const Shader::Info&) = Shader::Optimization::Wave64BinaryRevision;
};

struct Wave64Metadata {
    void (*write)(Serialization::Archive&, const Shader::Info&) = Vulkan::WriteWave64Meta;
    bool (*read)(Serialization::Archive&, Shader::Info&) = Vulkan::ReadWave64Meta;
};

struct LoweringMutant {
    const char* id;
    Wave64Lowering passes;
};
struct MetadataMutant {
    const char* id;
    Wave64Metadata passes;
};

extern const LoweringMutant LoweringMutants[];
extern const u32 LoweringMutantCount;
extern const MetadataMutant MetadataMutants[];
extern const u32 MetadataMutantCount;
