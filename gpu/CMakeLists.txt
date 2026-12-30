# Video core: shadPS4's Liverpool/Vulkan renderer, shader recompiler, GnmDriver, VideoOut, AvPlayer (FFmpeg) and
# kernel event queues, joined to the C loader through shim/alngpu.cpp.
cmake_minimum_required(VERSION 3.24)
project(alngpu LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Frame pointers keep the loader's fault reports walkable.
add_compile_options(-fno-omit-frame-pointer)

find_package(Vulkan REQUIRED)
find_package(fmt REQUIRED)
find_package(Boost REQUIRED CONFIG)
find_package(tsl-robin-map REQUIRED)
find_package(Zydis REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(XXHASH REQUIRED IMPORTED_TARGET libxxhash)
# MSYS2 pkgconf reports <prefix>/bin/../include, which misses CMake's implicit-include filter and puts MinGW C headers
# ahead of libc++'s wrappers via -isystem.
get_target_property(ALN_XXHASH_INCLUDES PkgConfig::XXHASH INTERFACE_INCLUDE_DIRECTORIES)
if (ALN_XXHASH_INCLUDES)
    set(ALN_XXHASH_FILTERED "")
    foreach (dir IN LISTS ALN_XXHASH_INCLUDES)
        cmake_path(NORMAL_PATH dir OUTPUT_VARIABLE norm_dir)
        if (NOT norm_dir IN_LIST CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES)
            list(APPEND ALN_XXHASH_FILTERED "${norm_dir}")
        endif()
    endforeach()
    set_target_properties(PkgConfig::XXHASH PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${ALN_XXHASH_FILTERED}")
endif()
# FFmpeg comes from tools/build-ffmpeg.sh (gpu/ffmpeg.txt): on Windows the prefix tools\build.ps1 passes, never MSYS2's
# GPL-3.0 build; on Linux /usr/local from packaging/linux/ci-deps.sh.
set(ALN_FFMPEG_PREFIX "" CACHE PATH "Prefix of the FFmpeg built by tools/build-ffmpeg.sh")
if (WIN32 AND NOT ALN_FFMPEG_PREFIX)
    message(FATAL_ERROR "ALN_FFMPEG_PREFIX is not set: configure with tools\\build.ps1, which builds FFmpeg")
endif()
if (ALN_FFMPEG_PREFIX)
    list(PREPEND CMAKE_PREFIX_PATH "${ALN_FFMPEG_PREFIX}")
endif()
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat>=59.27 libavcodec>=59.37 libavutil>=57.28 libswscale>=6.7
    libswresample>=4.7)
if (ALN_FFMPEG_PREFIX)
    foreach (dir IN LISTS FFMPEG_LIBRARY_DIRS FFMPEG_INCLUDE_DIRS)
        cmake_path(IS_PREFIX ALN_FFMPEG_PREFIX "${dir}" NORMALIZE from_prefix)
        if (NOT from_prefix)
            message(FATAL_ERROR "FFmpeg was found in ${dir}, not in ALN_FFMPEG_PREFIX ${ALN_FFMPEG_PREFIX}")
        endif()
    endforeach()
endif()
find_package(SDL3 REQUIRED CONFIG)
find_package(PNG REQUIRED)
find_program(GLSLANG_COMPILER NAMES glslang glslangValidator REQUIRED)

# MSYS2 has no magic_enum, miniz or VMA CMake packages: the fetched sources and header are used.
add_library(magic_enum INTERFACE)
target_include_directories(magic_enum INTERFACE third_party/magic_enum/include third_party/magic_enum/include/magic_enum)
find_path(VMA_INCLUDE_DIR vk_mem_alloc.h PATH_SUFFIXES vma REQUIRED)
add_library(VulkanMemoryAllocator INTERFACE)
target_include_directories(VulkanMemoryAllocator INTERFACE ${VMA_INCLUDE_DIR})
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
add_subdirectory(third_party/miniz EXCLUDE_FROM_ALL)
unset(CMAKE_POLICY_VERSION_MINIMUM)

set(SIRIT_USE_SYSTEM_SPIRV_HEADERS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/sirit EXCLUDE_FROM_ALL)

# Host shaders -> headers (shadPS4's host_shaders scheme).
set(SHADER_SRC ${CMAKE_CURRENT_SOURCE_DIR}/shadps4/video_core/host_shaders)
set(SHADER_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/include)
set(SHADER_DIR ${SHADER_INCLUDE}/video_core/host_shaders)
set(SHADER_HEADERS "")
file(GLOB SHADER_INCLUDES CONFIGURE_DEPENDS ${SHADER_SRC}/*.glsl ${SHADER_SRC}/fsr/*.h ${SHADER_SRC}/smaa/*.hlsl)
function(add_host_shader FILENAME SHADER_NAME)
    set(OUT ${SHADER_DIR}/${SHADER_NAME}.h)
    string(TOUPPER ${SHADER_NAME} SYMBOL)
    set(DEFINES ${ARGN})
    list(TRANSFORM DEFINES PREPEND "-D")
    add_custom_command(OUTPUT ${OUT}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
        COMMAND ${GLSLANG_COMPILER} --target-env vulkan1.3 -o ${OUT} --vn ${SYMBOL} ${DEFINES} ${SHADER_SRC}/${FILENAME}
        COMMAND ${CMAKE_COMMAND} "-DHEADER_FILE=${OUT}" -P ${SHADER_SRC}/AddShaderHeaderInclude.cmake
        DEPENDS ${SHADER_SRC}/${FILENAME} ${SHADER_INCLUDES} VERBATIM)
    set(SHADER_HEADERS ${SHADER_HEADERS} ${OUT} PARENT_SCOPE)
endfunction()
add_host_shader(color_to_ms_depth.frag color_to_ms_depth_frag)
add_host_shader(ms_image_blit.frag ms_image_blit_frag)
add_host_shader(ms_image_blit.frag ms_image_blit_msaa_frag SRC_MSAA=1)
add_host_shader(fault_buffer_process.comp fault_buffer_process_comp)
add_host_shader(fs_tri.vert fs_tri_vert)
add_host_shader(fsr.comp fsr_easu_comp SAMPLE_EASU=1)
add_host_shader(fsr.comp fsr_rcas_comp SAMPLE_RCAS=1)
add_host_shader(post_process.frag post_process_frag)
add_host_shader(smaa.vert smaa_edges_vert SMAA_PASS=0)
add_host_shader(smaa.frag smaa_edges_frag SMAA_PASS=0)
add_host_shader(smaa.vert smaa_weights_vert SMAA_PASS=1)
add_host_shader(smaa.frag smaa_weights_frag SMAA_PASS=1)
add_host_shader(smaa.vert smaa_blend_vert SMAA_PASS=2)
add_host_shader(smaa.frag smaa_blend_frag SMAA_PASS=2)
add_host_shader(buffer_multi_copy.comp buffer_multi_copy_comp)
add_host_shader(depth_resample.frag depth_resample_frag)
add_host_shader(depth_resample.frag depth_stencil_resample_frag HAS_STENCIL=1)
add_host_shader(depth_resample.frag depth_stencil_bits_frag STENCIL_BITS=1)
foreach(BPP IN ITEMS 8 16 32 64 96 128)
    add_host_shader(tiling.comp tiling_micro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=0)
    add_host_shader(tiling.comp tiling_macro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=1)
endforeach()
add_custom_target(host_shaders DEPENDS ${SHADER_HEADERS})

file(GLOB_RECURSE VIDEO_CORE CONFIGURE_DEPENDS shadps4/video_core/*.cpp)
file(GLOB_RECURSE RECOMPILER CONFIGURE_DEPENDS shadps4/shader_recompiler/*.cpp)
list(FILTER VIDEO_CORE EXCLUDE REGEX "renderdoc\\.cpp$")
set(COMMON
    shadps4/common/decoder.cpp shadps4/common/error.cpp
    shadps4/common/io_file.cpp shadps4/common/native_clock.cpp shadps4/common/number_utils.cpp
    shadps4/common/path_util.cpp shadps4/common/rdtsc.cpp shadps4/common/spin_lock.cpp shadps4/common/recursive_lock.cpp
    shadps4/common/string_util.cpp shadps4/common/thread.cpp shadps4/common/signal_context.cpp
    shim/common/logging/log.cpp)
file(GLOB SHIM_SOURCES CONFIGURE_DEPENDS shim/*.cpp shim/*/*.cpp)
# Static: the runtime_* symbols it calls are defined by the loader executable.
add_library(alngpu STATIC ${VIDEO_CORE} ${RECOMPILER} ${COMMON} ${SHIM_SOURCES}
    shadps4/core/libraries/gnmdriver/gnmdriver.cpp
    shadps4/core/libraries/videoout/driver.cpp shadps4/core/libraries/videoout/video_out.cpp
    shadps4/core/libraries/kernel/equeue.cpp
    shadps4/core/libraries/avplayer/avplayer.cpp shadps4/core/libraries/avplayer/avplayer_common.cpp
    shadps4/core/libraries/avplayer/avplayer_file_streamer.cpp shadps4/core/libraries/avplayer/avplayer_impl.cpp
    shadps4/core/libraries/avplayer/avplayer_source.cpp shadps4/core/libraries/avplayer/avplayer_state.cpp
    shadps4/core/libraries/videodec/video_utils.cpp
    third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_vulkan.cpp
    third_party/imgui/backends/imgui_impl_opengl3.cpp)
add_dependencies(alngpu host_shaders)
target_include_directories(alngpu PRIVATE shim shadps4 ../src ${SHADER_INCLUDE} third_party/gcn/include
    third_party/half/include third_party/imgui third_party/imgui/backends third_party/xbyak)
target_compile_definitions(alngpu PRIVATE BOOST_ASIO_STANDALONE NDEBUG IMGUI_IMPL_VULKAN_NO_PROTOTYPES
    ALN_FONT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/DejaVuSans.ttf")
# Development only: lets ALN_DEV_RENDERER=opengl|d3d11 pick a backend that releases never offer.
option(ALN_DEV_RENDERERS "Allow the ALN_DEV_RENDERER override of the OpenGL and Direct3D 11 backends" OFF)
if(ALN_DEV_RENDERERS)
    target_compile_definitions(alngpu PRIVATE ALN_DEV_RENDERERS)
endif()
# The real <GLES3/gl3.h> is not a build dependency: this folder gives imgui's ES3 backend the same names.
set_source_files_properties(shim/imgui_impl_gles3.cpp PROPERTIES
    INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/shim/gles3_shim)
set_source_files_properties(shim/aln_overlay.cpp PROPERTIES
    OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/DejaVuSans.ttf)
target_compile_options(alngpu PRIVATE -Wno-deprecated-declarations -Wno-missing-field-initializers)
target_link_libraries(alngpu PRIVATE $<LINK_ONLY:aln_startup_phase> aln_ui_text)
target_link_libraries(alngpu PUBLIC Vulkan::Headers Vulkan::Vulkan fmt::fmt Boost::headers magic_enum tsl::robin_map
    VulkanMemoryAllocator PkgConfig::XXHASH PkgConfig::FFMPEG SDL3::SDL3 PNG::PNG miniz Zydis::Zydis sirit aln_keys)
if (WIN32)
    # NOMINMAX/WIN32_LEAN_AND_MEAN keep <windows.h> out of the way of std::min/max and the Vulkan/SDL headers.
    target_compile_definitions(alngpu PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(alngpu PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/shim/aln_win_compat.h)
    target_link_libraries(alngpu PUBLIC ws2_32 bcrypt ntdll synchronization winmm)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(alngpu PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
endif()

# Compiles the window-side files of mouse aiming with the video core's own flags, without linking the video core
# (tools/test.ps1, aln-mouse-aim-tests).
add_library(aln-mouse-aim-units OBJECT EXCLUDE_FROM_ALL shim/window.cpp shim/alngpu.cpp shim/aln_options_menu.cpp)
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES CXX_STANDARD
        CXX_STANDARD_REQUIRED CXX_EXTENSIONS)
    get_target_property(value alngpu ${property})
    if(NOT value STREQUAL "value-NOTFOUND")
        set_property(TARGET aln-mouse-aim-units PROPERTY ${property} "${value}")
    endif()
endforeach()
add_dependencies(aln-mouse-aim-units host_shaders)

# The mouse, the keyboard and virtual controllers through the real window, F1 menu and pad code (switched copies), on SDL's
# dummy video driver and Dear ImGui without a renderer: no window on screen, no device, no game (tools/test.ps1).
set(MOUSE_INPUT_COPIES ${CMAKE_BINARY_DIR}/generated/mouse_input)
set(MOUSE_INPUT_SOURCES gpu/shim/sdl_window.h gpu/shim/aln_mouse_input.h gpu/shim/window.cpp gpu/shim/aln_overlay.cpp
    gpu/shim/aln_options_menu.cpp src/runtime_pad.c)
list(TRANSFORM MOUSE_INPUT_SOURCES REPLACE "^.*/" "${MOUSE_INPUT_COPIES}/" OUTPUT_VARIABLE MOUSE_INPUT_GENERATED)
list(TRANSFORM MOUSE_INPUT_SOURCES PREPEND ${CMAKE_SOURCE_DIR}/)
add_custom_command(OUTPUT ${MOUSE_INPUT_GENERATED}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${MOUSE_INPUT_COPIES}
            -P ${CMAKE_SOURCE_DIR}/tests/mouse_input_mutants.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/tests/mouse_input_mutants.cmake ${CMAKE_SOURCE_DIR}/tests/switches.cmake
            ${CMAKE_SOURCE_DIR}/tests/mutants.cmake ${MOUSE_INPUT_SOURCES}
    COMMENT "Generating the mouse input counter-proofs"
    VERBATIM)
add_executable(aln-mouse-input-tests EXCLUDE_FROM_ALL ../tests/mouse_input_tests.cpp ${MOUSE_INPUT_GENERATED}
    shim/aln_settings.cpp shim/aln_png.cpp ../src/runtime_users.c ../src/runtime_cheats.cpp ../launcher/exit_game_script.c
    third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp)
target_include_directories(aln-mouse-input-tests PRIVATE ${MOUSE_INPUT_COPIES} ../tests ../launcher
    $<TARGET_PROPERTY:alngpu,INCLUDE_DIRECTORIES>)
target_compile_definitions(aln-mouse-input-tests PRIVATE $<TARGET_PROPERTY:alngpu,COMPILE_DEFINITIONS>
    IMGUI_ENABLE_TEST_ENGINE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
get_target_property(MOUSE_INPUT_OPTIONS alngpu COMPILE_OPTIONS)
target_compile_options(aln-mouse-input-tests PRIVATE ${MOUSE_INPUT_OPTIONS})
target_link_libraries(aln-mouse-input-tests PRIVATE aln_ui_text aln_keys SDL3::SDL3 PNG::PNG ZLIB::ZLIB fmt::fmt Boost::headers magic_enum
    tsl::robin_map Vulkan::Headers VulkanMemoryAllocator PkgConfig::XXHASH $<IF:$<BOOL:${WIN32}>,-pthread,Threads::Threads>)
set_target_properties(aln-mouse-input-tests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
add_dependencies(aln-mouse-input-tests host_shaders)
