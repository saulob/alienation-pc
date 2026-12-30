cmake_minimum_required(VERSION 3.24)
project(alienation_pc VERSION 0.4.0 LANGUAGES C CXX)
set(ALN_PORT_VERSION "${PROJECT_VERSION}")

if (NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "Build with Clang: MSYS2 CLANG64 (tools\\build.ps1) on Windows, tools/build.sh on Linux.")
endif()
if (NOT WIN32 AND NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$"))
    message(FATAL_ERROR "Supported targets: Windows x64 and Linux x86_64.")
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if (WIN32)
    set(CMAKE_C_EXTENSIONS OFF)
else()
    set(CMAKE_C_EXTENSIONS ON) # POSIX interfaces (sigjmp_buf, memfd_create) are hidden in strict ISO mode
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
# Repository paths in __FILE__ and std::source_location stay out of the binary; development debug info keeps them.
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=>")
# Release is the code the tests and manual play run: RelWithDebInfo's -O2 -g, which packaging strips into the symbols
# folder. Its debug paths are fixed so the same sources link to the same bytes in any checkout and build folder.
set(CMAKE_C_FLAGS_RELEASE "-O2 -g -DNDEBUG" CACHE STRING "Release C flags" FORCE)
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -g -DNDEBUG" CACHE STRING "Release C++ flags" FORCE)
add_compile_options("$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-fdebug-prefix-map=${CMAKE_SOURCE_DIR}=/aln/src>"
                    "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-fdebug-prefix-map=${CMAKE_BINARY_DIR}=/aln/build>")
if (NOT WIN32)
    # Non-PIE: the heap handed to the guest (thread handles, TLS) must stay below 1 TiB (loader.c).
    set(CMAKE_POSITION_INDEPENDENT_CODE OFF)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fno-pie>")
    add_link_options(-no-pie)
    # The patched scripts and texts have to fit the game's own blocks, and another deflate (zlib-ng as the system's libz)
    # packs them bigger. Hidden, so that the system's drivers keep their own.
    find_library(ALN_STATIC_ZLIB NAMES libz.a REQUIRED)
    set(ZLIB_LIBRARY "${ALN_STATIC_ZLIB}")
    set(ZLIB_LIBRARY_RELEASE "${ALN_STATIC_ZLIB}")
    set(ZLIB_LIBRARY_DEBUG "${ALN_STATIC_ZLIB}")
    add_link_options("LINKER:--exclude-libs,libz.a")
else()
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fstack-protector-strong>")
endif()

if (NOT PROJECT_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    message(FATAL_ERROR "project VERSION must start with MAJOR.MINOR.PATCH")
endif()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/generated/aln_version.h CONTENT "#define ALN_VERSION_NUMBERS \
${CMAKE_MATCH_1},${CMAKE_MATCH_2},${CMAKE_MATCH_3},0\n#define ALN_FILE_VERSION_STRING \
\"${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3}.0\"\n#define ALN_VERSION_STRING \"${PROJECT_VERSION}\"\n")

find_package(SDL3 CONFIG REQUIRED)
find_package(Freetype REQUIRED)
find_package(Threads REQUIRED)

# Keyboard bindings shared by the launcher, the runtime pad and the video core.
add_library(aln_keys STATIC src/aln_keys.c)
target_include_directories(aln_keys PUBLIC src)
target_link_libraries(aln_keys PUBLIC SDL3::SDL3)
target_compile_options(aln_keys PRIVATE -Wall -Wextra -Werror)

# The online layer of the launcher's Online page and the game's online play (identity, lobby link, STUN, UPnP, peer
# transport); nothing in it runs unless Online play is on.
add_library(aln_net STATIC src/net/addr.cpp src/net/connection_test.cpp src/net/countries.cpp src/net/crypto.cpp src/net/identity.cpp
    src/net/invasion_find.cpp src/net/json.cpp src/net/lobby_link.cpp src/net/online_config.cpp src/net/online_version.cpp src/net/peer_socket.cpp
    src/net/relay_frame.cpp src/net/stun.cpp src/net/upnp.cpp src/net/websocket.cpp
    $<IF:$<BOOL:${WIN32}>,src/net/websocket_win.cpp,src/net/websocket_posix.cpp>)
target_include_directories(aln_net PUBLIC src)
target_compile_definitions(aln_net PRIVATE ALN_PORT_VERSION="${ALN_PORT_VERSION}")
set_target_properties(aln_net PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln_net PRIVATE -Wall -Wextra)
if (WIN32)
    target_link_libraries(aln_net PUBLIC winhttp ws2_32 bcrypt)
else()
    find_package(OpenSSL REQUIRED COMPONENTS SSL Crypto)
    target_link_libraries(aln_net PUBLIC OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
endif()

# The stage the process is in, for the crash report: used by the launcher, the loader and the window thread.
add_library(aln_startup_phase STATIC src/startup_phase.c)
target_include_directories(aln_startup_phase PUBLIC src)
target_compile_options(aln_startup_phase PRIVATE -Wall -Wextra -Werror)

# The port's own text, shared by the launcher and the in-game menus.
add_library(aln_ui_text STATIC launcher/localization/ui_text.cpp)
target_include_directories(aln_ui_text PUBLIC launcher src)
set_target_properties(aln_ui_text PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_subdirectory(gpu)
add_subdirectory(launcher)
find_package(ZLIB REQUIRED)

# The original UNX Global Matrix protocol and the per-character integrity bookkeeping (docs/UNX.md); pure C++, no game
# or window.
add_library(aln_unx STATIC src/unx/aes256.cpp src/unx/unx_value.cpp src/unx/unx_session.cpp src/unx/unx_router.cpp
    src/unx/league_score.cpp src/unx/unx_integrity.cpp src/unx/save_preview.cpp src/unx/save_heroes.cpp src/score/np_score.cpp)
target_include_directories(aln_unx PUBLIC src)
set_target_properties(aln_unx PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln_unx PRIVATE -Wall -Wextra)
target_link_libraries(aln_unx PUBLIC aln_net ZLIB::ZLIB)

set(ALN_RUNTIME_SOURCES
    src/boot_diagnostic.c
    src/exit_game.c
    src/guest_hook.c
    src/gpu_fault_artifact.c
    src/runtime.c
    src/runtime_ajm.c
    src/runtime_json.cpp
    src/runtime_aln.c
    src/runtime_audio.c
    src/runtime_audio3d.c
    src/runtime_cheats.cpp
    src/runtime_addons.cpp
    src/runtime_content.c
    src/runtime_eventflag.c
    src/runtime_fiber.c
    src/runtime_file.c
    src/runtime_font.c
    src/runtime_kernel.c
    src/runtime_matching2.cpp
    src/runtime_memory.c
    src/runtime_mutex.c
    src/runtime_np.c
    src/runtime_online.cpp
    src/runtime_p2p.cpp
    src/runtime_integrity.cpp
    src/runtime_hosting.cpp
    src/runtime_invasion.cpp
    src/runtime_unx.cpp
    src/runtime_score.cpp
    src/runtime_pad.c
    src/runtime_rtc.c
    src/runtime_rwlock.c
    src/runtime_savedata.c
    src/runtime_save_builds.cpp
    src/runtime_session_log.c
    src/runtime_sema.c
    src/runtime_services.c
    src/runtime_thread.c
    src/runtime_time.c
    src/runtime_users.c
    src/runtime_webapi.cpp
    src/script_hook.cpp
    src/online_status.c
    src/custom_value_guard.c
    src/departed_player.c
    src/loot_rarity.c
    src/skip_intro.c
    src/ultrawide_camera.c
    src/aim_camera.cpp
    src/effect_counts.cpp
    src/stepper_diag.c
    src/step_recovery.c
    src/video_side_fill.c)
# The built-in system fonts are assembled into runtime_font.c (.incbin): rebuild it when a font changes.
set(ALN_NOTO_SANS ${CMAKE_SOURCE_DIR}/third_party/fonts/NotoSans-Regular.ttf)
set(ALN_NOTO_SANS_TC ${CMAKE_SOURCE_DIR}/third_party/fonts/NotoSansTC-Regular.otf)
set_source_files_properties(src/runtime_font.c PROPERTIES
    COMPILE_DEFINITIONS "ALN_NOTO_SANS_PATH=\"${ALN_NOTO_SANS}\";ALN_NOTO_SANS_TC_PATH=\"${ALN_NOTO_SANS_TC}\""
    OBJECT_DEPENDS "${ALN_NOTO_SANS};${ALN_NOTO_SANS_TC}")

if (WIN32)
    enable_language(RC)
    # Focused tests of the sparse guest memory backing (tools/test.ps1); not part of the default build.
    add_executable(aln-memory-windows-tests EXCLUDE_FROM_ALL tests/memory_windows_tests.c)
    target_include_directories(aln-memory-windows-tests PRIVATE src)
    target_compile_definitions(aln-memory-windows-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    target_compile_options(aln-memory-windows-tests PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(aln-memory-windows-tests PRIVATE onecore -pthread)
    target_link_options(aln-memory-windows-tests PRIVATE -Wl,--disable-high-entropy-va)
    # Executable memory and DLL search hardening (tools/test.ps1); not part of the default build.
    add_executable(aln-windows-hardening-tests EXCLUDE_FROM_ALL tests/windows_hardening_tests.cpp gpu/shim/aln_dual_code.cpp)
    target_include_directories(aln-windows-hardening-tests PRIVATE gpu/shim gpu/third_party/xbyak)
    target_compile_definitions(aln-windows-hardening-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    target_compile_definitions(aln-windows-hardening-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    set_target_properties(aln-windows-hardening-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_options(aln-windows-hardening-tests PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(aln-windows-hardening-tests PRIVATE onecore)
    # Relink when the application icon, the manifest or the version changes.
    set_source_files_properties(src/alienation.rc PROPERTIES OBJECT_DEPENDS
        "${CMAKE_SOURCE_DIR}/packaging/icons/app-icon.ico;${CMAKE_SOURCE_DIR}/src/alienation.manifest;${CMAKE_BINARY_DIR}/generated/aln_version.h")
    set(ALN_PLATFORM_SOURCES src/compat_win.c src/crash_guard.c src/module_diagnostics.c src/module_history.c src/call_site.c src/runtime_log.c src/alienation.rc)
else()
    set(ALN_PLATFORM_SOURCES src/runtime_log_posix.c src/fault_signal_posix.c)
endif()
set(ALN_MAIN_SOURCES src/loader.c src/isa_emulate.c ${ALN_RUNTIME_SOURCES} ${ALN_PLATFORM_SOURCES})
if (WIN32)
    add_executable(alienation WIN32 ${ALN_MAIN_SOURCES})
else()
    add_executable(alienation ${ALN_MAIN_SOURCES})
endif()
set_target_properties(alienation PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(alienation PRIVATE src launcher ${CMAKE_BINARY_DIR}/generated)
target_compile_options(alienation PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror -fno-omit-frame-pointer>)
target_compile_options(alienation PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
if (WIN32)
    # Windows 10 1903+ APIs (VirtualAlloc2, MapViewOfFile3).
    target_compile_definitions(alienation PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    # The PS4 user range (64 GiB - 1 TiB) must stay free of host allocations: no high-entropy ASLR.
    # The guest main thread runs on the process stack: 16 MiB, committed (guest code has no stack probes).
    # A fixed (zero) PE time stamp: the same inputs link to the same bytes.
    target_link_options(alienation PRIVATE -Wl,--disable-high-entropy-va "SHELL:-Xlinker --stack -Xlinker 16777216,16777216"
        -Wl,--no-insert-timestamp)
    target_link_libraries(alienation PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB onecore bcrypt ws2_32 -pthread)
    # Windows Release: ThinLTO across the program and the project libraries it links, the LTO backend at the same -O2
    # as the compile (the level the tests run). The Release program is a different layout from the development
    # build's; VirusTotal's ML engine flagged the non-LTO layout of 0.2.2 and of 0.3.0 with aln_unx left out.
    # trg-updater has its own sources, no LTO.
    foreach(lto_target alienation alngpu aln_launcher aln_launcher_core trg_core trg_launcher aln_imgui_sdl aln_unx aln_net
            aln_keys aln_startup_phase aln_ui_text aln_site_checks)
        target_compile_options(${lto_target} PRIVATE "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-flto=thin>")
    endforeach()
    target_link_options(alienation PRIVATE "$<$<CONFIG:Release>:-flto=thin;-Wl,--lto-O2;-Wl,--thinlto-jobs=4;-Wl,--thinlto-cache-dir=${CMAKE_BINARY_DIR}/lto-cache>")
else()
    # -rdynamic: fault reports name host symbols (dladdr).
    target_link_options(alienation PRIVATE -rdynamic)
    target_link_libraries(alienation PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS} m)
endif()

target_link_libraries(alienation PRIVATE aln_unx)

# The launcher reads its images next to the executable; each copy is a build output, so an image-only change syncs.
set(ALN_LAUNCHER_ASSET_DIR "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/assets/launcher")
set(ALN_LAUNCHER_ASSET_COPIES)
foreach(asset header-art.png sponsor-heart.png)
    set(asset_source "${CMAKE_CURRENT_SOURCE_DIR}/assets/launcher/${asset}")
    set(asset_copy "${ALN_LAUNCHER_ASSET_DIR}/${asset}")
    add_custom_command(OUTPUT "${asset_copy}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${ALN_LAUNCHER_ASSET_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${asset_source}" "${asset_copy}"
        COMMAND ${CMAKE_COMMAND} -E touch_nocreate "${asset_copy}"
        DEPENDS "${asset_source}"
        VERBATIM)
    list(APPEND ALN_LAUNCHER_ASSET_COPIES "${asset_copy}")
endforeach()
add_custom_target(aln_launcher_assets DEPENDS ${ALN_LAUNCHER_ASSET_COPIES})
add_dependencies(alienation aln_launcher_assets)

if (WIN32)
    # GUI-subsystem processes start with closed standard streams; the log must still work. Not part of the default build.
    add_executable(aln-log-tests EXCLUDE_FROM_ALL tests/log_tests.c src/runtime_log.c src/runtime_session_log.c)
    target_include_directories(aln-log-tests PRIVATE src)
    target_compile_options(aln-log-tests PRIVATE -Wall -Wextra -Werror)
endif()

add_executable(aln-content-tests EXCLUDE_FROM_ALL tests/content_tests.c src/runtime_content.c src/runtime_file.c)
target_include_directories(aln-content-tests PRIVATE src)
target_compile_options(aln-content-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-content-tests PRIVATE Threads::Threads)
if (WIN32)
    target_sources(aln-content-tests PRIVATE src/compat_win.c)
    target_compile_definitions(aln-content-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    target_link_libraries(aln-content-tests PRIVATE onecore)
endif()

# The pure parts of the crash report: module history, call site decoding, fault ownership and the startup phase
# (tools/test.ps1); not part of the default build.
add_executable(aln-module-history-tests EXCLUDE_FROM_ALL tests/module_history_tests.c src/module_history.c src/call_site.c src/startup_phase.c)
target_include_directories(aln-module-history-tests PRIVATE src)
target_compile_options(aln-module-history-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the boot image and content profile contract between the producers and the loader (tools/test.ps1);
# not part of the default build.
add_executable(aln-image-format-tests EXCLUDE_FROM_ALL tests/image_format_tests.c)
target_include_directories(aln-image-format-tests PRIVATE src)
target_compile_definitions(aln-image-format-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-image-format-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the render resolution and frame rate patches (tools/test.ps1); not part of the default build.
add_executable(aln-resolution-patch-tests EXCLUDE_FROM_ALL tests/resolution_patch_tests.c launcher/resolution.c launcher/frame_rate.c)
target_include_directories(aln-resolution-patch-tests PRIVATE launcher)
target_compile_options(aln-resolution-patch-tests PRIVATE -Wall -Wextra -Werror)

# The real Options and Select Campaign code of each prepared build, run before and after the Exit Game patch
# (tools/test.ps1); not part of the default build.
add_executable(aln-exit-game-menu-tests EXCLUDE_FROM_ALL tests/exit_game_menu_tests.c launcher/exit_game_script.c)
target_include_directories(aln-exit-game-menu-tests PRIVATE launcher)
target_compile_definitions(aln-exit-game-menu-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-exit-game-menu-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-exit-game-menu-tests PRIVATE ZLIB::ZLIB)

# The PlayStation Store shortcut removal on each prepared build's real bytecode (tools/test.ps1); not part of the default build.
add_executable(aln-unx-assignments-tests EXCLUDE_FROM_ALL tests/unx_assignments_script_tests.cpp)
# BugReports02 (tools/test.ps1): the Phasing Mutant's own code on each prepared build, as the game has it and with every
# script patch of a game start.
add_executable(aln-bugreports02-phasing-tests EXCLUDE_FROM_ALL tests/bugreports02_phasing_tests.cpp)
target_include_directories(aln-bugreports02-phasing-tests PRIVATE tests gpu/shim)
add_executable(aln-bugreports06-original-tests EXCLUDE_FROM_ALL tests/bugreports06_original_tests.cpp)
foreach(target aln-unx-assignments-tests aln-bugreports02-phasing-tests aln-bugreports06-original-tests)
    target_sources(${target} PRIVATE launcher/unx_assignments_script.c launcher/room_leave_script.c
        launcher/league_row_script.c launcher/build_parity_script.c launcher/script_copies.c launcher/exit_game_script.c launcher/online_status_script.c launcher/ultrawide_script.c
        launcher/store_shortcut_script.c src/script_hook.cpp src/runtime_hosting.cpp src/runtime_invasion.cpp
        src/guest_hook.c src/runtime_cheats.cpp)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_include_directories(${target} PRIVATE src launcher)
    target_compile_definitions(${target} PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(${target} PRIVATE ZLIB::ZLIB)
endforeach()

add_executable(aln-store-shortcut-tests EXCLUDE_FROM_ALL tests/store_shortcut_tests.c launcher/store_shortcut_script.c
    launcher/exit_game_script.c launcher/online_status_script.c launcher/ultrawide_script.c)
target_include_directories(aln-store-shortcut-tests PRIVATE launcher src)
target_compile_definitions(aln-store-shortcut-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-store-shortcut-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-store-shortcut-tests PRIVATE ZLIB::ZLIB)

add_executable(aln-text-fix-tests EXCLUDE_FROM_ALL tests/text_fix_tests.c launcher/text_fix.c)
target_include_directories(aln-text-fix-tests PRIVATE launcher)
target_compile_definitions(aln-text-fix-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-text-fix-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-text-fix-tests PRIVATE ZLIB::ZLIB)

# Focused tests of Asian Menu Buttons, the menus' Confirm and Cancel per build (tools/test.ps1); not part of the default build.
add_executable(aln-menu-buttons-tests EXCLUDE_FROM_ALL tests/menu_buttons_tests.c launcher/menu_buttons.c)
target_include_directories(aln-menu-buttons-tests PRIVATE launcher)
target_compile_definitions(aln-menu-buttons-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-menu-buttons-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the Skip Intro hook site checks and the startup video tracking (tools/test.ps1); not part of the default build.
add_executable(aln-skip-intro-tests EXCLUDE_FROM_ALL tests/skip_intro_tests.c src/skip_intro.c src/guest_hook.c)
target_include_directories(aln-skip-intro-tests PRIVATE src)
target_compile_options(aln-skip-intro-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the Issue5Diag stepper sites, hook and accounting (tools/test.ps1); not part of the default build.
# Cheat hooks in the Stated bytecode: site verification, traps, the trap handler on a synthetic interpreter, the table
# stub; the prepared builds' real bytecode when present.
add_executable(aln-script-hook-tests EXCLUDE_FROM_ALL tests/script_hook_tests.cpp src/script_hook.cpp src/runtime_hosting.cpp src/runtime_invasion.cpp src/guest_hook.c
    src/runtime_cheats.cpp launcher/exit_game_script.c)
set_target_properties(aln-script-hook-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-script-hook-tests PRIVATE src launcher)
target_compile_definitions(aln-script-hook-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-script-hook-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-script-hook-tests PRIVATE ZLIB::ZLIB)

# Which characters are marked as modified, from the script traps to the UNX login, on synthetic players and saves; the
# second target has the same sources with switches for the counter-proofs.
set(CHEAT_INTEGRITY_COPIES ${CMAKE_BINARY_DIR}/generated/cheat_integrity)
set(CHEAT_INTEGRITY_SOURCES src/script_hook.cpp src/runtime_integrity.cpp src/unx/unx_integrity.cpp)
add_custom_command(OUTPUT ${CHEAT_INTEGRITY_COPIES}/script_hook.cpp ${CHEAT_INTEGRITY_COPIES}/runtime_integrity.cpp
        ${CHEAT_INTEGRITY_COPIES}/unx_integrity.cpp
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${CHEAT_INTEGRITY_COPIES}
            -P ${CMAKE_SOURCE_DIR}/tests/cheat_integrity_mutants.cmake
    DEPENDS tests/cheat_integrity_mutants.cmake tests/switches.cmake tests/mutants.cmake ${CHEAT_INTEGRITY_SOURCES}
    COMMENT "Generating the cheat integrity counter-proofs"
    VERBATIM)
add_executable(aln-cheat-integrity-tests EXCLUDE_FROM_ALL tests/cheat_integrity_tests.cpp ${CHEAT_INTEGRITY_SOURCES})
add_executable(aln-cheat-integrity-proof-tests EXCLUDE_FROM_ALL tests/cheat_integrity_tests.cpp
    ${CHEAT_INTEGRITY_COPIES}/script_hook.cpp ${CHEAT_INTEGRITY_COPIES}/runtime_integrity.cpp
    ${CHEAT_INTEGRITY_COPIES}/unx_integrity.cpp)
target_compile_definitions(aln-cheat-integrity-proof-tests PRIVATE ALN_SWITCHED_COPIES)
foreach(target aln-cheat-integrity-tests aln-cheat-integrity-proof-tests)
    target_sources(${target} PRIVATE src/runtime_hosting.cpp src/runtime_invasion.cpp src/guest_hook.c
        src/runtime_cheats.cpp src/step_recovery.c launcher/exit_game_script.c)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_include_directories(${target} PRIVATE src launcher tests)
    target_compile_definitions(${target} PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(${target} PRIVATE aln_unx aln_net ZLIB::ZLIB $<$<NOT:$<BOOL:${WIN32}>>:Threads::Threads>)
endforeach()

# Characters marked by version 0.3.0 (tools/test.ps1 -Filter CharacterIntegrityRecovery): what that version did, on its own
# sources from the history of the repository, and what is kept with a mark now (switched copies).
set(INTEGRITY_RELEASED ${CMAKE_BINARY_DIR}/generated/integrity_released)
set(INTEGRITY_RELEASED_SOURCES)
foreach(source src/script_hook.cpp src/runtime_integrity.cpp src/runtime_hosting.cpp src/runtime_invasion.cpp src/runtime_cheats.cpp
        src/guest_hook.c src/unx/unx_integrity.cpp src/unx/unx_router.cpp src/unx/unx_value.cpp src/unx/save_preview.cpp
        launcher/exit_game_script.c)
    list(APPEND INTEGRITY_RELEASED_SOURCES ${INTEGRITY_RELEASED}/${source})
endforeach()
add_custom_command(OUTPUT ${INTEGRITY_RELEASED_SOURCES} ${INTEGRITY_RELEASED}/tests/script_hook_tests.cpp
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${INTEGRITY_RELEASED}
            -P ${CMAKE_SOURCE_DIR}/tests/integrity_released.cmake
    DEPENDS tests/integrity_released.cmake
    COMMENT "Reading the sources of version 0.3.0"
    VERBATIM)
add_executable(aln-integrity-released-tests EXCLUDE_FROM_ALL tests/integrity_released_tests.cpp ${INTEGRITY_RELEASED_SOURCES}
    ${INTEGRITY_RELEASED}/tests/script_hook_tests.cpp)
set_source_files_properties(${INTEGRITY_RELEASED}/tests/script_hook_tests.cpp PROPERTIES HEADER_FILE_ONLY ON)
target_include_directories(aln-integrity-released-tests PRIVATE ${INTEGRITY_RELEASED}/tests ${INTEGRITY_RELEASED}/src
    ${INTEGRITY_RELEASED}/launcher tests)
target_compile_definitions(aln-integrity-released-tests PRIVATE ALN_RELEASED_SOURCES)
set(INTEGRITY_RECOVERY_COPIES ${CMAKE_BINARY_DIR}/generated/integrity_recovery)
add_custom_command(OUTPUT ${INTEGRITY_RECOVERY_COPIES}/script_hook.cpp ${INTEGRITY_RECOVERY_COPIES}/unx_integrity.cpp
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${INTEGRITY_RECOVERY_COPIES}
            -P ${CMAKE_SOURCE_DIR}/tests/integrity_recovery_mutants.cmake
    DEPENDS tests/integrity_recovery_mutants.cmake tests/switches.cmake tests/mutants.cmake src/script_hook.cpp
            src/unx/unx_integrity.cpp
    COMMENT "Generating the integrity recovery counter-proofs"
    VERBATIM)
add_executable(aln-integrity-recovery-tests EXCLUDE_FROM_ALL tests/integrity_recovery_tests.cpp
    ${INTEGRITY_RECOVERY_COPIES}/script_hook.cpp ${INTEGRITY_RECOVERY_COPIES}/unx_integrity.cpp src/runtime_integrity.cpp
    src/runtime_hosting.cpp src/runtime_invasion.cpp src/guest_hook.c src/runtime_cheats.cpp launcher/exit_game_script.c)
target_include_directories(aln-integrity-recovery-tests PRIVATE src launcher tests)
target_link_libraries(aln-integrity-recovery-tests PRIVATE aln_unx)
# Their one recovery (tools/test.ps1 -Filter CharacterIntegrityAmnesty): the player's computer on switched copies, and the
# whole way over the UNX connection to a loopback development lobby.
set(INTEGRITY_AMNESTY_COPIES ${CMAKE_BINARY_DIR}/generated/integrity_amnesty)
set(INTEGRITY_AMNESTY_SOURCES)
foreach(source src/script_hook.cpp src/runtime_integrity.cpp src/unx/unx_integrity.cpp src/unx/unx_router.cpp)
    get_filename_component(name ${source} NAME)
    list(APPEND INTEGRITY_AMNESTY_SOURCES ${INTEGRITY_AMNESTY_COPIES}/${name})
endforeach()
add_custom_command(OUTPUT ${INTEGRITY_AMNESTY_SOURCES}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${INTEGRITY_AMNESTY_COPIES}
            -P ${CMAKE_SOURCE_DIR}/tests/integrity_amnesty_mutants.cmake
    DEPENDS tests/integrity_amnesty_mutants.cmake tests/switches.cmake tests/mutants.cmake src/script_hook.cpp
            src/runtime_integrity.cpp src/unx/unx_integrity.cpp src/unx/unx_router.cpp
    COMMENT "Generating the integrity amnesty counter-proofs"
    VERBATIM)
add_executable(aln-integrity-amnesty-tests EXCLUDE_FROM_ALL tests/integrity_amnesty_tests.cpp ${INTEGRITY_AMNESTY_SOURCES})
add_executable(aln-integrity-amnesty-worker-tests EXCLUDE_FROM_ALL tests/integrity_amnesty_worker_tests.cpp src/script_hook.cpp
    src/runtime_integrity.cpp src/runtime_unx.cpp src/runtime_score.cpp)
target_compile_definitions(aln-integrity-amnesty-worker-tests PRIVATE ALN_UNX_CONNECTION)
foreach(target aln-integrity-amnesty-tests aln-integrity-amnesty-worker-tests)
    target_sources(${target} PRIVATE src/runtime_hosting.cpp src/runtime_invasion.cpp src/guest_hook.c src/runtime_cheats.cpp
        launcher/exit_game_script.c)
    target_include_directories(${target} PRIVATE src launcher tests)
    target_link_libraries(${target} PRIVATE aln_unx)
endforeach()
foreach(target aln-integrity-released-tests aln-integrity-recovery-tests aln-integrity-amnesty-tests
        aln-integrity-amnesty-worker-tests)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_definitions(${target} PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(${target} PRIVATE aln_net ZLIB::ZLIB $<$<NOT:$<BOOL:${WIN32}>>:Threads::Threads>)
endforeach()

# Which character and camera the mouse aims from as sessions, seats and menus change (switched copies on a test clock).
set(MOUSE_SESSION_COPIES ${CMAKE_BINARY_DIR}/generated/mouse_session)
add_custom_command(OUTPUT ${MOUSE_SESSION_COPIES}/script_hook.cpp ${MOUSE_SESSION_COPIES}/aim_camera.cpp
        ${MOUSE_SESSION_COPIES}/aim_player.h
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${MOUSE_SESSION_COPIES}
            -P ${CMAKE_SOURCE_DIR}/tests/mouse_session_mutants.cmake
    DEPENDS tests/mouse_session_mutants.cmake tests/switches.cmake tests/mutants.cmake src/script_hook.cpp src/aim_camera.cpp
            src/aim_player.h
    COMMENT "Generating the mouse aiming session counter-proofs"
    VERBATIM)
add_executable(aln-mouse-session-tests EXCLUDE_FROM_ALL tests/mouse_session_tests.cpp ${MOUSE_SESSION_COPIES}/script_hook.cpp
    ${MOUSE_SESSION_COPIES}/aim_camera.cpp ${MOUSE_SESSION_COPIES}/aim_player.h src/ultrawide_camera.c src/runtime_hosting.cpp
    src/runtime_invasion.cpp src/guest_hook.c src/runtime_cheats.cpp launcher/exit_game_script.c)
set_target_properties(aln-mouse-session-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-mouse-session-tests PRIVATE ${MOUSE_SESSION_COPIES} src launcher tests)
target_compile_definitions(aln-mouse-session-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-mouse-session-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-mouse-session-tests PRIVATE ZLIB::ZLIB $<$<NOT:$<BOOL:${WIN32}>>:Threads::Threads>)

add_executable(aln-stepper-diag-tests EXCLUDE_FROM_ALL tests/stepper_diag_tests.c src/stepper_diag.c src/step_recovery.c src/guest_hook.c)
target_include_directories(aln-stepper-diag-tests PRIVATE src)
target_compile_options(aln-stepper-diag-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the Exit Game bytecode patch, hook site checks and row text (tools/test.ps1, tools/build.sh --test);
# not part of the default build.
add_executable(aln-exit-game-tests EXCLUDE_FROM_ALL tests/exit_game_tests.c src/exit_game.c src/guest_hook.c
    launcher/exit_game_script.c)
target_include_directories(aln-exit-game-tests PRIVATE src launcher)
target_compile_definitions(aln-exit-game-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-exit-game-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the Windows crash reporting: each case crashes an isolated child process through the production
# handlers and checks the log, the minidump and the exit code (tools/test.ps1); not part of the default build.
if (WIN32)
    add_executable(aln-crash-guard-tests EXCLUDE_FROM_ALL tests/crash_guard_tests.c src/crash_guard.c src/runtime_log.c
        src/runtime_session_log.c src/startup_phase.c)
    target_include_directories(aln-crash-guard-tests PRIVATE src)
    target_compile_options(aln-crash-guard-tests PRIVATE -Wall -Wextra -Werror -fno-omit-frame-pointer)
endif()

# Focused tests of libSceRtc through the import resolver (tools/test.ps1, tools/build.sh --test); not part of the default
# build.
add_executable(aln-rtc-tests EXCLUDE_FROM_ALL tests/rtc_tests.c ${ALN_RUNTIME_SOURCES}
    $<$<BOOL:${WIN32}>:src/compat_win.c src/runtime_log.c> $<$<NOT:$<BOOL:${WIN32}>>:src/runtime_log_posix.c>)
target_include_directories(aln-rtc-tests PRIVATE src launcher ${CMAKE_BINARY_DIR}/generated)
set_target_properties(aln-rtc-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-rtc-tests PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror -fno-omit-frame-pointer>)
if (WIN32)
    target_compile_definitions(aln-rtc-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    target_link_libraries(aln-rtc-tests PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB onecore bcrypt ws2_32 -pthread)
else()
    target_link_libraries(aln-rtc-tests PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS} m)
endif()

# Focused tests of libSceIme keyboard functions through the import resolver (tools/test.ps1, tools/build.sh --test); not part of the default
# build.
add_executable(aln-ime-keyboard-tests EXCLUDE_FROM_ALL tests/ime_keyboard_tests.c ${ALN_RUNTIME_SOURCES}
    $<$<BOOL:${WIN32}>:src/compat_win.c src/runtime_log.c> $<$<NOT:$<BOOL:${WIN32}>>:src/runtime_log_posix.c>)
target_include_directories(aln-ime-keyboard-tests PRIVATE src launcher ${CMAKE_BINARY_DIR}/generated)
set_target_properties(aln-ime-keyboard-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-ime-keyboard-tests PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror -fno-omit-frame-pointer>)
if (WIN32)
    target_compile_definitions(aln-ime-keyboard-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    target_link_libraries(aln-ime-keyboard-tests PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB onecore bcrypt ws2_32 -pthread)
else()
    target_link_libraries(aln-ime-keyboard-tests PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS} m)
endif()

# Focused tests of libSceJson2 objects through the import resolver (tools/test.ps1, tools/build.sh --test); not part of the default
# build.
add_executable(aln-json2-tests EXCLUDE_FROM_ALL tests/json2_tests.c ${ALN_RUNTIME_SOURCES}
    $<$<BOOL:${WIN32}>:src/compat_win.c src/runtime_log.c> $<$<NOT:$<BOOL:${WIN32}>>:src/runtime_log_posix.c>)
target_include_directories(aln-json2-tests PRIVATE src launcher ${CMAKE_BINARY_DIR}/generated)
set_target_properties(aln-json2-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-json2-tests PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror -fno-omit-frame-pointer>)
if (WIN32)
    target_compile_definitions(aln-json2-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    target_link_libraries(aln-json2-tests PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB onecore bcrypt ws2_32 -pthread)
else()
    target_link_libraries(aln-json2-tests PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS} m)
endif()

# Focused tests of scePthreadCancel against every blocking wait (tools/test.ps1, tools/build.sh --test); not part of the default
# build.
add_executable(aln-thread-cancel-tests EXCLUDE_FROM_ALL tests/thread_cancel_tests.c ${ALN_RUNTIME_SOURCES}
    $<$<BOOL:${WIN32}>:src/compat_win.c src/runtime_log.c> $<$<NOT:$<BOOL:${WIN32}>>:src/runtime_log_posix.c>)
target_include_directories(aln-thread-cancel-tests PRIVATE src launcher ${CMAKE_BINARY_DIR}/generated)
set_target_properties(aln-thread-cancel-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-thread-cancel-tests PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror -fno-omit-frame-pointer>)
target_compile_definitions(aln-thread-cancel-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
if (WIN32)
    target_compile_definitions(aln-thread-cancel-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    target_link_libraries(aln-thread-cancel-tests PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB onecore bcrypt ws2_32 -pthread)
else()
    target_link_libraries(aln-thread-cancel-tests PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS} m)
endif()
# ALN-EXMWMN: the report's render script wait chain on the production threads and semaphores (tools/test.ps1).
add_executable(aln-guest-wait-chain-tests EXCLUDE_FROM_ALL tests/guest_wait_chain_tests.c ${ALN_RUNTIME_SOURCES}
    $<$<BOOL:${WIN32}>:src/compat_win.c src/runtime_log.c> $<$<NOT:$<BOOL:${WIN32}>>:src/runtime_log_posix.c>)
target_include_directories(aln-guest-wait-chain-tests PRIVATE src launcher ${CMAKE_BINARY_DIR}/generated)
set_target_properties(aln-guest-wait-chain-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-guest-wait-chain-tests PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror -fno-omit-frame-pointer>)
target_compile_definitions(aln-guest-wait-chain-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
if (WIN32)
    target_compile_definitions(aln-guest-wait-chain-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    target_link_libraries(aln-guest-wait-chain-tests PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB onecore bcrypt ws2_32 -pthread)
else()
    target_link_libraries(aln-guest-wait-chain-tests PRIVATE aln_launcher alngpu SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS} m)
endif()

# The runtime sources include the UNX endpoint, its integrity record and the NpScore library, which live in aln_unx.
foreach(target aln-rtc-tests aln-ime-keyboard-tests aln-json2-tests aln-thread-cancel-tests aln-guest-wait-chain-tests)
    target_link_libraries(${target} PRIVATE aln_unx)
endforeach()

# Focused tests of the GPU tiling parameters and macro-tiled addresses (tools/test.ps1); not part of the default build.
add_executable(aln-tiling-tests EXCLUDE_FROM_ALL tests/tiling_tests.cpp)
set_target_properties(aln-tiling-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-tiling-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_options(aln-tiling-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-tiling-tests PRIVATE alngpu)

# Focused tests of the GDS counter lane offset removal on hand-built IR (tools/test.ps1); not part of the default build.
add_executable(aln-gds-lane-offset-tests EXCLUDE_FROM_ALL tests/gds_lane_offset_tests.cpp)
set_target_properties(aln-gds-lane-offset-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-gds-lane-offset-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_link_libraries(aln-gds-lane-offset-tests PRIVATE alngpu)

# Focused tests of renderer resource lifetime under load (tools/test.ps1); not part of the default build.
add_executable(aln-render-lifetime-tests EXCLUDE_FROM_ALL tests/render_lifetime_tests.cpp)
set_target_properties(aln-render-lifetime-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-render-lifetime-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(aln-render-lifetime-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(aln-render-lifetime-tests PRIVATE alngpu $<$<BOOL:${WIN32}>:onecore>)

# Focused tests of decoded video frame layout (tools/test.ps1); not part of the default build.
add_executable(aln-video-frame-tests EXCLUDE_FROM_ALL tests/video_frame_tests.cpp)
set_target_properties(aln-video-frame-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-video-frame-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include)
target_link_libraries(aln-video-frame-tests PRIVATE alngpu)

# Focused tests of the interface between shader stages (tools/test.ps1); not part of the default build.
add_executable(aln-shader-interface-tests EXCLUDE_FROM_ALL tests/shader_interface_tests.cpp)
set_target_properties(aln-shader-interface-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-shader-interface-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_link_libraries(aln-shader-interface-tests PRIVATE alngpu)

# Which DMA sources are read from a render target's image, and which texel (tools/test.ps1); not part of the default build.
add_executable(aln-texel-readback-tests EXCLUDE_FROM_ALL tests/texel_readback_tests.cpp)
set_target_properties(aln-texel-readback-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-texel-readback-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_options(aln-texel-readback-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-texel-readback-tests PRIVATE alngpu)

# Focused tests of buffer arenas: sparse arenas and their barrier tracking, fully resident arenas without sparse buffers
# (tools/test.ps1); not part of the default build.
add_executable(aln-buffer-arena-tests EXCLUDE_FROM_ALL tests/buffer_arena_tests.cpp)
set_target_properties(aln-buffer-arena-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-buffer-arena-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(aln-buffer-arena-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-buffer-arena-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-buffer-arena-tests PRIVATE alngpu)

# Issue #13 write-through of guest bulk writes against the write fault path, byte for byte (tools/test.ps1);
# not part of the default build.
add_executable(aln-gpu-write-through-tests EXCLUDE_FROM_ALL tests/gpu_write_through_tests.cpp)
set_target_properties(aln-gpu-write-through-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-gpu-write-through-tests PRIVATE gpu/shadps4 gpu/shim)
target_compile_definitions(aln-gpu-write-through-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-gpu-write-through-tests PRIVATE -Wall -Wextra)

# ALN-SRRNAQ GPU buffer readbacks: batched downloads, early submission, readback log line (tools/test.ps1); not part of
# the default build.
add_executable(aln-gpu-readback-tests EXCLUDE_FROM_ALL tests/gpu_readback_tests.cpp)
set_target_properties(aln-gpu-readback-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-gpu-readback-tests PRIVATE gpu/shadps4 gpu/shim)
target_compile_definitions(aln-gpu-readback-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-gpu-readback-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-gpu-readback-tests PRIVATE Threads::Threads)

# ALN-GNXP8B visual-effects diagnostics and the texture cache's uploaded-content check (tools/test.ps1); not part of the
# default build.
add_executable(aln-visual-diag-tests EXCLUDE_FROM_ALL tests/visual_diag_tests.cpp)
set_target_properties(aln-visual-diag-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-visual-diag-tests PRIVATE gpu/shadps4 gpu/shim src)
target_compile_definitions(aln-visual-diag-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}" XXH_INLINE_ALL)
target_compile_options(aln-visual-diag-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-visual-diag-tests PRIVATE Threads::Threads)

# Automatic performance incidents (ALN-4D9E72): simulated frames and clocks, headless (tools/test.ps1).
add_executable(aln-perf-monitor-tests EXCLUDE_FROM_ALL tests/perf_monitor_tests.cpp)
set_target_properties(aln-perf-monitor-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-perf-monitor-tests PRIVATE gpu/shim)
target_compile_definitions(aln-perf-monitor-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-perf-monitor-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-perf-monitor-tests PRIVATE Threads::Threads)

# Focused tests of the persistent pipeline cache rules: seal, corrupt-data recovery, atomic writes, IO queue, identity,
# warm-up mode, failure policy (tools/test.ps1); not part of the default build.
add_executable(aln-pipeline-cache-tests EXCLUDE_FROM_ALL tests/pipeline_cache_tests.cpp)
set_target_properties(aln-pipeline-cache-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-pipeline-cache-tests PRIVATE gpu/shadps4 src)
target_compile_definitions(aln-pipeline-cache-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}" NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(aln-pipeline-cache-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-pipeline-cache-tests PRIVATE Threads::Threads)

# Focused tests of the issue #10 particle spawn loop bound on hand-built IR (tools/test.ps1); not part of the default
# build.
add_executable(aln-spawn-loop-bound-tests EXCLUDE_FROM_ALL tests/spawn_loop_bound_tests.cpp)
set_target_properties(aln-spawn-loop-bound-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-spawn-loop-bound-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(aln-spawn-loop-bound-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(aln-spawn-loop-bound-tests PRIVATE alngpu $<$<BOOL:${WIN32}>:onecore>)

# Focused tests of GCN float semantics in the shader translator (tools/test.ps1); not part of the default build.
add_executable(aln-shader-translate-tests EXCLUDE_FROM_ALL tests/shader_translate_tests.cpp)
set_target_properties(aln-shader-translate-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-shader-translate-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_link_libraries(aln-shader-translate-tests PRIVATE alngpu $<$<BOOL:${WIN32}>:onecore>)

# Focused tests of the wave64 Ballot lowering on hand-built IR (tools/test.ps1); not part of the default build.
add_executable(aln-wave64-lowering-tests EXCLUDE_FROM_ALL tests/wave64_lowering_tests.cpp)
set_target_properties(aln-wave64-lowering-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-wave64-lowering-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_link_libraries(aln-wave64-lowering-tests PRIVATE alngpu)

# The 64-lane masks on 32-lane subgroups (tools/test.ps1 -Filter Wave64Ballot): the game's own shaders and small programs
# against a machine of 64-lane waves, with generated copies with one change that the tests have to notice; not part of the
# default build.
set(WAVE64_BALLOT_GENERATED ${CMAKE_BINARY_DIR}/generated/wave64_ballot)
function(aln_wave64_ballot_mutants kind)
    list(TRANSFORM ARGN PREPEND ${CMAKE_SOURCE_DIR}/)
    add_custom_command(OUTPUT ${WAVE64_BALLOT_GENERATED}/${kind}_mutants.cpp
        COMMAND ${CMAKE_COMMAND} -DKIND=${kind} -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
                -DOUTPUT=${WAVE64_BALLOT_GENERATED}/${kind}_mutants.cpp
                -P ${CMAKE_SOURCE_DIR}/tests/wave64_ballot_mutants.cmake
        DEPENDS ${CMAKE_SOURCE_DIR}/tests/wave64_ballot_mutants.cmake ${CMAKE_SOURCE_DIR}/tests/mutants.cmake ${ARGN}
        COMMENT "Generating the 64-lane mask counter-proofs (${kind})"
        VERBATIM)
endfunction()
aln_wave64_ballot_mutants(lowering gpu/shadps4/shader_recompiler/ir/passes/mask_observers.cpp
    gpu/shadps4/shader_recompiler/ir/passes/lower_wave64_pass.cpp)
aln_wave64_ballot_mutants(metadata gpu/shadps4/video_core/renderer_vulkan/vk_wave64_meta.h)

add_executable(aln-wave64-ballot-tests EXCLUDE_FROM_ALL tests/wave64_ballot_tests.cpp
    ${WAVE64_BALLOT_GENERATED}/lowering_mutants.cpp ${WAVE64_BALLOT_GENERATED}/metadata_mutants.cpp)
set_target_properties(aln-wave64-ballot-tests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-wave64-ballot-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(aln-wave64-ballot-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(aln-wave64-ballot-tests PRIVATE alngpu $<$<BOOL:${WIN32}>:onecore>)

# Focused tests of the geometry shader output bound and the GPU crash trace (tools/test.ps1); not part of the
# default build.
add_executable(aln-gpu-crash-trace-tests EXCLUDE_FROM_ALL tests/gpu_crash_trace_tests.cpp)
set_target_properties(aln-gpu-crash-trace-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-gpu-crash-trace-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(aln-gpu-crash-trace-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(aln-gpu-crash-trace-tests PRIVATE alngpu)

# Issue #26 (tools/test.ps1 -Issue 26): the spawn loop passes, the order of CP DMA writes and the dispatch history of the GPU
# crash trace, each against generated copies with one change that the tests have to notice; not part of the default build.
set(ISSUE26_GENERATED ${CMAKE_BINARY_DIR}/generated/issue26)
function(aln_issue26_mutants kind)
    list(TRANSFORM ARGN PREPEND ${CMAKE_SOURCE_DIR}/)
    add_custom_command(OUTPUT ${ISSUE26_GENERATED}/${kind}_mutants.cpp
        COMMAND ${CMAKE_COMMAND} -DKIND=${kind} -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
                -DOUTPUT=${ISSUE26_GENERATED}/${kind}_mutants.cpp -P ${CMAKE_SOURCE_DIR}/tests/issue26_mutants.cmake
        DEPENDS ${CMAKE_SOURCE_DIR}/tests/issue26_mutants.cmake ${CMAKE_SOURCE_DIR}/tests/mutants.cmake ${ARGN}
        COMMENT "Generating the issue #26 counter-proofs (${kind})"
        VERBATIM)
endfunction()
aln_issue26_mutants(spawn gpu/shadps4/shader_recompiler/ir/passes/spawn_loop_bound.cpp)
aln_issue26_mutants(trace gpu/shim/common/gpu_trace.h gpu/shim/common/gpu_trace.cpp)
aln_issue26_mutants(dma gpu/shadps4/video_core/buffer_cache/pending_guest_reads.h)

add_executable(aln-issue26-shader-tests EXCLUDE_FROM_ALL tests/issue26_shader_tests.cpp
    tests/issue26_dma_tests.cpp ${ISSUE26_GENERATED}/spawn_mutants.cpp ${ISSUE26_GENERATED}/dma_mutants.cpp)
set_target_properties(aln-issue26-shader-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-issue26-shader-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(aln-issue26-shader-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(aln-issue26-shader-tests PRIVATE alngpu $<$<BOOL:${WIN32}>:onecore>)

add_executable(aln-issue26-trace-tests EXCLUDE_FROM_ALL tests/issue26_trace_tests.cpp gpu/shim/common/gpu_trace.cpp
    ${ISSUE26_GENERATED}/trace_mutants.cpp)
set_target_properties(aln-issue26-trace-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-issue26-trace-tests PRIVATE gpu/shim gpu/shadps4 src tests)
target_compile_definitions(aln-issue26-trace-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}" NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(aln-issue26-trace-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-issue26-trace-tests PRIVATE Threads::Threads)

# The lost devices of version 0.3.0 (tools/test.ps1 -Filter BugReports01): the spawn loops those reports have besides issue
# #26, a record copy that loses a range, what the crash trace says of the reports' submissions and a wait the loss ends;
# each with generated copies with one change that the tests have to notice; not part of the default build.
set(BUGREPORTS01_GENERATED ${CMAKE_BINARY_DIR}/generated/bugreports01)
function(aln_bugreports01_mutants kind)
    list(TRANSFORM ARGN PREPEND ${CMAKE_SOURCE_DIR}/)
    add_custom_command(OUTPUT ${BUGREPORTS01_GENERATED}/${kind}_mutants.cpp
        COMMAND ${CMAKE_COMMAND} -DKIND=${kind} -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
                -DOUTPUT=${BUGREPORTS01_GENERATED}/${kind}_mutants.cpp
                -P ${CMAKE_SOURCE_DIR}/tests/bugreports01_mutants.cmake
        DEPENDS ${CMAKE_SOURCE_DIR}/tests/bugreports01_mutants.cmake ${CMAKE_SOURCE_DIR}/tests/mutants.cmake ${ARGN}
        COMMENT "Generating the BugReports01 counter-proofs (${kind})"
        VERBATIM)
endfunction()
aln_bugreports01_mutants(spawn gpu/shadps4/shader_recompiler/ir/passes/spawn_loop_bound.cpp)
aln_bugreports01_mutants(copy gpu/shadps4/video_core/buffer_cache/range_set.h)
aln_bugreports01_mutants(trace gpu/shim/common/gpu_trace.h gpu/shim/common/gpu_trace.cpp)
aln_bugreports01_mutants(wait gpu/shadps4/video_core/renderer_vulkan/vk_semaphore.h)

add_executable(aln-bugreports01-shader-tests EXCLUDE_FROM_ALL tests/bugreports01_shader_tests.cpp
    ${BUGREPORTS01_GENERATED}/spawn_mutants.cpp ${BUGREPORTS01_GENERATED}/copy_mutants.cpp)
add_executable(aln-bugreports01-trace-tests EXCLUDE_FROM_ALL tests/bugreports01_trace_tests.cpp
    ${BUGREPORTS01_GENERATED}/trace_mutants.cpp ${BUGREPORTS01_GENERATED}/wait_mutants.cpp)
foreach(target aln-bugreports01-shader-tests aln-bugreports01-trace-tests)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_include_directories(${target} PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
        gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
    target_compile_definitions(${target} PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(${target} PRIVATE alngpu $<$<BOOL:${WIN32}>:onecore>)
endforeach()
target_compile_options(aln-bugreports01-trace-tests PRIVATE -Wall -Wextra)

# The three spawn loops BugReports05 left without an end on broken records (tools/test.ps1 -Filter ParticleLoopHardening),
# with generated copies of the pass with one change that the tests have to notice; not part of the default build.
set(PARTICLE_LOOP_MUTANTS ${CMAKE_BINARY_DIR}/generated/particle_loop_hardening/spawn_mutants.cpp)
add_custom_command(OUTPUT ${PARTICLE_LOOP_MUTANTS}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT=${PARTICLE_LOOP_MUTANTS}
            -P ${CMAKE_SOURCE_DIR}/tests/particle_loop_hardening_mutants.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/tests/particle_loop_hardening_mutants.cmake ${CMAKE_SOURCE_DIR}/tests/mutants.cmake
            ${CMAKE_SOURCE_DIR}/gpu/shadps4/shader_recompiler/ir/passes/spawn_loop_bound.cpp
    COMMENT "Generating the ParticleLoopHardening counter-proofs"
    VERBATIM)
add_executable(aln-particle-loop-hardening-tests EXCLUDE_FROM_ALL tests/particle_loop_hardening_tests.cpp
    ${PARTICLE_LOOP_MUTANTS})
set_target_properties(aln-particle-loop-hardening-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-particle-loop-hardening-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(aln-particle-loop-hardening-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(aln-particle-loop-hardening-tests PRIVATE alngpu $<$<BOOL:${WIN32}>:onecore>)

# Issues #25, #11 and #23 (tools/test.ps1 -Issue 25,11,23): the game's particle effects over a model of its effect manager
# and of the renderer's threads, and its own particle shaders; what the three share is a target of its own. Each has
# generated copies with one change that the tests have to notice; not part of the default build. BugReports02
# (-Filter BugReports02) puts several of the effects into one fight and adds the marks of alarmed enemies.
set(PARTICLE_EFFECTS_GENERATED ${CMAKE_BINARY_DIR}/generated/particle_effects)
foreach(kind issue25 issue11 issue23 common bugreports02 metadata)
    add_custom_command(OUTPUT ${PARTICLE_EFFECTS_GENERATED}/${kind}_mutants.cpp
        COMMAND ${CMAKE_COMMAND} -DKIND=${kind} -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
                -DOUTPUT=${PARTICLE_EFFECTS_GENERATED}/${kind}_mutants.cpp
                -P ${CMAKE_SOURCE_DIR}/tests/particle_effects_mutants.cmake
        DEPENDS ${CMAKE_SOURCE_DIR}/tests/particle_effects_mutants.cmake ${CMAKE_SOURCE_DIR}/tests/mutants.cmake
                ${CMAKE_SOURCE_DIR}/gpu/shadps4/video_core/buffer_cache/dispatch_args_mirror.h
                ${CMAKE_SOURCE_DIR}/gpu/shadps4/video_core/renderer_vulkan/pending_gpu_writes.h
                ${CMAKE_SOURCE_DIR}/gpu/shadps4/video_core/texture_cache/metadata_dispatch.h
        COMMENT "Generating the particle effect counter-proofs (${kind})"
        VERBATIM)
endforeach()

function(aln_effect_test target)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_include_directories(${target} PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
        gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
    target_compile_definitions(${target} PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(${target} PRIVATE ${ARGN})
endfunction()

add_executable(aln-issue25-particle-lifetime-tests EXCLUDE_FROM_ALL tests/issue25_particle_lifetime_tests.cpp
    ${PARTICLE_EFFECTS_GENERATED}/issue25_mutants.cpp)
add_executable(aln-issue11-pickup-residue-tests EXCLUDE_FROM_ALL tests/issue11_pickup_residue_tests.cpp
    ${PARTICLE_EFFECTS_GENERATED}/issue11_mutants.cpp)
add_executable(aln-issue23-transient-lighting-tests EXCLUDE_FROM_ALL tests/issue23_transient_lighting_tests.cpp
    ${PARTICLE_EFFECTS_GENERATED}/issue23_mutants.cpp)
add_executable(aln-particle-effects-common-tests EXCLUDE_FROM_ALL tests/particle_effects_common_tests.cpp
    ${PARTICLE_EFFECTS_GENERATED}/common_mutants.cpp)
add_executable(aln-bugreports02-effects-tests EXCLUDE_FROM_ALL tests/bugreports02_effect_tests.cpp
    ${PARTICLE_EFFECTS_GENERATED}/bugreports02_mutants.cpp ${PARTICLE_EFFECTS_GENERATED}/metadata_mutants.cpp)
aln_effect_test(aln-issue25-particle-lifetime-tests alngpu $<$<BOOL:${WIN32}>:onecore>)
aln_effect_test(aln-issue11-pickup-residue-tests alngpu $<$<BOOL:${WIN32}>:onecore>)
aln_effect_test(aln-issue23-transient-lighting-tests alngpu $<$<BOOL:${WIN32}>:onecore>)
aln_effect_test(aln-bugreports02-effects-tests alngpu $<$<BOOL:${WIN32}>:onecore>)
aln_effect_test(aln-particle-effects-common-tests Threads::Threads)
target_compile_options(aln-particle-effects-common-tests PRIVATE -Wall -Wextra)

# ALN-M6M8EG: the video player over the videos of each prepared build. Not part of the default build.
add_executable(aln-bugreports06-video-tests EXCLUDE_FROM_ALL tests/bugreports06_video_tests.cpp)
aln_effect_test(aln-bugreports06-video-tests alngpu $<$<BOOL:${WIN32}>:onecore>)

# Issue #13 (tools/test.ps1 -Issue 13): the buffer cache functions as they are in the source, over a guest, a driver and a
# GPU of the tests' own; generated copies with one change each have to be noticed. No engine and no Vulkan; not part of the
# default build.
set(ISSUE13_GENERATED ${CMAKE_BINARY_DIR}/generated/issue13)
set(ISSUE13_SOURCES tests/issue13_mutants.cmake tests/mutants.cmake
    gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp
    gpu/shadps4/video_core/buffer_cache/readback_ahead.h gpu/shadps4/video_core/buffer_cache/deferred_guest_writes.h
    gpu/shadps4/video_core/buffer_cache/region_manager.h gpu/shadps4/video_core/buffer_cache/memory_tracker.h
    gpu/shadps4/video_core/buffer_cache/range_set.h)
list(TRANSFORM ISSUE13_SOURCES PREPEND ${CMAKE_SOURCE_DIR}/)
foreach(kind coherence readback performance new-buffers)
    add_custom_command(OUTPUT ${ISSUE13_GENERATED}/${kind}_mutants.cpp
        COMMAND ${CMAKE_COMMAND} -DKIND=${kind} -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
                -DOUTPUT=${ISSUE13_GENERATED}/${kind}_mutants.cpp -P ${CMAKE_SOURCE_DIR}/tests/issue13_mutants.cmake
        DEPENDS ${ISSUE13_SOURCES}
        COMMENT "Generating the issue #13 counter-proofs (${kind})"
        VERBATIM)
endforeach()
add_executable(aln-issue13-memory-coherence-tests EXCLUDE_FROM_ALL tests/issue13_memory_coherence_tests.cpp
    ${ISSUE13_GENERATED}/coherence_mutants.cpp)
add_executable(aln-issue13-readback-tests EXCLUDE_FROM_ALL tests/issue13_readback_tests.cpp
    ${ISSUE13_GENERATED}/readback_mutants.cpp)
add_executable(aln-issue13-performance-tests EXCLUDE_FROM_ALL tests/issue13_performance_tests.cpp
    ${ISSUE13_GENERATED}/performance_mutants.cpp)
foreach(target aln-issue13-memory-coherence-tests aln-issue13-readback-tests aln-issue13-performance-tests)
    target_sources(${target} PRIVATE tests/issue13_machine.cpp gpu/shadps4/common/spin_lock.cpp)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    # The shim's log header stands before the engine's.
    target_include_directories(${target} PRIVATE tests/issue13_shim gpu/shim gpu/shadps4 tests src)
    target_compile_definitions(${target} PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}" NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-sign-compare -Wno-missing-field-initializers
        -Wno-unused-lambda-capture)
    target_link_libraries(${target} PRIVATE Threads::Threads)
endforeach()

# The effects' counters on pages of their own and new buffers filled without a wait (tools/test.ps1 -Filter
# PR30ParticleMemory): the hooks on the game's own code, and the renderer's side with the measurements. Not part of the
# default build.
set(EFFECT_COUNTS_MUTANTS ${CMAKE_BINARY_DIR}/generated/effect_counts/mutants.cpp)
set(EFFECT_COUNTS_SOURCES tests/effect_counts_mutants.cmake tests/mutants.cmake src/effect_counts.cpp src/effect_counts.h
    gpu/shim/aln_effect_counts.h)
list(TRANSFORM EFFECT_COUNTS_SOURCES PREPEND ${CMAKE_SOURCE_DIR}/)
add_custom_command(OUTPUT ${EFFECT_COUNTS_MUTANTS}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT=${EFFECT_COUNTS_MUTANTS}
            -P ${CMAKE_SOURCE_DIR}/tests/effect_counts_mutants.cmake
    DEPENDS ${EFFECT_COUNTS_SOURCES}
    COMMENT "Generating the counter-proofs of the effects' memory hooks"
    VERBATIM)
add_executable(aln-effect-counts-tests EXCLUDE_FROM_ALL tests/effect_counts_tests.cpp ${EFFECT_COUNTS_MUTANTS}
    src/effect_counts.cpp src/guest_hook.c src/aim_camera.cpp src/ultrawide_camera.c src/custom_value_guard.c src/departed_player.c
    src/skip_intro.c src/exit_game.c src/online_status.c src/stepper_diag.c src/step_recovery.c src/script_hook.cpp src/runtime_hosting.cpp
    src/runtime_invasion.cpp src/runtime_cheats.cpp launcher/exit_game_script.c
    gpu/shim/aln_settings.cpp)
target_include_directories(aln-effect-counts-tests PRIVATE src launcher gpu/shim tests)
target_link_libraries(aln-effect-counts-tests PRIVATE aln_keys ZLIB::ZLIB)
add_executable(aln-pr30-particle-memory-tests EXCLUDE_FROM_ALL tests/pr30_particle_memory_tests.cpp
    ${ISSUE13_GENERATED}/new-buffers_mutants.cpp tests/issue13_machine.cpp gpu/shadps4/common/spin_lock.cpp
    src/effect_counts.cpp src/guest_hook.c)
target_include_directories(aln-pr30-particle-memory-tests PRIVATE tests/issue13_shim gpu/shim gpu/shadps4 tests src)
foreach(target aln-effect-counts-tests aln-pr30-particle-memory-tests)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_definitions(${target} PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}" NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-sign-compare -Wno-missing-field-initializers
        -Wno-unused-lambda-capture)
    target_link_libraries(${target} PRIVATE Threads::Threads)
endforeach()

# ALN-M6M8EG (tools/test.ps1 -Filter BugReports06): the game's own stepper, controller update and frame rate calls of each
# prepared build with the port's step recovery and 30 FPS menus, and the setting that chooses between them. The C sources
# are copies whose changes for the counter-proofs are off until a test turns one on. Not part of the default build.
set(BUGREPORTS06_GENERATED ${CMAKE_BINARY_DIR}/generated/bugreports06)
set(BUGREPORTS06_COPIES step_recovery.c stepper_diag.c frame_rate.c)
list(TRANSFORM BUGREPORTS06_COPIES PREPEND ${BUGREPORTS06_GENERATED}/)
add_custom_command(OUTPUT ${BUGREPORTS06_COPIES}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${BUGREPORTS06_GENERATED}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${BUGREPORTS06_GENERATED}
            -P ${CMAKE_SOURCE_DIR}/tests/bugreports06_mutants.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/tests/bugreports06_mutants.cmake ${CMAKE_SOURCE_DIR}/tests/switches.cmake
            ${CMAKE_SOURCE_DIR}/tests/mutants.cmake ${CMAKE_SOURCE_DIR}/src/step_recovery.c
            ${CMAKE_SOURCE_DIR}/src/stepper_diag.c ${CMAKE_SOURCE_DIR}/launcher/frame_rate.c
    COMMENT "Generating the BugReports06 counter-proofs"
    VERBATIM)
add_library(aln-bugreports06-engine STATIC EXCLUDE_FROM_ALL ${BUGREPORTS06_COPIES} src/guest_hook.c src/skip_intro.c)
target_include_directories(aln-bugreports06-engine PRIVATE src launcher)
target_compile_options(aln-bugreports06-engine PRIVATE -Wall -Wextra)
add_executable(aln-bugreports06-stepper-tests EXCLUDE_FROM_ALL tests/bugreports06_stepper_tests.cpp)
add_executable(aln-bugreports06-menu-tests EXCLUDE_FROM_ALL tests/bugreports06_menu_tests.cpp)
add_executable(aln-bugreports06-simulation-tests EXCLUDE_FROM_ALL tests/bugreports06_simulation_tests.cpp)
foreach(area stepper menu simulation original)
    set_target_properties(aln-bugreports06-${area}-tests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_include_directories(aln-bugreports06-${area}-tests PRIVATE tests src launcher gpu/shim)
    target_compile_definitions(aln-bugreports06-${area}-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}" NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(aln-bugreports06-${area}-tests PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    target_link_libraries(aln-bugreports06-${area}-tests PRIVATE aln-bugreports06-engine Threads::Threads)
endforeach()

# Issue #5 (tools/test.ps1 -Issue 5): a frame's way from the game to the screen in simulated time, through the production
# pacing classes, and generated copies of them with one change each that have to be noticed. No engine and no Vulkan; not
# part of the default build.
set(ISSUE5_MUTANTS ${CMAKE_BINARY_DIR}/generated/issue5/pacing_mutants.cpp)
set(ISSUE5_SOURCES tests/issue5_mutants.cmake tests/mutants.cmake gpu/shim/aln_flip_slots.h gpu/shim/aln_present.h
    gpu/shim/aln_frame_pacing.h gpu/shim/aln_pacing_stats.h)
list(TRANSFORM ISSUE5_SOURCES PREPEND ${CMAKE_SOURCE_DIR}/)
add_custom_command(OUTPUT ${ISSUE5_MUTANTS}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT=${ISSUE5_MUTANTS}
            -P ${CMAKE_SOURCE_DIR}/tests/issue5_mutants.cmake
    DEPENDS ${ISSUE5_SOURCES}
    COMMENT "Generating the issue #5 counter-proofs"
    VERBATIM)
add_executable(aln-issue5-frame-pacing-tests EXCLUDE_FROM_ALL tests/issue5_frame_pacing_tests.cpp ${ISSUE5_MUTANTS})
set_target_properties(aln-issue5-frame-pacing-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-issue5-frame-pacing-tests PRIVATE gpu/shim gpu/shadps4 tests src)
target_compile_definitions(aln-issue5-frame-pacing-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}" NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(aln-issue5-frame-pacing-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-issue5-frame-pacing-tests PRIVATE Threads::Threads)

# Bug report lot 03 (tools/test.ps1 -Filter BugReports03): four slow computers in the pipeline of issue #5 and the part of
# a bug report that explains such a session, with changed copies that have to be noticed; not part of the default build.
set(BUGREPORTS03_MUTANTS ${CMAKE_BINARY_DIR}/generated/bugreports03/performance_mutants.cpp)
set(BUGREPORTS03_SOURCES tests/bugreports03_mutants.cmake tests/mutants.cmake gpu/shim/aln_flip_slots.h
    gpu/shim/aln_present.h launcher/performance_report.h)
list(TRANSFORM BUGREPORTS03_SOURCES PREPEND ${CMAKE_SOURCE_DIR}/)
add_custom_command(OUTPUT ${BUGREPORTS03_MUTANTS}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT=${BUGREPORTS03_MUTANTS}
            -P ${CMAKE_SOURCE_DIR}/tests/bugreports03_mutants.cmake
    DEPENDS ${BUGREPORTS03_SOURCES}
    COMMENT "Generating the BugReports03 counter-proofs"
    VERBATIM)
add_executable(aln-bugreports03-performance-tests EXCLUDE_FROM_ALL tests/bugreports03_performance_tests.cpp ${BUGREPORTS03_MUTANTS})
set_target_properties(aln-bugreports03-performance-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-bugreports03-performance-tests PRIVATE gpu/shim gpu/shadps4 launcher tests src)
target_compile_definitions(aln-bugreports03-performance-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}" NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(aln-bugreports03-performance-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-bugreports03-performance-tests PRIVATE Threads::Threads)

# Focused tests of the local VK_EXT_device_fault vendor binary artifact (tools/test.ps1); no Vulkan device.
add_executable(aln-gpu-fault-artifact-tests EXCLUDE_FROM_ALL tests/gpu_fault_artifact_tests.cpp
    src/gpu_fault_artifact.c)
set_target_properties(aln-gpu-fault-artifact-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)
target_include_directories(aln-gpu-fault-artifact-tests PRIVATE tests src)
target_compile_definitions(aln-gpu-fault-artifact-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-gpu-fault-artifact-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the graceful device-lost path: first-fault ownership, stopped submissions and waits, the crash report
# reason (tools/test.ps1); no Vulkan device. Not part of the default build.
add_executable(aln-device-lost-tests EXCLUDE_FROM_ALL tests/device_lost_tests.cpp)
set_target_properties(aln-device-lost-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-device-lost-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(aln-device-lost-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-device-lost-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-device-lost-tests PRIVATE alngpu)

# Focused tests of the deferred Vulkan command recording (tools/test.ps1); not part of the default build.
add_executable(aln-gpu-recording-tests EXCLUDE_FROM_ALL tests/gpu_recording_tests.cpp)
set_target_properties(aln-gpu-recording-tests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-gpu-recording-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_link_libraries(aln-gpu-recording-tests PRIVATE alngpu)

# Focused tests of the Renderer setting and the OpenGL requirements (tools/test.ps1); not part of the default build.
add_executable(aln-renderer-selection-tests EXCLUDE_FROM_ALL tests/renderer_selection_tests.cpp)
set_target_properties(aln-renderer-selection-tests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-renderer-selection-tests PRIVATE gpu/shim gpu/shadps4)
target_compile_definitions(aln-renderer-selection-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-renderer-selection-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the OpenGL detiler and of the emitted GLSL through glslangValidator (tools/test.ps1); no OpenGL
# context. Not part of the default build.
add_executable(aln-opengl-backend-tests EXCLUDE_FROM_ALL tests/opengl_backend_tests.cpp)
set_target_properties(aln-opengl-backend-tests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-opengl-backend-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(aln-opengl-backend-tests PRIVATE ALN_GLSLANG="${GLSLANG_COMPILER}")
target_link_libraries(aln-opengl-backend-tests PRIVATE alngpu $<$<BOOL:${WIN32}>:onecore>)

# Focused tests of the OpenGL write watch against real page faults, and of the state tracker and stream ring against
# recording entry points (tools/test.ps1); no OpenGL context. Not part of the default build.
add_executable(aln-opengl-perf-tests EXCLUDE_FROM_ALL tests/opengl_perf_tests.cpp)
set_target_properties(aln-opengl-perf-tests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-opengl-perf-tests PRIVATE gpu/shim gpu/shadps4)
target_compile_definitions(aln-opengl-perf-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-opengl-perf-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-opengl-perf-tests PRIVATE SDL3::SDL3 Threads::Threads)

# Focused tests of the Proton/Wine SDL HIDAPI default; not part of the default build.
add_executable(aln-sdl-compat-tests EXCLUDE_FROM_ALL tests/sdl_compat_tests.cpp)
set_target_properties(aln-sdl-compat-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-sdl-compat-tests PRIVATE src)
target_compile_definitions(aln-sdl-compat-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-sdl-compat-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the game window's cursor visibility (tools/test.ps1); not part of the default build.
add_executable(aln-cursor-tests EXCLUDE_FROM_ALL tests/cursor_tests.cpp)
set_target_properties(aln-cursor-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-cursor-tests PRIVATE gpu/shim src)
target_compile_definitions(aln-cursor-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-cursor-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the camera hooks mouse aiming uses (tools/test.ps1); not part of the default build.
add_executable(aln-aim-camera-tests EXCLUDE_FROM_ALL tests/aim_camera_tests.cpp src/aim_camera.cpp src/ultrawide_camera.c
    src/guest_hook.c src/effect_counts.cpp)
set_target_properties(aln-aim-camera-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-aim-camera-tests PRIVATE src)
target_compile_definitions(aln-aim-camera-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-aim-camera-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the windowed-mode size and centring arithmetic; not part of the default build.
add_executable(aln-window-tests EXCLUDE_FROM_ALL tests/window_fit_tests.cpp)
set_target_properties(aln-window-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-window-tests PRIVATE src)
target_compile_definitions(aln-window-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-window-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the launcher's renderer order, module pinning, frame cap and telemetry; no window. Not part of the
# default build.
add_executable(aln-launcher-renderer-tests EXCLUDE_FROM_ALL tests/launcher_renderer_tests.cpp)
set_target_properties(aln-launcher-renderer-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-launcher-renderer-tests PRIVATE launcher)
target_compile_definitions(aln-launcher-renderer-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-launcher-renderer-tests PRIVATE -Wall -Wextra -Werror)

# The launcher without Vulkan: the Vulkan probe on scripted systems, the graphics card list and its crash marker, the
# probe's delay and --launcher-renderer's arguments; no window, no SDL, no Vulkan.
add_executable(aln-launcher-startup-tests EXCLUDE_FROM_ALL tests/launcher_startup_tests.cpp launcher/game_process.cpp)
set_target_properties(aln-launcher-startup-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-launcher-startup-tests PRIVATE launcher src gpu/shim)
target_compile_definitions(aln-launcher-startup-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-launcher-startup-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-launcher-startup-tests PRIVATE Threads::Threads)

# Focused tests of the swapchain image count, present mode, Gamescope detection and the Gamescope-only flip pacing;
# not part of the default build.
add_executable(aln-present-tests EXCLUDE_FROM_ALL tests/present_tests.cpp)
set_target_properties(aln-present-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-present-tests PRIVATE gpu/shim)
target_compile_definitions(aln-present-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-present-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the Frame rate setting and the game's flip-paced timing under it (tools/test.ps1); not part of the
# default build.
add_executable(aln-frame-pacing-tests EXCLUDE_FROM_ALL tests/frame_pacing_tests.cpp src/stepper_diag.c src/step_recovery.c src/guest_hook.c)
set_target_properties(aln-frame-pacing-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-frame-pacing-tests PRIVATE gpu/shim src gpu/shadps4)
target_compile_definitions(aln-frame-pacing-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-frame-pacing-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-frame-pacing-tests PRIVATE Threads::Threads)

# Focused tests of the stale audio backlog protection (tools/test.ps1); no SDL, no audio device. Not part of the default
# build.
add_executable(aln-audio-backlog-tests EXCLUDE_FROM_ALL tests/audio_backlog_tests.cpp)
set_target_properties(aln-audio-backlog-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-audio-backlog-tests PRIVATE src)
target_compile_definitions(aln-audio-backlog-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-audio-backlog-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of command memory read in place and indirect buffer range validation (tools/test.ps1); not part of the
# default build.
add_executable(aln-command-snapshot-tests EXCLUDE_FROM_ALL tests/command_snapshot_tests.cpp)
set_target_properties(aln-command-snapshot-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-command-snapshot-tests PRIVATE gpu/shadps4)
target_compile_definitions(aln-command-snapshot-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-command-snapshot-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-command-snapshot-tests PRIVATE Threads::Threads)

# Focused tests of the AvPlayer worker threads joining themselves and each other (tools/test.ps1); not part of the default build.
add_executable(aln-avplayer-thread-tests EXCLUDE_FROM_ALL tests/avplayer_thread_tests.cpp)
set_target_properties(aln-avplayer-thread-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(aln-avplayer-thread-tests PRIVATE gpu/shadps4)
target_compile_definitions(aln-avplayer-thread-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(aln-avplayer-thread-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-avplayer-thread-tests PRIVATE Threads::Threads)

# Focused tests of the controller prompt style, asset patch identity and generated Xbox glyph table (tools/test.ps1,
# tools/build.sh --test); not part of the default build.
add_executable(aln-controller-prompts-tests EXCLUDE_FROM_ALL tests/controller_prompts_tests.c
    launcher/controller_prompts_style.c launcher/controller_prompts_data.c)
target_include_directories(aln-controller-prompts-tests PRIVATE launcher)
target_compile_options(aln-controller-prompts-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-controller-prompts-tests PRIVATE ZLIB::ZLIB)

# Focused tests of True Ultrawide: aspect math, the video side fill, the menu layout, video placement and pause cover patches
# on the prepared builds and the overlay the guest reads (tools/test.ps1, tools/build.sh --test); not part of the default build.
add_executable(aln-true-ultrawide-tests EXCLUDE_FROM_ALL tests/true_ultrawide_tests.cpp launcher/ultrawide_layout.cpp
    launcher/ultrawide_screen.cpp launcher/ultrawide_screen_pieces.c src/ultrawide_camera.c src/guest_hook.c
    launcher/ultrawide_script.c launcher/controller_prompts_data.c launcher/exit_game_script.c
    launcher/online_status_script.c launcher/resolution.c src/video_side_fill.c src/runtime_file.c
    $<$<BOOL:${WIN32}>:src/compat_win.c>)
target_include_directories(aln-true-ultrawide-tests PRIVATE launcher src gpu/shim)
target_compile_definitions(aln-true-ultrawide-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-true-ultrawide-tests PRIVATE -Wall -Wextra)
set_target_properties(aln-true-ultrawide-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
if (WIN32)
    target_link_libraries(aln-true-ultrawide-tests PRIVATE ZLIB::ZLIB bcrypt -pthread)
else()
    target_link_libraries(aln-true-ultrawide-tests PRIVATE ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS})
endif()

# Focused test of the borrowed overlay data in the guest file layer (tools/test.ps1); not part of the default build.
add_executable(aln-runtime-overlay-tests EXCLUDE_FROM_ALL tests/runtime_file_overlay_tests.c src/runtime_file.c
    $<$<BOOL:${WIN32}>:src/compat_win.c>)
target_include_directories(aln-runtime-overlay-tests PRIVATE src)
target_compile_definitions(aln-runtime-overlay-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
if (WIN32)
    target_link_libraries(aln-runtime-overlay-tests PRIVATE bcrypt -pthread)
else()
    target_link_libraries(aln-runtime-overlay-tests PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()

# Focused tests of the save data commit and profile isolation, and of the local NP identity layer (tools/test.ps1);
# not part of the default build.
add_executable(aln-savedata-tests EXCLUDE_FROM_ALL tests/savedata_tests.c src/runtime_savedata.c src/runtime_file.c
    $<$<BOOL:${WIN32}>:src/compat_win.c>)
target_include_directories(aln-savedata-tests PRIVATE src)
target_compile_definitions(aln-savedata-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-savedata-tests PRIVATE -Wall -Wextra -Werror)
# Characters of builds that share one save folder (tools/test.ps1 -Filter GameBuildParity), on switched copies.
set(SAVE_BUILDS_COPIES ${CMAKE_BINARY_DIR}/generated/save_builds)
add_custom_command(OUTPUT ${SAVE_BUILDS_COPIES}/save_heroes.cpp ${SAVE_BUILDS_COPIES}/runtime_save_builds.cpp
        ${SAVE_BUILDS_COPIES}/unx/whole_file.h
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${SAVE_BUILDS_COPIES}
            -P ${CMAKE_SOURCE_DIR}/tests/save_builds_mutants.cmake
    DEPENDS tests/save_builds_mutants.cmake tests/switches.cmake tests/mutants.cmake src/unx/save_heroes.cpp
            src/runtime_save_builds.cpp src/unx/whole_file.h
    COMMENT "Generating the save compatibility counter-proofs"
    VERBATIM)
add_executable(aln-save-builds-tests EXCLUDE_FROM_ALL tests/save_builds_tests.cpp ${SAVE_BUILDS_COPIES}/save_heroes.cpp
    ${SAVE_BUILDS_COPIES}/runtime_save_builds.cpp ${SAVE_BUILDS_COPIES}/unx/whole_file.h src/unx/unx_integrity.cpp
    src/runtime_savedata.c src/runtime_file.c
    $<$<BOOL:${WIN32}>:src/compat_win.c>)
# Several games of one profile, each a process (tools/test.ps1 -Filter Post030Review), on switched copies.
set(SHARED_PROFILE_COPIES ${CMAKE_BINARY_DIR}/generated/shared_profile)
add_custom_command(OUTPUT ${SHARED_PROFILE_COPIES}/runtime_savedata.c ${SHARED_PROFILE_COPIES}/unx_integrity.cpp
        ${SHARED_PROFILE_COPIES}/unx/whole_file.h ${SHARED_PROFILE_COPIES}/runtime_file.c
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${SHARED_PROFILE_COPIES}
            -P ${CMAKE_SOURCE_DIR}/tests/shared_profile_mutants.cmake
    DEPENDS tests/shared_profile_mutants.cmake tests/switches.cmake tests/mutants.cmake src/runtime_savedata.c
            src/runtime_file.c src/unx/unx_integrity.cpp src/unx/whole_file.h src/disk_sync.h src/file_lock.h src/interrupted.h
    COMMENT "Generating the shared profile counter-proofs"
    VERBATIM)
add_executable(aln-shared-profile-tests EXCLUDE_FROM_ALL tests/shared_profile_tests.cpp
    ${SHARED_PROFILE_COPIES}/runtime_savedata.c ${SHARED_PROFILE_COPIES}/unx_integrity.cpp
    ${SHARED_PROFILE_COPIES}/unx/whole_file.h src/unx/save_heroes.cpp src/runtime_save_builds.cpp
    ${SHARED_PROFILE_COPIES}/runtime_file.c
    $<$<BOOL:${WIN32}>:src/compat_win.c>)
foreach(target aln-save-builds-tests aln-shared-profile-tests)
    target_include_directories(${target} PRIVATE src tests)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(${target} PRIVATE aln_net ZLIB::ZLIB
        $<IF:$<BOOL:${WIN32}>,bcrypt;-pthread,Threads::Threads;${CMAKE_DL_LIBS}>)
endforeach()
# A game that ends itself during a save (tools/test.ps1 -Filter Release040Parity), on switched copies.
set(LOAD_EXEC_COPIES ${CMAKE_BINARY_DIR}/generated/load_exec)
add_custom_command(OUTPUT ${LOAD_EXEC_COPIES}/runtime_services.c ${LOAD_EXEC_COPIES}/runtime_online.cpp
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${LOAD_EXEC_COPIES}
            -P ${CMAKE_SOURCE_DIR}/tests/load_exec_mutants.cmake
    DEPENDS tests/load_exec_mutants.cmake tests/switches.cmake tests/mutants.cmake src/runtime_services.c
            src/runtime_online.cpp
    COMMENT "Generating the counter-proofs of a game that ends itself"
    VERBATIM)
add_executable(aln-load-exec-tests EXCLUDE_FROM_ALL tests/load_exec_tests.cpp ${LOAD_EXEC_COPIES}/runtime_services.c
    ${LOAD_EXEC_COPIES}/runtime_online.cpp src/runtime_integrity.cpp src/runtime_savedata.c src/runtime_save_builds.cpp
    src/runtime_file.c $<$<BOOL:${WIN32}>:src/compat_win.c>)
target_include_directories(aln-load-exec-tests PRIVATE src launcher tests)
set_target_properties(aln-load-exec-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-load-exec-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-load-exec-tests PRIVATE aln_unx aln_net aln_startup_phase ZLIB::ZLIB
    $<IF:$<BOOL:${WIN32}>,ws2_32;bcrypt;-pthread,Threads::Threads;${CMAKE_DL_LIBS}>)
# The installer of the game's texts on made-up games of 18 languages (tools/test.ps1 -Filter Post030Review).
set(TEXT_LANGUAGES_COPY ${CMAKE_BINARY_DIR}/generated/text_languages/text_fix_stream.cpp)
add_custom_command(OUTPUT ${TEXT_LANGUAGES_COPY}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${CMAKE_BINARY_DIR}/generated/text_languages
            -P ${CMAKE_SOURCE_DIR}/tests/text_languages_mutants.cmake
    DEPENDS tests/text_languages_mutants.cmake tests/switches.cmake tests/mutants.cmake launcher/text_fix_stream.cpp
    COMMENT "Generating the text languages counter-proofs"
    VERBATIM)
add_executable(aln-text-languages-tests EXCLUDE_FROM_ALL tests/text_languages_tests.cpp ${TEXT_LANGUAGES_COPY})
target_include_directories(aln-text-languages-tests PRIVATE tests src launcher)
set_target_properties(aln-text-languages-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-text-languages-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-text-languages-tests PRIVATE ZLIB::ZLIB)
# ALN-VECBNJ: the stall watchdog over the real save data layer on a controlled clock (tools/test.ps1).
add_executable(aln-stall-diag-tests EXCLUDE_FROM_ALL tests/stall_diag_tests.c src/boot_diagnostic.c
    src/runtime_savedata.c src/runtime_file.c $<$<BOOL:${WIN32}>:src/compat_win.c>)
target_include_directories(aln-stall-diag-tests PRIVATE src)
target_compile_definitions(aln-stall-diag-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-stall-diag-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-stall-diag-tests PRIVATE aln_startup_phase
    $<IF:$<BOOL:${WIN32}>,bcrypt;-pthread,Threads::Threads;${CMAKE_DL_LIBS}>)
add_executable(aln-np-tests EXCLUDE_FROM_ALL tests/np_tests.c src/runtime_np.c)
target_include_directories(aln-np-tests PRIVATE src)
target_compile_options(aln-np-tests PRIVATE -Wall -Wextra -Werror)
# The network status box: its states, texts per language, hook sites, the never-issued authorization code and the script
# patch run on each prepared build's bytecode (no game).
add_executable(aln-online-status-tests EXCLUDE_FROM_ALL tests/online_status_tests.c src/online_status.c src/guest_hook.c
    src/runtime_np.c launcher/exit_game_script.c launcher/online_status_script.c)
target_include_directories(aln-online-status-tests PRIVATE src launcher)
target_compile_definitions(aln-online-status-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-online-status-tests PRIVATE -Wall -Wextra -Werror)
if (WIN32)
    target_link_libraries(aln-savedata-tests PRIVATE bcrypt -pthread)
    target_link_libraries(aln-np-tests PRIVATE -pthread)
    target_link_libraries(aln-online-status-tests PRIVATE ZLIB::ZLIB -pthread)
else()
    target_link_libraries(aln-savedata-tests PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    target_link_libraries(aln-np-tests PRIVATE Threads::Threads)
    target_link_libraries(aln-online-status-tests PRIVATE ZLIB::ZLIB Threads::Threads)
endif()
# The classic Matching2, NpWebApi sessions, the Invitation dialog, DGRAM_P2P entry points and the launcher's online client
# against a loopback development lobby (tools/test.ps1 starts one).
add_executable(aln-online-hle-tests EXCLUDE_FROM_ALL tests/online_hle_tests.cpp src/runtime_matching2.cpp src/runtime_p2p.cpp
    src/runtime_unx.cpp    src/runtime_webapi.cpp src/runtime_invasion.cpp src/online_status.c src/guest_hook.c src/step_recovery.c launcher/online_client.cpp launcher/online_view.cpp)
target_include_directories(aln-online-hle-tests PRIVATE src launcher)
set_target_properties(aln-online-hle-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-online-hle-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-online-hle-tests PRIVATE aln_unx aln_net aln_startup_phase)
# The foreign-call register probe and the pipeline binary guard (ALN-VLP793, ALN-ZLYNBF); no game, no window.
add_executable(aln-abi-probe-tests EXCLUDE_FROM_ALL tests/abi_probe_tests.cpp gpu/shim/aln_abi_probe.cpp)
target_include_directories(aln-abi-probe-tests PRIVATE gpu/shim gpu/shadps4)
target_compile_definitions(aln-abi-probe-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
set_target_properties(aln-abi-probe-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-abi-probe-tests PRIVATE -Wall -Wextra)
# The NpScore library on a fake Worker: entry layouts, the request lifecycle and the results the game takes specially.
add_executable(aln-score-tests EXCLUDE_FROM_ALL tests/score_tests.cpp)
target_include_directories(aln-score-tests PRIVATE src)
set_target_properties(aln-score-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-score-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-score-tests PRIVATE aln_unx aln_net $<$<NOT:$<BOOL:${WIN32}>>:Threads::Threads>)
# The original UNX protocol, the virtual endpoint on a fake lobby, and the per-character integrity marks; no game, no window.
add_executable(aln-unx-tests EXCLUDE_FROM_ALL tests/unx_tests.cpp src/runtime_unx.cpp src/runtime_invasion.cpp)
target_include_directories(aln-unx-tests PRIVATE src)
set_target_properties(aln-unx-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-unx-tests PRIVATE -Wall -Wextra)
target_compile_definitions(aln-unx-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-unx-tests PRIVATE aln_unx aln_net $<$<NOT:$<BOOL:${WIN32}>>:Threads::Threads>)
# Bug report lot 04 (tools/test.ps1 -Filter BugReports04): the XP of a mission from each prepared build's own scripts over
# the UNX connection and a loopback development lobby into the league, with changed copies that have to be noticed.
set(BUGREPORTS04_MUTANTS ${CMAKE_BINARY_DIR}/generated/bugreports04/runs_mutants.cpp)
add_custom_command(OUTPUT ${BUGREPORTS04_MUTANTS}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT=${BUGREPORTS04_MUTANTS}
            -P ${CMAKE_SOURCE_DIR}/tests/bugreports04_mutants.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/tests/bugreports04_mutants.cmake ${CMAKE_SOURCE_DIR}/tests/mutants.cmake
            ${CMAKE_SOURCE_DIR}/src/unx/mission_runs.h ${CMAKE_SOURCE_DIR}/src/unx/unx_router.h
            ${CMAKE_SOURCE_DIR}/src/unx/unx_router.cpp
    COMMENT "Generating the BugReports04 counter-proofs"
    VERBATIM)
add_executable(aln-bugreports04-xp-tests EXCLUDE_FROM_ALL tests/bugreports04_xp_tests.cpp ${BUGREPORTS04_MUTANTS}
    launcher/unx_assignments_script.c launcher/room_leave_script.c launcher/league_row_script.c launcher/build_parity_script.c launcher/script_copies.c
    launcher/exit_game_script.c launcher/online_status_script.c launcher/ultrawide_script.c
    launcher/store_shortcut_script.c src/script_hook.cpp src/runtime_hosting.cpp src/runtime_invasion.cpp
    src/guest_hook.c src/runtime_cheats.cpp src/runtime_unx.cpp)
target_include_directories(aln-bugreports04-xp-tests PRIVATE tests gpu/shim src launcher)
set_target_properties(aln-bugreports04-xp-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_definitions(aln-bugreports04-xp-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(aln-bugreports04-xp-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-bugreports04-xp-tests PRIVATE aln_unx aln_net ZLIB::ZLIB $<$<NOT:$<BOOL:${WIN32}>>:Threads::Threads>)
# ALN-B2J5JN (tools/test.ps1 -Filter BugReports07): the league XP from the Worker of a loopback development lobby through the
# Router into the League row and the number formatting of each prepared build.
set(BUGREPORTS07_GENERATED ${CMAKE_BINARY_DIR}/generated/bugreports07)
set(BUGREPORTS07_COPIES ${BUGREPORTS07_GENERATED}/league_score.cpp ${BUGREPORTS07_GENERATED}/unx_router.cpp
    ${BUGREPORTS07_GENERATED}/league_row_script.cpp)
add_custom_command(OUTPUT ${BUGREPORTS07_COPIES}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${BUGREPORTS07_GENERATED}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${BUGREPORTS07_GENERATED}
            -P ${CMAKE_SOURCE_DIR}/tests/bugreports07_mutants.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/tests/bugreports07_mutants.cmake ${CMAKE_SOURCE_DIR}/tests/switches.cmake
            ${CMAKE_SOURCE_DIR}/tests/mutants.cmake ${CMAKE_SOURCE_DIR}/src/unx/league_score.cpp
            ${CMAKE_SOURCE_DIR}/src/unx/unx_router.cpp ${CMAKE_SOURCE_DIR}/launcher/league_row_script.c
    COMMENT "Generating the BugReports07 counter-proofs"
    VERBATIM)
add_executable(aln-bugreports07-league-xp-tests EXCLUDE_FROM_ALL tests/bugreports07_league_xp_tests.cpp ${BUGREPORTS07_COPIES}
    launcher/unx_assignments_script.c launcher/room_leave_script.c launcher/build_parity_script.c launcher/script_copies.c launcher/rankings_model.cpp
    launcher/exit_game_script.c launcher/online_status_script.c launcher/ultrawide_script.c
    launcher/store_shortcut_script.c src/script_hook.cpp src/runtime_hosting.cpp
    src/runtime_invasion.cpp src/guest_hook.c src/runtime_cheats.cpp src/runtime_unx.cpp)
target_include_directories(aln-bugreports07-league-xp-tests PRIVATE tests gpu/shim src launcher)
set_target_properties(aln-bugreports07-league-xp-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_definitions(aln-bugreports07-league-xp-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}" NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(aln-bugreports07-league-xp-tests PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
target_link_libraries(aln-bugreports07-league-xp-tests PRIVATE aln_unx aln_net ZLIB::ZLIB $<$<NOT:$<BOOL:${WIN32}>>:Threads::Threads>)
# What the older builds lack of 1.06 (tools/test.ps1 -Filter GameBuildParity, and LeagueBuildParity for the leagues alone):
# their own scripts before and after launcher/build_parity_script.c, and one league of the three builds on a loopback lobby.
set(BUILD_PARITY_COPY ${CMAKE_BINARY_DIR}/generated/build_parity/build_parity_script.cpp)
set(GAME_START_COPY ${CMAKE_BINARY_DIR}/generated/build_parity/exit_game_stream.cpp)
set(LEAGUE_NAMES_COPY ${CMAKE_BINARY_DIR}/generated/build_parity/league_names.cpp)
set(SCRIPT_COPIES_COPY ${CMAKE_BINARY_DIR}/generated/build_parity/script_copies.cpp)
set(MENU_LAYOUT_COPY ${CMAKE_BINARY_DIR}/generated/build_parity/ultrawide_layout.cpp)
set(ONLINE_VERSION_COPY ${CMAKE_BINARY_DIR}/generated/build_parity/online_version.cpp)
set(UNX_VALUE_COPY ${CMAKE_BINARY_DIR}/generated/build_parity/unx_value.cpp)
set(DEPARTED_PLAYER_COPY ${CMAKE_BINARY_DIR}/generated/build_parity/departed_player.cpp)
set(BALANCE_TABLES_COPY ${CMAKE_BINARY_DIR}/generated/build_parity/balance_tables.cpp)
set(LOOT_RARITY_COPY ${CMAKE_BINARY_DIR}/generated/build_parity/loot_rarity.cpp)
add_custom_command(OUTPUT ${BUILD_PARITY_COPY} ${GAME_START_COPY} ${LEAGUE_NAMES_COPY} ${SCRIPT_COPIES_COPY} ${MENU_LAYOUT_COPY} ${ONLINE_VERSION_COPY} ${UNX_VALUE_COPY} ${DEPARTED_PLAYER_COPY} ${BALANCE_TABLES_COPY} ${LOOT_RARITY_COPY}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/generated/build_parity
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT_DIR=${CMAKE_BINARY_DIR}/generated/build_parity
            -P ${CMAKE_SOURCE_DIR}/tests/build_parity_mutants.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/tests/build_parity_mutants.cmake ${CMAKE_SOURCE_DIR}/tests/switches.cmake
            ${CMAKE_SOURCE_DIR}/tests/mutants.cmake ${CMAKE_SOURCE_DIR}/launcher/build_parity_script.c
            ${CMAKE_SOURCE_DIR}/launcher/exit_game_stream.cpp ${CMAKE_SOURCE_DIR}/launcher/league_names.c
            ${CMAKE_SOURCE_DIR}/launcher/script_copies.c ${CMAKE_SOURCE_DIR}/launcher/script_copies.inc
            ${CMAKE_SOURCE_DIR}/launcher/ultrawide_layout.cpp ${CMAKE_SOURCE_DIR}/src/net/online_version.cpp
            ${CMAKE_SOURCE_DIR}/src/unx/unx_value.cpp ${CMAKE_SOURCE_DIR}/src/departed_player.c
            ${CMAKE_SOURCE_DIR}/launcher/balance_tables.cpp ${CMAKE_SOURCE_DIR}/src/loot_rarity.c
    COMMENT "Generating the build parity counter-proofs"
    VERBATIM)
add_custom_target(aln-build-parity-copy DEPENDS ${BUILD_PARITY_COPY} ${GAME_START_COPY} ${LEAGUE_NAMES_COPY} ${SCRIPT_COPIES_COPY} ${MENU_LAYOUT_COPY} ${ONLINE_VERSION_COPY} ${UNX_VALUE_COPY} ${DEPARTED_PLAYER_COPY} ${BALANCE_TABLES_COPY} ${LOOT_RARITY_COPY})
add_executable(aln-level-cap-tests EXCLUDE_FROM_ALL tests/level_cap_tests.cpp ${UNX_VALUE_COPY})
target_link_libraries(aln-level-cap-tests PRIVATE aln_net)
add_executable(aln-build-parity-tests EXCLUDE_FROM_ALL tests/build_parity_tests.cpp ${GAME_START_COPY} ${SCRIPT_COPIES_COPY} ${ONLINE_VERSION_COPY})
target_compile_definitions(aln-build-parity-tests PRIVATE ALN_PORT_VERSION="${ALN_PORT_VERSION}")
add_executable(aln-league-parity-tests EXCLUDE_FROM_ALL tests/league_parity_tests.cpp src/runtime_unx.cpp)
add_executable(aln-build-parity-behaviour-tests EXCLUDE_FROM_ALL tests/build_parity_behaviour_tests.cpp ${LEAGUE_NAMES_COPY} launcher/text_fix.c launcher/text_fix_stream.cpp
    src/step_recovery.c)
add_executable(aln-six-difficulties-tests EXCLUDE_FROM_ALL tests/six_difficulties_tests.cpp ${MENU_LAYOUT_COPY}
    launcher/controller_prompts_data.c launcher/resolution.c)
add_executable(aln-balance-parity-tests EXCLUDE_FROM_ALL tests/balance_parity_tests.cpp ${BALANCE_TABLES_COPY} ${LOOT_RARITY_COPY})
foreach(target aln-build-parity-tests aln-build-parity-behaviour-tests aln-league-parity-tests aln-six-difficulties-tests aln-level-cap-tests aln-balance-parity-tests)
    target_sources(${target} PRIVATE ${BUILD_PARITY_COPY}
        launcher/unx_assignments_script.c launcher/room_leave_script.c launcher/league_row_script.c launcher/exit_game_script.c
        launcher/online_status_script.c launcher/ultrawide_script.c launcher/store_shortcut_script.c src/script_hook.cpp
        src/runtime_hosting.cpp src/runtime_invasion.cpp src/guest_hook.c src/runtime_cheats.cpp)
    add_dependencies(${target} aln-build-parity-copy)
    target_include_directories(${target} PRIVATE tests gpu/shim src launcher)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_definitions(${target} PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}" NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(${target} PRIVATE -Wall -Wextra)
    target_link_libraries(${target} PRIVATE ZLIB::ZLIB)
endforeach()
set_target_properties(aln-balance-parity-tests PROPERTIES CXX_STANDARD 23)
target_compile_options(aln-balance-parity-tests PRIVATE -Wno-missing-field-initializers)
target_link_libraries(aln-league-parity-tests PRIVATE aln_unx aln_net $<$<NOT:$<BOOL:${WIN32}>>:Threads::Threads>)
add_executable(aln-departed-player-tests EXCLUDE_FROM_ALL tests/departed_player_tests.cpp ${DEPARTED_PLAYER_COPY} src/guest_hook.c)
add_dependencies(aln-departed-player-tests aln-build-parity-copy)
target_include_directories(aln-departed-player-tests PRIVATE tests gpu/shim src)
set_target_properties(aln-departed-player-tests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_definitions(aln-departed-player-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}" NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(aln-departed-player-tests PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
# Local co-op input: SDL3 virtual gamepads through libScePad and libSceUserService; no window, no physical controller.
add_executable(aln-local-pad-tests EXCLUDE_FROM_ALL tests/local_pad_tests.c src/runtime_pad.c src/runtime_users.c)
target_include_directories(aln-local-pad-tests PRIVATE src)
target_compile_options(aln-local-pad-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aln-local-pad-tests PRIVATE aln_keys SDL3::SDL3 $<IF:$<BOOL:${WIN32}>,-pthread,Threads::Threads>
    $<$<NOT:$<BOOL:${WIN32}>>:m>)
# The launcher's Online page model (sections, connection status, friends, invitations, public rooms); no window.
add_executable(aln-online-view-tests EXCLUDE_FROM_ALL tests/online_view_tests.cpp launcher/online_view.cpp)
target_include_directories(aln-online-view-tests PRIVATE launcher src)
set_target_properties(aln-online-view-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-online-view-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-online-view-tests PRIVATE aln_net)

# The launcher's Rankings page model (boards, requests, answers, countdown, request cache); no window.
add_executable(aln-rankings-tests EXCLUDE_FROM_ALL tests/rankings_tests.cpp launcher/rankings_model.cpp)
target_include_directories(aln-rankings-tests PRIVATE launcher src)
set_target_properties(aln-rankings-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-rankings-tests PRIVATE -Wall -Wextra)
target_link_libraries(aln-rankings-tests PRIVATE aln_unx aln_net)

foreach(target IN ITEMS aln-paths-tests aln-online-hle-tests aln-trophy-tests
                        aln-update-network-tests aln-incident-upload-tests aln-opengl-backend-tests
                        aln-update-helper-tests aln-local-pad-tests aln-content-tests
                        aln-log-tests aln-crash-guard-tests)
    if(TARGET ${target})
        target_compile_definitions(${target} PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    endif()
endforeach()

# ALN-C94WCH: the Stated custom-value destroy guard's decision and stub size.
add_executable(aln-custom-value-guard-tests EXCLUDE_FROM_ALL tests/custom_value_guard_tests.cpp src/custom_value_guard.c
    src/guest_hook.c)
target_include_directories(aln-custom-value-guard-tests PRIVATE src)
target_compile_options(aln-custom-value-guard-tests PRIVATE -Wall -Wextra -Werror)

if (NOT WIN32)
    # Focused tests of the memory and fiber layers (tools/build.sh --test); not part of the default build.
    add_executable(aln-runtime-tests EXCLUDE_FROM_ALL tests/runtime_tests.c src/runtime_memory.c src/runtime_fiber.c src/runtime_thread.c)
    target_include_directories(aln-runtime-tests PRIVATE src)
    target_compile_options(aln-runtime-tests PRIVATE -Wall -Wextra -Werror -fno-omit-frame-pointer)
    target_link_libraries(aln-runtime-tests PRIVATE aln_startup_phase Threads::Threads ${CMAKE_DL_LIBS})

    # A peer that closes its socket fails the write instead of killing the process.
    add_executable(aln-sigpipe-tests EXCLUDE_FROM_ALL tests/sigpipe_tests.c)
    target_compile_definitions(aln-sigpipe-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_compile_options(aln-sigpipe-tests PRIVATE -Wall -Wextra -Werror)

    # The production fault handler's ending in crashing child processes: report once, then the signal's own exit.
    add_executable(aln-fault-signal-tests EXCLUDE_FROM_ALL tests/fault_signal_tests.c src/fault_signal_posix.c src/runtime_log_posix.c
        src/runtime_session_log.c)
    target_include_directories(aln-fault-signal-tests PRIVATE src)
    target_compile_definitions(aln-fault-signal-tests PRIVATE ALN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_compile_options(aln-fault-signal-tests PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(aln-fault-signal-tests PRIVATE aln_startup_phase Threads::Threads)
endif()

if(TARGET aln-mouse-aim-units AND TARGET aln-mouse-aim-tests)
    add_dependencies(aln-mouse-aim-tests aln-mouse-aim-units)
endif()

# src/loader.c wires mouse aiming; compiled with the game's own flags beside the test, without linking the game.
add_library(aln-mouse-aim-loader-unit OBJECT EXCLUDE_FROM_ALL src/loader.c)
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES)
    get_target_property(value alienation ${property})
    if(NOT value STREQUAL "value-NOTFOUND")
        set_property(TARGET aln-mouse-aim-loader-unit PROPERTY ${property} "${value}")
    endif()
endforeach()
if(TARGET aln-mouse-aim-tests)
    add_dependencies(aln-mouse-aim-tests aln-mouse-aim-loader-unit)
endif()
# It turns the step recovery on, too.
add_dependencies(aln-bugreports06-menu-tests aln-mouse-aim-loader-unit)
