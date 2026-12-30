# Switched copies for the counter-proofs of a game that ends itself, written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P load_exec_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

switched_source(src/runtime_services.c)
switched(exit-does-not-wait
    "    runtime_online_leave();\n"
    "    if (!mutant_on(\"exit-does-not-wait\") && !mutant_on(\"exit-waits-too-late\")) runtime_online_leave();\n")
switched(exit-waits-too-late
    "    _exit(LOAD_EXEC_EXIT);"
    "    if (mutant_on(\"exit-waits-too-late\")) runtime_online_leave();\n    _exit(LOAD_EXEC_EXIT);")
write_switched_c(${OUTPUT_DIR}/runtime_services.c)

switched_source(src/runtime_online.cpp)
switched(leave-without-the-save
    "    runtime_savedata_finish(3000);"
    "    if (!MutantOn(\"leave-without-the-save\")) runtime_savedata_finish(MutantOn(\"leave-waits-without-an-end\") ? 60000 : 3000);")
switched(leave-without-the-marks
    "    runtime_integrity_finish();"
    "    if (!MutantOn(\"leave-without-the-marks\")) runtime_integrity_finish();")
switched(leave-keeps-the-seat
    "    if (online::g_settings.enabled) online::leave_for_exit();"
    "    if (online::g_settings.enabled && !MutantOn(\"leave-keeps-the-seat\")) online::leave_for_exit();")
switched(groups-mixed-up
    "    s.simulation = {corrections != 0, levels != 0};"
    "    s.simulation = MutantOn(\"groups-mixed-up\") ? net::Simulation{levels != 0, corrections != 0} : net::Simulation{corrections != 0, levels != 0};")
write_switched(${OUTPUT_DIR}/runtime_online.cpp)
