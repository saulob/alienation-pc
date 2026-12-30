# A switched copy of the launcher for the mouse launcher suite. The test draws its frames, so they are public there.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P mouse_launcher_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

switched_source(launcher/launcher.cpp)
switched(frames-for-the-test
    "private:\n    Outcome Frame() {"
    "public:\n    Outcome Frame() {")
switched(launcher-mouse-on-by-default
    "kMouseEnabledKey,\n                  false, \"Off\", \"On\");"
    "kMouseEnabledKey,\n                  ::MutantOn(\"launcher-mouse-on-by-default\"), \"Off\", \"On\");")
switched(launcher-reset-forgets-a-button
    "for (int input = 0; input < ALN_MOUSE_INPUTS; ++input) {\n                settings_.Set("
    "for (int input = 0; input < ALN_MOUSE_INPUTS - (::MutantOn(\"launcher-reset-forgets-a-button\") ? 1 : 0); ++input) {\n                settings_.Set(")
switched(launcher-row-changes-another-button
    "                     aln_mouse_input_keys[input], aln_mouse_action_names[aln_mouse_input_defaults[input]], actions);"
    "                     aln_mouse_input_keys[input < 2 && ::MutantOn(\"launcher-row-changes-another-button\") ? 1 - input : input],\n                     aln_mouse_action_names[aln_mouse_input_defaults[input]], actions);\n            if (input == 2 && ::MutantOn(\"launcher-text-over-a-row\")) {\n                ImGui::TableSetColumnIndex(0);\n                ImGui::TextUnformatted(\"Drawn over the row\");\n            }")
switched(launcher-name-is-cut
    "aln_mouse_action_labels[action]});"
    "::MutantOn(\"launcher-name-is-cut\") ? std::string(60, 'W') + aln_mouse_action_labels[action]\n                                                                                                   : std::string(aln_mouse_action_labels[action])});")
switched(launcher-row-out-of-reach
    "            ui.Combo(aln_mouse_input_labels[input], "
    "            const bool skip = input == 3 && ::MutantOn(\"launcher-row-out-of-reach\");\n            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, skip);\n            struct Pop {\n                ~Pop() { ImGui::PopItemFlag(); }\n            } pop;\n            ui.Combo(aln_mouse_input_labels[input], ")
switched(launcher-rows-stay-while-off
    "        if (settings_.Get(kMouseEnabledKey, \"0\") != \"1\") {\n            return;"
    "        if (settings_.Get(kMouseEnabledKey, \"0\") != \"1\" && !::MutantOn(\"launcher-rows-stay-while-off\")) {\n            return;")
switched(launcher-rows-work-while-starting
    "ImGui::BeginDisabled(play_.starting());"
    "ImGui::BeginDisabled(play_.starting() && !::MutantOn(\"launcher-rows-work-while-starting\"));")
switched(launcher-input-while-starting
    "        if (play_.starting()) {\n            io.ClearInputKeys();"
    "        if (play_.starting() && !::MutantOn(\"launcher-rows-work-while-starting\")) {\n            io.ClearInputKeys();")
write_switched(${OUTPUT_DIR}/launcher.cpp)
