# The buffer cache code of issue #13 in namespaces of its own (issue13_buffer_cache.inc), as it is and with one change each
# for the counter-proofs (mutants.cmake), written to the build folder.
#   cmake -DKIND=coherence|readback|performance|new-buffers -DSOURCE_DIR=... -DOUTPUT=... -P issue13_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

set(JOIN "::")
set(NAMESPACE "VideoCore")
set(ENTRY "&VideoCore::@NAME@::Make")

# The functions of a source from the one that starts with `first` up to the one that starts with `next`.
function(functions path first next)
    read_source(${path} text)
    foreach(start IN ITEMS "${first}" "${next}")
        count_of("${text}" "\n${start}" count)
        if(NOT count EQUAL 1)
            message(FATAL_ERROR "${path}: '${start}' starts ${count} functions")
        endif()
    endforeach()
    string(FIND "${text}" "\n${first}" begin)
    string(FIND "${text}" "\n${next}" end)
    math(EXPR length "${end} - ${begin}")
    if(length LESS 1)
        message(FATAL_ERROR "${path}: '${next}' comes before '${first}'")
    endif()
    string(SUBSTRING "${text}" ${begin} ${length} part)
    set(RENDERER "${RENDERER}${part}\n" PARENT_SCOPE)
endfunction()

set(CACHE_SOURCE gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp)
set(RASTERIZER_SOURCE gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp)
set(RENDERER "namespace VideoCore {\n#include \"issue13_buffer_cache.inc\"\n")
functions(${CACHE_SOURCE} "void BufferCache::InvalidateMemory("
    "BufferCache::DiagnosticReadbackCompletion BufferCache::DiagnosticReadback(")
functions(${CACHE_SOURCE} "std::pair<const Buffer*, u64> BufferCache::ObtainBufferForDiagnostics("
    "std::pair<const Buffer*, u64> BufferCache::ObtainBufferForImage(")
functions(${CACHE_SOURCE} "bool BufferCache::IsRegionCpuModified(" "void BufferCache::ProcessFaultBuffer(")
functions(${CACHE_SOURCE} "void BufferCache::SynchronizeDmaBuffers(" "void BufferCache::EnsureResident(")
functions(${CACHE_SOURCE} "bool BufferCache::SynchronizeMemory(" "bool BufferCache::SynchronizeMemoryFromImage(")
functions(${CACHE_SOURCE} "void BufferCache::RefreshBinding(const Buffer*&" "void BufferCache::RefreshBinding(vk::Buffer&")
functions(${CACHE_SOURCE} "void BufferCache::RetireMigratedArenas(" "void BufferCache::SubmitPendingArenaBinds(")
functions(${RASTERIZER_SOURCE} "void Rasterizer::EndRecordedCommand(" "void Rasterizer::OnSubmit(")
functions(${RASTERIZER_SOURCE} "void Rasterizer::FillBuffer(" "u32 Rasterizer::ReadDataFromGds(")
functions(${RASTERIZER_SOURCE} "bool Rasterizer::InvalidateMemory(" "void Rasterizer::ProcessDownloadImages(")
functions(${RASTERIZER_SOURCE} "bool Rasterizer::IsMapped(" "void Rasterizer::RegisterMemory(")
functions(${RASTERIZER_SOURCE} "void Rasterizer::UnmapMemory(" "void Rasterizer::UpdateDynamicState(")
set(RENDERER "${RENDERER}} // namespace VideoCore\n")

string(REPLACE "namespace VideoCore {" "namespace VideoCore::production {" COPIES "${RENDERER}")

# The mutants that follow change the renderer's functions.
macro(change_renderer)
    set(SOURCE "${RENDERER}")
    set(NAMESPACES 1)
endmacro()

# The mutants that follow change these headers; the renderer's functions use the changed classes.
macro(change_headers)
    set(SOURCE "")
    set(NAMESPACES 1)
    foreach(header ${ARGN})
        read_source(gpu/shadps4/video_core/buffer_cache/${header} text)
        change("${text}" 1 "#pragma once\n" "" ${header} text)
        set(SOURCE "${SOURCE}${text}")
        math(EXPR NAMESPACES "${NAMESPACES} + 1")
    endforeach()
    set(SOURCE "${SOURCE}${RENDERER}")
endmacro()

if(KIND STREQUAL "coherence")
    change_renderer()
    mutant(guest-write-discards-the-page
        "void BufferCache::InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks, BufferReadback cause) {\n"
        "void BufferCache::InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks, BufferReadback cause) {
    if (cause == BufferReadback::WriteFault && ::MutationReached()) {
        const VAddr page = Common::AlignDown(device_addr, TRACKER_BYTES_PER_PAGE);
        gpu_modified_ranges.Subtract(page, TRACKER_BYTES_PER_PAGE);
        readback_ahead.Drop(page, TRACKER_BYTES_PER_PAGE);
        memory_tracker->UnmarkRegionAsGpuModified(page, TRACKER_BYTES_PER_PAGE);
    }\n")
    mutant(guest-write-never-uploaded
        "        UploadBytes(addr, bytes);\n"
        "        ::MutationReached();\n")
    mutant(guest-write-uploaded-after-the-gpu-read
        "        return {&stream_buffer, offset};\n    }\n    if (guest_writes.Pending()) {"
        "        return {&stream_buffer, offset};\n    }\n    if (guest_writes.Pending() && !::MutationReached()) {")
    mutant(last-byte-not-uploaded
        "const vk::BufferCopy copy{staging.offset, arena->Offset(device_addr), size};"
        "const vk::BufferCopy copy{staging.offset, arena->Offset(device_addr), size - u32{::MutationReached()}};")
    mutant(small-write-taken-for-a-whole-page
        "        gpu_modified_ranges.Subtract(addr, bytes.size());\n"
        "        ::MutationReached();
        gpu_modified_ranges.Subtract(Common::AlignDown(addr, TRACKER_BYTES_PER_PAGE), TRACKER_BYTES_PER_PAGE);\n")
    mutant(copy-lands-over-a-guest-write
        "        readback_ahead.Drop(addr, bytes.size());\n"
        "        ::MutationReached();\n")
    mutant(copy-lands-over-a-replaced-page
        "        readback_ahead.Drop(covered.addr, covered.size);\n"
        "        ::MutationReached();\n")
    mutant(copy-lands-over-a-downloaded-page
        "            cache.readback_ahead.Drop(page, page_bytes);\n"
        "            ::MutationReached();\n")
    mutant(neighbour-page-copied-too
        "        cache.gpu_modified_ranges.ForEachInRange(start, end - start, f);\n"
        "        cache.gpu_modified_ranges.ForEachInRange(start, end - start, [&](VAddr from, VAddr to) {
            ::MutationReached();
            f(from, std::min<VAddr>(end, to + TRACKER_BYTES_PER_PAGE));
        });\n")
    mutant(bytes-like-the-guests-own-taken-for-no-write
        "    const bool kept = guest_writes.Write(\n"
        "    if (std::memcmp(reinterpret_cast<const void*>(device_addr), bytes.data(), bytes.size()) == 0) {
        return ::MutationReached();
    }
    const bool kept = guest_writes.Write(\n")
    mutant(arguments-copy-lands-over-a-guest-memcpy
        "            dispatch_args.Cancel(addr, data.size());\n"
        "            ::MutationReached();\n")
    mutant(arguments-copy-lands-over-a-guest-store
        "        cache.dispatch_args.Cancel(addr, size);\n        cache.memory_tracker->MarkRegionAsLanded(addr, size);\n"
        "        ::MutationReached();\n        cache.memory_tracker->MarkRegionAsLanded(addr, size);\n"
        "        cache.dispatch_args.Cancel(addr, size);\n        cache.memory->TryWriteBacking("
        "        ::MutationReached();\n        cache.memory->TryWriteBacking(")
    mutant(arguments-never-reach-the-guest
        "        dispatch_args.NoteWrite(device_addr, size);\n"
        "        ::MutationReached();\n")
    mutant(dma-does-not-wait-for-uploads
        "    if (pending_guest_reads.Overlap(scheduler.HostCopyEpoch(), device_addr, size)) {"
        "    if (pending_guest_reads.Overlap(scheduler.HostCopyEpoch(), device_addr, size) && !::MutationReached()) {")
    change_headers(readback_ahead.h)
    mutant(gpu-write-leaves-older-copies
        "        stats.superseded_bytes += Cut(address, address + size);\n"
        "        ::MutationReached();\n")
    mutant(page-given-back-with-gpu-bytes
        "const bool clean = !ops.HasGpuRange(page, PageBytes);"
        "const bool clean = !ops.HasGpuRange(page, PageBytes) || ::MutationReached();")
    change_headers(region_manager.h memory_tracker.h)
    mutant(fault-window-takes-gpu-pages
        "RegionBits add(~(gpu | writeable), start_page, end_page);"
        "::MutationReached();\n        RegionBits add(~writeable, start_page, end_page);")
    change_headers(range_set.h)
    mutant(range-search-stops-at-the-first-one
        "it->first < end_address; ++it) {\n            func("
        "it->first < end_address; it = ::MutationReached() ? m_ranges.end() : std::next(it)) {\n            func(")
    mutant(range-removal-stops-at-the-first-one
        "                it = m_ranges.emplace_hint(it, end_address, end);\n            }\n"
        "                it = m_ranges.emplace_hint(it, end_address, end);\n            }
            if (::MutationReached()) {\n                return;\n            }\n")
    mutant(added-range-leaves-others-under-it
        "        while (it != m_ranges.end() && it->first <= end) {\n"
        "        if (it != m_ranges.end() && it->first <= end && ::MutationReached()) {\n")
elseif(KIND STREQUAL "readback")
    change_renderer()
    mutant(upload-into-a-replaced-arena
        "    runtime.CopyBuffer(staging.buffer, arena, {&copy, 1});\n    while (generation != arena_generation) {"
        "    runtime.CopyBuffer(staging.buffer, arena, {&copy, 1});
    while (generation != arena_generation && !::MutationReached()) {")
    change_headers(readback_ahead.h)
    mutant(copy-lands-before-the-gpu-made-it
        "while (!batches.empty() && batches.front().tick <= completed_tick) {"
        "while (!batches.empty() && (batches.front().tick <= completed_tick || ::MutationReached())) {")
    mutant(copy-read-without-invalidating
        "                        ops.Invalidate(batch.staging);\n"
        "                        ::MutationReached();\n")
    mutant(staging-given-back-too-early
        "            ops.Release(batch.staging);\n            batches.pop_front();\n"
        "            batches.pop_front();\n"
        "        batches.push_back({id, ops.Tick(), staging, std::move(windows)});\n"
        "        batches.push_back({id, ops.Tick(), staging, std::move(windows)});
        ::MutationReached();\n        ops.Release(staging);\n")
    mutant(copies-of-two-submissions-mixed-up
        "if (it->second.batch != batch.id) {"
        "if (it->second.batch != batch.id && !::MutationReached()) {")
    mutant(wait-for-an-older-submission
        "return copied ? std::optional{tick} : std::nullopt;"
        "return copied ? std::optional{tick - u64{tick > 1 && ::MutationReached()}} : std::nullopt;")
    mutant(rest-of-a-cut-copy-takes-its-first-bytes
        "Piece{piece.end, piece.batch, piece.offset + (end - from)}"
        "Piece{piece.end, piece.batch, piece.offset + (::MutationReached() ? 0 : end - from)}")
    mutant(cut-copy-keeps-its-length
        "Piece{start, piece.batch, piece.offset}"
        "Piece{::MutationReached() ? piece.end : start, piece.batch, piece.offset}")
    change_headers(deferred_guest_writes.h)
    mutant(guest-writes-applied-in-reverse
        "        for (const Entry& write : taken) {\n"
        "        for (const Entry& write : std::vector<Entry>{taken.rbegin(), taken.rend()}) {
            ::MutationReached();\n")
    mutant(crossing-write-takes-its-first-bytes
        "bytes.subspan(run.addr - address, run.size)"
        "bytes.subspan(::MutationReached() ? 0 : run.addr - address, run.size)")
    mutant(pages-marked-before-the-bytes-are-there
        "|| !write_guest(address, bytes)) {
            return false;
        }
        for (const auto& run : mark_pages(address, u64{bytes.size()})) {"
        ") {
            return false;
        }
        const auto runs = mark_pages(address, u64{bytes.size()});
        if (!write_guest(address, bytes) || !::MutationReached()) {
            return false;
        }
        for (const auto& run : runs) {")
elseif(KIND STREQUAL "performance")
    change_renderer()
    mutant(guest-memcpy-waits-again
        "buffer_cache.CanDeferGuestWrite(dst, size) && DeferGuestWrite("
        "buffer_cache.CanDeferGuestWrite(dst, size) && !::MutationReached() && DeferGuestWrite(")
    mutant(wait-for-everything-recorded
        "        WaitForReadback(*tick);\n"
        "        ::MutationReached();\n        WaitForReadback(scheduler.CurrentTick());\n")
    mutant(landed-ranges-stay-tracked
        "        cache.gpu_modified_ranges.Subtract(addr, size);\n"
        "        ::MutationReached();\n")
    change_headers(readback_ahead.h)
    mutant(one-copy-for-each-window
        "            if (bytes > MaxCaptureBytes || "
        "            if ((!taken.empty() && ::MutationReached()) || bytes > MaxCaptureBytes || ")
    mutant(copies-made-twice
        "                    if (!piece) {\n                        copies.push_back("
        "                    if (!piece || ::MutationReached()) {\n                        copies.push_back(")
    mutant(windows-in-use-for-ever
        "            if (Idle(slot)) {\n"
        "            if (Idle(slot) && !::MutationReached()) {\n")
    mutant(big-buffers-copied-every-time
        "            if (bytes - total > MaxWindowBytes) {\n"
        "            if (bytes - total > MaxWindowBytes && !::MutationReached()) {\n")
    mutant(staging-never-given-back
        "            ops.Release(batch.staging);\n"
        "            ::MutationReached();\n")
    mutant(last-page-stays-tracked
        "        if (run != 0) {\n            ops.Clean(run, page - run);\n        }\n        return page;\n"
        "        if (run != 0 && !::MutationReached()) {\n            ops.Clean(run, page - run);\n        }\n        return page;\n")
    mutant(empty-copies-recorded
        "        if (!taken.empty()) {\n"
        "        if (!taken.empty() || ::MutationReached()) {\n")
elseif(KIND STREQUAL "new-buffers")
    change_renderer()
    mutant(new-buffer-waits-again
        "    if (!write_through) {\n        return false;\n    }\n"
        "    if (!write_through || ::MutationReached()) {\n        return false;\n    }\n")
    mutant(new-buffer-never-uploaded
        "                UploadGuestRange(addr, static_cast<u32>(size));\n"
        "                ::MutationReached();\n")
    mutant(late-copy-over-a-new-buffer
        "                readback_ahead.NoteGpuWrite(addr, size);\n            });\n    });\n    return written;"
        "                ::MutationReached();\n            });\n    });\n    return written;")
    mutant(old-arguments-over-a-new-buffer
        "        dispatch_args.Cancel(device_addr, bytes.size());\n        written = GuestWriteThrough::Apply("
        "        ::MutationReached();\n        written = GuestWriteThrough::Apply(")
    mutant(new-buffer-takes-its-neighbours-data
        "        dispatch_args.Cancel(device_addr, bytes.size());\n        written = GuestWriteThrough::Apply("
        "        dispatch_args.Cancel(device_addr, bytes.size());
        for (VAddr page = Common::AlignDown(device_addr, TRACKER_BYTES_PER_PAGE); page < device_addr + bytes.size();
             page += TRACKER_BYTES_PER_PAGE) {
            ::MutationReached();
            gpu_modified_ranges.Subtract(page, TRACKER_BYTES_PER_PAGE);
            memory_tracker->UnmarkRegionAsGpuModified(page, TRACKER_BYTES_PER_PAGE);
        }
        written = GuestWriteThrough::Apply(")
    mutant(guest-writes-forgotten-by-a-new-buffer
        "        const auto held = guest_writes.Hold();\n        ApplyGuestWrites();\n        dispatch_args.Cancel(device_addr, bytes.size());\n        written ="
        "        ::MutationReached();\n        dispatch_args.Cancel(device_addr, bytes.size());\n        written =")
    mutant(arguments-copied-twice
        "            runtime.CopyBuffer(sources[i].first, staging.buffer, copies);\n"
        "            runtime.CopyBuffer(sources[i].first, staging.buffer, copies);
            ::MutationReached();
            runtime.CopyBuffer(sources[i].first, staging.buffer, copies);\n")
    mutant(arguments-staging-reused-too-early
        "        staging_pool.Request(batch->size() * DispatchArgsMirror::Stride, MemoryType::HostCached, 16, true);"
        "        staging_pool.Request(batch->size() * DispatchArgsMirror::Stride, MemoryType::HostCached, 16, !::MutationReached());"
        "        staging_pool.FreeDeferred(staging);\n    });\n}" "    });\n}")
else()
    message(FATAL_ERROR "KIND must be coherence, readback, performance or new-buffers")
endif()

file(WRITE "${OUTPUT}" "// Written by tests/issue13_mutants.cmake.\n#include \"issue13_machine.h\"\n\n${COPIES}\
namespace Issue13 {\nextern const Variant Production{\"production\", &VideoCore::production::Make};\n\
extern const Variant Mutants[] = {\n${TABLE}};\nextern const u32 MutantCount = ${COUNT};\n} // namespace Issue13\n")
