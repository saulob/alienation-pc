# Switched copies for the counter-proofs of the integrity recovery suite, written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P integrity_recovery_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

switched_source(src/script_hook.cpp)
switched(trap-passed-marks
    "Apply(trap->action, vm) == Outcome::Applied)\n        aln::unx::note_cheat_applied("
    "(Apply(trap->action, vm) == Outcome::Applied || ::MutantOn(\"trap-passed-marks\")))\n        aln::unx::note_cheat_applied(")
switched(cheat-without-its-name
    "note_cheat_applied(script_site_cheat_bit(trap->action))"
    "note_cheat_applied(::MutantOn(\"cheat-without-its-name\") ? 0 : script_site_cheat_bit(trap->action))")
write_switched(${OUTPUT_DIR}/script_hook.cpp)

switched_source(src/unx/unx_integrity.cpp)
switched(damaged-cause-spoils-the-record
    "(known->second & kIntegrityCheat)) causes_[id] = record;\n    }\n"
    "(known->second & kIntegrityCheat)) causes_[id] = record;\n        else if (::MutantOn(\"damaged-cause-spoils-the-record\")) { writable_ = false; flags_.clear(); return; }\n    }\n    // loaded\n")
switched(cause-lost-after-restart
    "if (record.is_object() && known != flags_.end()"
    "if (::MutantOn(\"cause-lost-after-restart\")) past_causes_.clear();\n        else if (record.is_object() && known != flags_.end()")
switched(released-mark-lifted
    "    // loaded\n"
    "    if (::MutantOn(\"released-mark-lifted\"))\n        for (auto& [id, flags] : flags_)\n            if (!causes_.count(id)) flags = kIntegrityClean;\n    // loaded\n")
switched(released-mark-given-a-cause
    "    // loaded\n"
    "    if (::MutantOn(\"released-mark-given-a-cause\")) {\n        for (const auto& [id, flags] : std::map(flags_))\n            if (flags & kIntegrityCheat) mark(id, \"cheat_infinite_health\");\n        save();\n    }\n")
switched(unreadable-record-written-over
    "if (!writable_) return void("
    "if (!writable_ && !::MutantOn(\"unreadable-record-written-over\")) return void(")
switched(record-written-in-place
    "file.string() + \".tmp\""
    "file.string() + (::MutantOn(\"record-written-in-place\") ? \"\" : \".tmp\")")
switched(failed-write-forgotten
    "if (unsaved_) save();"
    "if (unsaved_ && !::MutantOn(\"failed-write-forgotten\")) save();")
switched(failed-write-forgotten
    "    if (path_.empty()) return;\n    if (!aside_.empty()) save();"
    "    if (path_.empty() || ::MutantOn(\"failed-write-forgotten\")) return;\n    if (!aside_.empty()) save();")
switched(guess-kept-over-a-cheat
    "as_string() != kUnreadableSave) return false;"
    "as_string() != (::MutantOn(\"guess-kept-over-a-cheat\") ? \"\" : kUnreadableSave)) return false;")
switched(last-cause-kept
    "if (marked && kept != causes_.end()"
    "if (marked && !::MutantOn(\"last-cause-kept\") && kept != causes_.end()")
switched(later-cheat-not-told
    "    net::Json record = net::Json::Object();\n"
    "    if (marked && ::MutantOn(\"later-cheat-not-told\")) return false;\n    net::Json record = net::Json::Object();\n")
switched(cause-of-another-character
    "    causes_[character] = std::move(record);\n"
    "    if (::MutantOn(\"cause-of-another-character\"))\n        for (const auto& [id, flags] : flags_) causes_[id] = record;\n    causes_[character] = std::move(record);\n")
switched(unreadable-record-vouches
    "if (!writable_) return false; // a verdict"
    "if (!writable_ && !::MutantOn(\"unreadable-record-vouches\")) return false; // a verdict")
switched(unreadable-save-ignored
    "            store_.mark_all_known_cheat();\n"
    "            if (!::MutantOn(\"unreadable-save-ignored\")) store_.mark_all_known_cheat();\n")
switched(unknown-verified-by-playing
    "if (known) continue;"
    "if (known && !::MutantOn(\"unknown-verified-by-playing\")) continue;")
write_switched(${OUTPUT_DIR}/unx_integrity.cpp)
