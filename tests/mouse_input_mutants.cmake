# Switched copies for the mouse input suite, written to the build folder. They run on the test's clock and display.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P mouse_input_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

macro(on_test_desktop after)
    switched(desktop-of-the-test "${after}\n" "#include \"mouse_desktop.h\"\n${after}\n")
endmacro()

switched_source(gpu/shim/sdl_window.h)
write_switched(${OUTPUT_DIR}/sdl_window.h)

switched_source(gpu/shim/aln_mouse_input.h)
switched(button-stays-down
    "        press.held = down;\n"
    "        if (down || !::MutantOn(\"button-stays-down\")) press.held = down;\n")
switched(drift-takes-the-aim
    "const bool out = dx * dx + dy * dy >= kStickClaim * kStickClaim;"
    "const bool out = dx * dx + dy * dy >= (::MutantOn(\"drift-takes-the-aim\") ? 4 : kStickClaim * kStickClaim);")
switched(controller-never-takes-the-aim
    "if (keys || (out && !stick_out_) || turned) {"
    "if ((keys || (out && !stick_out_) || turned) && !::MutantOn(\"controller-never-takes-the-aim\")) {")
switched(warp-counts-as-a-move
    "if (dx * dx + dy * dy < kMoveClaim * kMoveClaim) return;"
    "if (dx * dx + dy * dy < kMoveClaim * kMoveClaim && !::MutantOn(\"warp-counts-as-a-move\")) return;")
write_switched(${OUTPUT_DIR}/aln_mouse_input.h)

switched_source(gpu/shim/window.cpp)
on_test_desktop("#include \"aln_sdl_compat.h\"")
switched(click-goes-through-f1
    "text_active || AlnOverlay::CapturesInput() ||"
    "text_active || (AlnOverlay::CapturesInput() && !::MutantOn(\"click-goes-through-f1\")) ||")
switched(cursor-waits-for-the-focus
    "SDL_WINDOW_INPUT_FOCUS) != 0 || AlnPresent::SessionAlwaysFocused();"
    "SDL_WINDOW_INPUT_FOCUS) != 0 ||\n        (AlnPresent::SessionAlwaysFocused() && !::MutantOn(\"cursor-waits-for-the-focus\"));")
switched(focus-loss-keeps-the-button
    "((SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) == 0 && !AlnPresent::SessionAlwaysFocused())"
    "((SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) == 0 && !AlnPresent::SessionAlwaysFocused() &&\n            !::MutantOn(\"focus-loss-keeps-the-button\"))")
switched(aim-active-in-a-menu
    "!mouse_input.Aim(x, y, keys, in_play, SDL_GetTicks())"
    "!mouse_input.Aim(x, y, keys, in_play || ::MutantOn(\"aim-active-in-a-menu\"), SDL_GetTicks())")
switched(resize-counts-as-a-move
    "        mouse_input.Forget();\n"
    "        if (!::MutantOn(\"resize-counts-as-a-move\")) mouse_input.Forget();\n")
switched(touch-counts-as-the-mouse
    "if (event.button.which == SDL_TOUCH_MOUSEID || event.button.which == SDL_PEN_MOUSEID) {"
    "if ((event.button.which == SDL_TOUCH_MOUSEID || event.button.which == SDL_PEN_MOUSEID) &&\n            !::MutantOn(\"touch-counts-as-the-mouse\")) {")
switched(crosshair-kept-in-menus
    "mouse_input.InPlay(SDL_GetTicks()), overlay, focused"
    "mouse_input.InPlay(SDL_GetTicks()) || ::MutantOn(\"crosshair-kept-in-menus\"), overlay, focused")
switched(mouse-works-while-off
    "    if (!settings.mouse_enabled) {\n        return 0;\n    }"
    "    if (!settings.mouse_enabled && !::MutantOn(\"mouse-works-while-off\")) {\n        return 0;\n    }")
switched(wrong-button-by-default
    "const int action = settings.mouse_bind[input];"
    "const int action = input == ALN_MOUSE_LEFT && ::MutantOn(\"left-button-is-melee\")    ? int(ALN_MOUSE_R1)\n                               : input == ALN_MOUSE_RIGHT && ::MutantOn(\"right-button-shoots\") ? int(ALN_MOUSE_R2)\n                                                                                                   : settings.mouse_bind[input].load();")
switched(events-taken-while-off
    "if (AlnSettings::Get().mouse_enabled) {\n            mouse_input.Block(MouseBlocked());"
    "if (AlnSettings::Get().mouse_enabled || ::MutantOn(\"mouse-works-while-off\")) {\n            mouse_input.Block(MouseBlocked());")
switched(reset-while-off
    "        mouse_input.Reset();\n"
    "        if (!::MutantOn(\"mouse-works-while-off\")) mouse_input.Reset();\n")
write_switched(${OUTPUT_DIR}/window.cpp)

switched_source(gpu/shim/aln_overlay.cpp)
on_test_desktop("#include \"aln_accent.h\"")
switched(menu-keeps-a-lost-click
    "        io.ClearInputMouse();\n"
    "        if (!::MutantOn(\"menu-keeps-a-lost-click\")) io.ClearInputMouse();\n")
write_switched(${OUTPUT_DIR}/aln_overlay.cpp)

switched_source(gpu/shim/aln_options_menu.cpp)
switched(menu-cut-by-the-screen
    "const int visible = std::clamp(fit, kMinVisibleRows, int(max_rows));"
    "const int visible = ::MutantOn(\"menu-cut-by-the-screen\") ? int(max_rows) : std::clamp(fit, kMinVisibleRows, int(max_rows));")
switched(menu-text-overlaps
    "constexpr float kWidthEm = 40.0f;"
    "const auto WidthEm = [] { return ::MutantOn(\"menu-text-overlaps\") ? 15.0f : 40.0f; };")
switched(menu-width "em * kWidthEm" "em * WidthEm()")
switched(row-out-of-view
    "state.first = aln::menu::ScrollToShow(state.row, state.first, visible, int(rows.size()));"
    "if (!::MutantOn(\"row-out-of-view\")) state.first = aln::menu::ScrollToShow(state.row, state.first, visible, int(rows.size()));")
write_switched(${OUTPUT_DIR}/aln_options_menu.cpp)

switched_source(src/runtime_pad.c)
string(REPLACE "clock_gettime(CLOCK_MONOTONIC,&t)" "desk_time(&t)" SWITCHED "${SWITCHED}")
switched(clock-of-the-test "#include \"runtime.h\"\n"
    "#include \"runtime.h\"\n#define ALN_MOUSE_DESKTOP\n#include \"mouse_desktop.h\"\nstruct timespec;\nvoid desk_time(struct timespec *t);\n")
switched(virtual-controller-ignored
    "if (gamepad_assigned(ids[j])) continue;"
    "if (gamepad_assigned(ids[j]) || (SDL_IsJoystickVirtual(ids[j]) && mutant_on(\"virtual-controller-ignored\"))) continue;")
switched(game-reads-the-pad-under-f1
    "if (alngpu_overlay_captures_input()) return;"
    "if (alngpu_overlay_captures_input() && !mutant_on(\"game-reads-the-pad-under-f1\")) return;")
switched(buttons-swapped
    "    return buttons;\n}\nstatic void load_key_map(void) {"
    "    if (mutant_on(\"r1-r2-inverted\")) buttons=(buttons & ~(uint32_t)(BTN_R1|BTN_R2))|(buttons & BTN_R1 ? BTN_R2 : 0)|(buttons & BTN_R2 ? BTN_R1 : 0);\n    if (mutant_on(\"l1-l2-inverted\")) buttons=(buttons & ~(uint32_t)(BTN_L1|BTN_L2))|(buttons & BTN_L1 ? BTN_L2 : 0)|(buttons & BTN_L2 ? BTN_L1 : 0);\n    return buttons;\n}\nstatic void load_key_map(void) {")
string(REPLACE "#include \"mutant_switch.h\"\n" "" SWITCHED "${SWITCHED}")
file(WRITE "${OUTPUT_DIR}/runtime_pad.c" "${SWITCHED}")
