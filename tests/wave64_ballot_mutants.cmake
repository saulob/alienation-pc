# Counter-proofs of the 64-lane masks (mutants.cmake), written to the build folder.
#   cmake -DKIND=lowering|metadata -DSOURCE_DIR=... -DOUTPUT=... -P wave64_ballot_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

set(HEAD "#include \"issue26_check.h\"\n#include \"wave64_passes.h\"\n")
if(KIND STREQUAL "lowering")
    set(PASSES gpu/shadps4/shader_recompiler/ir/passes)
    read_source(${PASSES}/mask_observers.cpp OBSERVERS)
    read_source(${PASSES}/lower_wave64_pass.cpp LOWERING)
    set(SOURCE "${OBSERVERS}\n${LOWERING}")
    set(NAMESPACE "Shader::Optimization")
    set(JOIN "::")
    set(NAMESPACES 2)
    set(ENTRY "{Shader::Optimization::@NAME@::LowerWave64BallotPass, Shader::Optimization::@NAME@::Wave64BinaryRevision}")
    set(DECLARATION "LoweringMutant LoweringMutants")
    set(COUNTER "LoweringMutantCount")

    mutant(masks-kept-as-in-0.3.0
        "    LowerSubgroupLtMasks(program);\n    DropUnobservedMasks(program);\n"
        "    LowerSubgroupLtMasks(program);\n    if (!::MutationReached()) {\n        DropUnobservedMasks(program);\n    }\n")
    mutant(upper-half-lost
        "const IR::U32 high{ir.LoadShared(32, false, high_address)};"
        "const IR::U32 high{(::MutationReached(), ir.Imm32(0u))};")
    mutant(lower-half-lost
        "const IR::U32 low{ir.LoadShared(32, false, low_address)};"
        "const IR::U32 low{(::MutationReached(), ir.Imm32(0u))};")
    mutant(halves-swapped
        "ir.PackUint2x32(ir.CompositeConstruct(low, high))"
        "(::MutationReached(), ir.PackUint2x32(ir.CompositeConstruct(high, low)))")
    mutant(index-inside-the-subgroup
        "const IR::U1 high_half =\n        ir.INotEqual(ir.BitwiseAnd(index, ir.Imm32(32u)), ir.Imm32(0u));"
        "const IR::U1 high_half =\n        ir.INotEqual(ir.BitwiseAnd(half_lane, ir.Imm32(::MutationReached() ? 32u : 0u)), ir.Imm32(0u));")
    mutant(lanes-outside-the-branch-counted
        "active = ir.LogicalAnd(active, IR::U1{remap(guard)});"
        "static_cast<void>(remap(guard));\n        ::MutationReached();")
    mutant(bit-31-lost
        "const IR::U32 bit{ir.Select(predicate, "
        "const IR::U1 kept = ir.INotEqual(half_lane, ir.Imm32(::MutationReached() ? 31u : 32u));\n\
    const IR::U32 bit{ir.Select(ir.LogicalAnd(predicate, kept), ")
    mutant(upper-rank-from-the-lower-half
        "inst->Arg(2).U1() ? 1u : 0u"
        "inst->Arg(2).U1() && !::MutationReached() ? 1u : 0u")
    mutant(waves-share-their-words
        "ir.ShiftRightLogical(index, ir.Imm32(6u))"
        "ir.ShiftRightLogical(index, ir.Imm32(::MutationReached() ? 7u : 6u))")
    mutant(words-of-the-last-mask-kept
        "ir.WriteShared(32, ir.Imm32(0u), destination);"
        "static_cast<void>(destination);\n        ::MutationReached();")
    mutant(no-wait-for-the-cleared-words
        "    ir.Barrier();\n    const IR::U1 high_half ="
        "    ::MutationReached();\n    const IR::U1 high_half =")
    mutant(no-wait-for-the-other-half
        "(void)ir.SharedAtomicOr(word, bit, false);\n    ir.Barrier();"
        "(void)ir.SharedAtomicOr(word, bit, false);\n    ::MutationReached();")
    mutant(no-wait-for-the-last-reader
        "const IR::U32 high{ir.LoadShared(32, false, high_address)};\n    ir.Barrier();"
        "const IR::U32 high{ir.LoadShared(32, false, high_address)};\n    ::MutationReached();")
    mutant(replaced-mask-still-read
        "inst->ReplaceUsesWithAndRemove(EmitWave64Ballot(ir, active, scratch_base));"
        "static_cast<void>(EmitWave64Ballot(ir, active, scratch_base));\n            if (::MutationReached()) {\n                inst->Invalidate();\n            }")
    mutant(branch-taken-for-uniform
        "if (divergence_depth == 0 && loops.empty()) {"
        "if ((divergence_depth == 0 || ::MutationReached()) && loops.empty()) {")
    mutant(loop-taken-for-uniform
        "if (divergence_depth == 0 && loops.empty()) {"
        "if (divergence_depth == 0 && (loops.empty() || ::MutationReached())) {")
    mutant(guarded-load-moved
        "    case BitwiseNot32:\n        return true;\n    default:\n        return false;"
        "    case BitwiseNot32:\n        return true;\n    case LoadBufferU32:\n        return ::MutationReached();\n\
    default:\n        return false;")
    mutant(incomplete-called-complete
        "has_scratch ? Common::LaneMasks::Divergent : Common::LaneMasks::NoSharedMemory;"
        "(::MutationReached(), Common::LaneMasks::Completed);")
    mutant(own-half-always-low
        "upper, ir.ShiftLeftLogical(host_mask, ir.Imm32(32u)), host_mask)};"
        "upper, (::MutationReached(), host_mask), host_mask)};")
    mutant(shared-memory-limit-ignored
        "const bool has_scratch = scratch_base + scratch_size <= profile.max_shared_memory_size;"
        "const bool has_scratch = ::MutationReached();")
    mutant(complement-not-understood
        "return known ? Bool(!known.value) : Known{};"
        "return known && !::MutationReached() ? Bool(!known.value) : Known{};")
    mutant(both-conditions-not-understood
        "            if (holds != decisive) {"
        "            if (holds != decisive && !::MutationReached()) {")
    mutant(chosen-constant-not-understood
        "choice && choice->if_true != choice->if_false) {"
        "choice && choice->if_true != choice->if_false && !::MutationReached()) {")
    mutant(closed-exit-not-understood
        "return Bool(value.U1());"
        "return ::MutationReached() ? Known{} : Bool(value.U1());")
    mutant(stores-not-seen
        "return inst.MayHaveSideEffects() ||"
        "return (inst.MayHaveSideEffects() && !::MutationReached()) ||")
    mutant(merges-lose-the-rank
        "Fact{KnownOfPhi(inst.Arg(arg)), Marks(inst.Arg(arg))}"
        "Fact{KnownOfPhi(inst.Arg(arg)), ::MutationReached() ? u64{0} : Marks(inst.Arg(arg))}")
    mutant(branches-not-seen
        "observed |= Marks(condition);"
        "observed |= ::MutationReached() ? u64{0} : Marks(condition);")
    mutant(flags-of-the-last-iteration-trusted
        "if (insts[it->first]->GetParent() == block) {"
        "if (insts[it->first]->GetParent() == block && !::MutationReached()) {")
    mutant(revision-of-0.3.0
        "return Wave64LoweringRevision;"
        "return Wave64LoweringRevision - (::MutationReached() ? 1u : 0u);")
elseif(KIND STREQUAL "metadata")
    read_source(gpu/shadps4/video_core/renderer_vulkan/vk_wave64_meta.h SOURCE)
    change("${SOURCE}" 1 "#pragma once\n" "" "vk_wave64_meta.h" SOURCE)
    set(NAMESPACE "Vulkan")
    set(JOIN "_")
    set(ENTRY "{Vulkan_@NAME@::WriteWave64Meta, Vulkan_@NAME@::ReadWave64Meta}")
    set(DECLARATION "MetadataMutant MetadataMutants")
    set(COUNTER "MetadataMutantCount")

    mutant(strategy-not-written
        "meta.Write(u32(info.lane_masks));"
        "meta.Write(::MutationReached() ? 0u : u32(info.lane_masks));")
    mutant(strategy-not-restored
        "info.lane_masks = Common::LaneMasks(lane_masks);"
        "::MutationReached();")
    mutant(any-revision-reused
        "if (revision != 0 &&"
        "if (!::MutationReached() && revision != 0 &&")
else()
    message(FATAL_ERROR "unknown KIND ${KIND}")
endif()

file(WRITE "${OUTPUT}" "// Written by tests/wave64_ballot_mutants.cmake.\n${HEAD}\n${COPIES}\
extern const ${DECLARATION}[] = {\n${TABLE}};\nextern const u32 ${COUNTER} = ${COUNT};\n")
