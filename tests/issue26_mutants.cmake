# Counter-proofs of issue #26: copies of a source under test, each in a namespace of its own with one change, written to
# the build folder. The source itself is only read, and a change whose text no longer occurs exactly once stops the build.
# MutationReached (issue26_check.h) counts, in the changed text, how often the change ran.
#   cmake -DKIND=spawn|trace|dma -DSOURCE_DIR=... -DOUTPUT=... -P issue26_mutants.cmake
cmake_minimum_required(VERSION 3.20)

function(count_of text needle result)
    string(LENGTH "${needle}" size)
    set(count 0)
    string(FIND "${text}" "${needle}" at)
    while(NOT at EQUAL -1)
        math(EXPR count "${count} + 1")
        math(EXPR at "${at} + ${size}")
        string(SUBSTRING "${text}" ${at} -1 text)
        string(FIND "${text}" "${needle}" at)
    endwhile()
    set(${result} ${count} PARENT_SCOPE)
endfunction()

function(change text expected old new what result)
    count_of("${text}" "${old}" count)
    if(NOT count EQUAL expected)
        message(FATAL_ERROR "${what}: the text to change occurs ${count} time(s), not ${expected}:\n${old}")
    endif()
    string(REPLACE "${old}" "${new}" text "${text}")
    set(${result} "${text}" PARENT_SCOPE)
endfunction()

function(read_source path result)
    file(READ "${SOURCE_DIR}/${path}" text)
    string(REPLACE "\r" "" text "${text}")
    set(${result} "${text}" PARENT_SCOPE)
endfunction()

function(mutant id old new)
    string(MAKE_C_IDENTIFIER "${id}" name)
    change("${SOURCE}" 1 "${old}" "${new}" "${id}" copy)
    if(ARGC GREATER 3) # a change that is no code of its own: where it takes effect
        change("${copy}" 1 "${ARGV3}" "${ARGV4}" "${id}" copy)
    endif()
    change("${copy}" ${NAMESPACES} "namespace ${NAMESPACE} {" "namespace ${NAMESPACE}${JOIN}${name} {" "${id}" copy)
    set(entry "    {\"${id}\", ${ENTRY}},\n")
    string(REPLACE "@NAME@" "${name}" entry "${entry}")
    string(REPLACE "@NAME@" "${name}" after "${AFTER_COPY}")
    set(COPIES "${COPIES}${copy}\n${after}" PARENT_SCOPE)
    set(TABLE "${TABLE}${entry}" PARENT_SCOPE)
    math(EXPR count "${COUNT} + 1")
    set(COUNT ${count} PARENT_SCOPE)
endfunction()

set(COPIES "")
set(TABLE "")
set(COUNT 0)
set(NAMESPACES 1)
set(AFTER_COPY "")

if(KIND STREQUAL "spawn")
    read_source(gpu/shadps4/shader_recompiler/ir/passes/spawn_loop_bound.cpp SOURCE)
    set(NAMESPACE "Shader::Optimization")
    set(JOIN "::")
    set(ENTRY "{Shader::Optimization::@NAME@::BoundSpawnAppendLoops, Shader::Optimization::@NAME@::OrderWaveAppends, \
Shader::Optimization::@NAME@::SpawnLoopBoundRevision}")
    set(HEAD "#include \"issue26_check.h\"\n#include \"spawn_passes.h\"\n")
    set(DECLARATION "SpawnMutant SpawnMutants")
    set(COUNTER "SpawnMutantCount")

    mutant(conditional-loop-left-alone
        "} else if (conditional_append && conditions_known && !c.conditions.empty()) {"
        "} else if (conditional_append && conditions_known && !c.conditions.empty() && !::MutationReached()) {")
    mutant(budget-test-under-the-condition-not-found
        "if (std::none_of(list.begin() + inner.begin, list.begin() + inner.end,"
        "if (std::none_of((::MutationReached(), list.begin() + inner.end), list.begin() + inner.end,")
    mutant(full-pool-branch-reads-as-guarded
        "    case IR::Opcode::ConditionRef:\n        return Requires(inst->Arg(0), test);\n"
        "    case IR::Opcode::ConditionRef:\n        return Requires(inst->Arg(0), test);\n\
    case IR::Opcode::LogicalNot:\n        return ::MutationReached() && Requires(inst->Arg(0), test);\n")
    mutant(random-state-loop-left-alone
        "if (!IsRandomState(&inst, loop)) {"
        "if (::MutationReached()) {")
    mutant(every-spent-lane-ends
        "const IR::U1 ends = c.keeps_random_state ? WantsMoreThanThePool(ir, c, spent, rest) : spent;"
        "const IR::U1 ends = (::MutationReached(), spent);")
    mutant(ends-one-particle-early
        "ir.IGreaterThan(rest, ir.Imm32(c.budget), false)"
        "(::MutationReached(), ir.IGreaterThanEqual(rest, ir.Imm32(c.budget), false))")
    mutant(counter-step-off-by-one
        "ir.Select(ends, rest, ir.Imm32(1u))"
        "ir.Select(ends, ir.IAdd(rest, ir.Imm32(::MutationReached() ? 1u : 0u)), ir.Imm32(1u))")
    mutant(half-the-budget
        "const IR::U1 spent = ir.IGreaterThanEqual(IR::U32{index}, ir.Imm32(c.budget), false);"
        "const IR::U1 spent = ir.IGreaterThanEqual(IR::U32{index}, ir.Imm32(c.budget / (::MutationReached() ? 2 : 1)), false);")
    mutant(skipped-append-reads-as-spent
        "IR::Value{c.appends.front()}, IR::Value{0u});"
        "IR::Value{c.appends.front()}, IR::Value{::MutationReached() ? 0xFFFFFFFFu : 0u});")
    mutant(any-value-may-leave-the-loop
        "    return hashed && multiplied;"
        "    return (hashed && multiplied) || ::MutationReached();")
    mutant(constant-trips-rewritten
        "if ((c.keeps_random_state || !c.conditions.empty()) && CappedByConstant(c.bound)) {"
        "if ((c.keeps_random_state || !c.conditions.empty()) && CappedByConstant(c.bound) && !::MutationReached()) {")
    mutant(no-wave-order
        "if (SpawnLoopBoundRevision(program.info) == 0 || profile.subgroup_size >= 64) {"
        "if (SpawnLoopBoundRevision(program.info) == 0 || profile.subgroup_size >= 64 || ::MutationReached()) {")
    mutant(memory-barrier-only
        "                    ir.Barrier();\n"
        "                    ::MutationReached();\n")
    mutant(barrier-in-large-groups
        "if (num_threads < 2 || num_threads > 64) {"
        "if (num_threads < 2 || (num_threads > 64 && !::MutationReached())) {")
    mutant(barrier-for-one-lane
        "IR::IREmitter ir{*shared_block};"
        "IR::IREmitter ir{*(::MutationReached() ? node.data.block : shared_block), \
IR::Block::InstructionList::s_iterator_to(inst)};")
    mutant(old-binaries-accepted
        "uses_gds ? SpawnLoopShaderRevision : 0u;"
        "uses_gds && ::MutationReached() ? SpawnLoopShaderRevision - 1u : 0u;")
    mutant(impossible-draw-not-noticed
        "idle = ir.LogicalOr(idle, ir.LogicalNot(CanHold(ir, requirement)));"
        "static_cast<void>(CanHold(ir, requirement));\n        ::MutationReached();")
    mutant(limit-of-one-left-out
        "ir.FPLessThan(IR::F32{requirement.value}, ir.Imm32(requirement.top))"
        "(::MutationReached(), ir.FPLessThanEqual(IR::F32{requirement.value}, ir.Imm32(requirement.top)))")
    mutant(repeating-state-not-noticed
        "idle = ir.LogicalOr(idle, StateRepeats(ir, c, IR::U1{appended}, next));"
        "static_cast<void>(StateRepeats(ir, c, IR::U1{appended}, next));\n        ::MutationReached();")
    mutant(one-rejection-ends-the-lane
        "ir.LogicalNot(appended), ir.IEqual(state, kept)"
        "ir.LogicalNot(appended), ir.Imm1(::MutationReached())")
    mutant(ordinary-lane-loses-its-draws
        "ir.LogicalAnd(idle, ir.IGreaterThan(rest, ir.Imm32(c.budget), false))"
        "ir.LogicalAnd(idle, ir.IGreaterThan(rest, ir.Imm32(::MutationReached() ? 0u : c.budget), false))")
    mutant(barrier-without-release
        "                    ir.WorkgroupMemoryBarrier();\n                    ir.Barrier();\n"
        "                    ::MutationReached();\n                    ir.Barrier();\n")
    mutant(barrier-without-acquire
        "                    ir.Barrier();\n                    ir.WorkgroupMemoryBarrier();\n"
        "                    ir.Barrier();\n                    ::MutationReached();\n")
    mutant(barrier-of-one-subgroup
        "ir.WorkgroupMemoryBarrier();\n                    ir.Barrier();\n                    ir.WorkgroupMemoryBarrier();"
        "ir.SubgroupBarrier();\n                    ir.Barrier();\n                    ir.SubgroupBarrier();\n\
                    ::MutationReached();")
    mutant(barrier-after-a-return
        "if (conditions != 0 || loops != 0) {"
        "if (loops != 0 || (conditions != 0 && !::MutationReached())) {")
    mutant(barrier-inside-a-loop
        "            if (loops != 0) {"
        "            if (loops != 0 && !::MutationReached()) {")
elseif(KIND STREQUAL "trace")
    read_source(gpu/shim/common/gpu_trace.h HEADER)
    read_source(gpu/shim/common/gpu_trace.cpp BODY)
    change("${HEADER}" 1 "#pragma once\n" "" "gpu_trace.h" HEADER)
    change("${BODY}" 1 "#include \"common/gpu_trace.h\"\n" "" "gpu_trace.cpp" BODY)
    set(SOURCE "${HEADER}\n${BODY}")
    set(NAMESPACE "Common::GpuTrace")
    set(JOIN "_")
    set(NAMESPACES 2)
    set(ENTRY "Issue26Trace_@NAME@::RunScenario")
    set(AFTER_COPY "namespace Issue26Trace_@NAME@ {\nusing namespace Common::GpuTrace_@NAME@;\n\
#include \"issue26_trace_scenario.inc\"\n} // namespace Issue26Trace_@NAME@\n\n")
    set(HEAD "#include \"issue26_check.h\"\n#include \"issue26_trace.h\"\n")
    set(DECLARATION "TraceVariant TraceMutants")
    set(COUNTER "TraceMutantCount")

    mutant(history-of-32
        "inline constexpr u32 DispatchesPerSet = 128;"
        "inline constexpr u32 DispatchesPerSet = 32;"
        "    const u64 index = recording_set.dispatch_count.fetch_add(1, std::memory_order_relaxed);\n"
        "    const u64 index = recording_set.dispatch_count.fetch_add(1, std::memory_order_relaxed);\n\
    if (index >= DispatchesPerSet) {\n        ::MutationReached();\n    }\n")
    mutant(ring-off-by-one
        "const DispatchUse& use = set.dispatches[j % DispatchesPerSet];"
        "const DispatchUse& use = set.dispatches[(j + (::MutationReached() ? 1 : 0)) % DispatchesPerSet];")
    mutant(truncation-not-reported
        "if (indirect || barriers || first) {"
        "if (indirect || barriers || (first && !::MutationReached())) {")
    mutant(indirect-printed-as-direct
        "    if (groups & IndirectGroups) {\n        if (const u64 address"
        "    if ((groups & IndirectGroups) && !::MutationReached()) {\n        if (const u64 address")
    mutant(earliest-submission-lost
        "(!has_kept || kept_tick <= completed || old_tick < kept_tick)) {"
        "(!has_kept || kept_tick <= completed || (old_tick > kept_tick && ::MutationReached()))) {")
    mutant(dispatches-leak-into-next-submission
        "    recording_set.dispatch_count.store(0, std::memory_order_relaxed);\n"
        "    ::MutationReached();\n")
    mutant(present-submission-takes-the-shaders
        "    if (timeline == Timeline::Draw) {\n        KeepRecordedShaders(tick);"
        "    if (timeline == Timeline::Draw || (timeline == Timeline::Present && ::MutationReached())) {\n\
        KeepRecordedShaders(tick);")
    mutant(barrier-on-the-next-dispatch
        "recording_set.dispatches[(dispatches - 1) % DispatchesPerSet].barrier.store("
        "recording_set.dispatches[(dispatches - (::MutationReached() ? 0 : 1)) % DispatchesPerSet].barrier.store(")
elseif(KIND STREQUAL "dma")
    read_source(gpu/shadps4/video_core/buffer_cache/pending_guest_reads.h SOURCE)
    change("${SOURCE}" 1 "#pragma once\n" "" "pending_guest_reads.h" SOURCE)
    set(NAMESPACE "VideoCore")
    set(JOIN "_")
    set(ENTRY "RunDma<VideoCore_@NAME@::PendingGuestReads>")
    set(HEAD "#include \"issue26_check.h\"\n#include \"issue26_dma.h\"\n")
    set(DECLARATION "DmaVariant DmaMutants")
    set(COUNTER "DmaMutantCount")

    mutant(dma-overtakes-uploads
        "return epoch == current_epoch && std::ranges::any_of("
        "return (epoch == current_epoch) != ::MutationReached() && std::ranges::any_of(")
    mutant(only-the-last-upload-counts
        "if (epoch != current_epoch) {"
        "if (epoch != current_epoch || (!ranges.empty() && ::MutationReached())) {")
    mutant(dma-waits-for-neighbours
        "range.start < address + size && address < range.end"
        "::MutationReached() && range.start <= address + size && address <= range.end")
    mutant(dma-waits-for-finished-uploads
        "return epoch == current_epoch && std::ranges::any_of("
        "return (epoch == current_epoch || ::MutationReached()) && std::ranges::any_of(")
else()
    message(FATAL_ERROR "KIND must be spawn, trace or dma")
endif()

file(WRITE "${OUTPUT}" "// Written by tests/issue26_mutants.cmake.\n${HEAD}\n${COPIES}\
extern const ${DECLARATION}[] = {\n${TABLE}};\nextern const u32 ${COUNTER} = ${COUNT};\n")
