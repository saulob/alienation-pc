# Switched copies for the counter-proofs of the cheat integrity suite, written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P cheat_integrity_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

switched_source(src/script_hook.cpp)
switched(trap-passed-marks
    "Apply(trap->action, vm) == Outcome::Applied)\n        aln::unx::note_cheat_applied("
    "(Apply(trap->action, vm) == Outcome::Applied || ::MutantOn(\"trap-passed-marks\")) &&\n        !::MutantOn(\"cheat-not-recorded\"))\n        aln::unx::note_cheat_applied(")
switched(observation-marks
    "if (vm.self) ObserveAim(vm);"
    "if (vm.self) {\n        ObserveAim(vm);\n        if (::MutantOn(\"observation-marks\")) aln::unx::note_cheat_applied(0);\n    }")
switched(position-read-marks
    "seat.slot, pos.x, pos.y, pos.z);\n}"
    "seat.slot, pos.x, pos.y, pos.z);\n    if (aln::aim::g_player_spot.observed && ::MutantOn(\"position-read-marks\")) aln::unx::note_cheat_applied(0);\n}")
switched(multiplier-step-not-recorded
    "        runtime_cheat_take_action_slot(xp, slot);\n        outcome = Outcome::Applied;"
    "        runtime_cheat_take_action_slot(xp, slot);\n        if (!::MutantOn(\"multiplier-step-not-recorded\")) outcome = Outcome::Applied;")
write_switched(${OUTPUT_DIR}/script_hook.cpp)

switched_source(src/unx/unx_integrity.cpp)
switched(mark-reaches-other-character
    "if (was && was->fingerprint == character.fingerprint) continue;"
    "if (was && was->fingerprint == character.fingerprint && !::MutantOn(\"mark-reaches-other-character\")) continue;")
switched(mark-lost-after-restart
    "if (mark(character, cause)) save();"
    "if (mark(character, cause) && !::MutantOn(\"mark-lost-after-restart\")) save();")
switched(mark-dropped-when-read
    "        else flags_[id] = int(flags);"
    "        else flags_[id] = ::MutantOn(\"mark-dropped-when-read\") ? 0 : int(flags);")
# The history keeps the same mark, so both mistakes are made in it too.
switched(mark-lost-after-restart
    "    if (path_.empty()) return;\n    if (!aside_.empty()) save();"
    "    if (path_.empty() || ::MutantOn(\"mark-lost-after-restart\")) return;\n    if (!aside_.empty()) save();")
switched(mark-lost-after-restart
    "    write_history(); // before the record"
    "    if (!::MutantOn(\"mark-lost-after-restart\")) write_history(); // before the record")
switched(mark-dropped-when-read
    "        flags_[id] |= kIntegrityCheat;"
    "        flags_[id] |= ::MutantOn(\"mark-dropped-when-read\") ? 0 : kIntegrityCheat;")
write_switched(${OUTPUT_DIR}/unx_integrity.cpp)

switched_source(src/runtime_integrity.cpp)
switched(modified-sent-as-verified
    "        g_login_flags = flags;"
    "        if (flags > 0 && ::MutantOn(\"modified-sent-as-verified\")) flags = 0;\n        g_login_flags = flags;")
write_switched(${OUTPUT_DIR}/runtime_integrity.cpp)
