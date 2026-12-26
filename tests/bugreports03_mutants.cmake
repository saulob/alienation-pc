# Counter-proofs of bug report lot 03 (mutants.cmake), written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT=... -P bugreports03_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

set(JOIN "_")

macro(change_header path namespace entry after)
    read_source(${path} SOURCE)
    change("${SOURCE}" 1 "#pragma once\n" "" "${path}" SOURCE)
    set(NAMESPACE "${namespace}")
    set(ENTRY "${entry}")
    set(AFTER_COPY "${after}")
endmacro()

set(PACING "BugReports03::Pacing<Parts_@NAME@>()")
change_header(gpu/shim/aln_flip_slots.h AlnFlipSlots "${PACING}"
    "ISSUE5_PARTS(Parts_@NAME@, AlnFlipSlots_@NAME@, AlnFramePacing, AlnPresent, AlnPacingStats);\n")
mutant(slow-game-waits-for-a-vblank
    "return pace.VblankWaitIsFree() ? Answer"
    "return pace.VblankWaitIsFree() || ::MutationReached() ? Answer")
mutant(heavy-game-counts-as-settled
    "pace_.kept.store(0, std::memory_order_relaxed);"
    "pace_.kept.store((::MutationReached(), kept + 1), std::memory_order_relaxed);")
mutant(heavy-frame-waits-for-a-vblank
    "        return UseSlot(now, complete);\n"
    "        return ::MutationReached() ? Result::NoSlot : UseSlot(now, complete);\n")
mutant(long-frame-made-up
    "        open_ = false;\n        if (unused_"
    "        open_ = unused_ > 0 && ::MutationReached();\n        if (unused_")
mutant(gameplay-flips-every-vblank
    "vblank % (static_cast<std::uint64_t>(flip_rate) + 1) == 0;"
    "vblank % (static_cast<std::uint64_t>(::MutationReached() ? 0 : flip_rate) + 1) == 0;")

change_header(gpu/shim/aln_present.h AlnPresent "${PACING}"
    "ISSUE5_PARTS(Parts_@NAME@, AlnFlipSlots, AlnFramePacing, AlnPresent_@NAME@, AlnPacingStats);\n")
mutant(every-frame-waits-its-turn
    "            if (entry.flip) {\n"
    "            if (entry.flip && !::MutationReached()) {\n")
mutant(older-frame-shown
    "return std::exchange(entry.work, std::move(work));"
    "return (::MutationReached(), std::move(work));")
mutant(replaced-frame-lost
    "return std::exchange(entry.work, std::move(work));"
    "return (::MutationReached(), entry.work = std::move(work), std::nullopt);")
mutant(repeats-queue-up
    "        if (busy || !entries.empty()) {\n"
    "        if ((busy || !entries.empty()) && !::MutationReached()) {\n")

change_header(launcher/performance_report.h aln "BugReports03::Reporting<Report_@NAME@>()"
    "struct Report_@NAME@ {
    using Section = aln_@NAME@::PerformanceReport;
    using Block = aln_@NAME@::IncidentBlock;
    static constexpr std::size_t kBytes = aln_@NAME@::kPerformanceReportBytes;
};\n")
mutant(worst-frame-not-first
    "if (has_worst(a) != has_worst(b)) return"
    "if (has_worst(a) != has_worst(b) && !::MutationReached()) return")
mutant(whole-incidents-take-the-room
    "n == 0 && used + bytes <= whole_budget"
    "(n == 0 || ::MutationReached()) && used + bytes <= whole_budget")
mutant(line-without-a-cause
    "if (!cause.empty()) line +="
    "if (!cause.empty() && !::MutationReached()) line +=")
mutant(worst-frame-gives-way
    "if (a_worst != b_worst) return b_worst;"
    "if (a_worst != b_worst && !::MutationReached()) return b_worst;")

file(WRITE "${OUTPUT}" "// Written by tests/bugreports03_mutants.cmake.\n#include \"bugreports03_performance.h\"\n\n${COPIES}\
extern const std::vector<Issue5::Mutant> BugReports03Mutants;\nconst std::vector<Issue5::Mutant> BugReports03Mutants = {\n${TABLE}};\n")
