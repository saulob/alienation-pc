// SPDX-License-Identifier: GPL-2.0-or-later
// The Options menu's window: drawn and read once per overlay frame. The overlay owns when it opens and closes.
#pragma once

#include <cstdint>

#include "aln_menu_input.h"

namespace AlnOptions {
enum class Page;
}

namespace AlnOptionsUi {

enum class Result { Stay, Close };

void Reset();
Result Frame();

struct View {
    AlnOptions::Page page;
    int row;
};
View CurrentView();

// A controller button event: whether it completes the configured shortcut on that controller, and what the menus may
// receive from it (aln::menu::PadChords::Route).
aln::menu::RoutedButton RouteButton(uint32_t pad, int sdl_button, bool down, bool options_open);
// Gives ImGui what a routed button event lets through.
void SendToMenu(const aln::menu::RoutedButton& routed);
// A controller that leaves, or every controller on lost focus: their chord state and any ImGui gamepad key still down.
void ForgetPad(uint32_t pad);
void ForgetAllPads();
// A controller that arrives holds nothing yet: only its chord state starts fresh; keys other controllers hold stay down.
void ForgetPadChord(uint32_t pad);

} // namespace AlnOptionsUi
