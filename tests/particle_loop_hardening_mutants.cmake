# Counter-proofs of the spawn loops of cs 0x898d5278, 0xc6ca9ba2 and 0x5a5761c1 (mutants.cmake), written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT=... -P particle_loop_hardening_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

read_source(gpu/shadps4/shader_recompiler/ir/passes/spawn_loop_bound.cpp SOURCE)
set(NAMESPACE "Shader::Optimization")
set(JOIN "::")
set(ENTRY "{Shader::Optimization::@NAME@::BoundSpawnAppendLoops, Shader::Optimization::@NAME@::OrderWaveAppends, \
Shader::Optimization::@NAME@::SpawnLoopBoundRevision}")

mutant(as-revision-6-left-it
    "range->GetOpcode() != IR::Opcode::ULessThan32)) {"
    "(range->GetOpcode() != IR::Opcode::ULessThan32 || ::MutationReached()))) {"
    "                    if (IsSameAtTheEnd(inst, loop)) {"
    "                    if (IsSameAtTheEnd(inst, loop) && !::MutationReached()) {")
mutant(unsigned-range-refused
    "range->GetOpcode() != IR::Opcode::ULessThan32)) {"
    "(range->GetOpcode() != IR::Opcode::ULessThan32 || ::MutationReached()))) {")
mutant(unchanging-value-refuses-the-loop
    "                    if (IsSameAtTheEnd(inst, loop)) {"
    "                    if (IsSameAtTheEnd(inst, loop) && !::MutationReached()) {")
mutant(memory-read-counts-as-unchanging
    "return IsArithmetic(source.GetOpcode()) ? Visit::Follow : Visit::Refuse;"
    "return IsArithmetic(source.GetOpcode()) ||\n\
                       (source.GetOpcode() == IR::Opcode::LoadBufferU32 && ::MutationReached())\n\
                   ? Visit::Follow : Visit::Refuse;")
mutant(running-total-counts-as-unchanging
    "return IsArithmetic(source.GetOpcode()) ? Visit::Follow : Visit::Refuse;"
    "return IsArithmetic(source.GetOpcode()) ? Visit::Follow\n\
               : source.GetOpcode() == IR::Opcode::Phi && ::MutationReached() ? Visit::Stop : Visit::Refuse;")
mutant(second-end-not-looked-at
    "return loop.never_exits && VisitSources(&inst, loop,"
    "return (loop.never_exits || ::MutationReached()) && VisitSources(&inst, loop,")
mutant(rest-compared-with-a-sign
    "ir.IGreaterThan(rest, ir.Imm32(c.budget), false)"
    "ir.IGreaterThan(rest, ir.Imm32(c.budget), ::MutationReached())")
mutant(half-full-pool-counts-as-spent
    "IR::U32{IR::Value{c.appends.back()}}, ir.Imm32(c.budget), false);"
    "IR::U32{IR::Value{c.appends.back()}}, ir.Imm32(c.budget / (::MutationReached() ? 2 : 1)), false);")
mutant(counter-left-behind
    "        append->SetArg(2, IR::Value{step});"
    "        static_cast<void>(append);\n        ::MutationReached();")
mutant(index-left-behind
    "    c.increment->SetArg(1, IR::Value{step});"
    "    ::MutationReached();")
mutant(rest-read-before-the-step
    "c.last = increment_position > append_positions.back() ? c.increment : c.appends.back();"
    "c.last = increment_position > append_positions.back() && !::MutationReached() ? c.increment : c.appends.back();")
mutant(earlier-binaries-accepted
    "uses_gds ? SpawnLoopShaderRevision : 0u;"
    "uses_gds ? SpawnLoopShaderRevision - (::MutationReached() ? 1u : 0u) : 0u;")

file(WRITE "${OUTPUT}" "// Written by tests/particle_loop_hardening_mutants.cmake.\n\
#include \"issue26_check.h\"\n#include \"spawn_passes.h\"\n\n${COPIES}\
extern const SpawnMutant SpawnMutants[] = {\n${TABLE}};\nextern const u32 SpawnMutantCount = ${COUNT};\n")
