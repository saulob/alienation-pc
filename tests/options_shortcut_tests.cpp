// Issue #1: the Options menu's controller shortcut (src/aln_options_shortcut.h) as the launcher saves it, the video core
// reads it, the overlay recognises it per controller and runtime_pad.c hides it from the game. Settings files live in a
// guarded folder inside the build tree.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <SDL3/SDL_gamepad.h>

#include "aln_menu_input.h"
#include "aln_options_menu.h"
#include "aln_options_shortcut.h"
#include "aln_options_ui.h"
#include "game_profile.h"
#include "imgui.h"
#include "online_settings.h"
#include "options.h"
#include "settings.h"
#include "test_root_guard.h"
#include "utf8.h"

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++g_checks;                                             \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

namespace fs = std::filesystem;
constexpr char kLeaf[] = "options-shortcut-tests";

constexpr uint32_t Bit(SDL_GamepadButton button) {
    return 1u << unsigned(button);
}
constexpr uint32_t kL3 = Bit(SDL_GAMEPAD_BUTTON_LEFT_STICK), kR3 = Bit(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
constexpr uint32_t kL1 = Bit(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER), kR1 = Bit(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
constexpr uint32_t kBack = Bit(SDL_GAMEPAD_BUTTON_BACK), kUp = Bit(SDL_GAMEPAD_BUTTON_DPAD_UP);
constexpr uint32_t kDown = Bit(SDL_GAMEPAD_BUTTON_DPAD_DOWN), kSouth = Bit(SDL_GAMEPAD_BUTTON_SOUTH);

AlnTestTemp fixture{};

std::string RootPath() {
    return fixture.path;
}

bool PrepareRoot() {
    return aln_test_temp_create(&fixture, kLeaf, ALN_SOURCE_DIR);
}

std::string WriteSettings(const std::string& name, const std::string& text) {
    const std::string path = RootPath() + "/" + name;
    std::ofstream(path, std::ios::binary) << text;
    return path;
}

std::string ReadText(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

// Line endings as checked out (CRLF with core.autocrlf) do not matter.
std::string ReadSource(const char* relative) {
    std::string text = ReadText(std::string(ALN_SOURCE_DIR) + "/" + relative);
    std::erase(text, '\r');
    return text;
}

bool Contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

size_t Count(const std::string& text, const std::string& part) {
    size_t n = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) {
        ++n;
    }
    return n;
}

int VideoCore(const std::string& path) {
    AlnSettings::Values values;
    AlnSettings::Read(path, values);
    return values.options_shortcut.load();
}

std::string Launcher(const std::string& path) {
    return aln::LauncherSettings(aln::PathFromUtf8(path)).Get(aln::kControllerOptionsMenuKey, "l3+r3");
}

uint32_t ButtonsOf(int shortcut) {
    return aln_options_shortcut(shortcut)->buttons;
}

// One button event on one controller; 1 when it completes the shortcut.
int Press(aln::menu::PadChords& chords, uint32_t pad, SDL_GamepadButton button, bool down) {
    return chords.Button(pad, int(button), down) ? 1 : 0;
}

void TestTable() {
    CHECK(std::string(ALN_OPTIONS_SHORTCUT_KEY) == "controller_options_menu");
    CHECK(std::string(aln::kControllerOptionsMenuKey) == ALN_OPTIONS_SHORTCUT_KEY);
    const char* keys[] = {"l3+r3", "back+dpad_up", "l1+dpad_up", "r1+dpad_up", "off"};
    const char* labels[] = {"L3 + R3 (Original)", "View / Back + D-pad Up", "L1 + D-pad Up", "R1 + D-pad Up", "Off"};
    const uint32_t buttons[] = {kL3 | kR3, kBack | kUp, kL1 | kUp, kR1 | kUp, 0};
    CHECK(ALN_OPTIONS_SHORTCUT_COUNT == 5 && ALN_OPTIONS_SHORTCUT_DEFAULT == ALN_OPTIONS_SHORTCUT_L3_R3);
    for (int i = 0; i < ALN_OPTIONS_SHORTCUT_COUNT; ++i) {
        CHECK(std::string(aln_options_shortcut(i)->key) == keys[i]);
        CHECK(std::string(aln_options_shortcut(i)->label) == labels[i]);
        CHECK(ButtonsOf(i) == buttons[i]);
        CHECK(aln_options_shortcut_from_key(keys[i]) == i);
        CHECK((aln_options_shortcut(i)->buttons_text == nullptr) == (i == ALN_OPTIONS_SHORTCUT_OFF));
    }
    // Two buttons each, every chord different, and none of them the keyboard's F1 or F10 (they are keys, not buttons).
    for (int i = 0; i < ALN_OPTIONS_SHORTCUT_OFF; ++i) {
        CHECK(__builtin_popcount(ButtonsOf(i)) == 2);
        for (int j = i + 1; j < ALN_OPTIONS_SHORTCUT_OFF; ++j) {
            CHECK(ButtonsOf(i) != ButtonsOf(j));
        }
    }
    for (const char* bad : {"", "L3+R3", "l3 + r3", "dpad_up", "banana", "off ", "0", "1"}) {
        CHECK(aln_options_shortcut_from_key(bad) == -1);
    }
    CHECK(aln_options_shortcut_from_key(nullptr) == -1);
    CHECK(aln_options_shortcut(-1) == aln_options_shortcut(ALN_OPTIONS_SHORTCUT_DEFAULT));
    CHECK(aln_options_shortcut(ALN_OPTIONS_SHORTCUT_COUNT) == aln_options_shortcut(ALN_OPTIONS_SHORTCUT_DEFAULT));
}

// 1, 2, 3, 19: what the launcher saves is what the game reads; a missing or unknown value is L3 + R3.
void TestPersistence() {
    const AlnSettings::Values defaults;
    CHECK(defaults.options_shortcut == ALN_OPTIONS_SHORTCUT_L3_R3);
    const auto managed = aln::ManagedSettings();
    const auto it = std::find_if(managed.begin(), managed.end(),
                                 [](const aln::ManagedSetting& s) { return s.key == aln::kControllerOptionsMenuKey; });
    CHECK(it != managed.end() && it->default_value == aln_options_shortcut(ALN_OPTIONS_SHORTCUT_DEFAULT)->key);

    CHECK(VideoCore(RootPath() + "/missing.ini") == ALN_OPTIONS_SHORTCUT_L3_R3);
    const std::string old = WriteSettings("old.ini", "# 0.1.x file\nskip_intro = 1\nhotkey_cheats_menu = f10\n");
    CHECK(VideoCore(old) == ALN_OPTIONS_SHORTCUT_L3_R3 && Launcher(old) == "l3+r3");

    for (const char* bad : {"banana", "L1+DPAD_UP", "", "dpad_up", "l3+r3+l1"}) {
        const std::string path = WriteSettings("bad.ini", std::string("controller_options_menu = ") + bad + "\n");
        CHECK(VideoCore(path) == ALN_OPTIONS_SHORTCUT_L3_R3);
        CHECK(Launcher(path) == "l3+r3");
        CHECK(!aln::IsValidSetting(aln::kControllerOptionsMenuKey, bad));
    }

    const std::string text = "# player notes\nskip_intro = 1\nframe_rate=120\nasian_menu_buttons = 1\nunknown_key = kept\n"
                             "hotkey_cheats_menu = f9\n";
    const std::string path = WriteSettings("choice.ini", text);
    for (int i = 0; i < ALN_OPTIONS_SHORTCUT_COUNT; ++i) {
        const std::string key = aln_options_shortcut(i)->key;
        CHECK(aln::IsValidSetting(aln::kControllerOptionsMenuKey, key));
        aln::LauncherSettings settings(aln::PathFromUtf8(path));
        settings.Set(aln::kControllerOptionsMenuKey, key);
        CHECK(settings.Save());
        CHECK(Launcher(path) == key && VideoCore(path) == i);
        AlnSettings::Values values;
        CHECK(AlnSettings::Read(path, values));
        CHECK(values.skip_intro && values.frame_rate == 120 && values.cheat_menu_key == SDL_SCANCODE_F9);
        const std::string saved = ReadText(path);
        for (const char* line : {"# player notes\n", "skip_intro = 1\n", "frame_rate=120\n", "asian_menu_buttons = 1\n",
                                 "unknown_key = kept\n", "hotkey_cheats_menu = f9\n"}) {
            CHECK(Contains(saved, line));
        }
        CHECK(Contains(saved, "controller_options_menu = " + key + "\n"));
    }
    // CRLF files and spacing around the value.
    CHECK(VideoCore(WriteSettings("crlf.ini", "controller_options_menu=r1+dpad_up\r\n")) == ALN_OPTIONS_SHORTCUT_R1_DPAD_UP);
    CHECK(VideoCore(WriteSettings("spaced.ini", "  controller_options_menu   =   off  \n")) == ALN_OPTIONS_SHORTCUT_OFF);

    aln::LauncherSettings reset(aln::PathFromUtf8(path));
    reset.ResetToDefaults();
    CHECK(reset.Get(aln::kControllerOptionsMenuKey, "") == "l3+r3");

    const std::string summary = aln::SettingsSummary(aln::LauncherSettings(aln::PathFromUtf8(path)), nullptr, nullptr);
    CHECK(Contains(summary, "Options menu shortcut off"));
}

// The log names the protocol the build signs in with, whatever name the build is shown by.
void TestLoggedProtocol() {
    const aln::LauncherSettings settings(aln::PathFromUtf8(WriteSettings("online.ini", std::string(aln::kOnlineEnabledKey) + " = 1\n")));
    for (const aln::GameBuild& build : aln::SupportedBuilds()) {
        const int protocol = std::string{build.version} == "1.06" ? 1 : 2;
        CHECK(Contains(aln::SettingsSummary(settings, &build, nullptr), "Online Play on, online protocol " + std::to_string(protocol)));
    }
}

// The mouse has no launcher row yet, and is off by default: the video core reads its keys, and a launcher save keeps the lines.
void TestMouseAimSettings() {
    AlnSettings::Values defaults;
    CHECK(!defaults.mouse_enabled && defaults.mouse_aim_origin_x == 50 && defaults.mouse_aim_origin_y == 50 &&
          defaults.mouse_aim_vertical_scale == 100);

    const std::string text = "mouse_enabled = 1\nmouse_aim_origin_x = 48\nmouse_aim_origin_y = 55\nmouse_aim_vertical_scale = 120\n";
    const std::string path = WriteSettings("mouse_aim.ini", text);
    aln::LauncherSettings settings(aln::PathFromUtf8(path));
    settings.Set(aln::kControllerOptionsMenuKey, "off");
    CHECK(settings.Save());
    AlnSettings::Values values;
    CHECK(AlnSettings::Read(path, values));
    CHECK(values.mouse_enabled && values.mouse_aim_origin_x == 48 && values.mouse_aim_origin_y == 55 &&
          values.mouse_aim_vertical_scale == 120);

    AlnSettings::Values bad;
    CHECK(AlnSettings::Read(WriteSettings("mouse_aim_bad.ini", "mouse_enabled = maybe\nmouse_aim_origin_x = 900\n"
                                                               "mouse_aim_origin_y = left\nmouse_aim_vertical_scale = 1\n"), bad));
    CHECK(!bad.mouse_enabled && bad.mouse_aim_origin_x == 100 && bad.mouse_aim_origin_y == 50 && bad.mouse_aim_vertical_scale == 50);
}

// ALN-GNXP8B: the Visual Diagnostics Shortcut, chosen on the launcher's Graphics page.
int VideoCoreKey(const std::string& path) {
    AlnSettings::Values values;
    AlnSettings::Read(path, values);
    return values.visual_diag_key.load();
}

std::string LauncherKey(const std::string& path) {
    return aln::LauncherSettings(aln::PathFromUtf8(path)).Get(aln::kVisualDiagKeyKey, ALN_VISUAL_DIAG_KEY_DEFAULT);
}

bool Offered(const std::vector<aln::VisualDiagKeyChoice>& choices, const std::string& value) {
    return std::any_of(choices.begin(), choices.end(), [&](const auto& c) { return c.value == value; });
}

void TestVisualDiagKey() {
    const AlnSettings::Values defaults;
    CHECK(defaults.visual_diag_key == SDL_SCANCODE_F3);
    const auto managed = aln::ManagedSettings();
    const auto it = std::find_if(managed.begin(), managed.end(),
                                 [](const aln::ManagedSetting& s) { return s.key == aln::kVisualDiagKeyKey; });
    CHECK(it != managed.end() && it->default_value == "f3");
    CHECK(std::string(aln::kVisualDiagKeyKey) == "visual_diagnostics_key");

    // The dropdown's choices, in order.
    const char* const labels[] = {"F3 (Default)", "F4", "F5", "F6", "F7", "F8", "F9", "F12", "Insert", "Home", "End",
                                  "Page Up", "Page Down", "Off"};
    static_assert(std::size(labels) == ALN_VISUAL_DIAG_KEY_COUNT);
    for (int i = 0; i < ALN_VISUAL_DIAG_KEY_COUNT; ++i) CHECK(std::string(aln_visual_diag_keys()[i].label) == labels[i]);

    // Older files, a missing file and every invalid value give F3; F1, F2, F10 and F11 are not choices.
    CHECK(VideoCoreKey(RootPath() + "/missing-key.ini") == SDL_SCANCODE_F3);
    const std::string old = WriteSettings("old-key.ini", "# 0.2.1 file\ncontroller_options_menu = r1+dpad_up\n");
    CHECK(VideoCoreKey(old) == SDL_SCANCODE_F3 && LauncherKey(old) == "f3");
    for (const char* bad : {"banana", "f13", "", "escape", "space", "f1", "f2", "f10", "f11", "f1+f2"}) {
        CHECK(!aln::IsValidSetting(aln::kVisualDiagKeyKey, bad));
        CHECK(VideoCoreKey(WriteSettings("bad-key.ini", std::string("visual_diagnostics_key = ") + bad + "\n")) ==
              SDL_SCANCODE_F3);
    }
    CHECK(VideoCoreKey(WriteSettings("upper-key.ini", "visual_diagnostics_key = PgUp\r\n")) == SDL_SCANCODE_PAGEUP);

    // Every choice saved and read back alike; customized values kept.
    const std::string path = WriteSettings("key.ini", "# notes\ncontroller_options_menu = l1+dpad_up\nskip_intro = 1\n");
    const int expected[] = {SDL_SCANCODE_F3,  SDL_SCANCODE_F4,     SDL_SCANCODE_F5,   SDL_SCANCODE_F6,
                            SDL_SCANCODE_F7,  SDL_SCANCODE_F8,     SDL_SCANCODE_F9,   SDL_SCANCODE_F12,
                            SDL_SCANCODE_INSERT, SDL_SCANCODE_HOME, SDL_SCANCODE_END, SDL_SCANCODE_PAGEUP,
                            SDL_SCANCODE_PAGEDOWN, 0};
    static_assert(std::size(expected) == ALN_VISUAL_DIAG_KEY_COUNT);
    for (int i = 0; i < ALN_VISUAL_DIAG_KEY_COUNT; ++i) {
        const std::string key = aln_visual_diag_keys()[i].key;
        CHECK(aln::IsValidSetting(aln::kVisualDiagKeyKey, key));
        aln::LauncherSettings settings(aln::PathFromUtf8(path));
        settings.Set(aln::kVisualDiagKeyKey, key);
        CHECK(settings.Save());
        CHECK(LauncherKey(path) == key && VideoCoreKey(path) == expected[i]);
        CHECK(VideoCore(path) == ALN_OPTIONS_SHORTCUT_L1_DPAD_UP && Launcher(path) == "l1+dpad_up");
        CHECK(Contains(ReadText(path), "visual_diagnostics_key = " + key + "\n"));
        CHECK(Contains(ReadText(path), "skip_intro = 1\n") && Contains(ReadText(path), "# notes\n"));
    }
    CHECK(VideoCoreKey(path) == 0);

    aln::LauncherSettings reset(aln::PathFromUtf8(path));
    reset.ResetToDefaults();
    CHECK(reset.Get(aln::kVisualDiagKeyKey, "") == "f3" && reset.Get(aln::kControllerOptionsMenuKey, "") == "l3+r3");
    CHECK(reset.Save() && VideoCoreKey(path) == SDL_SCANCODE_F3);
    CHECK(Contains(aln::SettingsSummary(aln::LauncherSettings(aln::PathFromUtf8(path)), nullptr, nullptr),
                   "Options menu shortcut l3+r3, Visual Diagnostics key f3"));

    // Keys in use are left out: default bindings take none of the choices.
    aln::LauncherSettings defaults_file(aln::PathFromUtf8(WriteSettings("free.ini", "")));
    const auto free_keys = aln::VisualDiagKeyChoices(defaults_file);
    CHECK(free_keys.size() == size_t(ALN_VISUAL_DIAG_KEY_COUNT));
    CHECK(free_keys.front().value == "f3" && free_keys.front().label == "F3 (Default)");
    CHECK(free_keys.back().value == "off" && free_keys.back().label == "Off");
    // Rebound controls and hotkeys take their keys out of the list.
    aln::LauncherSettings rebound(aln::PathFromUtf8(
        WriteSettings("rebound.ini", "key_cross = home\nhotkey_cheats_menu = f12\nhotkey_window_mode = f9\n")));
    const auto rebound_keys = aln::VisualDiagKeyChoices(rebound);
    CHECK(!Offered(rebound_keys, "home") && !Offered(rebound_keys, "f12") && !Offered(rebound_keys, "f9"));
    CHECK(Offered(rebound_keys, "f3") && Offered(rebound_keys, "end") && rebound_keys.size() == size_t(ALN_VISUAL_DIAG_KEY_COUNT) - 3);
    CHECK(aln::VisualDiagKeyConflict(rebound, SDL_SCANCODE_HOME) == "Cross (A)");
    CHECK(aln::VisualDiagKeyConflict(rebound, SDL_SCANCODE_F12) == "Cheats menu");
    CHECK(aln::VisualDiagKeyConflict(rebound, SDL_SCANCODE_F1) == "Options menu");
    CHECK(aln::VisualDiagKeyConflict(rebound, SDL_SCANCODE_F2) == "Frame counter");
    // F9 is the developer's pad recording key only while ALN_PAD_RECORD is set.
    CHECK(aln::PadRecordingActive() == (std::getenv("ALN_PAD_RECORD") && *std::getenv("ALN_PAD_RECORD")));
    CHECK(aln::VisualDiagKeyConflict(defaults_file, SDL_SCANCODE_F9) ==
          (aln::PadRecordingActive() ? std::string("Pad recording (developer)") : std::string()));

    // The help names the key, or says the shortcut is disabled.
    aln::LauncherSettings help(aln::PathFromUtf8(WriteSettings("help.ini", "")));
    CHECK(aln::VisualDiagnosticsHelp(help) ==
          "Press F3 during gameplay to start recording; the first detailed capture and the automatic periodic samples "
          "need no other action. Press it again to stop. If the problem appears while recording, turn it off and "
          "immediately on again to mark that period. You can submit the log through Bug Report; nothing is sent "
          "automatically.");
    help.Set(aln::kVisualDiagKeyKey, "pgdown");
    CHECK(aln::VisualDiagnosticsHelp(help).starts_with("Press PageDown during gameplay"));
    help.Set(aln::kVisualDiagKeyKey, "off");
    CHECK(aln::VisualDiagnosticsHelp(help).starts_with("The Visual Diagnostics keyboard shortcut is disabled."));
    CHECK(Contains(aln::VisualDiagnosticsHelp(help), "Choose a key on the Controls page to record"));

    // In game: F1 opens the menu with any modifiers, as before; the diagnostics key alone toggles; never F1 or F2.
    for (unsigned mods : {unsigned(SDL_KMOD_NONE), unsigned(SDL_KMOD_LSHIFT), unsigned(SDL_KMOD_LCTRL)}) {
        CHECK(AlnOptions::IsMenuKey(SDL_SCANCODE_F1, mods));
    }
    CHECK(!AlnOptions::IsMenuKey(SDL_SCANCODE_F3, SDL_KMOD_NONE));
    CHECK(AlnOptions::IsVisualDiagKey(SDL_SCANCODE_F3, SDL_KMOD_NONE, SDL_SCANCODE_F3, false));
    CHECK(AlnOptions::IsVisualDiagKey(SDL_SCANCODE_HOME, SDL_KMOD_NUM, SDL_SCANCODE_HOME, false));
    CHECK(!AlnOptions::IsVisualDiagKey(SDL_SCANCODE_F3, SDL_KMOD_LSHIFT, SDL_SCANCODE_F3, false));
    CHECK(!AlnOptions::IsVisualDiagKey(SDL_SCANCODE_F4, SDL_KMOD_LALT, SDL_SCANCODE_F4, false));
    CHECK(!AlnOptions::IsVisualDiagKey(SDL_SCANCODE_F3, SDL_KMOD_NONE, 0, false));
    CHECK(!AlnOptions::IsVisualDiagKey(SDL_SCANCODE_F3, SDL_KMOD_NONE, SDL_SCANCODE_F5, false));
    CHECK(!AlnOptions::IsVisualDiagKey(SDL_SCANCODE_F1, SDL_KMOD_NONE, SDL_SCANCODE_F1, false));
    CHECK(!AlnOptions::IsVisualDiagKey(SDL_SCANCODE_F2, SDL_KMOD_NONE, SDL_SCANCODE_F2, false));
    // F9: a toggle in normal play; while ALN_PAD_RECORD is set it is only pad recording's (the saved key stays F9).
    CHECK(AlnOptions::IsVisualDiagKey(SDL_SCANCODE_F9, SDL_KMOD_NONE, SDL_SCANCODE_F9, false));
    CHECK(!AlnOptions::IsVisualDiagKey(SDL_SCANCODE_F9, SDL_KMOD_NONE, SDL_SCANCODE_F9, true));
    CHECK(AlnOptions::VisualDiagKeyBlocked(SDL_SCANCODE_F9, true) && !AlnOptions::VisualDiagKeyBlocked(SDL_SCANCODE_F9, false));
    CHECK(AlnOptions::IsVisualDiagKey(SDL_SCANCODE_F3, SDL_KMOD_NONE, SDL_SCANCODE_F3, true));
    CHECK(aln_visual_diag_key_scancode("f9") == SDL_SCANCODE_F9);
    CHECK(aln::PadRecordingActive() == (aln_pad_record_active() != 0));
    const std::string pad = ReadSource("src/runtime_pad.c");
    CHECK(Contains(pad, "path=getenv(\"ALN_PAD_RECORD\")") && Contains(pad, "if (!path || !*path || !sdl_ready) return;"));

    // The overlay: F1 first, then the diagnostics key, toggled once per press (no repeats), no menu opened.
    const std::string overlay = ReadSource("gpu/shim/aln_overlay.cpp");
    const size_t menu = overlay.find("if (AlnOptions::IsMenuKey(event.key.scancode, event.key.mod)) {");
    const size_t diag = overlay.find(
        "if (AlnOptions::IsVisualDiagKey(event.key.scancode, event.key.mod, AlnSettings::Get().visual_diag_key,\n"
        "                                        pad_recording)) {\n"
        "            if (down && !event.key.repeat) {\n                ToggleVisualDiagnostics();\n            }\n"
        "            return true;");
    CHECK(menu != std::string::npos && diag != std::string::npos && menu < diag);
    const size_t toggle = overlay.find("void ToggleVisualDiagnostics() {");
    const std::string toggle_body = overlay.substr(toggle, overlay.find("\n}\n", toggle) - toggle);
    CHECK(Contains(toggle_body, "AlnVisualDiag::session.Stop(now, false)") &&
          Contains(toggle_body, "AlnVisualDiag::session.Start(now)") && !Contains(toggle_body, "options_open"));
    // F3 is the only diagnostic control: the F1 menu has no session toggle or capture row.
    const std::string options_menu = ReadSource("gpu/shim/aln_options_menu.cpp");
    CHECK(!Contains(options_menu, "Kind::VisualDiagnostics") && !Contains(options_menu, "Kind::VisualCapture") &&
          !Contains(options_menu, "Capture now"));
    CHECK(Contains(overlay, "static const bool pad_recording = aln_pad_record_active() != 0;"));
    const size_t rows_at = options_menu.find("std::vector<RowRef> RowsOf(Page page) {");
    const std::string rows = options_menu.substr(rows_at, options_menu.find("\n}\n", rows_at) - rows_at);
    CHECK(!Contains(rows, "Kind::VisualDiagnostics") && !Contains(rows, "Kind::VisualCapture") &&
          !Contains(rows, "visual_diag_key"));

    // The launcher: the shortcut row with the port hotkeys on Controls, the explanation on Graphics.
    const std::string launcher = ReadSource("launcher/launcher.cpp");
    const std::string controls = launcher.substr(launcher.find("void PageControls(trg::Ui& ui) {"));
    const size_t hotkeys = controls.find("ui.Section(\"Port hotkeys\", true)");
    const size_t row = controls.find("VisualDiagKeyRow(ui);");
    CHECK(hotkeys != std::string::npos && hotkeys < row && row < controls.find("ui.Section(\"Controller shortcuts\", true)"));
    const std::string graphics = launcher.substr(launcher.find("void PageGraphics(trg::Ui& ui) {"),
                                                 launcher.find("void VisualDiagKeyRow(") - launcher.find("void PageGraphics(trg::Ui& ui) {"));
    CHECK(!Contains(graphics, "VisualDiagKeyRow(ui);") && Contains(graphics, "ui.Help(VisualDiagnosticsHelp(settings_).c_str());"));
    CHECK(Contains(launcher, "ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(FLT_MAX, room));"));
    CHECK(Contains(launcher, "F1 always works") && !Contains(launcher, "Shift+F1"));
    CHECK(!Contains(launcher, "OptionsMenuKeyRow") && !Contains(launcher, "options_menu_key"));
}

// 4, 6, 7, 8, 9, 10, 11, 12, 13, 15, 16: the overlay's recognition, one controller at a time.
void TestRecognition() {
    using aln::menu::PadChords;
    for (int i = 0; i < ALN_OPTIONS_SHORTCUT_OFF; ++i) {
        const uint32_t mask = ButtonsOf(i);
        std::vector<SDL_GamepadButton> pair;
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b) {
            if (mask & (1u << b)) {
                pair.push_back(SDL_GamepadButton(b));
            }
        }
        CHECK(pair.size() == 2);
        const SDL_GamepadButton first = pair[0], second = pair[1];

        PadChords chords(mask);
        // One press opens, held it never repeats, even while other buttons come and go.
        CHECK(Press(chords, 1, first, true) == 0);
        CHECK(Press(chords, 1, second, true) == 1);
        CHECK(Press(chords, 1, SDL_GAMEPAD_BUTTON_SOUTH, true) == 0 && Press(chords, 1, SDL_GAMEPAD_BUTTON_SOUTH, false) == 0);
        CHECK(Press(chords, 1, second, true) == 0);
        // A partial release and a new press of that button do not count again.
        CHECK(Press(chords, 1, first, false) == 0 && Press(chords, 1, first, true) == 0);
        CHECK(Press(chords, 1, first, false) == 0 && Press(chords, 1, second, false) == 0);
        // Released, the same chord (here in the other order) counts once more: the close.
        CHECK(Press(chords, 1, second, true) == 0 && Press(chords, 1, first, true) == 1);
        CHECK(Press(chords, 1, first, false) == 0 && Press(chords, 1, second, false) == 0);

        // Each button alone, or with any button outside the chord, never counts.
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b) {
            const SDL_GamepadButton other = SDL_GamepadButton(b);
            if (mask & (1u << b)) {
                continue;
            }
            int fired = Press(chords, 1, first, true) + Press(chords, 1, other, true);
            fired += Press(chords, 1, other, false) + Press(chords, 1, first, false);
            fired += Press(chords, 1, second, true) + Press(chords, 1, other, true);
            fired += Press(chords, 1, other, false) + Press(chords, 1, second, false);
            CHECK(fired == 0);
        }

        // Two controllers holding one button each never make the chord; each still makes its own.
        CHECK(Press(chords, 1, first, true) == 0 && Press(chords, 2, second, true) == 0);
        CHECK(Press(chords, 2, first, true) == 1 && Press(chords, 1, second, true) == 1);
        for (uint32_t pad : {1u, 2u}) {
            Press(chords, pad, first, false);
            Press(chords, pad, second, false);
        }

        // A controller that disconnects mid-chord forgets it; a new one starts clean and needs both buttons.
        CHECK(Press(chords, 3, first, true) == 0);
        chords.Forget(3);
        CHECK(Press(chords, 3, second, true) == 0);
        CHECK(Press(chords, 3, second, false) == 0 && Press(chords, 3, first, true) == 0 && Press(chords, 3, second, true) == 1);
        chords.Forget(3);
        // Focus lost with a button held: nothing completes from what was held before.
        CHECK(Press(chords, 4, first, true) == 0);
        chords.ForgetAll();
        CHECK(Press(chords, 4, second, true) == 0);
        CHECK(Press(chords, 4, first, false) == 0 && Press(chords, 4, first, true) == 1);
    }

    // L3 + R3 belongs to gameplay again when another shortcut is chosen, and to nothing under Off.
    for (int i : {int(ALN_OPTIONS_SHORTCUT_BACK_DPAD_UP), int(ALN_OPTIONS_SHORTCUT_L1_DPAD_UP),
                  int(ALN_OPTIONS_SHORTCUT_R1_DPAD_UP), int(ALN_OPTIONS_SHORTCUT_OFF)}) {
        PadChords chords(ButtonsOf(i));
        CHECK(Press(chords, 1, SDL_GAMEPAD_BUTTON_LEFT_STICK, true) == 0);
        CHECK(Press(chords, 1, SDL_GAMEPAD_BUTTON_RIGHT_STICK, true) == 0);
    }
    // Off: no sequence of any button on any controller ever counts (an empty chord used to count every other event).
    PadChords off(ButtonsOf(ALN_OPTIONS_SHORTCUT_OFF));
    int fired = 0;
    for (uint32_t pad = 1; pad <= 4; ++pad) {
        for (int b = 0; b < 32; ++b) {
            fired += off.Button(pad, b, true) + off.Button(pad, b, false) + off.Button(pad, b, false);
        }
    }
    CHECK(fired == 0);
    aln::menu::Chord empty(0);
    CHECK(!empty.Poll(0) && !empty.Poll(0) && !empty.Poll(0xffffffffu));
}

std::string Events(const aln::menu::RoutedButton& routed) {
    std::string text = routed.completes ? "chord" : "";
    for (int i = 0; i < routed.count; ++i) {
        text += " " + std::to_string(routed.events[i].button) + (routed.events[i].down ? "+" : "-");
    }
    return text;
}

// What a menu receives from the chord buttons (PadChords::Route), with every event's order kept.
void TestRouting() {
    using aln::menu::PadChords;
    const int l1 = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, up = SDL_GAMEPAD_BUTTON_DPAD_UP, down = SDL_GAMEPAD_BUTTON_DPAD_DOWN;
    const auto key = [](int button, const char* edge) { return " " + std::to_string(button) + edge; };
    PadChords chords(ButtonsOf(ALN_OPTIONS_SHORTCUT_L1_DPAD_UP));
    // Menu closed: everything as it comes (the game reads the pad itself).
    CHECK(Events(chords.Route(1, l1, true, false)) == key(l1, "+"));
    CHECK(Events(chords.Route(1, up, true, false)) == "chord" + key(up, "+"));
    CHECK(Events(chords.Route(1, up, false, true)) == key(up, "-"));
    CHECK(Events(chords.Route(1, l1, false, true)) == key(l1, "-"));
    // Menu open, closing by the chord in either order: the first button is held back, then dropped with the chord.
    CHECK(Events(chords.Route(1, l1, true, true)).empty());
    CHECK(Events(chords.Route(1, up, true, true)) == "chord" + key(up, "+"));
    CHECK(Events(chords.Route(1, l1, false, true)) == key(l1, "-"));
    CHECK(Events(chords.Route(1, up, false, true)) == key(up, "-"));
    CHECK(Events(chords.Route(1, up, true, true)).empty());
    CHECK(Events(chords.Route(1, l1, true, true)) == "chord" + key(l1, "+"));
    CHECK(Events(chords.Route(1, up, false, true)) == key(up, "-"));
    CHECK(Events(chords.Route(1, l1, false, true)) == key(l1, "-"));
    // Alone, each is a whole press at its release.
    CHECK(Events(chords.Route(1, l1, true, true)).empty());
    CHECK(Events(chords.Route(1, l1, false, true)) == key(l1, "+") + key(l1, "-"));
    CHECK(Events(chords.Route(1, up, true, true)).empty());
    CHECK(Events(chords.Route(1, up, false, true)) == key(up, "+") + key(up, "-"));
    // Another button's press lets a held one through first; other buttons are never held.
    CHECK(Events(chords.Route(1, l1, true, true)).empty());
    CHECK(Events(chords.Route(1, down, true, true)) == key(l1, "+") + key(down, "+"));
    CHECK(Events(chords.Route(1, down, false, true)) == key(down, "-"));
    CHECK(Events(chords.Route(1, l1, false, true)) == key(l1, "-"));
    // Two controllers: no chord, each its own press.
    CHECK(Events(chords.Route(1, l1, true, true)).empty() && Events(chords.Route(2, up, true, true)).empty());
    CHECK(Events(chords.Route(1, l1, false, true)) == key(l1, "+") + key(l1, "-"));
    CHECK(Events(chords.Route(2, up, false, true)) == key(up, "+") + key(up, "-"));
    // Opening drops what was held before; a controller forgotten mid-press never delivers it.
    CHECK(Events(chords.Route(3, l1, true, true)).empty());
    chords.DropHeldBack();
    CHECK(Events(chords.Route(3, l1, false, true)) == key(l1, "-"));
    CHECK(Events(chords.Route(4, l1, true, true)).empty());
    chords.Forget(4);
    CHECK(Events(chords.Route(4, l1, false, true)) == key(l1, "-"));
    // Off holds nothing back.
    PadChords off(ButtonsOf(ALN_OPTIONS_SHORTCUT_OFF));
    CHECK(Events(off.Route(1, l1, true, true)) == key(l1, "+") && Events(off.Route(1, up, true, true)) == key(up, "+"));
}

// The overlay's controller path over the real Options menu (aln_options_menu.cpp) on a headless ImGui context:
// Button() follows aln_overlay.cpp HandleEvent (pinned by TestWiring), Toggle() PressOptionsMenuKey with nothing busy,
// and a requested close waits like ClosingMenu until the menu's gamepad keys are up.
class MenuHarness {
public:
    MenuHarness() {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad | ImGuiBackendFlags_RendererHasTextures;
        io.DisplaySize = ImVec2(1920.0f, 1080.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        Frames(2);
    }
    ~MenuHarness() { ImGui::DestroyContext(); }

    void Toggle() {
        ++toggles;
        if (!open) {
            open = true;
            close_ = {};
            AlnOptionsUi::Reset();
        } else {
            close_.Request();
        }
    }

    void Button(uint32_t pad, SDL_GamepadButton button, bool down) {
        const aln::menu::RoutedButton routed = AlnOptionsUi::RouteButton(pad, int(button), down, open);
        if (routed.completes) {
            Toggle();
            return;
        }
        if (open) {
            AlnOptionsUi::SendToMenu(routed);
        }
    }

    void Frames(int count) {
        for (int i = 0; i < count; ++i) {
            ImGui::NewFrame();
            if (open && close_.requested()) {
                if (close_.Step(GamepadKeyDown(), ImGui::GetTime())) {
                    open = false;
                    close_ = {};
                    ImGui::GetIO().ClearInputKeys();
                }
            } else if (open && AlnOptionsUi::Frame() == AlnOptionsUi::Result::Close) {
                close_.Request();
            }
            ImGui::Render();
        }
    }

    // One event, then a frame: a press the menu acts on shows at once.
    void Step(uint32_t pad, SDL_GamepadButton button, bool down) {
        Button(pad, button, down);
        Frames(1);
    }
    void Tap(uint32_t pad, SDL_GamepadButton button) {
        Step(pad, button, true);
        Step(pad, button, false);
        Frames(1);
    }

    static bool GamepadKeyDown() {
        for (int key = ImGuiKey_GamepadStart; key <= ImGuiKey_GamepadRStickDown; ++key) {
            if (ImGui::IsKeyDown(ImGuiKey(key))) {
                return true;
            }
        }
        return false;
    }

    bool open = false;
    int toggles = 0;

private:
    aln::menu::CloseGate close_;
};

bool ViewIs(AlnOptions::Page page, int row) {
    const AlnOptionsUi::View view = AlnOptionsUi::CurrentView();
    return view.page == page && view.row == row;
}

struct SettingsSnapshot {
    explicit SettingsSnapshot(const AlnSettings::Values& v)
        : display_mode(v.display_mode), presentation(v.presentation), frame_rate(v.frame_rate),
          anisotropy(v.anisotropy), vsync(v.vsync), show_fps(v.show_fps), fsr1(v.fsr1), smaa(v.smaa) {}
    bool operator==(const SettingsSnapshot&) const = default;
    int display_mode, presentation, frame_rate, anisotropy;
    bool vsync, show_fps, fsr1, smaa;
};

std::vector<SDL_GamepadButton> ChordButtons(int shortcut) {
    std::vector<SDL_GamepadButton> buttons;
    for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b) {
        if (ButtonsOf(shortcut) & (1u << b)) {
            buttons.push_back(SDL_GamepadButton(b));
        }
    }
    return buttons;
}

// Every choice: the chord opens and closes the real menu without moving its page or row, and each of its buttons alone
// still navigates.
void TestNavigation(int shortcut) {
    using AlnOptions::Page;
    const SettingsSnapshot settings(AlnSettings::Get());
    MenuHarness menu;

    // Off: no pair of any choice ever toggles; F1 opens and L1, R1 and D-pad Up act on their press as before.
    if (shortcut == ALN_OPTIONS_SHORTCUT_OFF) {
        for (int other = 0; other < ALN_OPTIONS_SHORTCUT_OFF; ++other) {
            const std::vector<SDL_GamepadButton> pair = ChordButtons(other);
            menu.Step(1, pair[0], true);
            menu.Step(1, pair[1], true);
            menu.Step(1, pair[0], false);
            menu.Step(1, pair[1], false);
        }
        CHECK(menu.toggles == 0 && !menu.open);
        menu.Toggle();
        menu.Frames(2);
        CHECK(menu.open && ViewIs(Page::Display, 0));
        menu.Step(1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true);
        CHECK(ViewIs(Page::Graphics, 0));
        menu.Step(1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false);
        menu.Step(1, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true);
        menu.Step(1, SDL_GAMEPAD_BUTTON_DPAD_DOWN, false);
        menu.Step(1, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
        CHECK(ViewIs(Page::Graphics, 0));
        menu.Step(1, SDL_GAMEPAD_BUTTON_DPAD_UP, false);
        menu.Step(1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
        CHECK(ViewIs(Page::Display, 0));
        menu.Step(1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false);
        menu.Toggle();
        menu.Frames(3);
        CHECK(!menu.open && !MenuHarness::GamepadKeyDown() && menu.toggles == 2);
        CHECK(SettingsSnapshot(AlnSettings::Get()) == settings);
        return;
    }

    const std::vector<SDL_GamepadButton> pair = ChordButtons(shortcut);
    CHECK(pair.size() == 2);
    int toggles = 0;
    for (const bool reversed : {false, true}) {
        const SDL_GamepadButton first = reversed ? pair[1] : pair[0], second = reversed ? pair[0] : pair[1];

        // Opens on the second button, at the first row of the first page, and never repeats while held.
        menu.Step(1, first, true);
        CHECK(!menu.open);
        menu.Step(1, second, true);
        CHECK(menu.open && menu.toggles == ++toggles && ViewIs(Page::Display, 0));
        menu.Frames(40);
        CHECK(menu.open && menu.toggles == toggles && ViewIs(Page::Display, 0));
        // A partial release, then the other: nothing reaches the menu.
        menu.Step(1, second, false);
        CHECK(ViewIs(Page::Display, 0));
        menu.Step(1, first, false);
        menu.Frames(2);
        CHECK(menu.open && menu.toggles == toggles && ViewIs(Page::Display, 0) && !MenuHarness::GamepadKeyDown());

        // Each button alone still navigates: D-pad rows, L1 and R1 pages.
        menu.Tap(1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
        menu.Tap(1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
        CHECK(ViewIs(Page::Display, 2));
        menu.Tap(1, SDL_GAMEPAD_BUTTON_DPAD_UP);
        CHECK(ViewIs(Page::Display, 1));
        menu.Tap(1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        CHECK(ViewIs(Page::Graphics, 0));
        menu.Tap(1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
        CHECK(ViewIs(Page::Graphics, 1));
        menu.Tap(1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
        CHECK(ViewIs(Page::Display, 0));
        menu.Tap(1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
        CHECK(ViewIs(Page::Display, 1) && menu.toggles == toggles);

        // Closes on the second button without moving the page or the row, held or released in any order, then gives
        // the input back with no gamepad key left down.
        menu.Step(1, first, true);
        CHECK(menu.open && ViewIs(Page::Display, 1));
        menu.Step(1, second, true);
        CHECK(menu.toggles == ++toggles && ViewIs(Page::Display, 1));
        menu.Frames(40);
        CHECK(ViewIs(Page::Display, 1));
        menu.Step(1, first, false);
        menu.Step(1, second, false);
        menu.Frames(2);
        CHECK(!menu.open && menu.toggles == toggles && ViewIs(Page::Display, 1) && !MenuHarness::GamepadKeyDown());
    }

    // Both in the same frame, open and close.
    menu.Button(1, pair[0], true);
    menu.Button(1, pair[1], true);
    menu.Frames(1);
    CHECK(menu.open && menu.toggles == ++toggles && ViewIs(Page::Display, 0));
    menu.Button(1, pair[1], false);
    menu.Button(1, pair[0], false);
    menu.Frames(1);
    menu.Tap(1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    menu.Button(1, pair[1], true);
    menu.Button(1, pair[0], true);
    menu.Frames(1);
    CHECK(menu.toggles == ++toggles && ViewIs(Page::Display, 1));
    menu.Button(1, pair[0], false);
    menu.Button(1, pair[1], false);
    menu.Frames(3);
    CHECK(!menu.open && !MenuHarness::GamepadKeyDown());

    // Opened with F1: two controllers holding one button each never close it; each press stays its own.
    menu.Toggle();
    menu.Frames(1);
    menu.Step(1, pair[0], true);
    menu.Step(2, pair[1], true);
    menu.Frames(40);
    CHECK(menu.open && menu.toggles == toggles + 1 && ViewIs(Page::Display, 0));
    menu.Step(1, pair[0], false);
    menu.Step(2, pair[1], false);
    menu.Frames(1);
    CHECK(menu.open && menu.toggles == toggles + 1);

    // A controller unplugged mid-chord: its held press never arrives, gamepad keys left down in the menu are let go,
    // and the other button alone afterwards is not the chord.
    menu.Tap(1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    menu.Tap(1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    const AlnOptionsUi::View before = AlnOptionsUi::CurrentView();
    menu.Step(3, pair[0], true);
    menu.Button(5, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true);
    menu.Frames(1);
    CHECK(ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown));
    AlnOptionsUi::ForgetPad(3);
    menu.Frames(1);
    CHECK(!MenuHarness::GamepadKeyDown());
    menu.Step(3, pair[1], true);
    menu.Frames(2);
    CHECK(menu.open && menu.toggles == toggles + 1 && AlnOptionsUi::CurrentView().page == before.page);
    AlnOptionsUi::ForgetPad(3);
    menu.Frames(1);

    // Another controller arriving never lets go of a key held on this one, and starts its own chord fresh.
    menu.Button(5, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true);
    menu.Frames(1);
    CHECK(ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown));
    menu.Step(7, pair[0], true);
    AlnOptionsUi::ForgetPadChord(7);
    menu.Frames(1);
    CHECK(ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown));
    menu.Step(7, pair[1], true);
    menu.Frames(2);
    CHECK(menu.open && menu.toggles == toggles + 1 && AlnOptionsUi::CurrentView().page == before.page);
    menu.Button(5, SDL_GAMEPAD_BUTTON_DPAD_DOWN, false);
    AlnOptionsUi::ForgetPad(7);
    menu.Frames(1);
    CHECK(!MenuHarness::GamepadKeyDown());

    // Focus lost mid-chord: the same for every controller.
    menu.Step(4, pair[1], true);
    menu.Button(6, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true);
    menu.Frames(1);
    AlnOptionsUi::ForgetAllPads();
    menu.Frames(1);
    CHECK(!MenuHarness::GamepadKeyDown());
    menu.Step(4, pair[0], true);
    menu.Frames(2);
    CHECK(menu.open && menu.toggles == toggles + 1 && AlnOptionsUi::CurrentView().page == before.page);
    AlnOptionsUi::ForgetAllPads();
    menu.Toggle();
    menu.Frames(3);
    CHECK(!menu.open && !MenuHarness::GamepadKeyDown());
    CHECK(SettingsSnapshot(AlnSettings::Get()) == settings);
}

// 11, 14, 15, 16: what runtime_pad.c hides from the game, one controller at a time.
void TestGameLatch() {
    const uint32_t l1_up = ButtonsOf(ALN_OPTIONS_SHORTCUT_L1_DPAD_UP);
    AlnShortcutLatch latch{};
    // Each button alone and with others stays the game's.
    CHECK(aln_options_shortcut_hide(&latch, l1_up, kL1) == 0);
    CHECK(aln_options_shortcut_hide(&latch, l1_up, kL1 | kDown | kSouth) == 0);
    CHECK(aln_options_shortcut_hide(&latch, l1_up, kUp) == 0);
    CHECK(aln_options_shortcut_hide(&latch, l1_up, kUp | kR1) == 0);
    // The whole chord: both hidden, and each stays hidden until it is released (no phantom press after a partial release).
    CHECK(aln_options_shortcut_hide(&latch, l1_up, kL1 | kUp | kSouth) == (kL1 | kUp));
    CHECK(aln_options_shortcut_hide(&latch, l1_up, kL1) == kL1);
    CHECK(aln_options_shortcut_hide(&latch, l1_up, kL1 | kDown) == kL1);
    CHECK(aln_options_shortcut_hide(&latch, l1_up, kL1 | kUp) == (kL1 | kUp));
    CHECK(aln_options_shortcut_hide(&latch, l1_up, kUp) == kUp);
    CHECK(aln_options_shortcut_hide(&latch, l1_up, 0) == 0);
    // Released, the next press is the game's again.
    CHECK(aln_options_shortcut_hide(&latch, l1_up, kL1) == 0 && aln_options_shortcut_hide(&latch, l1_up, kUp) == 0);
    CHECK(aln_options_shortcut_hide(&latch, l1_up, 0) == 0);

    // L3 + R3 under another shortcut and under Off: never hidden.
    for (int i : {int(ALN_OPTIONS_SHORTCUT_BACK_DPAD_UP), int(ALN_OPTIONS_SHORTCUT_L1_DPAD_UP),
                  int(ALN_OPTIONS_SHORTCUT_R1_DPAD_UP), int(ALN_OPTIONS_SHORTCUT_OFF)}) {
        AlnShortcutLatch other{};
        CHECK(aln_options_shortcut_hide(&other, ButtonsOf(i), kL3 | kR3) == 0);
    }
    AlnShortcutLatch off{};
    CHECK(aln_options_shortcut_hide(&off, 0, 0xffffffffu) == 0 && off.hidden == 0);
    // The original shortcut: the pair hidden, then R3 alone after L3 is let go.
    AlnShortcutLatch original{};
    CHECK(aln_options_shortcut_hide(&original, kL3 | kR3, kL3 | kR3) == (kL3 | kR3));
    CHECK(aln_options_shortcut_hide(&original, kL3 | kR3, kR3) == kR3);
    CHECK(aln_options_shortcut_hide(&original, kL3 | kR3, 0) == 0);
    // A reset latch (disconnect, a new controller in the slot) hides nothing that was held before.
    AlnShortcutLatch reset{};
    CHECK(aln_options_shortcut_hide(&reset, l1_up, kL1) == 0);
}

// 18: the Options menu's Controls page shows the configured shortcut.
void TestHelpText() {
    CHECK(AlnOptions::MenuShortcutsText("F1", ALN_OPTIONS_SHORTCUT_L3_R3) == "F1  /  L3 + R3");
    CHECK(AlnOptions::MenuShortcutsText("F1", ALN_OPTIONS_SHORTCUT_BACK_DPAD_UP) == "F1  /  View + D-pad Up");
    CHECK(AlnOptions::MenuShortcutsText("F1", ALN_OPTIONS_SHORTCUT_L1_DPAD_UP) == "F1  /  L1 + D-pad Up");
    CHECK(AlnOptions::MenuShortcutsText("F1", ALN_OPTIONS_SHORTCUT_R1_DPAD_UP) == "F1  /  R1 + D-pad Up");
    CHECK(AlnOptions::MenuShortcutsText("F1", ALN_OPTIONS_SHORTCUT_OFF) == "F1  (Controller shortcut Off)");
    CHECK(AlnOptions::MenuShortcutsText("F1", 99) == "F1  /  L3 + R3");
    CHECK(AlnOptions::MenuShortcutsText(AlnOptions::kMenuKeyName, ALN_OPTIONS_SHORTCUT_L3_R3) == "F1  /  L3 + R3");
    CHECK(Contains(AlnOptions::PageNote(AlnOptions::Page::Controls), "controller shortcuts"));
    const std::string menu = ReadSource("gpu/shim/aln_options_menu.cpp");
    CHECK(Contains(menu, "AlnOptions::MenuShortcutsText(AlnOptions::kMenuKeyName, settings.options_shortcut)"));
    CHECK(!Contains(menu, "\"  /  L3 + R3\""));
}

// 5, 7, 8, 14, 17: the overlay and the pad layer use the one setting and keep F1 and F10 apart from it.
void TestWiring() {
    const AlnSettings::Values defaults;
    CHECK(defaults.visual_diag_key == SDL_SCANCODE_F3);
    CHECK(defaults.cheat_menu_key == SDL_SCANCODE_F10);
    CHECK(aln::menu::TogglePress(false, false, false) == aln::menu::ToggleAction::Open);
    CHECK(aln::menu::TogglePress(false, true, false) == aln::menu::ToggleAction::Close);
    CHECK(aln::menu::TogglePress(true, false, false) == aln::menu::ToggleAction::None);

    const std::string overlay = ReadSource("gpu/shim/aln_overlay.cpp");
    // F1 is its own path: it never asks the controller setting.
    const size_t f1 =
        overlay.find("if (AlnOptions::IsMenuKey(event.key.scancode, event.key.mod)) {");
    CHECK(f1 != std::string::npos);
    const std::string f1_block = overlay.substr(f1, overlay.find("return true;", f1) - f1);
    CHECK(Contains(f1_block, "PressOptionsMenuKey(event.key.repeat);") && !Contains(f1_block, "shortcut"));
    // F10 and the cheats keep their own key and menu.
    CHECK(Contains(overlay, "if (event.key.scancode == AlnSettings::Get().cheat_menu_key) {"));
    CHECK(Contains(overlay, "const bool busy = text_entry_active || choice_active || loading || options_open;"));
    // Tracked before the game's dialogs take the event, so a release under a dialog is never missed.
    const size_t track = overlay.find("const aln::menu::RoutedButton button = TrackOptionsShortcut(event);");
    const size_t dialogs = overlay.find("    if (choice_active) {\n        return HandleChoiceEvent(event);");
    CHECK(track != std::string::npos && dialogs != std::string::npos && track < dialogs);
    CHECK(Contains(overlay, "return AlnOptionsUi::RouteButton(event.gbutton.which, event.gbutton.button,\n"
                            "                                         event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, options_open);"));
    // The completing press opens or closes the menu and goes no further; anything else reaches a menu only as routed.
    // MenuHarness::Button below follows exactly these lines.
    CHECK(Contains(overlay, "        if (button.completes && PressOptionsMenuKey(false)) {\n            return true;\n        }\n"
                            "        if (!MenuOpen()) {\n            return false;\n        }\n"
                            "        AlnOptionsUi::SendToMenu(button);\n        return true;"));
    CHECK(!Contains(overlay, "AddKeyEvent(key, event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN)") &&
          !Contains(overlay, "KeyFromGamepad"));
    CHECK(Contains(overlay, "case SDL_EVENT_WINDOW_FOCUS_LOST:\n        AlnOptionsUi::ForgetAllPads();\n"));
    CHECK(Contains(overlay, "case SDL_EVENT_GAMEPAD_REMOVED: AlnOptionsUi::ForgetPad(event.gdevice.which); break;"));
    CHECK(Contains(overlay, "case SDL_EVENT_GAMEPAD_ADDED: AlnOptionsUi::ForgetPadChord(event.gdevice.which); break;"));

    const std::string pad = ReadSource("src/runtime_pad.c");
    // Hidden from the configured setting, updated even while the menu holds the game neutral.
    const size_t hidden = pad.find("uint32_t hidden=g ? options_shortcut_hidden(slot,g) : 0;");
    const size_t neutral = pad.find("    if (alngpu_overlay_captures_input()) return; /* settings menu open");
    CHECK(hidden != std::string::npos && neutral != std::string::npos && hidden < neutral);
    CHECK(Contains(pad, "aln_options_shortcut_hide(&slots[slot].options_shortcut,shortcut,held)"));
    // No Clip's own reset chord is separate, and Home is left to Visual Diagnostics when it owns that key.
    CHECK(Contains(pad, "aln_noclip_reset_pressed(&slots[slot].noclip_reset,lb_rb,home)"));
    CHECK(Contains(pad, "alngpu_visual_diag_key()!=SDL_SCANCODE_HOME"));
    CHECK(Contains(pad, "script_noclip_request_ground_reset()"));
    CHECK(Contains(pad, "const uint32_t shortcut=alngpu_options_shortcut_buttons();"));
    CHECK(!Contains(pad, "const bool chord=SDL_GetGamepadButton(g,SDL_GAMEPAD_BUTTON_LEFT_STICK)"));
    // Cleared on a disconnect and for a new controller in the slot.
    CHECK(Count(pad, "options_shortcut=(AlnShortcutLatch){0};") == 2);
    const std::string gpu = ReadSource("gpu/shim/alngpu.cpp");
    CHECK(Contains(gpu, "return aln_options_shortcut(AlnSettings::Get().options_shortcut)->buttons;"));
    const std::string menu = ReadSource("gpu/shim/aln_options_menu.cpp");
    CHECK(Contains(menu, "static aln::menu::PadChords chords{aln_options_shortcut(AlnSettings::Get().options_shortcut)->buttons};"));
    CHECK(Contains(menu, "void Reset() {\n    state = {};\n    Chords().DropHeldBack();\n}"));

    // One setting for every build: nothing here depends on the game build.
    for (const char* file : {"src/aln_options_shortcut.h", "src/aln_menu_input.h"}) {
        const std::string text = ReadSource(file);
        CHECK(!Contains(text, "CUSA") && !Contains(text, "aln_game_build"));
    }
    const std::string launcher = ReadSource("launcher/launcher.cpp");
    CHECK(Contains(launcher, "ui.Section(\"Controller shortcuts\", true)"));
    CHECK(Contains(launcher, "ui.Combo(\"Options Menu Shortcut\", kOptionsMenuShortcutHelp, kControllerOptionsMenuKey,"));
    CHECK(Contains(launcher, "Applies at the next game start."));
}

} // namespace

// `--navigation <value>`: the menu with that controller_options_menu choice (read once per process, as in the game).
int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--navigation") {
        const int shortcut = aln_options_shortcut_from_key(argv[2]);
        CHECK(shortcut >= 0);
        if (shortcut >= 0) {
            AlnSettings::Get().options_shortcut = shortcut;
            TestNavigation(shortcut);
        }
        std::printf("%s navigation %s (%d checks, %d failed)\n", g_failures ? "FAILED" : "passed", argv[2], g_checks,
                    g_failures);
        return g_failures ? 1 : 0;
    }
    if (!PrepareRoot()) {
        std::puts("FAIL: could not create temporary fixture");
        return 1;
    }
    TestTable();
    TestRecognition();
    TestRouting();
    TestNavigation(ALN_OPTIONS_SHORTCUT_DEFAULT);
    TestGameLatch();
    TestHelpText();
    TestWiring();
    if (!g_failures) {
        TestPersistence();
        TestLoggedProtocol();
        TestVisualDiagKey();
        TestMouseAimSettings();
    }
    CHECK(aln_test_temp_remove(&fixture, ALN_SOURCE_DIR));
    if (g_failures) {
        std::printf("%d of %d check(s) failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("options shortcut tests passed (%d checks)\n", g_checks);
    return 0;
}
