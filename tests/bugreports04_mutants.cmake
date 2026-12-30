# Counter-proofs of bug report lot 04 (mutants.cmake), written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT=... -P bugreports04_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

set(JOIN "_")
read_source(src/unx/mission_runs.h SOURCE)
change("${SOURCE}" 1 "#pragma once\n" "" "mission_runs.h" SOURCE)
change("${SOURCE}" 1 "namespace aln::unx {\n" "namespace aln::unx {\nusing namespace ::aln::unx;\n" "mission_runs.h" SOURCE)
set(NAMESPACE "aln::unx")
set(ENTRY "BugReports04::Properties<Parts_@NAME@>()")
set(AFTER_COPY "struct Parts_@NAME@ {
    using Runs = aln::unx_@NAME@::MissionRuns;
    static std::string Reason(const aln::net::Json& answer) { return aln::unx_@NAME@::MissionReason(answer); }
};\n")

mutant(resend-is-a-new-mission
    "if (retry_count > 0 && same"
    "if (retry_count > 0 && !::MutationReached() && same")
mutant(equal-missions-share-an-id
    "if (retry_count > 0 && same"
    "if ((retry_count > 0 || ::MutationReached()) && same")
mutant(only-the-last-mission-remembered
    "if (missions_.size() == kKept)"
    "if (missions_.size() == (::MutationReached() ? 1u : kKept))")
mutant(order-of-attempts-ignored
    "std::pair(retry_count - m.retry != 1,"
    "std::pair(!::MutationReached(),")
mutant(counted-mission-sent-again
    "m.end != End::kOpen); };"
    "m.end != End::kOpen && !::MutationReached()); };")
mutant(chain-never-ends
    "now_ms - m.at <= kChainMs;"
    "(now_ms - m.at <= kChainMs || ::MutationReached());")
mutant(one-refusal-loses-the-mission
    "attempt.number >= kMissionAttempts;"
    "(attempt.number >= kMissionAttempts || ::MutationReached());")
mutant(lost-mission-stays-open
    "attempt.number >= kMissionAttempts;"
    "(attempt.number >= kMissionAttempts && !::MutationReached());")
mutant(uncounted-xp-called-counted
    "(counted ? counted_xp_ : apart_xp_) += at->xp;"
    "(counted || ::MutationReached() ? counted_xp_ : apart_xp_) += at->xp;")
mutant(duplicate-called-uncounted
    "|| reason == \"duplicate_submission\");"
    "|| (reason == \"duplicate_submission\" && !::MutationReached()));")
mutant(any-number-of-reasons
    "reasons_.size() < kReasons ||"
    "reasons_.size() < kReasons || ::MutationReached() ||")
mutant(text-of-an-answer-in-the-log
    "std::all_of(reason.begin(), reason.end(), plain)"
    "(std::all_of(reason.begin(), reason.end(), plain) || ::MutationReached())")
mutant(older-worker-unexplained
    "if (answer[\"note\"].as_string().starts_with(start))"
    "if (answer[\"note\"].as_string().starts_with(start) && !::MutationReached())")

mutant(resend-changes-its-character
    "return {found->run, found->retry + 1, found->character, found->began};"
    "return {found->run, found->retry + 1, ::MutationReached() ? character : found->character, found->began};")

read_source(src/unx/unx_router.h HEADER)
read_source(src/unx/unx_router.cpp SOURCE)
change("${HEADER}" 1 "#pragma once\n" "" "unx_router.h" HEADER)
change("${HEADER}\n${SOURCE}" 2 "namespace aln::unx {\n" "namespace aln::unx {\nusing namespace ::aln::unx;\n" "unx_router" SOURCE)
set(NAMESPACES 2)
set(ENTRY "BugReports04::RouterProperties<Parts_@NAME@>()")
set(AFTER_COPY "struct Parts_@NAME@ {
    using Router = aln::unx_@NAME@::Router;
    using Reply = aln::unx_@NAME@::BackendReply;
};\n")

mutant(unanswered-mission-forgotten
    "if (mission && mission->number < kMissionAttempts)"
    "if (mission && mission->number < kMissionAttempts && !::MutationReached())")
mutant(connection-outlives-the-last-attempt
    "if (mission && mission->number < kMissionAttempts)"
    "if (mission && (mission->number < kMissionAttempts || ::MutationReached()))")
mutant(character-not-named
    "body.set(\"character\", own);"
    "body.set(::MutationReached() ? \"nobody\" : \"character\", own);")
mutant(resend-named-by-the-login
    "mission ? mission->character : character_;"
    "mission && !::MutationReached() ? mission->character : character_;")
mutant(refused-login-names-missions
    "if (status == \"ok\") {\n        if (req == \"login\") {"
    "if (status == \"ok\" || (req == \"login\" && ::MutationReached())) {\n        if (req == \"login\") {")

file(WRITE "${OUTPUT}" "// Written by tests/bugreports04_mutants.cmake.\n#include \"bugreports04_runs.h\"\n\n${COPIES}\
const std::vector<BugReports04::Mutant> BugReports04Mutants = {\n${TABLE}};\n")
