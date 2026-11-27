// The launcher's Cheats page rows: the saved cheats bound to alienation.ini, the session-only ones to this launcher.
#pragma once

#include <cstdint>
#include <string>

#include "aln_cheats.h"

namespace trg {
class Ui;
}

namespace aln {

// The row's help text: a session-only cheat also says that its choice is never saved.
std::string CheatRowHelp(const cheats::CheatInfo& cheat);

// One row per cheat in aln_cheats.h order; a cheat without a verified hook on this build is shown disabled.
void DrawCheatRows(trg::Ui& ui, uint32_t supported);

} // namespace aln
