# Counter-proofs of the lost devices of version 0.3.0 (mutants.cmake), written to the build folder.
#   cmake -DKIND=spawn|copy|trace|wait -DSOURCE_DIR=... -DOUTPUT=... -P bugreports01_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

if(KIND STREQUAL "spawn")
    read_source(gpu/shadps4/shader_recompiler/ir/passes/spawn_loop_bound.cpp SOURCE)
    set(NAMESPACE "Shader::Optimization")
    set(JOIN "::")
    set(ENTRY "{Shader::Optimization::@NAME@::BoundSpawnAppendLoops, Shader::Optimization::@NAME@::OrderWaveAppends, \
Shader::Optimization::@NAME@::SpawnLoopBoundRevision}")
    set(HEAD "#include \"issue26_check.h\"\n#include \"spawn_passes.h\"\n")
    set(DECLARATION "SpawnMutant SpawnMutants")
    set(COUNTER "SpawnMutantCount")

    mutant(as-issue-26-left-it
        "        } else if (auto w = MatchWide(program, *loop, *range, body)) {"
        "        } else if (auto w = ::MutationReached() ? std::optional<WideLoop>{} : MatchWide(program, *loop, *range, body)) {"
        "        if (!c.state) {\n            FindIndexCauses(c);"
        "        if (!c.state && !::MutationReached()) {\n            FindIndexCauses(c);"
        "misses, ir.Imm32(c.budget), false);"
        "misses, ir.Imm32(::MutationReached() ? 0xFFFFFFFFu : 0u), false);"
        "                    if (!Leaves(inst, loop)) {"
        "                    if (!Leaves(inst, loop) && !::MutationReached()) {")
    mutant(spent-pool-forgotten
        "closed = ir.LogicalOr(IR::U1{IR::Value{before}}, past);"
        "closed = (::MutationReached(), past);")
    mutant(one-spent-pool-ends-the-lane
        "all_closed = ir.LogicalAnd(all_closed, closed);"
        "all_closed = (::MutationReached(), ir.LogicalOr(all_closed, closed));")
    mutant(one-pool-counts-for-both
        "            c.budget += pool.budget;"
        "            c.budget = (::MutationReached(), pool.budget);")
    mutant(repeating-draws-not-noticed
        "all_closed = ir.LogicalOr(all_closed, StateRepeats(ir, c, took_slot, next));"
        "static_cast<void>(StateRepeats(ir, c, took_slot, next));\n            ::MutationReached();")
    mutant(rejected-append-counts-as-progress
        "took_slot = ir.LogicalOr(took_slot, ir.LogicalAnd(appended, ir.LogicalNot(past)));"
        "took_slot = (::MutationReached(), ir.LogicalOr(took_slot, appended));")
    mutant(impossible-pool-keeps-the-lane
        "closed = ir.LogicalOr(closed, ir.LogicalNot(CanHold(ir, requirement)));"
        "static_cast<void>(CanHold(ir, requirement));\n                ::MutationReached();")
    mutant(any-value-may-leave-two-pools
        "        !OnlyDrawsLeave(range, loop)) {"
        "        (!OnlyDrawsLeave(range, loop) && !::MutationReached())) {")
    mutant(index-decided-loop-left-alone
        "        if (!c.state) {\n            FindIndexCauses(c);"
        "        if (!c.state && !::MutationReached()) {\n            FindIndexCauses(c);")
    mutant(unread-value-stops-the-skip
        "if (!cause.reached.IsEmpty()) {"
        "if (!cause.reached.IsEmpty() && !::MutationReached()) {")
    mutant(far-end-not-looked-at
        "        alike = ir.LogicalAnd(alike, same);"
        "        ::MutationReached();")
    mutant(skips-one-too-many
        "ir.IAdd(far, ir.Imm32(1u))"
        "ir.IAdd(far, ir.Imm32(::MutationReached() ? 2u : 1u))")
    mutant(formula-change-not-looked-at
        "for (size_t k = 0; k < switches.size(); ++k) {"
        "for (size_t k = 0; k < switches.size() && !::MutationReached(); ++k) {")
    mutant(no-number-not-noticed
        "ir.LogicalXor(ir.FPIsNan(IR::F32{here(side)}), ir.FPIsNan(IR::F32{there(side)}));"
        "(static_cast<void>(side), ir.Imm1(!::MutationReached()));")
    mutant(both-signs-alike
        "ir.IGreaterThanEqual(IR::U32{ir.BitwiseXor(index, far)}, ir.Imm32(0u), true)"
        "ir.Imm1(::MutationReached())")
    mutant(search-without-an-end
        "misses, ir.Imm32(c.budget), false);"
        "misses, ir.Imm32(::MutationReached() ? 0xFFFFFFFFu : 0u), false);")
    mutant(misses-kept-after-an-append
        "ir.Select(appended, ir.Imm32(0u), missed)"
        "ir.Select(appended, ::MutationReached() ? missed : ir.Imm32(0u), missed)")
    mutant(ordinary-lane-skips
        "const IR::U1 skips = WantsMoreThanThePool(ir, c, alike, rest);"
        "const IR::U1 skips = (::MutationReached(), alike);")
    mutant(standing-index-not-noticed
        "w.may_stand_still = has_append && MayStandStill(program, loop, range);"
        "w.may_stand_still = has_append && MayStandStill(program, loop, range) && !::MutationReached();")
    mutant(inner-loop-left-alone
        "wide |= w.pools.size() > 1 || HandsIndexOn(range, loop);"
        "wide |= w.pools.size() > 1 || (HandsIndexOn(range, loop) && !::MutationReached());")
    mutant(dead-edge-counts-as-an-exit
        "(use.user->GetOpcode() != IR::Opcode::Phi || !loop.never_exits ||"
        "(use.user->GetOpcode() != IR::Opcode::Phi || !loop.never_exits || ::MutationReached() ||")
    mutant(inner-loop-ends-one-too-far
        "resumed = ir.Select(ends, bound, IR::U32{resumed});"
        "resumed = ir.Select(ends, ir.IAdd(bound, ir.Imm32(::MutationReached() ? 1u : 0u)), IR::U32{resumed});")
    mutant(any-standing-index-ends
        "w.may_stand_still = has_append && MayStandStill(program, loop, range);"
        "w.may_stand_still = has_append && (MayStandStill(program, loop, range) || ::MutationReached());")
    mutant(changing-inner-loop-is-stuck
        "IsFixed(steps->bound, loop) &&"
        "(IsFixed(steps->bound, loop) || ::MutationReached()) &&")
    mutant(dead-edge-refuses-the-loop
        "                    if (!Leaves(inst, loop)) {"
        "                    if (!Leaves(inst, loop) && !::MutationReached()) {")
    mutant(slot-read-later-ignored
        "                    if (!Leaves(inst, loop)) {"
        "                    if (!Leaves(inst, loop) || ::MutationReached()) {")
    mutant(earlier-binaries-accepted
        "uses_gds ? SpawnLoopShaderRevision : 0u;"
        "uses_gds ? SpawnLoopShaderRevision - (::MutationReached() ? 1u : 0u) : 0u;")
elseif(KIND STREQUAL "copy")
    read_source(gpu/shadps4/video_core/buffer_cache/range_set.h SOURCE)
    change("${SOURCE}" 1 "#pragma once\n" "" "range_set.h" SOURCE)
    set(NAMESPACE "VideoCore")
    set(JOIN "_")
    set(ENTRY "BugReports01::PoolAfterCopies<VideoCore_@NAME@::RangeSet>")
    set(HEAD "#include \"bugreports01_memory.h\"\n#include \"issue26_check.h\"\n")
    set(DECLARATION "CopyVariant CopyMutants")
    set(COUNTER "CopyMutantCount")

    # What boost::icl made of libc++ 22 in version 0.3.0 on Windows: one of the ranges a query meets.
    mutant(one-range-of-several-copied
        "            func(std::max(it->first, base_addr), std::min(it->second, end_address));"
        "            if (std::next(it) != m_ranges.end() && std::next(it)->first < end_address && ::MutationReached()) {\n\
                continue;\n            }\n\
            func(std::max(it->first, base_addr), std::min(it->second, end_address));")
elseif(KIND STREQUAL "trace")
    read_source(gpu/shim/common/gpu_trace.h HEADER)
    read_source(gpu/shim/common/gpu_trace.cpp BODY)
    change("${HEADER}" 1 "#pragma once\n" "" "gpu_trace.h" HEADER)
    change("${BODY}" 1 "#include \"common/gpu_trace.h\"\n" "" "gpu_trace.cpp" BODY)
    set(SOURCE "${HEADER}\n${BODY}")
    set(NAMESPACE "Common::GpuTrace")
    set(JOIN "_")
    set(NAMESPACES 2)
    set(ENTRY "BugReports01Trace_@NAME@::Replay")
    set(AFTER_COPY "namespace BugReports01Trace_@NAME@ {\nusing namespace Common::GpuTrace_@NAME@;\n\
#include \"bugreports01_replay.inc\"\n} // namespace BugReports01Trace_@NAME@\n\n")
    set(HEAD "#include \"bugreports01_trace.h\"\n#include \"issue26_check.h\"\n")
    set(DECLARATION "ReplayVariant ReplayMutants")
    set(COUNTER "ReplayMutantCount")

    mutant(ticks-between-only-counted
        "        } else if (i < UnfinishedNamed) {"
        "        } else if (i < UnfinishedNamed && !::MutationReached()) {")
    mutant(unnamed-ticks-not-told
        "found > UnfinishedNamed + 1 ? found - UnfinishedNamed - 1 : 0;"
        "found > UnfinishedNamed + 1 && !::MutationReached() ? found - UnfinishedNamed - 1 : 0;")
elseif(KIND STREQUAL "wait")
    read_source(gpu/shadps4/video_core/renderer_vulkan/vk_semaphore.h SOURCE)
    string(FIND "${SOURCE}" "/// Ticks are handed out" from)
    string(FIND "${SOURCE}" "class Semaphore {" to)
    if(from EQUAL -1 OR to LESS from)
        message(FATAL_ERROR "vk_semaphore.h: the tick waits are not where they were")
    endif()
    math(EXPR length "${to} - ${from}")
    string(SUBSTRING "${SOURCE}" ${from} ${length} SOURCE)
    set(SOURCE "namespace Vulkan {\n${SOURCE}} // namespace Vulkan\n")
    set(NAMESPACE "Vulkan")
    set(JOIN "_")
    set(ENTRY "BugReports01Wait_@NAME@::LoseDeviceWhileWaiting")
    set(AFTER_COPY "namespace BugReports01Wait_@NAME@ {\nusing namespace Vulkan_@NAME@;\n\
#include \"bugreports01_wait.inc\"\n} // namespace BugReports01Wait_@NAME@\n\n")
    set(HEAD "#include \"bugreports01_trace.h\"\n#include \"common/device_lost.h\"\n#include \"common/gpu_trace.h\"\n\
#include \"issue26_check.h\"\n")
    set(DECLARATION "WaitVariant WaitMutants")
    set(COUNTER "WaitMutantCount")

    mutant(progress-of-the-wait-not-seen
        "        if (slice == Timeout) {"
        "        if (slice == Timeout && !::MutationReached()) {")
else()
    message(FATAL_ERROR "KIND must be spawn, copy, trace or wait")
endif()

file(WRITE "${OUTPUT}" "// Written by tests/bugreports01_mutants.cmake.\n${HEAD}\n${COPIES}\
extern const ${DECLARATION}[] = {\n${TABLE}};\nextern const u32 ${COUNTER} = ${COUNT};\n")
