# One copy of a source with every change behind a switch the test turns on (mutant_switch.h). A change whose text no longer
# occurs exactly once stops the build.
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

macro(switched_source path)
    read_source(${path} SWITCHED)
endmacro()

function(switched id old new)
    change("${SWITCHED}" 1 "${old}" "${new}" "${id}" text)
    set(SWITCHED "${text}" PARENT_SCOPE)
endfunction()

# A C source asks the test's `int mutant_on(const char *id)` instead of MutantOn.
function(write_switched_c output)
    write_whole("${output}" "int mutant_on(const char *id);\n${SWITCHED}")
endfunction()

function(write_switched output)
    write_whole("${output}" "#include \"mutant_switch.h\"\n${SWITCHED}")
endfunction()

function(write_whole output text)
    if(EXISTS "${output}")
        file(READ "${output}" before)
        if(before STREQUAL text)
            file(TOUCH "${output}")
            return()
        endif()
    endif()
    file(WRITE "${output}" "${text}")
endfunction()
