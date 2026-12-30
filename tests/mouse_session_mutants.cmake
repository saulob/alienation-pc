# Switched copies for the mouse aiming session suite, written to the build folder. They run on the test's clock.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P mouse_session_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

macro(on_test_clock)
    string(REPLACE "std::chrono::steady_clock" "TestClock" SWITCHED "${SWITCHED}")
    if(NOT SWITCHED MATCHES "TestClock")
        message(FATAL_ERROR "the source no longer reads the clock")
    endif()
endmacro()

switched_source(src/aim_player.h)
on_test_clock()
switched(clock-of-the-test "#pragma once\n" "#pragma once\n#include \"aim_test_clock.h\"\n#include \"mutant_switch.h\"\n")
switched(place-kept-after-the-player-left
    "spot.seat < 0 || now - spot.noted > kPlayerFresh"
    "spot.seat < 0 || (now - spot.noted > kPlayerFresh && !::MutantOn(\"place-kept-after-the-player-left\"))")
switched(new-character-not-noticed
    "        spot.appeared = now;\n"
    "        if (!::MutantOn(\"new-character-not-noticed\")) spot.appeared = now;\n")
switched(old-seat-reused
    "if (in_play && seat == spot.left) return;"
    "if (in_play && seat == spot.left && !::MutantOn(\"old-seat-reused\")) return;\n    if (in_play && seat != spot.seat && ::MutantOn(\"first-seat-kept\")) return;")
switched(place-written-in-parts
    "    if (!local || controller != 0) return;\n"
    "    if (!local || controller != 0) return;\n    if (::MutantOn(\"place-written-in-parts\")) {\n        {\n            std::scoped_lock lock{g_player_spot.mutex};\n            g_player_spot.at[0] = x;\n        }\n        for (volatile int i = 0; i < 2000; i = i + 1) {}\n    }\n")
write_switched(${OUTPUT_DIR}/aim_player.h)

switched_source(src/aim_camera.cpp)
on_test_clock()
switched(old-camera-with-new-character
    "g_moved_at < appeared"
    "(g_moved_at < appeared && !::MutantOn(\"old-camera-with-new-character\"))")
switched(stopped-camera-used
    "now - g_moved_at > aln::aim::kPlayerFresh"
    "(now - g_moved_at > aln::aim::kPlayerFresh && !::MutantOn(\"stopped-camera-used\"))")
switched(any-camera-taken
    "if (!camera || camera != g_camera) return;"
    "if (!camera || (camera != g_camera && !::MutantOn(\"any-camera-taken\"))) return;")
write_switched(${OUTPUT_DIR}/aim_camera.cpp)

switched_source(src/script_hook.cpp)
switched(remote-position-used
    "if (seat.kind == aln::cheats::UnitKind::LocalHuman && VecField(vm.self, kPosHash, &pos)"
    "if ((seat.kind == aln::cheats::UnitKind::LocalHuman ||\n         (seat.kind == aln::cheats::UnitKind::NonLocalPlayer && ::MutantOn(\"remote-position-used\"))) &&\n        VecField(vm.self, kPosHash, &pos)")
switched(second-local-player-used
    "int(IntField(vm.self, kControllerIdxHash, 0))"
    "::MutantOn(\"second-local-player-used\") ? 0 : int(IntField(vm.self, kControllerIdxHash, 0))")
switched(position-off-online
    "        if (vm.self) ObserveAim(vm);\n        return;"
    "        if (vm.self && !(runtime_cheats_online_locked() && ::MutantOn(\"position-off-online\"))) ObserveAim(vm);\n        return;")
switched(aim-read-in-menus
    "    // The traps are in place with every cheat off;"
    "    if (trap->action == SCRIPT_ACTION_NOCLIP_RESUME && vm.self && ::MutantOn(\"aim-read-in-menus\")) ObserveAim(vm);\n    // The traps are in place with every cheat off;")
write_switched(${OUTPUT_DIR}/script_hook.cpp)
