# Counter-proofs of the mouse aiming suite (mutants.cmake), written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT=... -P mouse_aim_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

set(JOIN "_")

macro(change_header path namespace parts)
    read_source(${path} SOURCE)
    change("${SOURCE}" 1 "#pragma once\n" "" "${path}" SOURCE)
    set(NAMESPACE "${namespace}")
    set(ENTRY "&Holds<${parts}_@NAME@>")
    set(AFTER_COPY "PR29_${parts}(@NAME@);\n")
endmacro()

change_header(gpu/shim/aln_mouse_aim.h AlnMouseAim Aim)
mutant(aim-from-screen-centre
    "aim.stick = Stick{"
    "aim.stick = ::MutationReached() ? *StickFrom(cursor, {}) : Stick{")
mutant(horizontal-inverted
    "aln_axis_byte((dx * right_x + dz * right_z) / distance)"
    "aln_axis_byte((::MutationReached() ? -1.0f : 1.0f) * (dx * right_x + dz * right_z) / distance)")
mutant(vertical-inverted
    "aln_axis_byte(-(dx * forward_x + dz * forward_z) / distance)"
    "aln_axis_byte((::MutationReached() ? 1.0f : -1.0f) * (dx * forward_x + dz * forward_z) / distance)")
mutant(weapon-height-ignored
    "y = world.player[1] + height,"
    "y = world.player[1] + (::MutationReached() ? 0.0f : height),")
mutant(aspect-ignored
    "known ? static_cast<float>(view.image_width)"
    "::MutationReached() ? 1.0f : known ? static_cast<float>(view.image_width)")
mutant(dpi-ignored
    "view.density > 0.0f ? view.density : 1.0f"
    "view.density > 0.0f && !::MutationReached() ? view.density : 1.0f")
mutant(black-bars-ignored
    "known && !view.stretch"
    "known && !view.stretch && !::MutationReached()")
mutant(wrong-internal-scale
    "AlnPresentBlit::Fit(view.image_width, view.image_height,"
    "AlnPresentBlit::Fit(::MutationReached() ? view.image_height * 4 / 3 : view.image_width, view.image_height,")

change_header(gpu/shim/aln_mouse_input.h AlnMouseInput Input)
mutant(click-through-menu
    "(blocked_ && down)"
    "(blocked_ && down && !::MutationReached())")
mutant(button-stuck-after-focus-loss
    "        if (blocked) {\n"
    "        if (blocked && !::MutationReached()) {\n")
mutant(released-stick-returns-to-still-mouse
    "stick_out_ = out;\n"
    "stick_out_ = out;\n        if (!out && ::MutationReached()) source_ = Source::Mouse;\n")
mutant(drift-takes-control
    ">= kStickClaim * kStickClaim;"
    ">= (::MutationReached() ? 1 : kStickClaim * kStickClaim);")
mutant(menu-click-shoots-after-it-closed
    "!(in_play && press.outside)"
    "!(in_play && press.outside && !::MutationReached())")
mutant(mouse-drives-menus
    "source_ == Source::Mouse && in_play"
    "source_ == Source::Mouse && (in_play || ::MutationReached())")

change_header(src/aim_player.h aln::aim Player)
mutant(remote-player-as-origin
    "if (!local || controller"
    "if ((!local && !::MutationReached()) || controller")
mutant(expired-position-accepted
    "now - spot.noted > kPlayerFresh) return false;"
    "(now - spot.noted > kPlayerFresh && !::MutationReached())) return false;")
mutant(mouse-follows-player-two
    "controller != 0) return;"
    "(controller != 0 && !::MutationReached())) return;")
mutant(client-has-no-position
    "if (!local || controller"
    "if ((seat != 0 && ::MutationReached()) || !local || controller")

change_header(src/aim_camera_sites.h AlnAimSites Sites)
mutant(hook-on-wrong-signature
    "pattern.hex)) return false;"
    "pattern.hex) && !::MutationReached()) return false;")
mutant(hook-over-particle-memory
    "return camera_new - kMovedSite;"
    "return ::MutationReached() ? ::g_particle_site : camera_new - kMovedSite;")

change_header(gpu/shim/aln_options_menu.h AlnOptions Menu)
mutant(setting-not-saved
    "AlnSettings::Entries entries{{setting.key, std::string(value)}};"
    "AlnSettings::Entries entries;\n        if (!::MutationReached()) entries.emplace_back(setting.key, std::string(value));")

file(WRITE "${OUTPUT}" "// Written by tests/mouse_aim_mutants.cmake.\n${COPIES}\
const Mutant kMutants[] = {\n${TABLE}};\n")
