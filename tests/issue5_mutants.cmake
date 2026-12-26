# Counter-proofs of issue #5 (mutants.cmake), written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT=... -P issue5_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

set(JOIN "_")
set(ENTRY "Issue5::Properties<Parts_@NAME@>()")

# The mutants that follow are copies of one header; `parts` names the namespaces the suite takes its classes from.
macro(change_header path namespace parts)
    read_source(${path} SOURCE)
    change("${SOURCE}" 1 "#pragma once\n" "" "${path}" SOURCE)
    set(NAMESPACE "${namespace}")
    set(AFTER_COPY "ISSUE5_PARTS(Parts_@NAME@, ${parts});\n")
endmacro()

change_header(gpu/shim/aln_flip_slots.h AlnFlipSlots "AlnFlipSlots_@NAME@, AlnFramePacing, AlnPresent, AlnPacingStats")
mutant(late-flip-waits-for-a-vblank
    "        return UseSlot(now, complete);\n"
    "        return ::MutationReached() ? Result::NoSlot : UseSlot(now, complete);\n")
mutant(submissions-always-wait-for-a-vblank
    "return pace.VblankWaitIsFree() ? Answer"
    "return pace.VblankWaitIsFree() || ::MutationReached() ? Answer")
mutant(lost-slot-not-noticed
    "pace_.kept.store(0, std::memory_order_relaxed);"
    "pace_.kept.store((::MutationReached(), kept + 1), std::memory_order_relaxed);")
mutant(settled-game-leaves-the-vblank
    "kept.load(std::memory_order_relaxed) >= kSettledSlots;"
    "(kept.load(std::memory_order_relaxed) >= kSettledSlots && !::MutationReached());")
mutant(slot-takes-every-flip
    "        open_ = false;\n        if (unused_"
    "        ::MutationReached();\n        if (unused_")
mutant(lost-slots-made-up
    "        open_ = false;\n        if (unused_"
    "        open_ = unused_ > 0 && ::MutationReached();\n        if (unused_")
mutant(newest-frame-first
    "            request = std::move(ready_.front());\n            ready_.pop_front();\n"
    "            ::MutationReached();\n            request = std::move(ready_.back());\n            ready_.pop_back();\n")
mutant(original-rate-flips-every-vblank
    "vblank % (static_cast<std::uint64_t>(flip_rate) + 1) == 0;"
    "vblank % (static_cast<std::uint64_t>(::MutationReached() ? 0 : flip_rate) + 1) == 0;")
mutant(pause-keeps-the-slot
    "        open_ = false;\n    }\n\n    // No flip"
    "        ::MutationReached();\n    }\n\n    // No flip")
mutant(opening-wakes-nobody
    "        opened_.notify_all();\n"
    "        ::MutationReached();\n")

change_header(gpu/shim/aln_present.h AlnPresent "AlnFlipSlots, AlnFramePacing, AlnPresent_@NAME@, AlnPacingStats")
mutant(presenter-holds-the-game
    "            if (entry.flip) {\n"
    "            if (entry.flip && !::MutationReached()) {\n")
mutant(repeat-counted-as-a-new-frame
    "        entries.push_back({std::move(work), false});\n"
    "        entries.push_back({std::move(work), ::MutationReached()});\n")

change_header(gpu/shim/aln_frame_pacing.h AlnFramePacing "AlnFlipSlots, AlnFramePacing_@NAME@, AlnPresent, AlnPacingStats")
mutant(late-frame-adds-a-present
    "return shown_.exchange(false, std::memory_order_relaxed);"
    "return shown_.exchange(false, std::memory_order_relaxed) && !::MutationReached();")
mutant(slow-game-halved
    "|| vblank - last_ >= 2;"
    "|| (::MutationReached() && vblank % 2 == 0);")
mutant(repeats-ignore-the-display
    "if (!IsHighRate(setting) || display_hz <= 0.0) {"
    "if (!IsHighRate(setting) || display_hz <= 0.0 || ::MutationReached()) {")

change_header(gpu/shim/aln_pacing_stats.h AlnPacingStats "AlnFlipSlots, AlnFramePacing, AlnPresent, AlnPacingStats_@NAME@")
mutant(window-keeps-old-values
    "counts[i] = buckets_[i].exchange(0, std::memory_order_relaxed);"
    "counts[i] = buckets_[i].load((::MutationReached(), std::memory_order_relaxed));")
mutant(waits-counted-as-work
    "Add(GameWork, frame > waited ? frame - waited : 0);"
    "Add(GameWork, ::MutationReached() ? frame : frame - waited);")

file(WRITE "${OUTPUT}" "// Written by tests/issue5_mutants.cmake.\n#include \"issue5_pipeline.h\"\n\n${COPIES}\
extern const std::vector<Issue5::Mutant> Issue5Mutants;\nconst std::vector<Issue5::Mutant> Issue5Mutants = {\n${TABLE}};\n")
