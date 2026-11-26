// The launcher window's placement, sizes per display scale, startup order, Escape handling and the Bug Report text field.
// ImGui runs without a window or renderer; no SDL window is created.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "aln_displays.h"
#include "launcher_quit.h"
#include "options.h"
#include "placement.h"
#include "settings.h"
#include "text_field.h"
#include "trg/launcher.h"
#include "trg/layout.h"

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
    // Moved to a display of another scale, the window gets the minimum it would open with there.
    const Display wide = MakeDisplay(1920, 1080, 40, 1.0f), dense = MakeDisplay(1920, 1080, 40, 2.25f);
    for (const Display* display : {&wide, &dense}) {
        int moved_width = 0, moved_height = 0;
        ScaledWindowSize(1280, 720, *display, moved_width, moved_height);
        const int min_width = ScaledMinimum(900, display->scale, moved_width);
        const int min_height = ScaledMinimum(560, display->scale, moved_height);
        CHECK(min_width <= display->usable.w && min_height <= display->usable.h);
        CHECK(display == &wide ? (min_width == 900 && min_height == 560) : (min_width == 1728 && min_height == 936));
    }
    const std::string host = ReadAll(fs::path(ALN_SOURCE_DIR) / "launcher" / "host.cpp");
    CHECK(InOrder(Between(host, "bool LauncherHost::PumpEvents() {", "bool LauncherHost::Minimized()"),
                  {"case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:", "UpdateMinimumSize();"}));
    CHECK(InOrder(Between(host, "void LauncherHost::UpdateMinimumSize() {", "bool LauncherHost::Minimized()"),
                  {"SDL_GetDisplayForWindow(window_)", "ScaledWindowSize(logical_size_.width, logical_size_.height,",
                   "ScaledMinimum(logical_size_.min_width, display.scale, width)",
                   "ScaledMinimum(logical_size_.min_height, display.scale, height)"}));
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
                         "ChooseOpenPlacement(options.restore, usable)", "RendererRequestLine(request_, order)",
                         "SelectLauncherRenderer(", "RunRendererAttempt(steps, name)", "Launcher: window %dx%d",
                         "PlacementLine(OpenPlacementStage("}));
    // Each renderer attempt: a hidden window, the renderer, its first frame, then Dear ImGui.
    const std::string steps = Between(host, "class LauncherHost::AttemptSteps final", "bool LauncherHost::Fail(");
    CHECK(InOrder(steps, {"aln_startup_phase(\"launcher creating window\");", "SDL_CreateWindowWithProperties(props)",
                          "aln_startup_phase(\"launcher creating renderer\");", "SDL_CreateRenderer(",
                          "SDL_RenderPresent(host_.renderer_)", "aln_startup_phase(\"launcher starting ImGui\");",
                          "ImGui::CreateContext()"}));
    // Created hidden; only Show makes it visible, and never a window opened hidden.
    CHECK(steps.find("SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);") != std::string::npos);
    CHECK(steps.find("SDL_ShowWindow") == std::string::npos && steps.find("SDL_RaiseWindow") == std::string::npos);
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
                        "while (outcome == Outcome::kRunning) {", "host_.EndFrame(LauncherTheme().bg);",
                        "GraphicsProbeDue(", "aln_startup_phase(\"launcher loop ended\");",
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
                              "launcher destroying window", "launcher SDL shutdown", "launcher host closed",
                              "launcher graphics card detection"}) {
        CHECK(Count(all, std::string("aln_startup_phase(\"") + phase + "\");") == 1);
    }
    // Placement lines: displays and the opening once per Open, the closing once; none from the frame loop.
    CHECK(Count(host, "PlacementLine(") == 3 && Count(app, "LogPlacement(") == 1);
    const std::string frame = Between(app, "Outcome Frame() {", "std::filesystem::path InstallDir() const {");
    CHECK(frame.find("LogPlacement") == std::string::npos && frame.find("Log(") == std::string::npos);
}

// ---- Sidebar scrolling, with TRG's real launcher frame (no window, no renderer) ----

struct LogicalWindow {
    float width, height;
};

constexpr float kDisplayScales[] = {1.0f, 1.5f, 2.25f};
// The default size and the minimum, where every page fits.
constexpr LogicalWindow kRoomyWindows[] = {{900, 560}, {1280, 720}};
// 1080p at 225% and 768p at 150% with a taskbar, where the minimum is capped by the display, then shorter.
constexpr LogicalWindow kShortWindows[] = {{853, 458}, {910, 490}, {900, 420}, {900, 300}};

int SidebarIndex(PageId page) {
    return int(std::find(std::begin(kPageOrder), std::end(kPageOrder), page) - std::begin(kPageOrder));
}

float SidebarBody(const LogicalWindow& window) {
    using namespace trg::layout;
    return std::max(100.0f, window.height - HeaderHeight(window.height, 1.0f) - kBodyGap - kFooterHeight);
}

void TestSidebarScrollRange() {
    using namespace trg::layout;
    const int pages = int(std::size(kPageOrder));
    CHECK(pages == 11 && kPageOrder[0] == PageId::kPlay && kPageOrder[pages - 1] == PageId::kAbout);

    for (const LogicalWindow& window : kRoomyWindows) {
        const float body = SidebarBody(window), row = SidebarRowFor(pages, body);
        CHECK(SidebarScrollMax(pages, row, body) == 0.0f);
        for (int page = 0; page < pages; ++page) {
            CHECK(SidebarScrollToShow(page, pages, row, body, 0.0f) == 0.0f);
        }
    }

    for (const LogicalWindow& window : kShortWindows) {
        const float body = SidebarBody(window), row = SidebarRowFor(pages, body);
        const float max = SidebarScrollMax(pages, row, body);
        CHECK(row == kSidebarRowMin);
        CHECK(SidebarHeight(pages, row) > body && max == SidebarHeight(pages, row) - body);
        CHECK(SidebarScrollToShow(0, pages, row, body, -50.0f) == 0.0f);
        CHECK(SidebarScrollToShow(pages - 1, pages, row, body, max + 50.0f) == max);

        // Moving down reveals each next row at the bottom edge, moving up at the top edge.
        float scroll = 0.0f;
        for (int page = 0; page < pages; ++page) {
            const float next = SidebarScrollToShow(page, pages, row, body, scroll);
            const float top = SidebarRowTop(page, row);
            CHECK(next >= scroll && top - next >= 0.0f && top + row - next <= body);
            scroll = next;
        }
        CHECK(scroll == max);
        CHECK(SidebarRowTop(pages - 1, row) + row + kSidebarPadding - scroll == body);
        for (int page = pages - 1; page >= 0; --page) {
            const float next = SidebarScrollToShow(page, pages, row, body, scroll);
            const float top = SidebarRowTop(page, row);
            CHECK(next <= scroll && top - next >= 0.0f && top + row - next <= body);
            scroll = next;
        }
        CHECK(scroll == 0.0f);

        // A row already in view leaves the scroll where it is.
        const float middle = max * 0.5f;
        for (int page = 0; page < pages; ++page) {
            const float top = SidebarRowTop(page, row) - kSidebarPadding;
            if (top >= middle && top + row + kSidebarPadding * 2.0f <= middle + body) {
                CHECK(SidebarScrollToShow(page, pages, row, body, middle) == middle);
            }
        }
    }

    // A scrollbar takes the right padding's place and never more.
    for (const float scale : kDisplayScales) {
        const float narrow = SidebarWidth(900.0f * scale, scale) / scale;
        CHECK(SidebarRowWidth(narrow, 0.0f) == narrow - kSidebarPadding * 2.0f);
        CHECK(SidebarRowWidth(narrow, 10.0f) == narrow - kSidebarPadding - 10.0f);
        CHECK(SidebarRowWidth(narrow, 3.0f) == narrow - kSidebarPadding * 2.0f);
    }

    const fs::path source(ALN_SOURCE_DIR);
    const std::string trg = ReadAll(source / "third_party" / "trg-launcher" / "src" / "launcher.cpp");
    const std::string sidebar = Between(trg, "void Launcher::DrawSidebar(", "void Launcher::DrawContent(");
    CHECK(!sidebar.empty() && sidebar.find("ImGuiWindowFlags_NoScrollbar") == std::string::npos);
    CHECK(sidebar.find("NoScrollWithMouse") == std::string::npos && sidebar.find("NavFlattened") == std::string::npos);
    const size_t content_size = sidebar.find("ImGui::SetNextWindowContentSize(ImVec2(0.0f, layout::SidebarHeight(pages, row) * s_));");
    CHECK(content_size != std::string::npos && content_size < sidebar.find("ImGui::BeginChild(\"##sidebar\""));
    CHECK(sidebar.find("SetScrollY") == std::string::npos && sidebar.find("SetNextWindowScroll") != std::string::npos);
    CHECK(sidebar.find("ImGuiButtonFlags_EnableNav") != std::string::npos);
    CHECK(Between(trg, "void Launcher::DrawContent(", "void Launcher::OutlinePanel(").find("sidebar_") == std::string::npos);
    const std::string patch = ReadAll(source / "gpu" / "patches" / "trg-launcher" / "0019-sidebar-scroll.patch");
    CHECK(patch.find("SidebarScrollToShow") != std::string::npos && patch.find('\r') == std::string::npos);
}

class MemorySettings final : public trg::SettingsStore {
public:
    std::string Get(std::string_view key, std::string_view def) const override {
        const auto found = values_.find(std::string(key));
        return found == values_.end() || found->second.empty() ? std::string(def) : found->second;
    }
    void Set(std::string_view key, std::string value) override { values_[std::string(key)] = std::move(value); }
    bool Save() override { return true; }

private:
    std::map<std::string, std::string> values_;
};

// Launcher::Frame() with the launcher's sidebar pages, no window and no renderer. Positions are physical pixels.
class HeadlessLauncher {
public:
    HeadlessLauncher(const LogicalWindow& window, float scale, int start_page = 0) : scale_(scale) {
        context_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.Fonts->AddFontDefault();
        ImGui::GetStyle().FontScaleDpi = scale;
        Resize(window);

        trg::LauncherConfig config;
        config.settings = &settings_;
        config.start_page = start_page;
        config.fonts.size = trg::layout::kTextBody;
        accent_ = trg::Col(config.theme.accent);
        for (const PageId id : kPageOrder) {
            trg::Page page;
            page.name = PageName(id);
            if (id == PageId::kOnline) {
                page.badge = [] { return 3; };
            }
            page.draw = [](trg::Ui&) {
                for (int line = 0; line < 120; ++line) {
                    ImGui::TextUnformatted("A page taller than the window");
                }
            };
            config.pages.push_back(std::move(page));
        }
        launcher_ = std::make_unique<trg::Launcher>(std::move(config));
    }
    ~HeadlessLauncher() {
        launcher_.reset();
        ImGui::DestroyContext(context_);
    }
    HeadlessLauncher(const HeadlessLauncher&) = delete;
    HeadlessLauncher& operator=(const HeadlessLauncher&) = delete;

    void Resize(const LogicalWindow& window) {
        ImGui::GetIO().DisplaySize = ImVec2(window.width * scale_, window.height * scale_);
    }

    void Frames(int count = 1) {
        for (int i = 0; i < count; ++i) {
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            launcher_->Frame();
            ImGui::Render();
        }
    }

    void Key(ImGuiKey key, int times = 1) {
        for (int i = 0; i < times; ++i) {
            ImGui::GetIO().AddKeyEvent(key, true);
            Frames();
            ImGui::GetIO().AddKeyEvent(key, false);
            Frames(2);
        }
    }

    void KeyWith(ImGuiKey modifier, ImGuiKey key) {
        Frames();
        ImGui::GetIO().AddKeyEvent(modifier, true);
        Key(key);
        ImGui::GetIO().AddKeyEvent(modifier, false);
        Frames(2);
    }

    void MoveMouse(ImVec2 at) {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        Frames(2);
    }

    void Click(ImVec2 at) {
        MoveMouse(at);
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        Frames(2);
    }

    void Wheel(ImVec2 at, float steps) {
        MoveMouse(at);
        ImGui::GetIO().AddMouseWheelEvent(0.0f, steps);
        Frames(2);
    }

    ImGuiWindow* Find(std::string_view name) const {
        for (ImGuiWindow* window : GImGui->Windows) {
            if (window->Active && std::string_view(window->Name).find(name) != std::string_view::npos) {
                return window;
            }
        }
        return nullptr;
    }
    ImGuiWindow* Sidebar() const { return Find("/##sidebar_"); }
    ImGuiWindow* PageBody() const { return Find("/##page_body_"); }

    float Scroll() const { return Sidebar()->Scroll.y; }
    float ScrollMax() const { return Sidebar()->ScrollMax.y; }
    float Row() const { return trg::layout::SidebarRowFor(int(std::size(kPageOrder)), Sidebar()->Size.y / scale_); }
    float RowTop(int page) const { return Sidebar()->Pos.y + trg::layout::SidebarRowTop(page, Row()) * scale_ - Scroll(); }
    ImVec2 RowCenter(int page) const {
        return ImVec2(Sidebar()->Pos.x + Sidebar()->Size.x * 0.4f, RowTop(page) + Row() * scale_ * 0.5f);
    }
    bool RowVisible(int page) const {
        const float top = RowTop(page), bottom = top + Row() * scale_, tolerance = 0.5f;
        return top >= Sidebar()->Pos.y - tolerance && bottom <= Sidebar()->Pos.y + Sidebar()->Size.y + tolerance;
    }
    ImVec2 SidebarPoint() const { return ImVec2(Sidebar()->Pos.x + 20.0f, Sidebar()->Pos.y + Sidebar()->Size.y * 0.5f); }

    // Every draw command of the sidebar stays inside the sidebar.
    bool Clipped() const {
        const ImGuiWindow* sidebar = Sidebar();
        const ImVec2 min = sidebar->Pos, max(sidebar->Pos.x + sidebar->Size.x, sidebar->Pos.y + sidebar->Size.y);
        for (const ImDrawCmd& cmd : sidebar->DrawList->CmdBuffer) {
            if (cmd.ElemCount == 0) {
                continue;
            }
            if (cmd.ClipRect.x < min.x - 0.5f || cmd.ClipRect.y < min.y - 0.5f || cmd.ClipRect.z > max.x + 0.5f ||
                cmd.ClipRect.w > max.y + 0.5f) {
                return false;
            }
        }
        return true;
    }

    // The middle of the accent-coloured shapes in view: the badge while the selected row is scrolled away.
    std::optional<float> AccentCenter() const {
        const ImGuiWindow* sidebar = Sidebar();
        float top = FLT_MAX, bottom = -FLT_MAX;
        for (const ImDrawVert& vertex : sidebar->DrawList->VtxBuffer) {
            if (vertex.col != accent_ || vertex.pos.y < sidebar->Pos.y || vertex.pos.y > sidebar->Pos.y + sidebar->Size.y) {
                continue;
            }
            top = std::min(top, vertex.pos.y);
            bottom = std::max(bottom, vertex.pos.y);
        }
        if (top > bottom) {
            return std::nullopt;
        }
        return (top + bottom) * 0.5f;
    }

    int page() const { return launcher_->page(); }
    bool SidebarBoxFocused() const { return GImGui->NavId == Sidebar()->ChildId && GImGui->NavCursorVisible; }

private:
    float scale_;
    ImGuiContext* context_ = nullptr;
    MemorySettings settings_;
    std::unique_ptr<trg::Launcher> launcher_;
    ImU32 accent_ = 0;
};

void TestSidebarScrollFrames() {
    const int pages = int(std::size(kPageOrder));
    const int first = 0, about = SidebarIndex(PageId::kAbout), bug_report = SidebarIndex(PageId::kBugReport);
    const int online = SidebarIndex(PageId::kOnline);
    constexpr float kHalfPixel = 0.5f;
    const float padding = trg::layout::kSidebarPadding;

    for (const float scale : kDisplayScales) {
        // Every page fits: no scroll range, no scrollbar, the wheel does nothing.
        for (const LogicalWindow& window : kRoomyWindows) {
            HeadlessLauncher launcher(window, scale, about);
            launcher.Frames(3);
            CHECK(launcher.Sidebar() != nullptr);
            if (!launcher.Sidebar()) {
                return;
            }
            CHECK(launcher.ScrollMax() <= kHalfPixel && !launcher.Sidebar()->ScrollbarY && launcher.Scroll() == 0.0f);
            for (int page = 0; page < pages; ++page) {
                CHECK(launcher.RowVisible(page));
            }
            launcher.Wheel(launcher.SidebarPoint(), -3.0f);
            CHECK(launcher.Scroll() == 0.0f);
        }

        for (const LogicalWindow& window : kShortWindows) {
            HeadlessLauncher launcher(window, scale);
            launcher.Frames(3);
            CHECK(launcher.page() == first && launcher.Scroll() == 0.0f);
            const float body = launcher.Sidebar()->Size.y / scale;
            const float max = trg::layout::SidebarScrollMax(pages, launcher.Row(), body) * scale;
            CHECK(std::abs(launcher.ScrollMax() - max) <= kHalfPixel && max > 0.0f && launcher.Sidebar()->ScrollbarY);
            CHECK(!launcher.RowVisible(about) && launcher.Clipped());

            // Mouse wheel over the sidebar: to the bottom clamp and back, the page body untouched.
            const float body_scroll = launcher.PageBody()->Scroll.y;
            launcher.Wheel(launcher.SidebarPoint(), -1.0f);
            CHECK(launcher.Scroll() > 0.0f && launcher.Scroll() <= launcher.ScrollMax());
            launcher.Wheel(launcher.SidebarPoint(), -100.0f);
            CHECK(launcher.Scroll() == launcher.ScrollMax() && launcher.RowVisible(about) && launcher.RowVisible(bug_report));
            CHECK(launcher.PageBody()->Scroll.y == body_scroll && launcher.Clipped());
            if (launcher.RowVisible(online)) {
                const std::optional<float> badge = launcher.AccentCenter();
                CHECK(badge && std::abs(*badge - launcher.RowCenter(online).y) <= 1.0f);
            }

            // Clicks hit the rows where they are drawn now, and choosing a page keeps the scroll.
            launcher.Click(launcher.RowCenter(bug_report));
            CHECK(launcher.page() == bug_report);
            const float kept = launcher.Scroll();
            launcher.Click(launcher.RowCenter(about));
            CHECK(launcher.page() == about && launcher.Scroll() == kept);
            launcher.Frames(10);
            CHECK(launcher.Scroll() == kept);

            launcher.Wheel(launcher.SidebarPoint(), 100.0f);
            CHECK(launcher.Scroll() == 0.0f && launcher.RowVisible(first));

            // Wheel over the page scrolls the page, not the sidebar.
            const ImGuiWindow* page_body = launcher.PageBody();
            launcher.Wheel(ImVec2(page_body->Pos.x + page_body->Size.x * 0.5f, page_body->Pos.y + page_body->Size.y * 0.5f), -2.0f);
            CHECK(launcher.PageBody()->Scroll.y > 0.0f && launcher.Scroll() == 0.0f);

            // Keyboard: focus follows the arrows and the sidebar keeps it in view.
            launcher.Click(launcher.RowCenter(first));
            CHECK(launcher.page() == first);
            for (int page = 1; page < pages; ++page) {
                launcher.Key(ImGuiKey_DownArrow);
                CHECK(launcher.RowVisible(page));
            }
            CHECK(launcher.Scroll() >= launcher.ScrollMax() - padding * scale && launcher.Scroll() <= launcher.ScrollMax());
            launcher.Key(ImGuiKey_Space);
            CHECK(launcher.page() == about);
            for (int page = pages - 2; page >= 0; --page) {
                launcher.Key(ImGuiKey_UpArrow);
                CHECK(launcher.RowVisible(page));
            }
            CHECK(launcher.Scroll() <= padding * scale);
            launcher.Key(ImGuiKey_Space);
            CHECK(launcher.page() == first);

            // Tab walks the rows down, Shift+Tab back up.
            launcher.Key(ImGuiKey_Tab, pages - 1);
            CHECK(launcher.RowVisible(about));
            launcher.Key(ImGuiKey_Space);
            CHECK(launcher.page() == about);
            launcher.KeyWith(ImGuiMod_Shift, ImGuiKey_Tab);
            CHECK(launcher.RowVisible(bug_report));
            launcher.Key(ImGuiKey_Space);
            CHECK(launcher.page() == bug_report && launcher.Clipped());
        }

        // Controller only: the D-pad reaches the sidebar, A enters it, then every row is reachable.
        HeadlessLauncher pad(kShortWindows[0], scale);
        pad.Frames(3);
        pad.Key(ImGuiKey_GamepadDpadDown);
        pad.Key(ImGuiKey_GamepadDpadUp);
        CHECK(pad.SidebarBoxFocused());
        pad.Key(ImGuiKey_GamepadFaceDown);
        for (int page = 1; page < pages; ++page) {
            pad.Key(ImGuiKey_GamepadDpadDown);
            CHECK(pad.RowVisible(page));
        }
        CHECK(pad.Scroll() >= pad.ScrollMax() - padding * scale);
        pad.Key(ImGuiKey_GamepadFaceDown);
        CHECK(pad.page() == about);
        pad.Key(ImGuiKey_GamepadDpadUp, pages - 2);
        CHECK(pad.RowVisible(1));
        pad.Key(ImGuiKey_GamepadDpadUp);
        CHECK(pad.RowVisible(first) && pad.Scroll() <= padding * scale);
        pad.Key(ImGuiKey_GamepadFaceDown);
        CHECK(pad.page() == first && pad.Clipped());

        // Opening on the last page shows it; maximize and restore keep the scroll valid and the page in view.
        HeadlessLauncher opened(kShortWindows[0], scale, about);
        opened.Frames(3);
        CHECK(opened.page() == about && opened.RowVisible(about) && std::abs(opened.Scroll() - opened.ScrollMax()) <= kHalfPixel);
        opened.Resize({1920, 1080});
        opened.Frames(3);
        CHECK(opened.ScrollMax() <= kHalfPixel && opened.Scroll() == 0.0f && !opened.Sidebar()->ScrollbarY);
        opened.Resize(kShortWindows[0]);
        opened.Frames(3);
        CHECK(opened.RowVisible(about) && opened.Scroll() <= opened.ScrollMax() + kHalfPixel);
        // Continuous resizing keeps the current page in view at every height.
        for (float height = 560.0f; height >= 300.0f; height -= 7.0f) {
            opened.Resize({900.0f, height});
            opened.Frames();
            CHECK(opened.RowVisible(about) && opened.Scroll() <= opened.ScrollMax() + kHalfPixel);
        }
    }
}

// The labels fit beside the scrollbar in the system font the launcher really uses, at every scale.
void TestSidebarLabelsFit() {
    using namespace trg::layout;
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = ImVec2(1280, 720);
    const trg::Fonts fonts = trg::LoadSystemFonts(kTextBody);
    if (!fonts.semibold && !fonts.bold) {
        std::printf("  note: no system font, sidebar label widths not measured\n");
        ImGui::DestroyContext();
        return;
    }
    ImGui::NewFrame();
    ImGui::PushFont(fonts.semibold ? fonts.semibold : fonts.bold, kTextSidebar);
    float widest = 0.0f;
    for (const PageId id : kPageOrder) {
        widest = std::max(widest, ImGui::CalcTextSize(PageName(id)).x);
    }
    ImGui::PopFont();
    ImGui::EndFrame();
    ImGui::DestroyContext();
    CHECK(widest > 20.0f);
    for (const float scale : kDisplayScales) {
        const float narrow = SidebarWidth(900.0f * scale, scale) / scale;
        CHECK(SidebarLabelX() + widest + kSidebarPadding <= SidebarRowWidth(narrow, 10.0f));
    }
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
    TestSidebarScrollRange();
    TestSidebarScrollFrames();
    TestSidebarLabelsFit();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
