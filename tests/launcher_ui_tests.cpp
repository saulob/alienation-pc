// The launcher window's placement, sizes per display scale, startup order, Escape handling and the Bug Report text field.
// ImGui runs without a window or renderer; no SDL window is created.
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include "aln_displays.h"
#include "launcher_quit.h"
#include "placement.h"
#include "settings.h"
#include "text_field.h"

namespace fs = std::filesystem;
using namespace aln;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(cond)) {                                                   \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);          \
            ++g_failures;                                                \
        }                                                                \
    } while (0)

std::string ReadAll(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

std::string Between(const std::string& text, const std::string& from, const std::string& to) {
    const size_t start = text.find(from);
    if (start == std::string::npos) {
        return {};
    }
    const size_t end = text.find(to, start + from.size());
    return end == std::string::npos ? std::string() : text.substr(start, end - start);
}

size_t Count(const std::string& text, const std::string& needle) {
    size_t count = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) {
        ++count;
    }
    return count;
}

// Each needle after the previous one.
bool InOrder(const std::string& text, std::initializer_list<const char*> needles) {
    size_t at = 0;
    for (const char* needle : needles) {
        const size_t found = text.find(needle, at);
        if (found == std::string::npos) {
            std::printf("  not found in order: %s\n", needle);
            return false;
        }
        at = found + std::strlen(needle);
    }
    return true;
}

WindowPlacement Placed(int x, int y, int width, int height, bool maximized = false, bool fullscreen = false) {
    return {{x, y, x + width, y + height}, maximized, fullscreen};
}

WindowState Window(int x, int y, int width, int height, bool maximized = false, bool minimized = false) {
    return {{x, y, x + width, y + height}, maximized, minimized};
}

// ---- Placement ----

// A primary 1920x1080 (taskbar at the bottom), a 2560x1440 to its left and a 1280x1024 above it.
const std::vector<Rect> kThreeDisplays = {{0, 0, 1920, 1040}, {-2560, -200, 0, 1240}, {200, -1024, 1480, 0}};

void TestOpenPlacement() {
    // First run: nothing saved, the default place.
    OpenPlacement open = ChooseOpenPlacement(std::nullopt, kThreeDisplays);
    CHECK(!open.restore && open.source == PlacementSource::kNone);
    CHECK(std::string(OpenPlacementStage(open.source)) == "default");
    // Settings with no window keys read as an empty rectangle: the same.
    open = ChooseOpenPlacement(WindowPlacement{}, kThreeDisplays);
    CHECK(!open.restore && open.source == PlacementSource::kNone);

    // A window on any display, negative coordinates included, comes back exactly where it was.
    for (const WindowPlacement& saved : {Placed(120, 80, 1280, 720), Placed(-2400, -100, 1600, 900),
                                         Placed(400, -900, 1000, 700), Placed(-640, 300, 1280, 720)}) {
        open = ChooseOpenPlacement(saved, kThreeDisplays);
        CHECK(open.source == PlacementSource::kSaved && open.restore && *open.restore == saved);
        CHECK(std::string(OpenPlacementStage(open.source)) == "restored");
    }

    // Partly off screen but enough to grab (100 x 50 on a display) is restored as it is, not centred again.
    const WindowPlacement edge = Placed(1820, 990, 1280, 720);
    open = ChooseOpenPlacement(edge, kThreeDisplays);
    CHECK(open.source == PlacementSource::kSaved && open.restore->normal == edge.normal);
    // 99 pixels wide or 49 high on the display is not enough.
    CHECK(ChooseOpenPlacement(Placed(1821, 100, 1280, 720), std::vector<Rect>{{0, 0, 1920, 1040}}).source ==
          PlacementSource::kOffscreen);
    CHECK(ChooseOpenPlacement(Placed(100, 991, 1280, 720), std::vector<Rect>{{0, 0, 1920, 1040}}).source ==
          PlacementSource::kOffscreen);

    // The left display was disconnected: its window opens at the default place, maximized and fullscreen kept.
    const std::vector<Rect> primary_only = {{0, 0, 1920, 1040}};
    for (const bool maximized : {false, true}) {
        for (const bool fullscreen : {false, true}) {
            const WindowPlacement gone = Placed(-2400, -100, 1600, 900, maximized, fullscreen);
            open = ChooseOpenPlacement(gone, primary_only);
            CHECK(open.source == PlacementSource::kOffscreen && open.restore);
            CHECK(!PlacementIsSet(*open.restore) && open.restore->normal == Rect{});
            CHECK(open.restore->maximized == maximized && open.restore->fullscreen == fullscreen);
            CHECK(std::string(OpenPlacementStage(open.source)) == "offscreen");
        }
    }
    // Reconnected: the same saved window is restored on it again.
    CHECK(ChooseOpenPlacement(Placed(-2400, -100, 1600, 900), kThreeDisplays).source == PlacementSource::kSaved);

    // The display's resolution dropped: a window still partly on it stays, one now beyond it is rejected.
    const std::vector<Rect> smaller = {{0, 0, 1280, 680}};
    CHECK(ChooseOpenPlacement(Placed(1000, 400, 1280, 720), smaller).source == PlacementSource::kSaved);
    CHECK(ChooseOpenPlacement(Placed(1500, 100, 400, 300), smaller).source == PlacementSource::kOffscreen);
    // A taller taskbar: a window left only in the strip it now covers is rejected.
    const std::vector<Rect> taskbar = {{0, 0, 1920, 1000}};
    CHECK(ChooseOpenPlacement(Placed(300, 1010, 800, 600), taskbar).source == PlacementSource::kOffscreen);
    CHECK(ChooseOpenPlacement(Placed(300, 900, 800, 600), taskbar).source == PlacementSource::kSaved);
    // The primary display changed: coordinates are virtual-desktop ones, so a window on the old primary stays put.
    const std::vector<Rect> swapped = {{-2560, -200, 0, 1240}, {0, 0, 1920, 1040}};
    CHECK(ChooseOpenPlacement(Placed(120, 80, 1280, 720), swapped).source == PlacementSource::kSaved);

    // A too small rectangle from old or edited settings is no placement; its maximized flag still is.
    open = ChooseOpenPlacement(Placed(100, 100, 200, 100), kThreeDisplays);
    CHECK(!open.restore && open.source == PlacementSource::kNone);
    open = ChooseOpenPlacement(Placed(100, 100, 200, 100, true), kThreeDisplays);
    CHECK(open.source == PlacementSource::kNone && open.restore && open.restore->maximized && !PlacementIsSet(*open.restore));
    // No display at all rejects every rectangle.
    CHECK(ChooseOpenPlacement(Placed(120, 80, 1280, 720), std::vector<Rect>{}).source == PlacementSource::kOffscreen);
}

void TestTracker() {
    const WindowPlacement saved = Placed(120, 80, 1280, 720);
    PlacementTracker tracker(saved);
    double now = 0.0;

    // Unchanged: nothing to save, at once or later.
    tracker.Observe(Window(120, 80, 1280, 720), false, now);
    CHECK(!tracker.TakeSettled(now + 5.0) && !tracker.Flush());

    // Moving: saved once, after it settled, not on every move.
    for (int x = 130; x <= 400; x += 10) {
        now += 0.016;
        tracker.Observe(Window(x, 80, 1280, 720), false, now);
        CHECK(!tracker.TakeSettled(now));
    }
    CHECK(!tracker.TakeSettled(now + kPlacementSaveDelaySeconds - 0.01));
    std::optional<WindowPlacement> settled = tracker.TakeSettled(now + kPlacementSaveDelaySeconds);
    CHECK(settled && settled->normal == (Rect{400, 80, 1680, 800}));
    CHECK(!tracker.TakeSettled(now + 10.0));

    // Maximized: the restored rectangle is kept, not replaced by the maximized one.
    now += 1.0;
    tracker.Observe(Window(0, 0, 1920, 1040, true), false, now);
    settled = tracker.Flush();
    CHECK(settled && settled->maximized && settled->normal == (Rect{400, 80, 1680, 800}));

    // Minimized from maximized: SDL reports neither maximized nor the real rectangle; nothing changes.
    now += 1.0;
    tracker.Observe(Window(-32000, -32000, 160, 28, false, true), false, now);
    CHECK(!tracker.Flush());
    CHECK(tracker.Current()->maximized && tracker.Current()->normal == (Rect{400, 80, 1680, 800}));
    // Restored to maximized again, then to normal.
    tracker.Observe(Window(0, 0, 1920, 1040, true), false, now);
    CHECK(!tracker.Flush());
    tracker.Observe(Window(400, 80, 1280, 720), false, now);
    settled = tracker.Flush();
    CHECK(settled && !settled->maximized && settled->normal == (Rect{400, 80, 1680, 800}));

    // F11 fullscreen: neither the rectangle nor the maximized flag follow the fullscreen window.
    tracker.Observe(Window(0, 0, 1920, 1080), true, now);
    settled = tracker.Flush();
    CHECK(settled && settled->fullscreen && !settled->maximized && settled->normal == (Rect{400, 80, 1680, 800}));
    // Minimized while fullscreen and closed so: still fullscreen over the same window.
    tracker.Observe(Window(0, 0, 0, 0, false, true), false, now);
    CHECK(!tracker.Flush() && tracker.Current()->fullscreen);
    // Back from fullscreen.
    tracker.Observe(Window(400, 80, 1280, 720), false, now);
    settled = tracker.Flush();
    CHECK(settled && !settled->fullscreen && settled->normal == (Rect{400, 80, 1680, 800}));

    // Fullscreen over a maximized window keeps both.
    tracker.Observe(Window(0, 0, 1920, 1040, true), false, now);
    tracker.Observe(Window(0, 0, 1920, 1080), true, now);
    settled = tracker.Flush();
    CHECK(settled && settled->fullscreen && settled->maximized && settled->normal == (Rect{400, 80, 1680, 800}));

    // Closed while minimized from a normal window: the last normal placement.
    PlacementTracker minimized(saved);
    minimized.Observe(Window(300, 200, 1000, 700), false, 0.0);
    minimized.Observe(Window(0, 0, 0, 0, false, true), false, 0.1);
    settled = minimized.Flush();
    CHECK(settled && settled->normal == (Rect{300, 200, 1300, 900}) && !settled->maximized);

    // The saved window lay on a disconnected display: the default place is saved once it settles, maximized or not.
    const OpenPlacement offscreen = ChooseOpenPlacement(Placed(-2400, -100, 1600, 900), std::vector<Rect>{{0, 0, 1920, 1040}});
    PlacementTracker healed(offscreen.restore);
    healed.Observe(Window(320, 180, 1280, 720), false, 0.0);
    settled = healed.TakeSettled(1.0);
    CHECK(settled && settled->normal == (Rect{320, 180, 1600, 900}));
    const OpenPlacement offscreen_max =
        ChooseOpenPlacement(Placed(-2400, -100, 1600, 900, true), std::vector<Rect>{{0, 0, 1920, 1040}});
    PlacementTracker healed_max(offscreen_max.restore);
    healed_max.Observe(Window(0, 0, 1920, 1040, true), false, 0.0);
    CHECK(!healed_max.TakeSettled(1.0));
    healed_max.Observe(Window(320, 180, 1280, 720), false, 2.0);
    settled = healed_max.TakeSettled(3.0);
    CHECK(settled && !settled->maximized && settled->normal == (Rect{320, 180, 1600, 900}));

    // First run: the default place is not written until the window changes.
    PlacementTracker first;
    first.Observe(Window(320, 180, 1280, 720), false, 0.0);
    CHECK(!first.TakeSettled(5.0) && !first.Flush());
    first.Observe(Window(330, 180, 1280, 720), false, 6.0);
    CHECK(first.TakeSettled(7.0));

    // A window too small to restore is never saved.
    PlacementTracker tiny(saved);
    tiny.Observe(Window(0, 0, 100, 100), false, 0.0);
    CHECK(!tiny.TakeSettled(5.0) && !tiny.Flush());
}

struct TempFolder {
    fs::path path;
    TempFolder() {
        path = fs::temp_directory_path() / ("aln_launcher_ui_" + std::to_string(std::rand()) + std::to_string(g_checks));
        fs::create_directories(path);
    }
    ~TempFolder() {
        std::error_code ec;
        fs::permissions(path / "alienation.ini", fs::perms::owner_all, fs::perm_options::add, ec);
        fs::remove_all(path, ec);
    }
};

void TestSettingsRoundTrip() {
    TempFolder temp;
    const fs::path file = temp.path / "alienation.ini";

    // Saved and read back by a new launcher.
    {
        LauncherSettings settings(file);
        CHECK(settings.SaveNow(PlacementValues(Placed(-1500, -120, 1400, 800, true, true))));
    }
    LauncherSettings reopened(file);
    CHECK(ReadPlacement(reopened) == Placed(-1500, -120, 1400, 800, true, true));

    // Settings from before the fullscreen key, and damaged values: an empty rectangle and no flags.
    std::ofstream(file, std::ios::binary | std::ios::trunc)
        << "launcher_x = 10\nlauncher_y = 20\nlauncher_width = 1200\nlauncher_height = 700\nlauncher_maximized = 1\n";
    LauncherSettings old(file);
    const WindowPlacement older = ReadPlacement(old);
    CHECK(older == Placed(10, 20, 1200, 700, true, false));
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "launcher_x = left\nlauncher_width = wide\nlauncher_height = -5\n";
    LauncherSettings damaged(file);
    CHECK(!ChooseOpenPlacement(ReadPlacement(damaged), kThreeDisplays).restore);

    // A save that fails leaves the file and the values read from it as they were.
    {
        LauncherSettings settings(file);
        CHECK(settings.SaveNow(PlacementValues(Placed(100, 100, 1280, 720))));
    }
    const std::string before = ReadAll(file);
    fs::permissions(file, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
    LauncherSettings locked(file);
    if (!locked.SaveNow(PlacementValues(Placed(900, 500, 1280, 720)))) {
        CHECK(ReadAll(file) == before);
        CHECK(ReadPlacement(locked) == Placed(100, 100, 1280, 720));
    } else {
        std::printf("  note: a read-only file could still be written here; the failed save case was not exercised\n");
    }
}

void TestPlacementLines() {
    CHECK(PlacementLine("restored", 2, 3, 1.5, {120, 80, 1400, 800}, false, false) ==
          "Launcher placement: stage=restored display=2/3 scale=1.50 x=120 y=80 width=1280 height=720 maximized=0 "
          "fullscreen=0");
    CHECK(PlacementLine("rejected", 0, 1, 0.0, {-2400, -100, -800, 800}, true, true) ==
          "Launcher placement: stage=rejected display=0/1 scale=0.00 x=-2400 y=-100 width=1600 height=900 maximized=1 "
          "fullscreen=1");
    CHECK(DisplayLine(2, 2, false, {-2560, -200, 0, 1240}, {-2560, -200, 0, 1200}, 2.25) ==
          "Launcher display: display=2/2 primary=0 scale=2.25 x=-2560 y=-200 width=2560 height=1440 usable_x=-2560 "
          "usable_y=-200 usable_width=2560 usable_height=1400");
    // Numbers and tokens only: never a name or a path.
    const std::string line = PlacementLine("close", 1, 1, 1.0, {0, 0, 1280, 720}, false, false);
    for (const char c : line.substr(std::strlen("Launcher placement: "))) {
        CHECK((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '=' || c == '.' || c == ' ' || c == '/' ||
              c == '-');
    }
}

// ---- Display scale ----

Display MakeDisplay(int width, int height, int taskbar, float scale) {
    Display display;
    display.bounds = {0, 0, width, height};
    display.usable = {0, 0, width, height - taskbar};
    display.scale = scale;
    return display;
}

void TestScaledSizes() {
    struct Case {
        int width, height, taskbar;
        float scale;
        int expect_width, expect_height, min_width, min_height;
    };
    // The launcher's 1280x720 and 900x560 minimum, at 100, 150 and 225 percent.
    for (const Case& c : {Case{1920, 1080, 40, 1.0f, 1280, 720, 900, 560}, Case{2560, 1440, 60, 1.5f, 1920, 1080, 1350, 840},
                          Case{3840, 2160, 90, 2.25f, 2880, 1620, 2025, 1260},
                          // Too large for the display: 90 percent of its usable area, the minimum never above it.
                          Case{1920, 1080, 40, 1.5f, 1728, 936, 1350, 840}, Case{2560, 1440, 60, 2.25f, 2304, 1242, 2025, 1242},
                          Case{1366, 768, 40, 1.0f, 1229, 655, 900, 560}}) {
        const Display display = MakeDisplay(c.width, c.height, c.taskbar, c.scale);
        int width = 0, height = 0;
        ScaledWindowSize(1280, 720, display, width, height);
        CHECK(width == c.expect_width && height == c.expect_height);
        CHECK(ScaledMinimum(900, display.scale, width) == c.min_width && ScaledMinimum(560, display.scale, height) == c.min_height);
        CHECK(width <= display.usable.w && height <= display.usable.h);
    }
    // The explanation window: 640x300, minimum 360x220.
    int width = 0, height = 0;
    ScaledWindowSize(640, 300, MakeDisplay(3840, 2160, 90, 2.25f), width, height);
    CHECK(width == 1440 && height == 675 && ScaledMinimum(360, 2.25f, width) == 810);
    // A display without a usable area keeps the scaled size.
    Display empty;
    empty.scale = 1.5f;
    ScaledWindowSize(1280, 720, empty, width, height);
    CHECK(width == 1920 && height == 1080);
}

// ---- Text field and Escape, on a real ImGui context ----

struct HeadlessImGui {
    HeadlessImGui() {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.DisplaySize = ImVec2(1280, 720);
        io.DeltaTime = 1.0f / 60.0f;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad | ImGuiBackendFlags_RendererHasTextures;
        io.Fonts->AddFontDefault();
    }
    ~HeadlessImGui() { ImGui::DestroyContext(); }

    template <typename Draw>
    void Frame(Draw&& draw) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(1280, 720));
        ImGui::Begin("page", nullptr, ImGuiWindowFlags_NoDecoration);
        draw();
        ImGui::End();
        ImGui::Render();
    }
};

void Press(ImGuiKey key, bool down) {
    ImGui::GetIO().AddKeyEvent(key, down);
}

enum class Field { kKept, kPlain };

struct FieldRun {
    char text[256] = {};
    bool active = false;
    int changes = 0;
};

// Focuses the field, types, then leaves it with `cancel`; a few frames more for anything ImGui applies late.
FieldRun TypeAndCancel(Field field, const char* start, const char* typed, ImGuiKey cancel) {
    HeadlessImGui imgui;
    FieldRun run;
    std::snprintf(run.text, sizeof(run.text), "%s", start);
    bool focus = true;
    const auto draw = [&] {
        if (std::exchange(focus, false)) {
            ImGui::SetKeyboardFocusHere();
        }
        const bool changed = field == Field::kKept
                                 ? InputTextKeptOnCancel("##description", run.text, sizeof(run.text), ImVec2(-FLT_MIN, 100))
                                 : ImGui::InputTextMultiline("##description", run.text, sizeof(run.text), ImVec2(-FLT_MIN, 100));
        run.changes += changed ? 1 : 0;
        run.active = ImGui::IsItemActive();
    };
    imgui.Frame(draw);
    imgui.Frame(draw);
    Press(ImGuiKey_End, true);
    imgui.Frame(draw);
    Press(ImGuiKey_End, false);
    ImGui::GetIO().AddInputCharactersUTF8(typed);
    imgui.Frame(draw);
    imgui.Frame(draw);
    Press(cancel, true);
    imgui.Frame(draw);
    Press(cancel, false);
    for (int i = 0; i < 4; ++i) {
        imgui.Frame(draw);
    }
    return run;
}

void TestDescriptionKeepsTypedText() {
    // The premise: a plain ImGui field throws away what was typed since it was focused.
    FieldRun plain = TypeAndCancel(Field::kPlain, "", "It froze in Pripyat", ImGuiKey_Escape);
    CHECK(std::string(plain.text).empty() && !plain.active);
    plain = TypeAndCancel(Field::kPlain, "Crash: ", "after the boss", ImGuiKey_GamepadFaceRight);
    CHECK(std::string(plain.text) == "Crash: " && !plain.active);

    // The description keeps it: Escape and the gamepad's cancel button only leave the field.
    FieldRun kept = TypeAndCancel(Field::kKept, "", "It froze in Pripyat", ImGuiKey_Escape);
    CHECK(std::string(kept.text) == "It froze in Pripyat" && !kept.active && kept.changes >= 1);
    kept = TypeAndCancel(Field::kKept, "Crash: ", "after the boss", ImGuiKey_GamepadFaceRight);
    CHECK(std::string(kept.text) == "Crash: after the boss" && !kept.active);
    // Nothing typed: Escape leaves it as it was.
    kept = TypeAndCancel(Field::kKept, "Already here", "", ImGuiKey_Escape);
    CHECK(std::string(kept.text) == "Already here" && !kept.active && kept.changes == 0);
    // UTF-8 text survives byte for byte.
    kept = TypeAndCancel(Field::kKept, "", "Não abre \xE2\x80\x94 tela preta", ImGuiKey_Escape);
    CHECK(std::string(kept.text) == "Não abre \xE2\x80\x94 tela preta");

    // Escape without the field focused changes nothing, and typing after a cancel goes on from the kept text.
    HeadlessImGui imgui;
    char text[64] = "kept";
    bool focus = false;
    const auto draw = [&] {
        if (std::exchange(focus, false)) {
            ImGui::SetKeyboardFocusHere();
        }
        InputTextKeptOnCancel("##description", text, sizeof(text), ImVec2(-FLT_MIN, 100));
    };
    imgui.Frame(draw);
    Press(ImGuiKey_Escape, true);
    imgui.Frame(draw);
    Press(ImGuiKey_Escape, false);
    imgui.Frame(draw);
    CHECK(std::string(text) == "kept");
    focus = true;
    imgui.Frame(draw);
    imgui.Frame(draw);
    Press(ImGuiKey_End, true);
    imgui.Frame(draw);
    Press(ImGuiKey_End, false);
    ImGui::GetIO().AddInputCharactersUTF8(" more");
    imgui.Frame(draw);
    imgui.Frame(draw);
    CHECK(std::string(text) == "kept more");
}

// A held Escape is one press: what reacts to Escape with IsKeyPressed(..., false) does it once, never on key repeat.
void TestHeldEscapeIsOnePress() {
    HeadlessImGui imgui;
    int presses = 0, repeats = 0;
    Press(ImGuiKey_Escape, true);
    for (int i = 0; i < 90; ++i) {
        imgui.Frame([&] {
            presses += ImGui::IsKeyPressed(ImGuiKey_Escape, false) ? 1 : 0;
            repeats += ImGui::IsKeyPressed(ImGuiKey_Escape, true) ? 1 : 0;
        });
    }
    Press(ImGuiKey_Escape, false);
    imgui.Frame([] {});
    CHECK(presses == 1 && repeats > 1);
}

// A confirmation pop-up closes on Escape, and the same press does not reach the quit decision.
void TestEscapeClosesOnlyThePopup() {
    HeadlessImGui imgui;
    bool open_popup = true, popup_open_after = true, quit_requested = false, quit = false;
    const auto draw = [&] {
        if (std::exchange(open_popup, false)) {
            ImGui::OpenPopup("##remove");
        }
        if (ImGui::BeginPopupModal("##remove", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
            if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        popup_open_after = ImGui::IsPopupOpen("##remove");
        // TRG asks to quit on an Escape no pop-up, capture or text field took (its HandleHotkeys runs after the pages).
        const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        if (escape && !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
            quit_requested = true;
            quit = quit || LauncherQuitAllowed(escape);
        }
    };
    imgui.Frame(draw);
    imgui.Frame(draw);
    CHECK(popup_open_after);
    Press(ImGuiKey_Escape, true);
    imgui.Frame(draw);
    Press(ImGuiKey_Escape, false);
    imgui.Frame(draw);
    CHECK(!popup_open_after);
    // The pop-up was already closed when TRG looked, so it did ask; the launcher's guard is what keeps it open.
    CHECK(quit_requested && !quit);
}

void TestQuitPolicy(const fs::path& source) {
    CHECK(!LauncherQuitAllowed(true) && LauncherQuitAllowed(false));

    const std::string app = ReadAll(source / "launcher" / "launcher.cpp");
    const std::string quit_case = Between(app, "case trg::Result::kQuit:", "case trg::Result::kNone:");
    CHECK(quit_case.find("!play_.starting() && LauncherQuitAllowed(ImGui::IsKeyPressed(ImGuiKey_Escape, false))") !=
          std::string::npos);
    CHECK(Count(app, "return Outcome::kQuit;") == 2);
    CHECK(app.find("c.hints = \"Enter  Play     Alt+F4  Quit     Ctrl+S  Save\";") != std::string::npos);
    // While the game starts, input is dropped and Quit ignored.
    CHECK(InOrder(app, {"if (play_.starting()) {", "io.ClearInputKeys();", "io.ClearInputMouse();"}));

    // Alt+F4, the window's close button and a system request end the loop on their own, Escape or not.
    const std::string host = ReadAll(source / "launcher" / "host.cpp");
    const std::string pump = Between(host, "bool LauncherHost::PumpEvents() {", "bool LauncherHost::Minimized()");
    CHECK(InOrder(pump, {"case SDL_EVENT_QUIT:", "quit_ = true;", "case SDL_EVENT_WINDOW_CLOSE_REQUESTED:", "quit_ = true;"}));
    CHECK(pump.find("SDLK_ESCAPE") == std::string::npos && host.find("ImGuiKey_Escape") == std::string::npos);
    const std::string loop = Between(app, "while (outcome == Outcome::kRunning) {", "aln_startup_phase(\"launcher loop ended\");");
    CHECK(InOrder(loop, {"if (!host_.WaitForFrame()) {", "outcome = Outcome::kQuit;"}));

    // TRG: Escape ends a key capture without binding anything, and asks to quit only with no capture, text field or pop-up.
    const std::string trg = ReadAll(source / "third_party" / "trg-launcher" / "src" / "launcher.cpp");
    const std::string capture = Between(trg, "std::optional<ImGuiKey> Ui::KeyCapture(", "std::optional<ImGuiKey> Ui::KeyBindRow(");
    CHECK(InOrder(capture, {"if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {", "capturing_.clear();", "} else {",
                            "result = ImGuiKey(k);"}));
    CHECK(capture.find("GetFrameCount() > capture_frame_") != std::string::npos);
    const std::string hotkeys = Between(trg, "void Launcher::HandleHotkeys() {", "bool ShouldShowLauncher(");
    CHECK(hotkeys.find("if (capturing_key() || io.WantTextInput || ImGui::IsPopupOpen(\"\", ImGuiPopupFlags_AnyPopupId)) return;") !=
          std::string::npos);

    // The launcher's own pop-ups and dialogs close or cancel on Escape and do nothing else.
    for (const char* file : {"my_reports.cpp", "problem_dialog.cpp", "trophy_page.cpp", "dlc_page.cpp"}) {
        const std::string text = ReadAll(source / "launcher" / file);
        CHECK(Count(text, "ImGuiKey_Escape") == 1);
        CHECK(text.find("Outcome::kQuit") == std::string::npos && text.find("Result::kQuit") == std::string::npos);
    }
    const std::string page = ReadAll(source / "launcher" / "incident_page.cpp");
    CHECK(page.find("InputTextKeptOnCancel(\"##description\", description_") != std::string::npos);
    CHECK(page.find("ImGui::InputTextMultiline(\"##description\"") == std::string::npos);
}

// ---- Startup order (the logic needs a window; the order is checked in the sources) ----

void TestStartupOrder(const fs::path& source) {
    const std::string host = ReadAll(source / "launcher" / "host.cpp");
    const std::string open = Between(host, "bool LauncherHost::Open(", "void LauncherHost::LogPlacement(");
    CHECK(InOrder(open, {"aln_startup_phase(\"launcher SDL video\");", "SDL_InitSubSystem(SDL_INIT_VIDEO)",
                         "aln_startup_phase(\"launcher listing displays\");", "ListDisplays()", "DisplayLine(",
                         "ChooseOpenPlacement(options.restore, usable)", "aln_startup_phase(\"launcher creating window\");",
                         "SDL_CreateWindowWithProperties(props)", "aln_startup_phase(\"launcher creating renderer\");",
                         "CreateLauncherRenderer(", "aln_startup_phase(\"launcher starting ImGui\");",
                         "ImGui::CreateContext()", "Launcher: window %dx%d", "PlacementLine(OpenPlacementStage("}));
    // Created hidden; only Show makes it visible, and never a window opened hidden.
    CHECK(open.find("SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);") != std::string::npos);
    CHECK(open.find("SDL_ShowWindow") == std::string::npos && open.find("SDL_RaiseWindow") == std::string::npos);
    CHECK(Count(host, "SDL_ShowWindow(") == 1);
    const std::string show = Between(host, "void LauncherHost::Show() {", "ImTextureID LauncherHost::CreateTexture(");
    CHECK(InOrder(show, {"if (!window_ || hidden_) {", "return;", "SDL_ShowWindow(window_);", "SDL_RaiseWindow(window_);"}));
    CHECK(host.find("SDL_Delay(500") == std::string::npos && host.find("SDL_Delay(1000") == std::string::npos);
    // F11 waits for the window system before the next frame records the placement.
    CHECK(InOrder(Between(host, "void LauncherHost::SetFullscreen(", "std::optional<WindowState> LauncherHost::State()"),
                  {"SDL_SetWindowFullscreen(window_, fullscreen);", "SDL_SyncWindow(window_);"}));
    // Restored maximized and fullscreen are asked for while hidden, so the window appears in that state.
    CHECK(InOrder(open, {"const bool maximized = restored_ && restored_->maximized;", "SDL_MaximizeWindow(window_);",
                         "SDL_SetWindowFullscreen(window_, true);"}));

    // The first frame is drawn and presented before the window is shown, then the loop runs.
    const std::string app = ReadAll(source / "launcher" / "launcher.cpp");
    const std::string run = Between(app, "bool Run(Outcome& outcome) {", "Outcome Frame() {");
    CHECK(InOrder(run, {"options.restore = ReadPlacement(settings_);", "aln_startup_phase(\"launcher opening\");",
                        "if (!host_.Open(options)) {", "aln_startup_phase(\"launcher loading pages\");",
                        "LoadSystemFonts(", "updater_->StartCheck();", "Log(\"pages ready in %llu ms\"",
                        "aln_startup_phase(\"launcher first frame\");", "host_.BeginFrame();", "outcome = Frame();",
                        "host_.EndFrame(LauncherTheme().bg);", "aln_startup_phase(\"launcher showing\");", "host_.Show();",
                        "Log(\"shown, first frame in %llu ms\"", "aln_startup_phase(\"launcher running\");",
                        "while (outcome == Outcome::kRunning) {", "aln_startup_phase(\"launcher loop ended\");",
                        "SavePlacement(placement_.Flush());", "host_.LogPlacement(\"close\", *placement_.Current());",
                        "host_.Close();"}));
    CHECK(Count(run, "host_.Show();") == 1);
    const std::string explain = Between(app, "AlnLauncherResult ExplainInWindow(", "AlnLauncherResult PlayOrExplain(");
    CHECK(InOrder(explain, {"if (!host.Open(options)) {", "host.BeginFrame();", "dialog.Draw(fonts, theme);",
                            "host.EndFrame(theme.bg);", "host.Show();", "while (dialog.open() && host.WaitForFrame()) {"}));
    // EndFrame presents: Show follows a finished SDL_RenderPresent.
    const std::string end_frame = Between(host, "void LauncherHost::EndFrame(", "bool LauncherHost::Fullscreen()");
    CHECK(end_frame.find("SDL_RenderPresent(renderer_);") != std::string::npos);

    // Every stage name is written once in the launcher, so the crash report's phase names one place.
    std::string all = host + app;
    for (const char* phase : {"launcher SDL video", "launcher listing displays", "launcher creating window",
                              "launcher creating renderer", "launcher starting ImGui", "launcher opening",
                              "launcher loading pages", "launcher first frame", "launcher showing", "launcher running",
                              "launcher loop ended", "launcher host closing", "launcher destroying renderer",
                              "launcher destroying window", "launcher SDL shutdown", "launcher host closed"}) {
        CHECK(Count(all, std::string("aln_startup_phase(\"") + phase + "\");") == 1);
    }
    // Placement lines: displays and the opening once per Open, the closing once; none from the frame loop.
    CHECK(Count(host, "PlacementLine(") == 3 && Count(app, "LogPlacement(") == 1);
    const std::string frame = Between(app, "Outcome Frame() {", "std::filesystem::path InstallDir() const {");
    CHECK(frame.find("LogPlacement") == std::string::npos && frame.find("Log(") == std::string::npos);
}

} // namespace

int main() {
    const fs::path source(ALN_SOURCE_DIR);
    TestOpenPlacement();
    TestTracker();
    TestSettingsRoundTrip();
    TestPlacementLines();
    TestScaledSizes();
    TestDescriptionKeepsTypedText();
    TestHeldEscapeIsOnePress();
    TestEscapeClosesOnlyThePopup();
    TestQuitPolicy(source);
    TestStartupOrder(source);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
