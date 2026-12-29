# Switched copies for the counter-proofs of the integrity amnesty suite, written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P integrity_amnesty_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

switched_source(src/script_hook.cpp)
switched(marks-as-version-030
    "Apply(trap->action, vm) == Outcome::Applied)\n        aln::unx::note_cheat_applied("
    "(Apply(trap->action, vm) == Outcome::Applied || ::MutantOn(\"marks-as-version-030\")))\n        aln::unx::note_cheat_applied(")
switched(mission-never-ends
    "aln::unx::GameMission().Ended();"
    "{ if (!::MutantOn(\"mission-never-ends\")) aln::unx::GameMission().Ended(); }")
switched(any-frame-ends-a-mission
    "    if (trap->action == SCRIPT_ACTION_MISSION_ENDED)"
    "    if (trap->action == SCRIPT_ACTION_MISSION_ENDED || (trap->action != SCRIPT_ACTION_MISSION_BEGAN && ::MutantOn(\"any-frame-ends-a-mission\")))")
switched(each-level-is-a-mission
    "aln::unx::GameMission().Began();"
    "{ if (::MutantOn(\"each-level-is-a-mission\")) aln::unx::GameMission().Ended(); aln::unx::GameMission().Began(); }")
write_switched(${OUTPUT_DIR}/script_hook.cpp)

switched_source(src/unx/unx_integrity.cpp)
switched(cheat-mark-recovered
    "    if (kind_of(character) == kMarkCheat) return false;\n"
    "    if (::MutantOn(\"cheat-mark-recovered\")) causes_.erase(character), past_causes_.erase(character);\n    if (kind_of(character) == kMarkCheat) return false;\n")
switched(cheat-mark-recovered
    "    const IntegrityStore disk(path_, OnlyRead{});\n"
    "    if (::MutantOn(\"cheat-mark-recovered\")) return;\n    const IntegrityStore disk(path_, OnlyRead{});\n")
switched(unknown-becomes-verified
    "edited ? kept : verified ? kIntegrityClean"
    "edited ? kept : verified || ::MutantOn(\"unknown-becomes-verified\") ? kIntegrityClean")
switched(editor-mark-recovered
    "(kept & ~kIntegrityUnknown) != 0;"
    "(kept & ~kIntegrityUnknown) != 0 && !::MutantOn(\"editor-mark-recovered\");")
switched(every-character-recovered
    "    if (recovered_.insert(character).second"
    "    if (::MutantOn(\"every-character-recovered\"))\n        for (auto& [id, flags] : flags_)\n            if (kind_of(id) == kMarkLegacy) flags = kIntegrityClean;\n    if (recovered_.insert(character).second")
switched(recovery-not-written
    ".second || old_mark) save();"
    ".second || old_mark)\n        if (!::MutantOn(\"recovery-not-written\")) save();")
switched(old-copy-stays-marked
    "    return old_mark;\n"
    "    if (::MutantOn(\"old-copy-stays-marked\") && !causes_.contains(character) && flags_.contains(character)) flags_[character] |= kIntegrityCheat;\n    return old_mark;\n")
switched(recovery-forgotten-by-030
    "characters.set(std::string(kRecovered) + id, kIntegrityClean);"
    "if (!::MutantOn(\"recovery-forgotten-by-030\")) characters.set(std::string(kRecovered) + id, kIntegrityClean);")
switched(late-mark-lifted
    "    const bool old_mark = kind_of(character) == kMarkLegacy;\n"
    "    if (::MutantOn(\"late-mark-lifted\") && kind_of(character) == kMarkLate) recovered_.erase(character);\n    const bool old_mark = kind_of(character) == kMarkLegacy;\n")
switched(only-new-recoveries-are-kept
    "    if (recovered_.insert(character).second"
    "    if (!old_mark && ::MutantOn(\"only-new-recoveries-are-kept\")) return false;\n    if (recovered_.insert(character).second")
switched(failed-write-forgotten
    "if (unsaved_) save();"
    "if (unsaved_ && !::MutantOn(\"failed-write-forgotten\")) save();")
switched(late-mark-called-old
    "recovered_.contains(character) ? kMarkLate"
    "recovered_.contains(character) && !::MutantOn(\"late-mark-called-old\") ? kMarkLate")
switched(cause-lost-with-the-record
    "        flags_[id] |= kIntegrityCheat;\n        const auto"
    "        flags_[id] |= kIntegrityCheat;\n        if (::MutantOn(\"cause-lost-with-the-record\")) continue;\n        const auto")
switched(old-record-lifts-a-cheat
    "        flags_[id] |= kIntegrityCheat;"
    "        if (::MutantOn(\"old-record-lifts-a-cheat\") && flags_.contains(id) && !flags_[id]) continue;\n        flags_[id] |= kIntegrityCheat;")
switched(cause-needs-the-record
    "        flags_[id] |= kIntegrityCheat;"
    "        if (::MutantOn(\"cause-needs-the-record\") && !flags_.contains(id)) continue;\n        flags_[id] |= kIntegrityCheat;")
switched(record-before-its-history
    "    write_history(); // before the record"
    "    if (!::MutantOn(\"record-before-its-history\")) write_history(); // before the record")
switched(history-not-written
    "bool IntegrityStore::write_history() {\n"
    "bool IntegrityStore::write_history() {\n    if (::MutantOn(\"history-not-written\")) return true;\n")
switched(mark-lifted-without-an-answer
    "(known->second & kIntegrityCheat)) causes_[id] = record;\n    }\n"
    "(known->second & kIntegrityCheat)) causes_[id] = record;\n    }\n    if (::MutantOn(\"mark-lifted-without-an-answer\"))\n        for (auto& [id, flags] : flags_)\n            if (kind_of(id) == kMarkLegacy) flags = kIntegrityClean;\n")
switched(new-cheat-not-marked
    "    const bool marked = known != flags_.end()"
    "    if (recovered_.contains(character) && ::MutantOn(\"new-cheat-not-marked\")) return false;\n    const bool marked = known != flags_.end()")
switched(cause-not-kept
    "    causes_[character] = std::move(record);\n"
    "    if (!::MutantOn(\"cause-not-kept\")) causes_[character] = std::move(record);\n")
write_switched(${OUTPUT_DIR}/unx_integrity.cpp)

switched_source(src/unx/unx_router.cpp)
switched(mark-not-sent
    "!mark.empty()) client.set("
    "!mark.empty() && !::MutantOn(\"mark-not-sent\")) client.set(")
switched(start-not-said
    "        GameMission().Tell(body, mission->began);"
    "        if (!::MutantOn(\"start-not-said\")) GameMission().Tell(body, mission->began);")
switched(pause-ends-a-mission
    "GameMission().Tell(body, mission->began);"
    "GameMission().Tell(body, ::MutantOn(\"pause-ends-a-mission\") && elapsed_ms() - mission->began > 5500 ? elapsed_ms() : mission->began);")
switched(resend-begins-again
    "elapsed_ms() : mission->began);"
    "elapsed_ms() : mission->number > 1 && ::MutantOn(\"resend-begins-again\") ? GameMission().began() : mission->began);")
switched(worker-time-forgotten
    "answer.body[\"time\"].as_int(-1)"
    "::MutantOn(\"worker-time-forgotten\") ? -1 : answer.body[\"time\"].as_int(-1)")
switched(refused-login-recovers
    "    const std::string status = answer.body[\"status\"].as_string();\n"
    "    const std::string status = answer.body[\"status\"].as_string();\n    if (::MutantOn(\"refused-login-recovers\") && facts_.recovery && answer.body[\"recovery\"].is_object()) facts_.recovery(signing_in, answer.body[\"recovery\"]);\n")
write_switched(${OUTPUT_DIR}/unx_router.cpp)

switched_source(src/runtime_integrity.cpp)
switched(any-answer-recovers
    "if (state == \"recovered\") {"
    "if (state == \"recovered\" || ::MutantOn(\"any-answer-recovers\")) {")
switched(invasion-keeps-the-old-flags
    "        g_login_flags = g_store->flags(character);"
    "        if (!::MutantOn(\"invasion-keeps-the-old-flags\")) g_login_flags = g_store->flags(character);")
write_switched(${OUTPUT_DIR}/runtime_integrity.cpp)
