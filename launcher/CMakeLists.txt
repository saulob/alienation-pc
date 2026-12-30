# The launcher: TRG Launcher (third_party/trg-launcher, fetched by tools\build.ps1) in a window of its own that is
# closed before the loader creates the game window.
set(TRG_DIR ${PROJECT_SOURCE_DIR}/third_party/trg-launcher)
if (NOT EXISTS ${TRG_DIR}/include/trg/launcher.h)
    message(FATAL_ERROR "TRG Launcher is missing: run tools\\build.ps1, which fetches it (gpu\\deps.txt).")
endif()
set(IMGUI_DIR ${PROJECT_SOURCE_DIR}/gpu/third_party/imgui)

# TRG's settings file, platform helpers and HTTPS downloads do not need Dear ImGui.
add_library(trg_core STATIC ${TRG_DIR}/src/settings.cpp ${TRG_DIR}/src/platform.cpp ${TRG_DIR}/src/download.cpp)
target_include_directories(trg_core PUBLIC ${TRG_DIR}/include)
target_compile_definitions(trg_core PRIVATE _CRT_SECURE_NO_WARNINGS)
if (WIN32)
    target_link_libraries(trg_core PRIVATE shell32 ole32 comdlg32 winhttp)
else()
    target_link_libraries(trg_core PRIVATE Threads::Threads)
endif()

# The launcher draws with the Dear ImGui compiled into the video core library.
add_library(trg_launcher STATIC ${TRG_DIR}/src/launcher.cpp ${TRG_DIR}/src/headers.cpp)
target_include_directories(trg_launcher PUBLIC ${IMGUI_DIR})
target_compile_definitions(trg_launcher PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(trg_launcher PUBLIC trg_core alngpu)

# Written for C++17: in C++20 and later u8string() is a different type.
set_target_properties(trg_core trg_launcher PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_library(aln_imgui_sdl STATIC ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp ${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
target_include_directories(aln_imgui_sdl PUBLIC ${IMGUI_DIR})
target_link_libraries(aln_imgui_sdl PUBLIC SDL3::SDL3)

# Game files (check, PKG unpacking, install, boot image), the trophies (src/trophies) and the settings file: no window
# needed (tests link only this).
find_package(ZLIB REQUIRED)
find_package(PNG REQUIRED)
# The loader's site verifiers and locators, for the unsupported-build diagnostics; the game executable builds the same
# sources itself, so it never links these copies.
add_library(aln_site_checks STATIC ${PROJECT_SOURCE_DIR}/src/exit_game.c ${PROJECT_SOURCE_DIR}/src/guest_hook.c
    ${PROJECT_SOURCE_DIR}/src/online_status.c ${PROJECT_SOURCE_DIR}/src/runtime_cheats.cpp ${PROJECT_SOURCE_DIR}/src/script_hook.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime_hosting.cpp ${PROJECT_SOURCE_DIR}/src/runtime_invasion.cpp
    ${PROJECT_SOURCE_DIR}/src/skip_intro.c ${PROJECT_SOURCE_DIR}/src/stepper_diag.c ${PROJECT_SOURCE_DIR}/src/step_recovery.c ${PROJECT_SOURCE_DIR}/src/ultrawide_camera.c)
target_include_directories(aln_site_checks PUBLIC ${PROJECT_SOURCE_DIR}/src PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
set_target_properties(aln_site_checks PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln_site_checks PRIVATE -Wall -Wextra)

add_library(aln_launcher_core STATIC addon_install.cpp balance_tables.cpp boot_image.cpp build_diagnostics.cpp build_features.cpp build_scan.cpp
    dlc_catalog.cpp dlc_diagnostics.cpp dlc_view.cpp
    file_browser.cpp game_files.cpp game_install.cpp game_process.cpp
    game_profile.cpp header_art.cpp incident_report.cpp install_source.cpp installed_files.cpp log_scrubber.cpp report_history.cpp online_client.cpp online_settings.cpp
    online_view.cpp options.cpp page_icons.cpp paths.cpp rankings_model.cpp recomplauncher.cpp frame_rate.c menu_buttons.c path_links.cpp pkg_extract.cpp resolution.c settings.cpp
    controller_prompts.cpp controller_prompts_style.c controller_prompts_data.c
    controller_prompts_glyphs_data.c exit_game_script.c exit_game_stream.cpp online_status_script.c text_fix.c league_names.c text_fix_stream.cpp
    ultrawide_layout.cpp ultrawide_screen.cpp ultrawide_screen_pieces.c ultrawide_script.c store_shortcut_script.c unx_assignments_script.c
    room_leave_script.c league_row_script.c build_parity_script.c script_copies.c
    trophy_content.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_data.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trophy_key.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trophy_pack.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_runtime.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trophy_service.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_store.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trophy_view.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trp_archive.cpp)
target_include_directories(aln_launcher_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(aln_launcher_core PUBLIC trg_core SDL3::SDL3 aln_ui_text aln_keys aln_unx aln_net aln_startup_phase aln_site_checks
    PRIVATE ZLIB::ZLIB)
# Hashes and ciphers: CNG on Windows, OpenSSL's libcrypto elsewhere.
if (WIN32)
    target_sources(aln_launcher_core PRIVATE crypto_win.cpp)
    target_link_libraries(aln_launcher_core PRIVATE bcrypt)
    set(ALN_LOG_SOURCE ${PROJECT_SOURCE_DIR}/src/runtime_log.c)
else()
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    target_sources(aln_launcher_core PRIVATE crypto_openssl.cpp)
    target_link_libraries(aln_launcher_core PRIVATE OpenSSL::Crypto)
    set(ALN_LOG_SOURCE ${PROJECT_SOURCE_DIR}/src/runtime_log_posix.c)
endif()
set(ALN_LOG_SOURCES ${ALN_LOG_SOURCE} ${PROJECT_SOURCE_DIR}/src/runtime_session_log.c)

# The sidebar's page icons (assets/launcher/icons/*.svg) as a table of byte arrays, page_icons.cpp.
file(GLOB ALN_PAGE_ICONS CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/assets/launcher/icons/*.svg)
list(SORT ALN_PAGE_ICONS)
set(ALN_PAGE_ICON_LIST ${CMAKE_BINARY_DIR}/generated/page_icons.txt)
file(CONFIGURE OUTPUT ${ALN_PAGE_ICON_LIST} CONTENT "${ALN_PAGE_ICONS}")
set(ALN_PAGE_ICON_SOURCE ${CMAKE_BINARY_DIR}/generated/page_icon_data.cpp)
add_custom_command(OUTPUT ${ALN_PAGE_ICON_SOURCE}
    COMMAND ${CMAKE_COMMAND} -DINPUT_LIST=${ALN_PAGE_ICON_LIST} -DOUTPUT=${ALN_PAGE_ICON_SOURCE} -DSYMBOL=kPageIconFiles
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    DEPENDS ${ALN_PAGE_ICON_LIST} ${ALN_PAGE_ICONS} ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    COMMENT "Embedding the page icons")
target_sources(aln_launcher_core PRIVATE ${ALN_PAGE_ICON_SOURCE})

# The country flags of the Rankings page (assets/launcher/flags/*.svg), the same way, country_flags.cpp.
file(GLOB ALN_COUNTRY_FLAGS CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/assets/launcher/flags/*.svg)
list(SORT ALN_COUNTRY_FLAGS)
set(ALN_COUNTRY_FLAG_LIST ${CMAKE_BINARY_DIR}/generated/country_flags.txt)
file(CONFIGURE OUTPUT ${ALN_COUNTRY_FLAG_LIST} CONTENT "${ALN_COUNTRY_FLAGS}")
set(ALN_COUNTRY_FLAG_SOURCE ${CMAKE_BINARY_DIR}/generated/country_flag_data.cpp)
add_custom_command(OUTPUT ${ALN_COUNTRY_FLAG_SOURCE}
    COMMAND ${CMAKE_COMMAND} -DINPUT_LIST=${ALN_COUNTRY_FLAG_LIST} -DOUTPUT=${ALN_COUNTRY_FLAG_SOURCE} -DSYMBOL=kCountryFlagFiles
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    DEPENDS ${ALN_COUNTRY_FLAG_LIST} ${ALN_COUNTRY_FLAGS} ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    COMMENT "Embedding the country flags")
target_sources(aln_launcher_core PRIVATE ${ALN_COUNTRY_FLAG_SOURCE} country_flags.cpp)

add_library(aln_launcher STATIC cheats_page.cpp dlc_page.cpp host.cpp incident_page.cpp launcher.cpp my_reports.cpp online_page.cpp package_browser.cpp problem_dialog.cpp rankings_page.cpp shift_key.cpp text_field.cpp trophy_page.cpp update_config.cpp
    updater/github_release.cpp updater/json.cpp updater/sha256.cpp updater/third_party/miniz/miniz.c
    updater/update_controller.cpp updater/update_job.cpp updater/update_paths.cpp updater/update_platform.cpp
    updater/update_ui.cpp updater/update_zip.cpp updater/version.cpp)
set_source_files_properties(updater/third_party/miniz/miniz.c PROPERTIES COMPILE_OPTIONS "-w")
target_compile_definitions(aln_launcher PRIVATE ALN_PORT_VERSION="${PROJECT_VERSION}")
target_include_directories(aln_launcher PRIVATE ${PROJECT_SOURCE_DIR}/gpu/shim)
target_link_libraries(aln_launcher PUBLIC aln_launcher_core trg_launcher aln_imgui_sdl ${CMAKE_DL_LIBS})

# Windows helper that replaces the launcher after it exits; not part of the Linux package.
if (WIN32)
    add_executable(trg-updater WIN32 updater/helper_main.cpp updater/install_transaction.cpp updater/sha256.cpp
        updater/update_job.cpp updater/update_paths.cpp updater/update_platform.cpp)
    target_include_directories(trg-updater PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(trg-updater PRIVATE shell32)
    target_link_options(trg-updater PRIVATE -static -Wl,--no-insert-timestamp)
    set_target_properties(trg-updater PROPERTIES OUTPUT_NAME "trg-updater" CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)
    target_compile_options(trg-updater PRIVATE -Wall -Wextra)

    add_executable(aln-update-restart-marker EXCLUDE_FROM_ALL WIN32 ../tests/update_restart_marker.cpp)
    target_link_libraries(aln-update-restart-marker PRIVATE shell32)
    target_link_options(aln-update-restart-marker PRIVATE -static)
    set_target_properties(aln-update-restart-marker PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)

    add_executable(aln-update-helper-tests EXCLUDE_FROM_ALL ../tests/update_helper_tests.cpp)
    target_compile_definitions(aln-update-helper-tests PRIVATE
        ALN_UPDATER_EXE="$<TARGET_FILE:trg-updater>"
        ALN_MARKER_EXE="$<TARGET_FILE:aln-update-restart-marker>")
    add_dependencies(aln-update-helper-tests trg-updater aln-update-restart-marker)
    set_target_properties(aln-update-helper-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)
    target_compile_options(aln-update-helper-tests PRIVATE -Wall -Wextra)
endif()

set_target_properties(aln_launcher_core aln_launcher PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln_launcher_core PRIVATE -Wall -Wextra)
target_compile_options(aln_launcher PRIVATE -Wall -Wextra)

# Focused updater tests: versions, release JSON, SHA-256, ZIP safety, staging, jobs and rollback; no network.
add_executable(aln-update-tests EXCLUDE_FROM_ALL ../tests/update_tests.cpp
    updater/github_release.cpp updater/install_transaction.cpp updater/json.cpp updater/sha256.cpp
    updater/update_job.cpp updater/update_paths.cpp updater/update_platform.cpp updater/update_zip.cpp
    updater/version.cpp updater/third_party/miniz/miniz.c)
target_include_directories(aln-update-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(aln-update-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    ALN_UPDATER_SRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
if (WIN32)
    target_link_libraries(aln-update-tests PRIVATE shell32)
endif()
set_target_properties(aln-update-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-update-tests PRIVATE -Wall -Wextra)

# The update controller and TRG downloads against a scripted loopback HTTP server: statuses, lengths, stalls,
# cancellation, .part handling, redirects, retries, and the production address and asset names. Never contacts GitHub.
add_executable(aln-update-network-tests EXCLUDE_FROM_ALL ../tests/update_network_tests.cpp update_config.cpp
    updater/github_release.cpp updater/install_transaction.cpp updater/json.cpp updater/sha256.cpp
    updater/update_controller.cpp updater/update_job.cpp updater/update_paths.cpp updater/update_platform.cpp
    updater/update_zip.cpp updater/version.cpp updater/third_party/miniz/miniz.c)
target_include_directories(aln-update-network-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(aln-update-network-tests PRIVATE ALN_PORT_VERSION="${ALN_PORT_VERSION}")
target_link_libraries(aln-update-network-tests PRIVATE trg_core aln_net)
if (WIN32)
    target_link_libraries(aln-update-network-tests PRIVATE shell32 ws2_32)
else()
    target_link_libraries(aln-update-network-tests PRIVATE ${CMAKE_DL_LIBS})
endif()
set_target_properties(aln-update-network-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-update-network-tests PRIVATE -Wall -Wextra)

# The data folder: beside the program, beside the AppImage file or in $XDG_DATA_HOME, never inside the AppImage.
add_executable(aln-paths-tests EXCLUDE_FROM_ALL ../tests/paths_tests.cpp)
target_link_libraries(aln-paths-tests PRIVATE aln_launcher_core)
set_target_properties(aln-paths-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-paths-tests PRIVATE -Wall -Wextra)

# Cheats: the one list, saved and session values, the Online Play lock (settings and ALN_ONLINE), the F10 and Options
# menu models, the hotkey and the hook arithmetic; no window, no game.
add_executable(aln-cheats-tests EXCLUDE_FROM_ALL ../tests/cheats_tests.cpp ../src/runtime_cheats.cpp)
target_include_directories(aln-cheats-tests PRIVATE ${PROJECT_SOURCE_DIR}/gpu/shim)
target_compile_definitions(aln-cheats-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-cheats-tests PRIVATE aln_launcher_core)
set_target_properties(aln-cheats-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-cheats-tests PRIVATE -Wall -Wextra -Werror)

# ALN-FPS-UI: the one Frame rate setting in the launcher, the game start, the video core's settings reader and the Options
# menu; no window, no game.
add_executable(aln-gameplay-frame-rate-tests EXCLUDE_FROM_ALL ../tests/gameplay_frame_rate_tests.cpp
    ${PROJECT_SOURCE_DIR}/gpu/shim/aln_settings.cpp)
target_include_directories(aln-gameplay-frame-rate-tests PRIVATE ${PROJECT_SOURCE_DIR}/gpu/shim ${PROJECT_SOURCE_DIR}/tests)
target_compile_definitions(aln-gameplay-frame-rate-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-gameplay-frame-rate-tests PRIVATE aln_launcher_core)
set_target_properties(aln-gameplay-frame-rate-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-gameplay-frame-rate-tests PRIVATE -Wall -Wextra -Werror)

# GPU Write-Through is no launcher setting: old files stay off, only the developer switch turns it on (tools/test.ps1).
add_executable(aln-gpu-write-through-settings-tests EXCLUDE_FROM_ALL ../tests/gpu_write_through_settings_tests.cpp
    ${PROJECT_SOURCE_DIR}/gpu/shim/aln_settings.cpp)
target_include_directories(aln-gpu-write-through-settings-tests PRIVATE ${PROJECT_SOURCE_DIR}/gpu/shim
    ${PROJECT_SOURCE_DIR}/gpu/shadps4 ${PROJECT_SOURCE_DIR}/tests)
target_compile_definitions(aln-gpu-write-through-settings-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-gpu-write-through-settings-tests PRIVATE aln_launcher_core)
set_target_properties(aln-gpu-write-through-settings-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)
target_compile_options(aln-gpu-write-through-settings-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the Bug Report page's logic, on synthetic logs in temporary folders: no window, no network. Both incident
# suites also run the launcher's My reports code from before Awaiting player test (tests/legacy_report_history).
add_executable(aln-incident-tests EXCLUDE_FROM_ALL ../tests/incident_tests.cpp ../tests/legacy_report_history/legacy_report_history.cpp)
target_compile_definitions(aln-incident-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-incident-tests PRIVATE aln_launcher_core)
set_target_properties(aln-incident-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-incident-tests PRIVATE -Wall -Wextra)

# The launcher window's placement, sizes per display scale, startup order, Escape handling, the Bug Report text field and
# the Bug Report page, with Dear ImGui and no window or renderer. The test-engine hooks let the tests find items by label.
set(ALN_TEST_IMGUI_SOURCES ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp)
set_source_files_properties(${ALN_TEST_IMGUI_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")

# Issue #1: the Options menu's controller shortcut in the launcher, the video core's settings reader, the overlay's
# recognition and the pad layer's hiding, and the real Options menu on a headless ImGui context; no window, no game.
add_executable(aln-options-shortcut-tests EXCLUDE_FROM_ALL ../tests/options_shortcut_tests.cpp
    ${PROJECT_SOURCE_DIR}/gpu/shim/aln_settings.cpp ${PROJECT_SOURCE_DIR}/gpu/shim/aln_options_menu.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime_cheats.cpp ${ALN_TEST_IMGUI_SOURCES})
target_include_directories(aln-options-shortcut-tests PRIVATE ${PROJECT_SOURCE_DIR}/gpu/shim ${PROJECT_SOURCE_DIR}/tests
    ${IMGUI_DIR})
target_compile_definitions(aln-options-shortcut-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-options-shortcut-tests PRIVATE aln_launcher_core)
set_target_properties(aln-options-shortcut-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-options-shortcut-tests PRIVATE -Wall -Wextra -Werror)
# TRG's launcher on Dear ImGui alone, so the tests draw its real frames (sidebar scrolling, navigation, DPI).
add_library(trg_launcher_headless STATIC EXCLUDE_FROM_ALL ${TRG_DIR}/src/launcher.cpp ${ALN_TEST_IMGUI_SOURCES})
target_include_directories(trg_launcher_headless PUBLIC ${IMGUI_DIR})
target_compile_definitions(trg_launcher_headless PRIVATE _CRT_SECURE_NO_WARNINGS PUBLIC IMGUI_ENABLE_TEST_ENGINE)
target_link_libraries(trg_launcher_headless PUBLIC trg_core)
set_target_properties(trg_launcher_headless PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_executable(aln-launcher-ui-tests EXCLUDE_FROM_ALL ../tests/launcher_ui_tests.cpp text_field.cpp incident_page.cpp my_reports.cpp
    cheats_page.cpp rankings_page.cpp)
target_compile_definitions(aln-launcher-ui-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-launcher-ui-tests PRIVATE aln_launcher_core trg_launcher_headless)
target_include_directories(aln-launcher-ui-tests PRIVATE ${PROJECT_SOURCE_DIR}/gpu/shim)
set_target_properties(aln-launcher-ui-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-launcher-ui-tests PRIVATE -Wall -Wextra)

# ALN-B2J5JN: every length of XP on the Rankings page, with changed copies of it that have to be noticed: no window.
set(BUGREPORTS07_PAGE ${CMAKE_BINARY_DIR}/generated/bugreports07-launcher)
add_custom_command(OUTPUT ${BUGREPORTS07_PAGE}/rankings_page.cpp
    COMMAND ${CMAKE_COMMAND} -E make_directory ${BUGREPORTS07_PAGE}
    COMMAND ${CMAKE_COMMAND} -DKIND=launcher -DSOURCE_DIR=${PROJECT_SOURCE_DIR} -DOUTPUT_DIR=${BUGREPORTS07_PAGE}
            -P ${PROJECT_SOURCE_DIR}/tests/bugreports07_mutants.cmake
    DEPENDS ${PROJECT_SOURCE_DIR}/tests/bugreports07_mutants.cmake ${PROJECT_SOURCE_DIR}/tests/switches.cmake
            ${PROJECT_SOURCE_DIR}/tests/mutants.cmake rankings_page.cpp
    COMMENT "Generating the counter-proofs of the Rankings page"
    VERBATIM)
add_executable(aln-bugreports07-launcher-tests EXCLUDE_FROM_ALL ../tests/bugreports07_launcher_tests.cpp ${BUGREPORTS07_PAGE}/rankings_page.cpp)
target_link_libraries(aln-bugreports07-launcher-tests PRIVATE aln_launcher_core trg_launcher_headless)
target_include_directories(aln-bugreports07-launcher-tests PRIVATE . ../tests ${PROJECT_SOURCE_DIR}/gpu/shim)
set_target_properties(aln-bugreports07-launcher-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-bugreports07-launcher-tests PRIVATE -Wall -Wextra)

# The launcher's crash dump upload against a loopback development lobby (tools/test.ps1 starts one): no window.
add_executable(aln-incident-upload-tests EXCLUDE_FROM_ALL ../tests/incident_upload_tests.cpp ../tests/legacy_report_history/legacy_report_history.cpp)
target_link_libraries(aln-incident-upload-tests PRIVATE aln_launcher_core)
set_target_properties(aln-incident-upload-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-incident-upload-tests PRIVATE -Wall -Wextra)

# Focused tests of Install game and Install update, on synthetic packages and folders: no window, no game files needed.
add_executable(aln-game-install-tests EXCLUDE_FROM_ALL ../tests/game_install_tests.cpp)
target_compile_definitions(aln-game-install-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-game-install-tests PRIVATE aln_launcher_core)
set_target_properties(aln-game-install-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-game-install-tests PRIVATE -Wall -Wextra)

# Issue #27 (tools/test.ps1 -Issue 27): the production installer and the code that finds its folders behind linked home
# folders, on synthetic games, packages, links, permissions and disks, and generated copies of it with one change each that
# have to be noticed. No window, no game files; not part of the default build.
set(ISSUE27_GENERATED ${CMAKE_BINARY_DIR}/generated/issue27)
set(ISSUE27_SOURCES tests/issue27_mutants.cmake tests/mutants.cmake launcher/path_links.h launcher/path_links.cpp
    launcher/paths.h launcher/paths.cpp launcher/install_source.h launcher/install_source.cpp launcher/installed_files.h
    launcher/installed_files.cpp launcher/game_install.h launcher/game_install.cpp launcher/addon_install.h
    launcher/addon_install.cpp launcher/recomplauncher.cpp)
list(TRANSFORM ISSUE27_SOURCES PREPEND ${PROJECT_SOURCE_DIR}/)
set(ISSUE27_MUTANTS)
foreach(part RANGE 5)
    set(copies ${ISSUE27_GENERATED}/installer_mutants_${part}.cpp)
    add_custom_command(OUTPUT ${copies}
        COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${PROJECT_SOURCE_DIR} -DOUTPUT=${copies} -DPART=${part} -DPARTS=6
                -DLINUX=$<NOT:$<BOOL:${WIN32}>> -P ${PROJECT_SOURCE_DIR}/tests/issue27_mutants.cmake
        DEPENDS ${ISSUE27_SOURCES}
        COMMENT "Generating the issue #27 counter-proofs (${part})"
        VERBATIM)
    list(APPEND ISSUE27_MUTANTS ${copies})
endforeach()
add_executable(aln-issue27-game-install-tests EXCLUDE_FROM_ALL ../tests/issue27_game_install_tests.cpp ${ISSUE27_MUTANTS})
target_include_directories(aln-issue27-game-install-tests PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_compile_definitions(aln-issue27-game-install-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    $<$<BOOL:${WIN32}>:NOMINMAX> $<$<BOOL:${WIN32}>:WIN32_LEAN_AND_MEAN>)
target_link_libraries(aln-issue27-game-install-tests PRIVATE aln_launcher_core $<$<BOOL:${WIN32}>:advapi32>)
set_target_properties(aln-issue27-game-install-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-issue27-game-install-tests PRIVATE -Wall -Wextra)

# ALN-ISSUE15: RecompLauncher's data folder, its setup step through the production installer, settings and updater
# ownership, on synthetic folders in a temporary folder: no window, no game files.
add_executable(aln-recomplauncher-tests EXCLUDE_FROM_ALL ../tests/recomplauncher_tests.cpp)
target_compile_definitions(aln-recomplauncher-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-recomplauncher-tests PRIVATE aln_launcher_core)
set_target_properties(aln-recomplauncher-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-recomplauncher-tests PRIVATE -Wall -Wextra -Werror)

# Unsupported-build diagnostics on synthetic SELF images, folders and stream blocks; the prepared builds as positive
# controls when game\prepared holds them. Read-only: no game file is written, nothing is installed.
add_executable(aln-build-diagnostics-tests EXCLUDE_FROM_ALL ../tests/build_diagnostics_tests.cpp)
target_compile_definitions(aln-build-diagnostics-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-build-diagnostics-tests PRIVATE aln_launcher_core ZLIB::ZLIB)
set_target_properties(aln-build-diagnostics-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-build-diagnostics-tests PRIVATE -Wall -Wextra)

add_executable(aln-addon-install-tests EXCLUDE_FROM_ALL ../tests/addon_install_tests.cpp ../src/runtime_addons.cpp)
target_compile_definitions(aln-addon-install-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-addon-install-tests PRIVATE aln_launcher_core)
set_target_properties(aln-addon-install-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-addon-install-tests PRIVATE -Wall -Wextra)

# Focused tests of the local trophies (tools/test.ps1); not part of the default build.
add_executable(aln-trophy-tests EXCLUDE_FROM_ALL ../tests/trophy_tests.cpp ${ALN_LOG_SOURCES} ../gpu/shim/aln_png.cpp)
target_link_libraries(aln-trophy-tests PRIVATE aln_launcher_core PNG::PNG)
target_include_directories(aln-trophy-tests PRIVATE ${PROJECT_SOURCE_DIR}/gpu/shim)
target_compile_definitions(aln-trophy-tests PRIVATE ALN_TROPHY_SOURCE_DIR="${PROJECT_SOURCE_DIR}/src/trophies")
set_target_properties(aln-trophy-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-trophy-tests PRIVATE -Wall -Wextra)

# Mouse aiming (PR #29, issue #24): aim accuracy, input, F1 rows, saved settings and counter-proofs; no window, no game.
# The window-side files and the launcher page are compiled with it (tools/test.ps1).
set(MOUSE_AIM_GENERATED ${CMAKE_BINARY_DIR}/generated/mouse_aim)
set(MOUSE_AIM_SOURCES tests/mouse_aim_mutants.cmake tests/mutants.cmake gpu/shim/aln_mouse_aim.h
    gpu/shim/aln_mouse_input.h gpu/shim/aln_options_menu.h src/aim_player.h src/aim_camera_sites.h)
list(TRANSFORM MOUSE_AIM_SOURCES PREPEND ${PROJECT_SOURCE_DIR}/)
add_custom_command(OUTPUT ${MOUSE_AIM_GENERATED}/mouse_aim_mutants.inc
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${PROJECT_SOURCE_DIR} -DOUTPUT=${MOUSE_AIM_GENERATED}/mouse_aim_mutants.inc
            -P ${PROJECT_SOURCE_DIR}/tests/mouse_aim_mutants.cmake
    DEPENDS ${MOUSE_AIM_SOURCES}
    COMMENT "Generating the mouse aiming counter-proofs"
    VERBATIM)
add_executable(aln-mouse-aim-tests EXCLUDE_FROM_ALL ../tests/mouse_aim_tests.cpp ${PROJECT_SOURCE_DIR}/gpu/shim/aln_settings.cpp
    ${PROJECT_SOURCE_DIR}/src/effect_counts.cpp ${PROJECT_SOURCE_DIR}/src/guest_hook.c
    ${PROJECT_SOURCE_DIR}/src/ultrawide_camera.c ${MOUSE_AIM_GENERATED}/mouse_aim_mutants.inc)
target_include_directories(aln-mouse-aim-tests PRIVATE ${PROJECT_SOURCE_DIR}/gpu/shim ${PROJECT_SOURCE_DIR}/tests
    ${MOUSE_AIM_GENERATED})
target_compile_definitions(aln-mouse-aim-tests PRIVATE ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-mouse-aim-tests PRIVATE aln_launcher_core)
set_target_properties(aln-mouse-aim-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-mouse-aim-tests PRIVATE -Wall -Wextra -Werror)
add_library(aln-mouse-aim-launcher-unit OBJECT EXCLUDE_FROM_ALL launcher.cpp)
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES CXX_STANDARD
        CXX_STANDARD_REQUIRED CXX_EXTENSIONS)
    get_target_property(value aln_launcher ${property})
    if(NOT value STREQUAL "value-NOTFOUND")
        set_property(TARGET aln-mouse-aim-launcher-unit PROPERTY ${property} "${value}")
    endif()
endforeach()
add_dependencies(aln-mouse-aim-tests aln-mouse-aim-launcher-unit)

# The launcher's own Controls page with the Mouse section, drawn without a window: a switched copy of launcher.cpp with the
# pages and the updater it links, and a window and a lobby link that do nothing (tools/test.ps1).
set(MOUSE_LAUNCHER_COPIES ${CMAKE_BINARY_DIR}/generated/mouse_launcher)
add_custom_command(OUTPUT ${MOUSE_LAUNCHER_COPIES}/launcher.cpp
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${PROJECT_SOURCE_DIR} -DOUTPUT_DIR=${MOUSE_LAUNCHER_COPIES}
            -P ${PROJECT_SOURCE_DIR}/tests/mouse_launcher_mutants.cmake
    DEPENDS ${PROJECT_SOURCE_DIR}/tests/mouse_launcher_mutants.cmake ${PROJECT_SOURCE_DIR}/tests/switches.cmake
            ${PROJECT_SOURCE_DIR}/tests/mutants.cmake launcher.cpp
    COMMENT "Generating the mouse launcher counter-proofs"
    VERBATIM)
set_source_files_properties(${MOUSE_LAUNCHER_COPIES}/launcher.cpp PROPERTIES HEADER_FILE_ONLY ON)
get_target_property(MOUSE_LAUNCHER_SOURCES aln_launcher SOURCES)
list(REMOVE_ITEM MOUSE_LAUNCHER_SOURCES host.cpp launcher.cpp online_page.cpp)
add_executable(aln-mouse-launcher-tests EXCLUDE_FROM_ALL ../tests/mouse_launcher_tests.cpp ${MOUSE_LAUNCHER_COPIES}/launcher.cpp
    ${MOUSE_LAUNCHER_SOURCES} ${TRG_DIR}/src/headers.cpp ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
    ${PROJECT_SOURCE_DIR}/gpu/shim/aln_settings.cpp ${PROJECT_SOURCE_DIR}/gpu/shim/aln_png.cpp)
target_include_directories(aln-mouse-launcher-tests PRIVATE ${MOUSE_LAUNCHER_COPIES} ${PROJECT_SOURCE_DIR}/gpu/shim
    ${PROJECT_SOURCE_DIR}/tests)
target_compile_definitions(aln-mouse-launcher-tests PRIVATE ALN_PORT_VERSION="${PROJECT_VERSION}"
    ALN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(aln-mouse-launcher-tests PRIVATE aln_launcher_core trg_launcher_headless PNG::PNG ${CMAKE_DL_LIBS})
set_target_properties(aln-mouse-launcher-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(aln-mouse-launcher-tests PRIVATE -Wall -Wextra)
