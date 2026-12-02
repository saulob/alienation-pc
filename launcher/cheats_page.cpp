#include "cheats_page.h"

#include <vector>

#include <imgui.h>
#include <trg/launcher.h>

#include "localization/ui_text.h"
#include "settings.h"

namespace aln {

std::string CheatRowHelp(const cheats::CheatInfo& cheat) {
    std::string help = Tr(cheat.help);
    if (!cheats::Persisted(cheat.cheat)) {
        if (help.empty() || (help.back() != '.' && help.back() != '?' && help.back() != '!')) {
            help += '.';
        }
        help += ' ';
        help += Tr(cheats::kSessionOnlyNote);
    }
    return help;
}

void DrawCheatRows(trg::Ui& ui, uint32_t supported) {
    for (const cheats::CheatInfo& cheat : cheats::kCheats) {
        const std::string help = CheatRowHelp(cheat);
        ImGui::BeginDisabled((supported & cheats::Bit(cheat.cheat)) == 0);
        if (!cheats::Persisted(cheat.cheat)) {
            ui.Row(cheat.label, help.c_str());
            const int on = cheats::IsOff(cheat.cheat, SessionCheatValue(cheat.cheat)) ? 0 : 1;
            if (const int chosen = ui.Segmented(cheat.key, {"Off", "On"}, on); chosen >= 0) {
                SetSessionCheatValue(cheat.cheat, cheat.choices[size_t(chosen)].value);
            }
        } else if (cheat.toggle()) {
            ui.Toggle(cheat.label, help.c_str(), cheat.key, false, "Off", "On");
        } else {
            std::vector<trg::Option> choices;
            for (const cheats::Choice& choice : cheat.choices) {
                choices.push_back({choice.saved, choice.label});
            }
            ui.Combo(cheat.label, help.c_str(), cheat.key, cheats::OffSaved(cheat.cheat), choices);
        }
        ImGui::EndDisabled();
    }
}

} // namespace aln
