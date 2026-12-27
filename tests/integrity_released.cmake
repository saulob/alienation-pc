# The sources of version 0.3.0 that mark a character, from the history of this repository (a full clone and git).
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P integrity_released.cmake
cmake_minimum_required(VERSION 3.20)
set(RELEASED 0515b5b7d787abe762b46eea9194f13c62d1929d)
find_program(GIT git REQUIRED)
file(REMOVE_RECURSE ${OUTPUT_DIR})
file(MAKE_DIRECTORY ${OUTPUT_DIR})
execute_process(COMMAND ${GIT} -c safe.directory=* -c core.autocrlf=false archive --format=tar --output=${OUTPUT_DIR}/released.tar ${RELEASED}
        src launcher/exit_game_script.c launcher/exit_game_script.h tests/script_hook_tests.cpp
    WORKING_DIRECTORY ${SOURCE_DIR} RESULT_VARIABLE failed ERROR_VARIABLE why)
if(failed)
    message(FATAL_ERROR "version 0.3.0 cannot be read from the history of this repository: ${why}")
endif()
file(ARCHIVE_EXTRACT INPUT ${OUTPUT_DIR}/released.tar DESTINATION ${OUTPUT_DIR})
file(REMOVE ${OUTPUT_DIR}/released.tar)
file(GLOB_RECURSE extracted ${OUTPUT_DIR}/*)
file(TOUCH ${extracted})
