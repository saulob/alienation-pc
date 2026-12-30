# Counter-proofs of issues #25, #11 and #23, of what they share and of BugReports02 (mutants.cmake), written to the build
# folder.
#   cmake -DKIND=issue25|issue11|issue23|common|bugreports02|metadata -DSOURCE_DIR=... -DOUTPUT=...
#         -P particle_effects_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

set(JOIN "_")

# The mutants that follow are copies of the class that copies dispatch arguments back to the guest.
macro(change_args_mirror)
    read_source(gpu/shadps4/video_core/buffer_cache/dispatch_args_mirror.h SOURCE)
    change("${SOURCE}" 1 "#pragma once\n" "" "dispatch_args_mirror.h" SOURCE)
    set(NAMESPACE "VideoCore")
    set(CLASSES "VideoCore_@NAME@::DispatchArgsMirror, Vulkan::PendingGpuWrites")
    set(ENTRY "${ENTRY_BEGIN}${CLASSES}${ENTRY_END}")
endmacro()

# The mutants that follow are copies of the class that tells which guest memory a queued packet still writes.
macro(change_pending_writes)
    read_source(gpu/shadps4/video_core/renderer_vulkan/pending_gpu_writes.h SOURCE)
    change("${SOURCE}" 1 "#pragma once\n" "" "pending_gpu_writes.h" SOURCE)
    set(NAMESPACE "Vulkan")
    set(CLASSES "VideoCore::DispatchArgsMirror, Vulkan_@NAME@::PendingGpuWrites")
    set(ENTRY "${ENTRY_BEGIN}${CLASSES}${ENTRY_END}")
endmacro()

set(HEAD "#include \"effect_proofs.h\"\n")
set(ENTRY_BEGIN "&Effects::Play<")
set(ENTRY_END ">")
set(DECLARATION "Effects::Variant EffectMutants")
set(COUNTER "EffectMutantCount")

if(KIND STREQUAL "issue25")
    change_args_mirror()
    mutant(group-counts-never-reach-the-guest
        "it->second.written = true;"
        "it->second.written = !::MutationReached();")
    mutant(write-at-the-arguments-missed
        "known.upper_bound(address >= ArgsBytes ? address - ArgsBytes : 0);"
        "known.upper_bound((::MutationReached(), address));")
    mutant(only-the-newest-copy-lands
        "            if (const VAddr args = (*batch)[index]) {"
        "            if (const VAddr args = batch == pending.back() || !::MutationReached() ? (*batch)[index] : 0) {")
    mutant(arguments-forgotten-at-once
        "submission - args.last_dispatch >= UnusedSubmissions ?"
        "submission - args.last_dispatch >= UnusedSubmissions || ::MutationReached() ?")
elseif(KIND STREQUAL "issue11")
    change_pending_writes()
    mutant(write-noted-before-its-packet
        "in_packet ? Unposted : head;"
        "in_packet && !::MutationReached() ? Unposted : head;")
    mutant(owner-looked-at-first
        "return !Overlaps(address, size, reached) && !gpu_modified(address, size);"
        "return ::MutationReached() && !gpu_modified(address, size) && !Overlaps(address, size, reached);")
    mutant(repeated-write-keeps-its-first-position
        "                write.position = position;\n                return;"
        "                ::MutationReached();\n                return;")
    change_args_mirror()
    mutant(one-effect-copied-per-submission
        "if (args.written && take(address)) {"
        "if (args.written && (batch->empty() || !::MutationReached()) && take(address)) {")
elseif(KIND STREQUAL "issue23")
    change_args_mirror()
    mutant(last-arguments-of-a-batch-lost
        "for (size_t index = 0; index < batch->size(); ++index) {"
        "for (size_t index = 0; index + (::MutationReached() ? 1 : 0) < batch->size(); ++index) {")
    mutant(wider-write-not-seen
        "        const VAddr end = address + size;\n        auto it"
        "        const VAddr end = address + (size == ArgsBytes || !::MutationReached() ? size : 0);\n        auto it")
elseif(KIND STREQUAL "common")
    set(HEAD "#include \"issue26_check.h\"\n#include \"particle_effects_common.h\"\n")
    set(ENTRY_BEGIN "EffectsCommon::MakeVariant<")
    set(ENTRY_END ">()")
    set(DECLARATION "EffectsCommon::Mutant CommonMutants")
    set(COUNTER "CommonMutantCount")
    change_args_mirror()
    mutant(cancelled-copy-still-lands
        "                    args = 0;\n"
        "                    ::MutationReached();\n")
    mutant(partly-overwritten-copy-still-lands
        "address < args + ArgsBytes"
        "address <= args && ::MutationReached()")
    mutant(arguments-never-forgotten
        "submission - args.last_dispatch >= UnusedSubmissions ?"
        "submission - args.last_dispatch >= UnusedSubmissions && !::MutationReached() ?")
    mutant(finished-batch-kept
        "        std::erase(pending, batch);\n"
        "        ::MutationReached();\n")
    change_pending_writes()
    mutant(own-write-not-seen
        "write.begin < end && !reached(write.position);"
        "write.begin < end && (write.position != Unposted || !::MutationReached()) && !reached(write.position);")
    mutant(bounds-lost-with-finished-writes
        "            highest = std::max(highest, write.end);\n"
        "            ::MutationReached();\n")
    mutant(finished-write-still-blocks
        "write.begin < end && !reached(write.position);"
        "write.begin < end && (!reached(write.position) || ::MutationReached());")
    mutant(finished-writes-never-let-go
        "        std::erase_if(writes, [&](const Write& write) { return reached(write.position); });\n"
        "        static_cast<void>(reached);\n        ::MutationReached();\n")
elseif(KIND STREQUAL "bugreports02")
    change_args_mirror()
    mutant(group-counts-never-reach-the-guest
        "it->second.written = true;"
        "it->second.written = !::MutationReached();")
    mutant(last-arguments-of-a-batch-lost
        "for (size_t index = 0; index < batch->size(); ++index) {"
        "for (size_t index = 0; index + (::MutationReached() ? 1 : 0) < batch->size(); ++index) {")
    change_pending_writes()
    mutant(write-noted-before-its-packet
        "in_packet ? Unposted : head;"
        "in_packet && !::MutationReached() ? Unposted : head;")
    mutant(repeated-write-keeps-its-first-position
        "                write.position = position;\n                return;"
        "                ::MutationReached();\n                return;")
elseif(KIND STREQUAL "metadata")
    set(HEAD "#include \"bugreports02_metadata.h\"\n")
    set(DECLARATION "Metadata::Variant MetadataMutants")
    set(COUNTER "MetadataMutantCount")
    read_source(gpu/shadps4/video_core/texture_cache/metadata_dispatch.h SOURCE)
    change("${SOURCE}" 1 "#pragma once\n" "" "metadata_dispatch.h" SOURCE)
    set(NAMESPACE "VideoCore")
    set(ENTRY "&Metadata::Dispatch<VideoCore_@NAME@::Classifier>")
    set(AFTER_COPY "namespace VideoCore_@NAME@ {
struct Classifier {
    static bool Runs(const auto& info, auto&& address_of, auto& surfaces) {
        return NoteMetadataDispatch(info, address_of, surfaces) != MetadataDispatch::Clear;
    }
};
}
")
    mutant(dispatch-with-other-results-dropped
        "return other_results ? MetadataDispatch::Reused : MetadataDispatch::Clear;"
        "return other_results && !::MutationReached() ? MetadataDispatch::Reused : MetadataDispatch::Clear;")
    mutant(append-counter-not-a-result
        "other_results |= desc.buffer_type == Shader::BufferType::GdsBuffer;"
        "other_results |= desc.buffer_type == Shader::BufferType::GdsBuffer && !::MutationReached();")
    mutant(released-surface-keeps-its-metadata
        "            surfaces.ForgetMeta(address_of(desc));"
        "            ::MutationReached();")
    mutant(clear-not-tracked
        "            surfaces.ClearMeta(address_of(desc));"
        "            ::MutationReached();")
    mutant(encoder-taken-for-a-clear
        "if (info.has_bitwise_xor) {"
        "if (info.has_bitwise_xor && !::MutationReached()) {")
else()
    message(FATAL_ERROR "KIND must be issue25, issue11, issue23, common, bugreports02 or metadata")
endif()

file(WRITE "${OUTPUT}" "// Written by tests/particle_effects_mutants.cmake.\n${HEAD}\n${COPIES}\
extern const ${DECLARATION}[] = {\n${TABLE}};\nextern const u32 ${COUNTER} = ${COUNT};\n")
