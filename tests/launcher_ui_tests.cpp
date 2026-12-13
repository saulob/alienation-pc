// The launcher window's placement, sizes per display scale, startup order, Escape handling, the Bug Report text field and
// the Bug Report page with My reports. ImGui runs without a window or renderer; no SDL window is created.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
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
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "aln_displays.h"
#include "aln_launcher.h"
#include "cheats_page.h"
#include "country_flags.h"
#include "graphics_cards.h"
#include "settings.h"
#include "incident_page.h"
#include "launcher_quit.h"
#include "net/countries.h"
#include "net/hosting.h"
#include "online_settings.h"
#include "options.h"
#include "placement.h"
#include "rankings_page.h"
#include "play_gate.h"
#include "settings.h"
#include "text_field.h"
#include "trg/launcher.h"
#include "trg/layout.h"

#include "test_temp_dir.h"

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

struct TempFolder : TestTempDir {
    TempFolder() : TestTempDir("aln-launcher-ui") {}
};

// INV-C9F274: the Hosting Preferences keys: Use Game Setting by default and for a file without them, saved and read back,
// a value that is not a choice is the game's own setting, and Reset puts them back.
void TestHostingPreferences() {
    TempFolder temp;
    const fs::path file = temp.path / "alienation.ini";

    LauncherSettings fresh(file);
    net::OnlineConfig config = OnlineConfigOf(fresh);
    CHECK(config.hosting_visibility == "game" && config.hosting_invasion == "game");

    std::ofstream(file, std::ios::binary | std::ios::trunc) << "online_enabled = 1\nonline_name = Saulo\n";
    LauncherSettings old(file);
    config = OnlineConfigOf(old);
    CHECK(config.enabled && config.hosting_visibility == "game" && config.hosting_invasion == "game");

    {
        LauncherSettings settings(file);
        CHECK(settings.SaveNow({{kHostingVisibilityKey, "friends"}, {kHostingInvasionKey, "off"}}));
    }
    LauncherSettings saved(file);
    config = OnlineConfigOf(saved);
    CHECK(config.hosting_visibility == "friends" && config.hosting_invasion == "off");
    for (const char* choice : {"game", "public", "friends", "invite"}) CHECK(IsValidOnlineSetting(kHostingVisibilityKey, choice));
    for (const char* choice : {"game", "on", "off"}) CHECK(IsValidOnlineSetting(kHostingInvasionKey, choice));
    CHECK(!IsValidOnlineSetting(kHostingVisibilityKey, "everyone") && !IsValidOnlineSetting(kHostingInvasionKey, "friends"));
    CHECK(!IsValidOnlineSetting(kHostingVisibilityKey, "") && !IsValidOnlineSetting(kHostingInvasionKey, "On"));

    std::ofstream(file, std::ios::binary | std::ios::trunc) << "hosting_visibility = everyone\nhosting_invasion = maybe\n";
    LauncherSettings damaged(file);
    config = OnlineConfigOf(damaged);
    CHECK(config.hosting_visibility == "game" && config.hosting_invasion == "game");

    LauncherSettings again(file);
    again.Set(kHostingVisibilityKey, "invite");
    again.Set(kHostingInvasionKey, "on");
    again.ResetToDefaults();
    config = OnlineConfigOf(again);
    CHECK(config.hosting_visibility == "game" && config.hosting_invasion == "game");
}

// The choices the preferences turn into: the game's fields for each visibility, Hardcore and Invite Only rules, and a game
// mode that is not known.
void TestHostingStart() {
    using namespace net;
    constexpr HostMode normal = HostMode::kNormal, hardcore = HostMode::kHardcore, unknown = HostMode::kUnknown;
    for (HostMode mode : {normal, hardcore, unknown}) {
        const HostingStart start = HostingStartOf(HostVisibility::kGame, HostInvasion::kGame, mode);
        CHECK(!start.visibility_set && !start.invasion_set);
    }
    HostingStart start = HostingStartOf(HostVisibility::kPublic, HostInvasion::kOff, normal);
    CHECK(start.visibility_set && !start.friends_only && !start.is_private && start.invasion_set && !start.invasion_allowed);
    start = HostingStartOf(HostVisibility::kFriendsOnly, HostInvasion::kOn, normal);
    CHECK(start.friends_only && !start.is_private && start.invasion_set && start.invasion_allowed);
    start = HostingStartOf(HostVisibility::kInviteOnly, HostInvasion::kOn, normal);
    CHECK(start.is_private && !start.friends_only && start.invasion_set && !start.invasion_allowed);
    start = HostingStartOf(HostVisibility::kInviteOnly, HostInvasion::kGame, normal);
    CHECK(start.is_private && start.invasion_set && !start.invasion_allowed);
    start = HostingStartOf(HostVisibility::kInviteOnly, HostInvasion::kGame, hardcore);
    CHECK(start.is_private && !start.invasion_set);
    // Hardcore invasion cannot be turned off: an explicit choice starts it allowed, Use Game Setting leaves the game's.
    start = HostingStartOf(HostVisibility::kGame, HostInvasion::kOff, hardcore);
    CHECK(start.invasion_set && start.invasion_allowed);
    start = HostingStartOf(HostVisibility::kFriendsOnly, HostInvasion::kOn, hardcore);
    CHECK(start.friends_only && start.invasion_set && start.invasion_allowed);
    // A mode the screen does not name never starts invasion off.
    start = HostingStartOf(HostVisibility::kGame, HostInvasion::kOff, unknown);
    CHECK(!start.invasion_set);
    start = HostingStartOf(HostVisibility::kPublic, HostInvasion::kOn, unknown);
    CHECK(start.invasion_set && start.invasion_allowed);
    CHECK(NormalizeHostVisibility("public") == "public" && NormalizeHostVisibility("PUBLIC") == "game" &&
          NormalizeHostInvasion("on") == "on" && NormalizeHostInvasion("") == "game");
}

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
    struct RestorePermissions {
        const fs::path& path;
        fs::perms previous;
        ~RestorePermissions() {
            std::error_code error;
            fs::permissions(path, previous, error);
            CHECK(!error);
        }
    } restore{file, fs::status(file).permissions()};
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
                        "aln::launcher::StartupSteps steps(SDL_GetTicks());", "steps.Done(\"displays\"",
                        "LoadSystemFonts(", "steps.Done(\"fonts\"", "steps.Done(\"dlc\"", "steps.Done(\"layout\"",
                        "updater_->StartCheck();", "steps.Done(\"updater\"", "Log(\"%s\", steps.Line().c_str());",
                        "aln_startup_phase(\"launcher first frame\");", "host_.BeginFrame();", "outcome = Frame();",
                        "host_.EndFrame(LauncherTheme().bg);", "aln_startup_phase(\"launcher showing\");", "host_.Show();",
                        "Log(\"shown, first frame in %llu ms\"", "aln_startup_phase(\"launcher running\");",
                        "aln::launcher::InteractionTrace trace(SDL_GetTicks(), host_.Focused());",
                        "host_.TraceInput(&trace);", "while (outcome == Outcome::kRunning) {", "host_.WaitForFrame()",
                        "outcome = Frame();", "trace.Release(", "host_.EndFrame(LauncherTheme().bg);",
                        "trace.PageShown(presented, SidebarPageName(shown_page))", "GraphicsProbeDue(",
                        "graphics_detection_.Take()", "trace.Frame(ended,", "host_.TraceInput(nullptr);",
                        "trace.Close(SDL_GetTicks())", "graphics_detection_.Wait();",
                        "aln_startup_phase(\"launcher loop ended\");",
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
    CHECK(pages == 12 && kPageOrder[0] == PageId::kPlay && kPageOrder[pages - 1] == PageId::kAbout);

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

// The first click after the window appears selects its page at once, at every scale and maximized; hover alone selects
// nothing; clicks queued behind a stall are applied in order; a focus loss does not eat the next click; and graphics
// card detection running in the background never holds a page change back.
void TestFirstInteraction() {
    const int dlc = SidebarIndex(PageId::kDlc), cheats = SidebarIndex(PageId::kCheats);
    const int controls = SidebarIndex(PageId::kControls), display = SidebarIndex(PageId::kDisplay);
    constexpr LogicalWindow kMaximized{1536, 824};  // a 1920x1080 display at 125% less its taskbar
    for (const float scale : {1.0f, 1.25f, 1.5f, 2.25f}) {
        for (const LogicalWindow& window : {kRoomyWindows[1], kMaximized}) {
            HeadlessLauncher launcher(window, scale);
            launcher.Frames(1);
            ImGuiIO& io = ImGui::GetIO();
            const ImVec2 target = launcher.RowCenter(controls);
            io.AddMousePosEvent(target.x, target.y);
            io.AddMouseButtonEvent(0, true);
            launcher.Frames(1);
            io.AddMouseButtonEvent(0, false);
            launcher.Frames(2);
            CHECK(launcher.page() == controls);
            launcher.MoveMouse(launcher.RowCenter(dlc));
            launcher.Frames(3);
            CHECK(launcher.page() == controls);
            launcher.Click(launcher.RowCenter(dlc));
            CHECK(launcher.page() == dlc);
        }
    }

    {
        HeadlessLauncher launcher(kRoomyWindows[1], 1.25f);
        launcher.Frames(1);
        ImGuiIO& io = ImGui::GetIO();
        const ImVec2 first = launcher.RowCenter(cheats), passing = launcher.RowCenter(display);
        const ImVec2 last = launcher.RowCenter(controls);
        io.AddMousePosEvent(first.x, first.y);
        io.AddMouseButtonEvent(0, true);
        io.AddMouseButtonEvent(0, false);
        io.AddMousePosEvent(passing.x, passing.y);
        io.AddMousePosEvent(last.x, last.y);
        io.AddMouseButtonEvent(0, true);
        io.AddMouseButtonEvent(0, false);
        std::vector<int> pages;
        for (int frame = 0; frame < 8; ++frame) {
            launcher.Frames(1);
            if (pages.empty() || pages.back() != launcher.page()) pages.push_back(launcher.page());
        }
        CHECK((pages == std::vector<int>{0, cheats, controls}));
    }

    {
        HeadlessLauncher launcher(kMaximized, 1.25f);
        launcher.Frames(1);
        ImGuiIO& io = ImGui::GetIO();
        io.AddFocusEvent(false);
        launcher.Frames(2);
        const ImVec2 target = launcher.RowCenter(controls);
        io.AddFocusEvent(true);
        io.AddMousePosEvent(target.x, target.y);
        io.AddMouseButtonEvent(0, true);
        launcher.Frames(1);
        io.AddMouseButtonEvent(0, false);
        launcher.Frames(2);
        CHECK(launcher.page() == controls);
        // Focus lost in the middle of a click: the next click works on its own.
        launcher.MoveMouse(launcher.RowCenter(display));
        io.AddMouseButtonEvent(0, true);
        launcher.Frames(1);
        io.AddFocusEvent(false);
        launcher.Frames(1);
        io.AddFocusEvent(true);
        io.AddMouseButtonEvent(0, false);
        launcher.Frames(2);
        launcher.Click(launcher.RowCenter(dlc));
        CHECK(launcher.page() == dlc);
    }

    {
        HeadlessLauncher launcher(kRoomyWindows[1], 1.5f);
        launcher.Frames(1);
        GraphicsDetection detection;
        std::atomic<bool> clicked{false}, saw_click{false};
        CHECK(detection.Start([&] {
            const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!clicked.load() && std::chrono::steady_clock::now() < give_up) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            saw_click = clicked.load();
            return GraphicsCards{};
        }));
        launcher.Click(launcher.RowCenter(controls));
        CHECK(launcher.page() == controls && detection.Busy());
        clicked = true;
        std::optional<GraphicsCards> cards;
        for (int frame = 0; frame < 5000 && !(cards = detection.Take()); ++frame) {
            launcher.Frames(1);
        }
        CHECK(cards.has_value() && saw_click.load());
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


// ---- Lote 11: the Bug Report page and My reports on a real ImGui frame ----

// Every item ImGui submits this frame, through its test-engine hooks: where it is, its label, whether it is disabled.
struct SeenItem {
    ImGuiID id = 0;
    ImRect rect;
    std::string label;
    bool disabled = false;
};
std::vector<SeenItem> g_items;

std::string_view VisibleLabel(std::string_view label) { return label.substr(0, label.find("##")); }

void SetLobby(const std::string& url) {
#ifdef _WIN32
    _putenv_s("ALN_LOBBY", url.c_str());
#else
    setenv("ALN_LOBBY", url.c_str(), 1);
#endif
}

// A loopback port that takes connections and never answers, so a request stays on its way until this closes.
class SilentLobby {
public:
    SilentLobby() {
#ifdef _WIN32
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        socket_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof(at);
        bind(socket_, reinterpret_cast<sockaddr*>(&at), sizeof(at));
        listen(socket_, 8);
        getsockname(socket_, reinterpret_cast<sockaddr*>(&at), &size);
        url_ = "ws://127.0.0.1:" + std::to_string(ntohs(at.sin_port)) + "/";
    }
    ~SilentLobby() { Close(); }
    SilentLobby(const SilentLobby&) = delete;
    SilentLobby& operator=(const SilentLobby&) = delete;
    const std::string& url() const { return url_; }
    void Close() {
        if (closed_) return;
        closed_ = true;
#ifdef _WIN32
        closesocket(socket_);
        WSACleanup();
#else
        close(socket_);
#endif
    }

private:
#ifdef _WIN32
    SOCKET socket_ = INVALID_SOCKET;
#else
    int socket_ = -1;
#endif
    std::string url_;
    bool closed_ = false;
};

// A page drawn as the launcher draws it, in a window tall enough that nothing is clipped. The lobby is never reached:
// ALN_LOBBY points at a closed loopback port (see main) or at a SilentLobby.
class BugReportFrames {
public:
    explicit BugReportFrames(IncidentPage::Places places) {
        context_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.Fonts->AddFontDefault();
        io.DisplaySize = ImVec2(1400, 6000);
        GImGui->TestEngineHookItems = true;
        page_ = std::make_unique<IncidentPage>(std::move(places));
        trg::LauncherConfig config;
        config.settings = &settings_;
        config.fonts.size = trg::layout::kTextBody;
        trg::Page page;
        page.name = "Bug Report";
        page.draw = [this](trg::Ui& ui) { page_->Draw(ui, {"0.2.0", "CUSA00062 1.06", "1.06", "CUSA00062", "Windows 11"}); };
        config.pages.push_back(std::move(page));
        launcher_ = std::make_unique<trg::Launcher>(std::move(config));
    }
    ~BugReportFrames() {
        launcher_.reset();
        page_.reset();
        ImGui::DestroyContext(context_);
    }
    BugReportFrames(const BugReportFrames&) = delete;
    BugReportFrames& operator=(const BugReportFrames&) = delete;

    void Frames(int count = 1) {
        for (int i = 0; i < count; ++i) {
            g_items.clear();
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            launcher_->Frame();
            ImGui::Render();
        }
    }

    // Frames until `done` holds, a few milliseconds apart, for work the page runs off the UI thread.
    template <typename Done>
    bool FramesUntil(Done&& done, int seconds = 15) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (std::chrono::steady_clock::now() < until) {
            Frames();
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }

    std::vector<SeenItem> Items(std::string_view label) const {
        std::vector<SeenItem> found;
        for (const SeenItem& item : g_items) {
            if (VisibleLabel(item.label) == label) found.push_back(item);
        }
        return found;
    }
    bool Shows(std::string_view label) const { return !Items(label).empty(); }

    bool Click(std::string_view label, size_t which = 0) {
        const std::vector<SeenItem> found = Items(label);
        if (which >= found.size() || found[which].disabled) return false;
        const ImVec2 at = found[which].rect.GetCenter();
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        Frames(2);
        return true;
    }

    IncidentPage& page() { return *page_; }
    void ClosePage() { page_.reset(); }

private:
    ImGuiContext* context_ = nullptr;
    MemorySettings settings_;
    std::unique_ptr<IncidentPage> page_;
    std::unique_ptr<trg::Launcher> launcher_;
};

const std::string kGameplayLog = "[run] 2026-11-05T03:51:00\nLauncher: closed, starting the game\nALN: game build CUSA00062 1.06\n"
                                 "Runtime: guest thread 'guest' created (stack=1048576, prio=700)\nGame: it froze\n";
const std::string kReceipt(64, 'a');
constexpr char kClosedLobby[] = "ws://127.0.0.1:1/";

std::string HistoryEntry(const std::string& ticket, int64_t submitted, const std::string& status, int64_t updated,
                         const std::string& message, bool unseen, const std::string& extra = {}) {
    return "{\"ticket\":\"" + ticket + "\",\"receipt\":\"" + kReceipt + "\",\"submitted_at\":" + std::to_string(submitted) +
           ",\"description\":\"It froze\",\"log_file\":\"alienation_001.log\",\"status\":\"" + status +
           "\",\"status_updated_at\":" + std::to_string(updated) + ",\"fixed_version\":\"\",\"player_message\":\"" + message +
           "\",\"unseen\":" + (unseen ? "true" : "false") + ",\"message_unseen\":" + (unseen && !message.empty() ? "true" : "false") +
           extra + "}";
}

struct BugReportFolders {
    TempFolder temp;
    fs::path logs = temp.path / "logs";
    fs::path user = temp.path / "user";
    BugReportFolders(const std::vector<std::string>& entries) {
        fs::create_directories(logs);
        fs::create_directories(user);
        std::ofstream(logs / "alienation_001.log", std::ios::binary) << kGameplayLog;
        std::string list;
        for (const std::string& entry : entries) list += (list.empty() ? "" : ",") + entry;
        std::ofstream(user / kReportHistoryFile, std::ios::binary) << "{\"version\":1,\"reports\":[" + list + "]}";
    }
    IncidentPage::Places Places() const { return {logs, {}, user, {temp.path}}; }
    TrackedReport Saved(const std::string& ticket) const {
        ReportHistory history(user / kReportHistoryFile);
        history.Load();
        for (const TrackedReport& report : history.reports()) {
            if (report.ticket == ticket) return report;
        }
        return {};
    }
};

void TestBugReportLoadsItsLogsOffTheUiThread() {
    BugReportFolders folders({});
    BugReportFrames frames(folders.Places());
    frames.Frames();
    // The first frame is the loading view: no form that could send with a list still being made.
    CHECK(frames.page().Loading() && !frames.Shows("Send report"));
    CHECK(frames.FramesUntil([&] { return !frames.page().Loading(); }));
    frames.Frames(2);
    CHECK(frames.Shows("Send report") && frames.Items("Send this log").size() == 1);
}

void TestNewReplyOpensItsOwnReportFirst() {
    BugReportFolders folders({HistoryEntry("ALN-AAAAAA", 3000, "investigating", 9000, "", true),
                              HistoryEntry("ALN-BBBBBB", 2000, kAwaitingPlayerTest, 5000, "Please try 0.2.1", true)});
    BugReportFrames frames(folders.Places());
    CHECK(frames.FramesUntil([&] { return !frames.page().Loading(); }));
    frames.Frames(2);
    CHECK(frames.page().HasReportUpdates() && frames.Shows("Show"));
    CHECK(!frames.Shows("Yes, fixed"));
    // The reply opens before the newer plain update, and opening it marks only that report seen.
    CHECK(frames.Click("Show"));
    CHECK(frames.Shows("Yes, fixed") && frames.Shows("No, still happening") && frames.Items("Hide details").size() == 1);
    CHECK(!folders.Saved("ALN-BBBBBB").message_unseen && !folders.Saved("ALN-BBBBBB").unseen);
    CHECK(folders.Saved("ALN-AAAAAA").unseen);
    // The next notice opens the other report, which asks nothing.
    CHECK(frames.Click("Show"));
    CHECK(!frames.Shows("Yes, fixed") && frames.Items("Hide details").size() == 1);
    CHECK(!folders.Saved("ALN-AAAAAA").unseen && !frames.Shows("Show"));
}

void TestAnAnswerThatCannotBeSentIsNotKept() {
    BugReportFolders folders({HistoryEntry("ALN-BBBBBB", 2000, kAwaitingPlayerTest, 5000, "Please try 0.2.1", false)});
    BugReportFrames frames(folders.Places());
    CHECK(frames.FramesUntil([&] { return !frames.page().Loading(); }));
    CHECK(frames.Click("View details"));
    SilentLobby lobby;
    SetLobby(lobby.url());
    CHECK(frames.Click("Yes, fixed"));
    // While the answer is on its way neither answer can be sent again, and the page keeps drawing.
    frames.Frames(10);
    const std::vector<SeenItem> yes = frames.Items("Yes, fixed"), no = frames.Items("No, still happening");
    CHECK(yes.size() == 1 && no.size() == 1 && yes[0].disabled && no[0].disabled);
    CHECK(!frames.Click("No, still happening"));
    lobby.Close();
    SetLobby(kClosedLobby);
    CHECK(frames.FramesUntil([&] {
        const std::vector<SeenItem> yes = frames.Items("Yes, fixed");
        return !yes.empty() && !yes[0].disabled;
    }));
    // The lobby could not be reached: nothing is recorded and the question stays open.
    CHECK(folders.Saved("ALN-BBBBBB").test_feedback.empty() && PlayerTestOf(folders.Saved("ALN-BBBBBB")) == PlayerTest::kAwaitingAnswer);
    CHECK(frames.Shows("No, still happening"));
}

void TestStillHappeningLeadsToANewReport() {
    const std::string answered = ",\"test_feedback\":\"not_fixed\",\"test_feedback_revision\":5000";
    BugReportFolders folders({HistoryEntry("ALN-BBBBBB", 2000, kAwaitingPlayerTest, 5000, "Please try 0.2.1", false, answered)});
    BugReportFrames frames(folders.Places());
    CHECK(frames.FramesUntil([&] { return !frames.page().Loading(); }));
    CHECK(frames.Click("View details"));
    CHECK(!frames.Shows("Yes, fixed") && frames.Shows("Send a new report"));
    // A newer session's log, written after the page listed the logs: a new report offers it, without sending anything.
    std::ofstream(folders.logs / "alienation_002.log", std::ios::binary) << kGameplayLog;
    fs::last_write_time(folders.logs / "alienation_002.log", fs::file_time_type::clock::now() + std::chrono::seconds(5));
    CHECK(frames.Click("Send a new report"));
    CHECK(!frames.page().Loading() && frames.Shows("Send report"));
    CHECK(frames.FramesUntil([&] { return frames.Items("Send this log").size() == 2; }));
    CHECK(PlayerTestOf(folders.Saved("ALN-BBBBBB")) == PlayerTest::kStillHappening);
    CHECK(folders.Saved("ALN-BBBBBB").test_feedback == kTestNotFixed);
}

void TestClosingWithWorkInFlight() {
    BugReportFolders folders({HistoryEntry("ALN-BBBBBB", 2000, kAwaitingPlayerTest, 5000, "Please try 0.2.1", false)});
    SilentLobby lobby;
    SetLobby(lobby.url());
    {
        // Closed while the logs are still being listed and My reports is still being checked.
        BugReportFrames frames(folders.Places());
        frames.Frames();
        frames.ClosePage();
    }
    {
        BugReportFrames frames(folders.Places());
        CHECK(frames.FramesUntil([&] { return !frames.page().Loading(); }));
        CHECK(frames.Click("View details") && frames.Click("No, still happening"));
        frames.page().Poll();
        frames.ClosePage();
    }
    // The threads own what they write to; once the lobby goes they finish against nothing that was closed.
    lobby.Close();
    SetLobby(kClosedLobby);
    std::this_thread::sleep_for(std::chrono::seconds(3));
    CHECK(PlayerTestOf(folders.Saved("ALN-BBBBBB")) == PlayerTest::kAwaitingAnswer);
}

// ALN-NOCLIP: the launcher's Cheats page as the launcher draws it (DrawCheatRows): eight rows, No Clip with Off and On
// bound to this launcher session, never to the settings file, then Stealth Mode; disabled without verified hooks.
class CheatsFrames {
public:
    explicit CheatsFrames(uint32_t supported) : supported_(supported) {
        context_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.Fonts->AddFontDefault();
        io.DisplaySize = ImVec2(1400, 3000);
        GImGui->TestEngineHookItems = true;
        trg::LauncherConfig config;
        config.settings = &settings_;
        config.fonts.size = trg::layout::kTextBody;
        trg::Page page;
        page.name = "Cheats";
        page.draw = [this](trg::Ui& ui) {
            aln::DrawCheatRows(ui, supported_);
            ui.EndRows();
        };
        config.pages.push_back(std::move(page));
        launcher_ = std::make_unique<trg::Launcher>(std::move(config));
        Frames(3);
    }
    ~CheatsFrames() {
        launcher_.reset();
        ImGui::DestroyContext(context_);
    }
    CheatsFrames(const CheatsFrames&) = delete;
    CheatsFrames& operator=(const CheatsFrames&) = delete;

    void Frames(int count = 1) {
        for (int i = 0; i < count; ++i) {
            g_items.clear();
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            launcher_->Frame();
            ImGui::Render();
        }
    }

    std::vector<SeenItem> Items(std::string_view label) const {
        std::vector<SeenItem> found;
        for (const SeenItem& item : g_items) {
            if (VisibleLabel(item.label) == label) found.push_back(item);
        }
        return found;
    }

    bool Click(const SeenItem& item) {
        if (item.disabled) return false;
        const ImVec2 at = item.rect.GetCenter();
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        Frames(2);
        return true;
    }

    MemorySettings& settings() { return settings_; }

private:
    uint32_t supported_;
    ImGuiContext* context_ = nullptr;
    MemorySettings settings_;
    std::unique_ptr<trg::Launcher> launcher_;
};

void TestCheatsPage() {
    using aln::cheats::Cheat;
    aln::ClearSessionCheats();
    const uint32_t all = aln::cheats::SupportedCheats("CUSA00062-1.06");
    {
        CheatsFrames page(all);
        const std::vector<SeenItem> off = page.Items("Off"), on = page.Items("On");
        // Infinite Health, Infinite Ammo, Infinite Rush, Fast Cooldowns and No Clip are Off/On; Stealth Mode follows
        // No Clip. The two multipliers are combos between Fast Cooldowns and No Clip.
        CHECK(off.size() == 6 && on.size() == 6);
        if (off.size() != 6 || on.size() != 6) return;
        int between = 0;
        for (const SeenItem& item : g_items) {
            between += item.rect.Min.y > on[3].rect.Max.y && item.rect.Max.y < on[4].rect.Min.y;
        }
        CHECK(between >= 2);
        for (size_t row = 0; row < 4; ++row) {
            CHECK(on[row].rect.Max.y < on[4].rect.Min.y && off[row].rect.Max.y < off[4].rect.Min.y);
        }
        CHECK(!on[4].disabled && aln::SessionCheatValue(Cheat::NoClip) == 0);
        CHECK(page.Click(on[4]));
        CHECK(aln::SessionCheatValue(Cheat::NoClip) == 1);
        CHECK(page.settings().Get(aln::cheats::Info(Cheat::NoClip).key, "absent") == "absent");
        CHECK(page.Click(page.Items("Off")[4]));
        CHECK(aln::SessionCheatValue(Cheat::NoClip) == 0);
        CHECK(page.Click(page.Items("On")[4]));
        CHECK(page.Click(page.Items("On")[0]));
        CHECK(page.settings().Get(aln::cheats::Info(Cheat::InfiniteHealth).key, "absent") != "absent");
        CHECK(aln::SessionCheatValue(Cheat::NoClip) == 1);
        CHECK(page.settings().Get(aln::cheats::Info(Cheat::NoClip).key, "absent") == "absent");
    }
    {
        // A build whose No Clip hooks did not verify: the row is there and cannot be chosen.
        aln::ClearSessionCheats();
        CheatsFrames page(all & ~aln::cheats::Bit(Cheat::NoClip));
        const std::vector<SeenItem> on = page.Items("On");
        CHECK(on.size() == 6 && on[4].disabled && !on[0].disabled);
        if (on.size() == 6) CHECK(!page.Click(on[4]));
        CHECK(aln::SessionCheatValue(Cheat::NoClip) == 0);
    }
    const std::string help = aln::CheatRowHelp(aln::cheats::Info(Cheat::NoClip));
    CHECK(help.rfind("Walk through walls and obstacles without falling. Press LB + RB on your controller or Home on your keyboard to return to ground level. Only active for this session.", 0) == 0 &&
          help.find(aln::cheats::kSessionOnlyNote) != std::string::npos);
    CHECK(aln::CheatRowHelp(aln::cheats::Info(Cheat::MovementSpeed)) == aln::cheats::Info(Cheat::MovementSpeed).help);
    aln::ClearSessionCheats();
}

} // namespace

void ImGuiTestEngineHook_ItemAdd(ImGuiContext*, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item) {
    if (id == 0) return;
    g_items.push_back({id, bb, {}, item && (item->ItemFlags & ImGuiItemFlags_Disabled) != 0});
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags) {
    for (auto it = g_items.rbegin(); it != g_items.rend(); ++it) {
        if (it->id == id) {
            if (label) it->label = label;
            return;
        }
    }
}

void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }

namespace {
} // namespace

void TestUnlockUnxAssignmentsEarly(const fs::path& source) {
    TempFolder temp;
    const fs::path file = temp.path / "alienation.ini";
    const std::string path = file.string();

    CHECK(std::string(kUnlockUnxAssignmentsEarlyKey) == "unlock_unx_assignments_early");
    CHECK(aln_unlock_unx_assignments_early(nullptr) == 0 && aln_unlock_unx_assignments_early("") == 0 &&
          aln_unlock_unx_assignments_early(path.c_str()) == 0);
    {
        LauncherSettings settings(file);
        CHECK(!settings.GetBool(kUnlockUnxAssignmentsEarlyKey, false));
        CHECK(settings.Get(kUnlockUnxAssignmentsEarlyKey, "?") == "?");
        settings.Set(kUnlockUnxAssignmentsEarlyKey, "1");
        CHECK(settings.Get(kUnlockUnxAssignmentsEarlyKey, "?") == "1");
        CHECK(settings.Save());
    }
    CHECK(ReadAll(file).find("unlock_unx_assignments_early") != std::string::npos);
    CHECK(aln_unlock_unx_assignments_early(path.c_str()) == 1);
    LauncherSettings reopened(file);
    CHECK(reopened.GetBool(kUnlockUnxAssignmentsEarlyKey, false));
    CHECK(SettingsSummary(reopened, nullptr, nullptr).find("Unlock UNX Assignments Early on") != std::string::npos);

    reopened.ResetToDefaults();
    CHECK(!reopened.GetBool(kUnlockUnxAssignmentsEarlyKey, true));
    CHECK(reopened.Save());
    CHECK(aln_unlock_unx_assignments_early(path.c_str()) == 0);
    CHECK(SettingsSummary(LauncherSettings(file), nullptr, nullptr).find("Unlock UNX Assignments Early off") != std::string::npos);

    for (const char* value : {"yes", "true", "on"}) {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << "unlock_unx_assignments_early = " << value << "\n";
        CHECK(aln_unlock_unx_assignments_early(path.c_str()) == LauncherSettings(file).GetBool(kUnlockUnxAssignmentsEarlyKey, false));
    }
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "unlock_unx_assignments_early = maybe\n";
    CHECK(aln_unlock_unx_assignments_early(path.c_str()) == 0);

    const std::string app = ReadAll(source / "launcher" / "launcher.cpp");
    const std::string gameplay = Between(app, "void PageGameplay(trg::Ui& ui) {", "void PageCheats(trg::Ui& ui) {");
    CHECK(gameplay.find("ui.Toggle(\"Unlock UNX Assignments Early\", kUnlockUnxAssignmentsHelp, kUnlockUnxAssignmentsEarlyKey, false, "
                        "\"Off\", \"On\");") != std::string::npos);
    CHECK(app.find("\"Access UNX Assignments without completing the campaign or reaching World Level 2\"") != std::string::npos);
    const std::string cheats = Between(app, "void PageCheats(trg::Ui& ui) {", "void PageOnline(");
    CHECK(cheats.find("Assignments") == std::string::npos);
}

void TestPlayLifecycle(const fs::path& source) {
    int saves = 0;
    PlayGate gate;
    CHECK(gate.Request(false, true, [&] { return ++saves > 0; }) == PlayRequest::kStarting && saves == 1);
    CHECK(gate.starting());
    CHECK(gate.Request(false, true, [&] { return ++saves > 0; }) == PlayRequest::kBusy && saves == 1);

    PlayGate refused;
    CHECK(refused.Request(true, true, [&] { return ++saves > 0; }) == PlayRequest::kBusy && !refused.starting());
    CHECK(refused.Request(false, false, [&] { return ++saves > 0; }) == PlayRequest::kFilesNotReady && saves == 1);
    CHECK(refused.Request(false, true, [] { return false; }) == PlayRequest::kSaveFailed && !refused.starting());
    CHECK(refused.Request(false, true, [&] { return ++saves > 0; }) == PlayRequest::kStarting && saves == 2);
    refused.Cancel();
    CHECK(!refused.starting());

    // The frame that accepted PLAY can take seconds; the message still gets its full time on screen afterwards.
    PlayFeedback feedback(0.4);
    double now = 10.0;
    CHECK(!feedback.Elapsed(now));
    now += 3.2;
    CHECK(!feedback.Elapsed(now));
    feedback.MessageDrawn();
    int presented = 0;
    for (; !feedback.Elapsed(now) && presented < 1000; ++presented) {
        now += 1.0 / 60.0;
        feedback.MessageDrawn();
    }
    CHECK(presented >= 24 && presented <= 26);
    feedback.Reset();
    CHECK(!feedback.Elapsed(now + 5.0));

    PlayFeedback instant(0.0);
    CHECK(!instant.Elapsed(1.0));
    instant.MessageDrawn();
    CHECK(instant.Elapsed(1.0));

    const std::string app = ReadAll(source / "launcher" / "launcher.cpp");
    const std::string frame = Between(app, "Outcome Frame() {", "std::filesystem::path InstallDir() const {");
    CHECK(InOrder(frame, {"play_feedback_.Elapsed(ImGui::GetTime())", "StartGameProcess(config_, settings_, error)",
                          "play_.Cancel();", "play_feedback_.Reset();", "launcher_->SetStatus(Tr(\"Could not start the game. \")",
                          "RequestPlay();", "DrawStartingMessage();", "play_feedback_.MessageDrawn();",
                          "return Outcome::kRunning;"}));
    CHECK(Count(app, "DrawStartingMessage();") == 1);
    const std::string request = Between(app, "void RequestPlay() {", "bool GraphicsUsable() {");
    CHECK(InOrder(request, {"if (play_.starting()) {", "Recheck();", "play_.Request(", "launcher_->Save()", "case PlayRequest::kStarting:",
                            "play_feedback_.Reset();", "case PlayRequest::kSaveFailed:", "could not save the settings"}));
    CHECK(Count(request, "launcher_->Save()") == 1);
    // Accept and play from an invitation goes through the same gate.
    const std::string invitation = Between(app, "online_page_->TakePlayRequest()", "void PageOnline(");
    CHECK(invitation.find("RequestPlay();") != std::string::npos && invitation.find("Save()") == std::string::npos);
    CHECK(app.find("c.save_on_play = false;") != std::string::npos);
}

struct Rgb {
    int r, g, b, a;
};

Rgb PixelAt(const FlagImage& flag, float fx, float fy) {
    const int x = std::min(flag.width - 1, int(fx * float(flag.width))), y = std::min(flag.height - 1, int(fy * float(flag.height)));
    const uint8_t* p = &flag.rgba[(size_t(y) * size_t(flag.width) + size_t(x)) * 4];
    return {p[0], p[1], p[2], p[3]};
}

size_t CountPixels(const FlagImage& flag, bool (*match)(const Rgb&)) {
    size_t n = 0;
    for (int y = 0; y < flag.height; ++y)
        for (int x = 0; x < flag.width; ++x) n += match(PixelAt(flag, (float(x) + 0.5f) / float(flag.width), (float(y) + 0.5f) / float(flag.height)));
    return n;
}

bool Red(const Rgb& c) { return c.r > 170 && c.g < 70 && c.b < 90; }
bool White(const Rgb& c) { return c.r > 230 && c.g > 230 && c.b > 230; }
bool Blue(const Rgb& c) { return c.b > 90 && c.r < 70 && c.g < 90; }
bool Yellow(const Rgb& c) { return c.r > 220 && c.g > 160 && c.b < 90; }

void TestCountryFlagPixels() {
    const auto flag = [](const char* code) { return RenderCountryFlag(code, 96); };
    const FlagImage cn = flag("cn");
    CHECK(Red(PixelAt(cn, 0.8f, 0.8f)) && Yellow(PixelAt(cn, 0.1875f, 0.25f)));
    CHECK(Yellow(PixelAt(cn, 0.375f, 0.1f)) && Yellow(PixelAt(cn, 0.45f, 0.2f)) && Yellow(PixelAt(cn, 0.45f, 0.35f)) &&
          Yellow(PixelAt(cn, 0.375f, 0.45f)));
    const FlagImage in = flag("in");
    const Rgb saffron = PixelAt(in, 0.5f, 0.1f), green = PixelAt(in, 0.5f, 0.9f), chakra = PixelAt(in, 0.5f, 0.5f);
    CHECK(saffron.r > 220 && saffron.g > 120 && saffron.g < 180 && saffron.b < 90);
    CHECK(green.g > 100 && green.r < 60 && White(PixelAt(in, 0.1f, 0.5f)));
    CHECK(chakra.b > chakra.r + 40 && CountPixels(in, Blue) > 80);
    const FlagImage ar = flag("ar");
    CHECK(PixelAt(ar, 0.5f, 0.1f).b > 200 && PixelAt(ar, 0.5f, 0.1f).r < 150 && White(PixelAt(ar, 0.05f, 0.5f)));
    CHECK(CountPixels(ar, Yellow) > 40 && PixelAt(ar, 0.5f, 0.9f).b > 200);
    const FlagImage nz = flag("nz");
    CHECK(Blue(PixelAt(nz, 0.9f, 0.95f)) && CountPixels(nz, Red) > 120 && CountPixels(nz, White) > 200);
    const FlagImage pt = flag("pt");
    CHECK(PixelAt(pt, 0.1f, 0.5f).g > 80 && PixelAt(pt, 0.1f, 0.5f).r < 60 && Red(PixelAt(pt, 0.9f, 0.5f)));
    CHECK(CountPixels(pt, Yellow) > 30);
    const FlagImage jp = flag("jp");
    CHECK(White(PixelAt(jp, 0.05f, 0.05f)) && Red(PixelAt(jp, 0.5f, 0.5f)));
}

void TestCountryFlags() {
    for (const net::Country& country : net::map_countries()) {
        CHECK(HasCountryFlag(country.code));
        const FlagImage flag = RenderCountryFlag(country.code, 24);
        CHECK(flag.height == 24 && flag.width == 32 && flag.rgba.size() == size_t(32) * 24 * 4);
        size_t opaque = 0;
        for (size_t i = 3; i < flag.rgba.size(); i += 4) opaque += flag.rgba[i] == 255;
        CHECK(opaque > flag.rgba.size() / 4 / 2);
    }
    for (const char* code : {"", "xx", "bra", "BR", "b"}) {
        CHECK(!HasCountryFlag(code) && RenderCountryFlag(code, 24).rgba.empty());
    }
    CHECK(RenderCountryFlag("br", 2).rgba.empty() && RenderCountryFlag("br", 1000).rgba.empty());
    CHECK(RenderCountryFlag("jp", 24).rgba != RenderCountryFlag("br", 24).rgba);
}

void TestRankingsReadOnlyAndStatisticsSync(const fs::path& source) {
    const std::string page = ReadAll(source / "launcher" / "rankings_page.cpp");
    const std::string model = ReadAll(source / "launcher" / "rankings_model.cpp");
    CHECK(!page.empty() && !model.empty());
    for (const char* write : {"score.record", "submitMissionEndStats", "joinLeague", "\"login\"", "profile.set", "SetCountry"}) {
        CHECK(page.find(write) == std::string::npos && model.find(write) == std::string::npos);
    }
    CHECK(page.find("generation") != std::string::npos);

    const std::string client = ReadAll(source / "launcher" / "online_client.cpp");
    const std::string update = Between(client, "void OnlineClient::Update(", "void OnlineClient::SyncRooms(");
    CHECK(update.find("TrackStatistics(config.unx_statistics);") != std::string::npos &&
          update.find("TrackStatistics") < update.find("if (!on)"));
    const std::string track = Between(client, "void OnlineClient::TrackStatistics(", "void OnlineClient::SyncStatistics(double now)");
    CHECK(track.find("statistics_seen_ &&") != std::string::npos && Count(track, "statistics_dirty_ = true;") == 1);
    const std::string sync = Between(client, "void OnlineClient::SyncStatistics(double now)", "void OnlineClient::SyncRooms(");
    CHECK(sync.find("!statistics_dirty_") != std::string::npos && sync.find("Link::kUp") != std::string::npos);
    CHECK(sync.find("country") == std::string::npos);
}


// ---- The Rankings page drawn for real (no window, no renderer) from canned Worker answers ----

net::Json ParseJson(const std::string& text) { return net::Json::parse(text).value_or(net::Json()); }

std::string Entries(int from, int count, int total, const std::string& long_name = {}) {
    std::string text = "{\"status\":\"ok\",\"result\":{\"total\":" + std::to_string(total) + ",\"entries\":[";
    for (int i = 0; i < count; ++i) {
        const int index = from + i;
        if (i) text += ",";
        const std::string name = i == 1 && !long_name.empty() ? long_name : "Player " + std::to_string(index + 1);
        text += "{\"index\":" + std::to_string(index) + ",\"rank\":" + std::to_string(index + 1) + ",\"name\":\"" + name +
                "\",\"score\":" + std::to_string(900 - index) + ",\"info\":\"\",\"time\":1796119200000}";
    }
    return text + "]}}";
}

class RankingsFrames {
public:
    RankingsFrames(const LogicalWindow& window, float scale, bool flags = false) : scale_(scale) {
        context_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.Fonts->AddFontDefault();
        ImGui::GetStyle().FontScaleDpi = scale;
        GImGui->TestEngineHookItems = true;
        Resize(window);

        state_.link = aln::OnlineLink::kUp;
        state_.unx_version = 1;
        state_.profile_country = "br";
        state_.name = "Player 3";
        state_.server_time_ms = aln::rankings::ParseUtcMs("2026-12-03T00:00:00Z").value();
        state_.server_time_local = 0.0;

        aln::RankingsHooks hooks;
        hooks.state = [this] { return &state_; };
        hooks.build = [] { return std::string("CUSA00062-1.06"); };
        hooks.flag = [flags](const std::string&, int) { return flags ? ImTextureID(7) : ImTextureID{}; };
        hooks.open_online_page = [this] { ++online_opened_; };
        page_ = std::make_unique<aln::RankingsPage>(std::move(hooks));

        trg::LauncherConfig config;
        config.settings = &settings_;
        config.fonts.size = trg::layout::kTextBody;
        config.start_page = SidebarIndex(PageId::kRankings);
        for (const PageId id : kPageOrder) {
            trg::Page page;
            page.name = PageName(id);
            page.draw = [this, id](trg::Ui& ui) {
                if (id == PageId::kRankings) page_->Draw(ui);
            };
            config.pages.push_back(std::move(page));
        }
        launcher_ = std::make_unique<trg::Launcher>(std::move(config));
        Frames(3);
    }
    ~RankingsFrames() {
        launcher_.reset();
        page_.reset();
        ImGui::DestroyContext(context_);
    }
    RankingsFrames(const RankingsFrames&) = delete;
    RankingsFrames& operator=(const RankingsFrames&) = delete;

    void Resize(const LogicalWindow& window) { ImGui::GetIO().DisplaySize = ImVec2(window.width * scale_, window.height * scale_); }

    void Frames(int count = 1) {
        for (int i = 0; i < count; ++i) {
            g_items.clear();
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            launcher_->Frame();
            ImGui::Render();
        }
    }

    std::vector<SeenItem> Items(std::string_view label) const {
        std::vector<SeenItem> found;
        for (const SeenItem& item : g_items) {
            const bool by_id = label.substr(0, 2) == "##" && item.label.size() >= label.size() &&
                               item.label.compare(item.label.size() - label.size(), label.size(), label) == 0;
            if (by_id || item.label == label || VisibleLabel(item.label) == label) found.push_back(item);
        }
        return found;
    }
    std::optional<SeenItem> One(std::string_view label) const {
        const std::vector<SeenItem> found = Items(label);
        return found.empty() ? std::nullopt : std::optional<SeenItem>(found.front());
    }

    bool Click(std::string_view label) {
        const std::optional<SeenItem> item = One(label);
        if (!item || item->disabled) return false;
        const ImVec2 at = item->rect.GetCenter();
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        Frames(2);
        return true;
    }

    void Seed(double at = 0.0) {
        using namespace aln::rankings;
        aln::rankings::AnswerCache& cache = page_->cache();
        const auto ok = [](const std::string& result) { return ParseJson("{\"status\":\"ok\",\"result\":" + result + "}"); };
        cache.Answer(kCountryKey,
                     ok(R"({"current_stats":{"created_at":"2026-12-03T10:00:00Z","stats":[
            {"country":"jp","score_high_bits":0,"score_low_bits":2000,"score_ratio":2000,"total_aliens_killed_high_bits":0,"total_aliens_killed_low_bits":9},
            {"country":"ar","score_high_bits":0,"score_low_bits":1800,"score_ratio":1800,"total_aliens_killed_high_bits":0,"total_aliens_killed_low_bits":9},
            {"country":"nz","score_high_bits":0,"score_low_bits":1700,"score_ratio":1700,"total_aliens_killed_high_bits":0,"total_aliens_killed_low_bits":9},
            {"country":"br","score_high_bits":0,"score_low_bits":1500,"score_ratio":1500,"total_aliens_killed_high_bits":0,"total_aliens_killed_low_bits":9}]}})"),
                     at);
        cache.Answer(kLeagueKey,
                     ok(R"({"current":{"id":7,"tier_index":3,"starts_at":"2026-11-30T00:00:00Z","end_time":"2026-12-07T00:00:00Z",
            "members_promote":[{"id":11,"user_id":"Ann","country":29282,"score":900},{"id":12,"user_id":"Bob","country":28261,"score":700}],
            "members_remain":[{"id":13,"user_id":"Player 3","country":29282,"score":500},{"id":15,"user_id":"A Very Long Player Name That Does Not Fit Any Column At All","country":0,"score":300}],
            "members_demote":[{"id":14,"user_id":"Di","country":29282,"score":0}]},"concluded":[{}]})"),
                     at);
        cache.Answer(kMeKey, ParseJson(R"({"known":true,"participating":true,"counted":true,"integrity":"verified","country":"br","player_id":13})"), at);
        for (int board = 0; board < kBoardCount; ++board) {
            const bool ranked = board == 0 || board == 7 || board == 12;
            cache.Answer(OwnKey(board, false),
                         ok(ranked ? R"({"entry_count":50,"own_index":25,"own":{"rank":26,"name":"Player 3","score":77,"info":"","time":1796119200000}})"
                                   : R"({"entry_count":0,"own_index":-1})"),
                         at);
        }
    }

    void SeedBoard(int board, int page, int total, const std::string& long_name = {}) {
        const int from = page * aln::rankings::kPageSize;
        const int count = std::max(0, std::min(aln::rankings::kPageSize, total - from));
        page_->cache().Answer(aln::rankings::RangeKey(board, page, false), ParseJson(Entries(from, count, total, long_name)), 0.0);
    }

    aln::RankingsPage& page() { return *page_; }
    ImGuiWindow* PageBody() const {
        for (ImGuiWindow* window : GImGui->Windows) {
            if (window->Active && std::string_view(window->Name).find("/##page_body_") != std::string_view::npos) return window;
        }
        return nullptr;
    }
    // The tables drawn in the last frame.
    std::vector<const ImGuiTable*> Tables() const {
        std::vector<const ImGuiTable*> found;
        for (int i = 0; i < GImGui->Tables.GetMapSize(); ++i) {
            const ImGuiTable* table = GImGui->Tables.TryGetMapData(i);
            if (table && table->LastFrameActive >= GImGui->FrameCount - 1) found.push_back(table);
        }
        return found;
    }
    // The combos under the tabs (they report no label), left to right.
    std::vector<SeenItem> Filters() const {
        const std::optional<SeenItem> tab = One("Country");
        std::vector<SeenItem> found;
        if (!tab) return found;
        for (const SeenItem& item : g_items) {
            if (!item.label.empty() || item.rect.Min.y <= tab->rect.Max.y || item.rect.Min.y > tab->rect.Max.y + 150.0f * scale_) continue;
            if (item.rect.GetWidth() < 80.0f * scale_ || item.rect.GetWidth() > 300.0f * scale_ || item.rect.GetHeight() > 60.0f * scale_) continue;
            found.push_back(item);
        }
        std::sort(found.begin(), found.end(), [](const SeenItem& a, const SeenItem& b) { return a.rect.Min.x < b.rect.Min.x; });
        return found;
    }
    int online_opened() const { return online_opened_; }
    aln::OnlineClient::State& state() { return state_; }

private:
    float scale_;
    ImGuiContext* context_ = nullptr;
    MemorySettings settings_;
    aln::OnlineClient::State state_;
    std::unique_ptr<aln::RankingsPage> page_;
    std::unique_ptr<trg::Launcher> launcher_;
    int online_opened_ = 0;
};

void SetOnline(bool on) {
#ifdef _WIN32
    _putenv_s("ALN_ONLINE", on ? "1" : "");
#else
    if (on) setenv("ALN_ONLINE", "1", 1);
    else unsetenv("ALN_ONLINE");
#endif
}

bool SameRow(const SeenItem& a, const SeenItem& b) { return std::fabs(a.rect.Min.y - b.rect.Min.y) < 2.0f; }

void CheckRankingsLayout(RankingsFrames& frames, const char* tag, bool one_row = true) {
    const ImGuiWindow* body = frames.PageBody();
    CHECK(body != nullptr);
    if (!body) return;
    if (body->ScrollMax.x > 1.0f) std::printf("wide page %s: scroll %.1f content %.1f inner %.1f%c", tag, body->ScrollMax.x, body->ContentSize.x, body->InnerRect.GetWidth(), 10);
    CHECK(body->ScrollMax.x <= 1.0f);
    for (const ImGuiTable* table : frames.Tables()) {
        if (table->OuterRect.Max.x > body->InnerRect.Max.x + 1.0f) std::printf("table too wide in %s\n", tag);
        CHECK(table->OuterRect.Max.x <= body->InnerRect.Max.x + 1.0f);
    }
    if (!one_row) return;
    // Tabs side by side with Refresh on their row, nothing overlapping or leaving the page.
    std::vector<SeenItem> tabs;
    for (const char* label : {"Country", "Ark Ship", "Invasion", "Leagues", "My Records"}) {
        const std::optional<SeenItem> item = frames.One(label);
        CHECK(item.has_value());
        if (item) tabs.push_back(*item);
    }
    const std::optional<SeenItem> refresh = frames.One("Refresh");
    CHECK(refresh.has_value());
    if (tabs.size() != 5 || !refresh) return;
    for (const SeenItem& tab : tabs) {
        if (!SameRow(tab, *refresh)) std::printf("refresh row %s: %.0f vs %.0f%c", tag, tab.rect.Min.y, refresh->rect.Min.y, 10);
        CHECK(SameRow(tab, *refresh) && tab.rect.Max.y <= refresh->rect.Max.y + 2.0f);
    }
    for (size_t i = 1; i < tabs.size(); ++i) CHECK(tabs[i].rect.Min.x >= tabs[i - 1].rect.Max.x);
    CHECK(refresh->rect.Min.x >= tabs.back().rect.Max.x && refresh->rect.Max.x <= body->InnerRect.Max.x + 1.0f);
}

void TestRankingsPage(const fs::path& source) {
    SetOnline(true);
    for (const LogicalWindow& window : kRoomyWindows) {
        for (const float scale : kDisplayScales) {
            const std::string tag = std::to_string(int(window.width)) + "x" + std::to_string(int(window.height)) + " @" + std::to_string(scale);
            RankingsFrames frames(window, scale, scale == 1.5f);
            frames.Seed();
            frames.SeedBoard(0, 0, 45, "A Very Long Player Name That Does Not Fit Any Column At All");
            frames.Frames(3);
            CheckRankingsLayout(frames, tag.c_str());

            // Country: no settings rows, the table and the player's own country card.
            CHECK(!frames.One("Squad Type") && !frames.One("Game Mode") && !frames.One("Friends Only"));
            CHECK(frames.Tables().size() == 1);

            // Ark Ship: the three filters side by side in one row, none of them full width.
            CHECK(frames.Click("Ark Ship"));
            CheckRankingsLayout(frames, tag.c_str());
            const std::vector<SeenItem> filters = frames.Filters();
            CHECK(filters.size() == 3);
            if (filters.size() == 3) {
                const std::optional<SeenItem> type = filters[0], mode = filters[1], scope = filters[2];
                CHECK(SameRow(*type, *mode) && SameRow(*mode, *scope) && type->rect.Max.x <= mode->rect.Min.x &&
                      mode->rect.Max.x <= scope->rect.Min.x);
                const float width = frames.PageBody()->InnerRect.GetWidth();
                CHECK(type->rect.GetWidth() < width * 0.45f && mode->rect.GetWidth() < width * 0.3f && scope->rect.GetWidth() < width * 0.3f);
                CHECK(type->rect.GetHeight() < 48.0f * scale);
            }
            CHECK(frames.One("##show_me"));
            if (frames.One("##show_me") && filters.size() == 3) CHECK(SameRow(filters[2], *frames.One("##show_me")));
            CHECK(frames.Tables().size() == 1);

            // Invasion: its own two filters in one row.
            CHECK(frames.Click("Invasion"));
            const std::vector<SeenItem> invasion_filters = frames.Filters();
            CHECK(invasion_filters.size() == 2 && SameRow(invasion_filters[0], invasion_filters[1]));

            // Leagues: standings beside the ladder at 70 / 30, nothing wider than the page.
            CHECK(frames.Click("Leagues"));
            CheckRankingsLayout(frames, tag.c_str());
            int layout_tables = 0;
            for (const ImGuiTable* table : frames.Tables()) {
                if (table->ColumnsCount != 2) continue;
                ++layout_tables;
                const float first = table->Columns[0].WidthGiven, second = table->Columns[1].WidthGiven;
                CHECK(std::fabs(first / (first + second) - aln::rankings::kLeagueTableShare) < 0.03f);
            }
            CHECK(layout_tables == 1 && frames.Tables().size() == 2);

            CHECK(frames.Click("My Records"));
            CheckRankingsLayout(frames, tag.c_str());
            CHECK(frames.Tables().size() == 1);
        }
    }

    {
        // Narrower than the side-by-side width: the ladder moves above the standings.
        RankingsFrames frames({760, 560}, 1.0f);
        frames.Seed();
        CHECK(frames.Click("Leagues"));
        for (const ImGuiTable* table : frames.Tables()) CHECK(table->ColumnsCount != 2);
        CHECK(frames.Tables().size() == 1);
        CheckRankingsLayout(frames, "760x560", false);
    }

    {
        // Paging: Next asks for the next page, whose answer makes Previous available again. The window is tall so the
        // pager below the table is not clipped.
        RankingsFrames frames({900, 2400}, 1.0f);
        frames.Seed();
        CHECK(frames.Click("Ark Ship"));
        frames.SeedBoard(0, 0, 45);
        frames.Frames(2);
        CHECK(frames.One("##previous") && frames.One("##previous")->disabled && frames.One("##next") && !frames.One("##next")->disabled);
        CHECK(frames.Click("##next"));
        CHECK(!frames.One("##previous"));
        frames.SeedBoard(0, 1, 45);
        frames.Frames(2);
        CHECK(frames.One("##previous") && !frames.One("##previous")->disabled && !frames.One("##next")->disabled);
        frames.SeedBoard(0, 2, 45);
        CHECK(frames.Click("##next"));
        frames.Frames(2);
        CHECK(frames.One("##next") && frames.One("##next")->disabled);
        // Show Me goes to the page holding the player (index 25, the middle page), not the last one.
        CHECK(frames.Click("##show_me"));
        CHECK(frames.One("##next") && !frames.One("##next")->disabled && frames.One("##previous") && !frames.One("##previous")->disabled);
    }

    {
        // An empty board has no pager; the empty state stays compact.
        RankingsFrames frames({900, 2400}, 1.0f);
        frames.Seed();
        CHECK(frames.Click("Ark Ship"));
        frames.SeedBoard(0, 0, 0);
        frames.Frames(2);
        CHECK(!frames.One("##next") && frames.One("##show_me"));
        CheckRankingsLayout(frames, "empty");
    }

    for (const float scale : kDisplayScales) {
        // INV-H8D462: a background read of a key already shown changes nothing in the header; only Refresh says Updating,
        // and the tabs and the button keep their place either way.
        RankingsFrames frames({900, 900}, scale);
        frames.Seed();
        frames.Frames(2);
        const std::optional<SeenItem> before = frames.One("##rankings_refresh"), tab = frames.One("My Records");
        CHECK(before && tab && !frames.page().cache().Updating());
        frames.page().cache().Begin(aln::rankings::kCountryKey, ImGui::GetTime());
        frames.Frames(2);
        CHECK(frames.page().cache().Busy() && !frames.page().cache().Updating());
        const std::optional<SeenItem> during = frames.One("##rankings_refresh");
        CHECK(during && before && during->rect.Min.x == before->rect.Min.x && during->rect.Min.y == before->rect.Min.y);
        frames.page().cache().Answer(aln::rankings::kCountryKey, ParseJson(R"({"status":"ok","result":{}})"), ImGui::GetTime());
        // Past the gap after the refresh of opening the page.
        frames.Frames(int(aln::rankings::AnswerCache::kManualGapSeconds * 60.0) + 2);
        CHECK(frames.Click("##rankings_refresh") && frames.page().cache().Updating());
        const std::optional<SeenItem> manual = frames.One("##rankings_refresh"), tab_after = frames.One("My Records");
        CHECK(manual && before && manual->rect.Min.x == before->rect.Min.x && tab_after && tab && tab_after->rect.Min.x == tab->rect.Min.x);
    }

    {
        // Offline: only the way to Online, no tabs data and no Refresh.
        SetOnline(false);
        RankingsFrames frames({900, 560}, 1.0f);
        frames.Frames(2);
        CHECK(!frames.One("Refresh") && frames.One("Go to Online"));
        CHECK(frames.Click("Go to Online") && frames.online_opened() == 1);
        SetOnline(true);
    }

    {
        // Connecting and unreachable show no data and no controls that ask for it.
        RankingsFrames frames({900, 560}, 1.0f);
        frames.state().link = aln::OnlineLink::kConnecting;
        frames.Frames(2);
        CHECK(!frames.One("Refresh") && !frames.One("##ark_type"));
        frames.state().link = aln::OnlineLink::kUp;
        frames.state().unx_version = 0;
        frames.Frames(2);
        CHECK(!frames.One("Refresh"));
    }
    SetOnline(false);

    const std::string page = ReadAll(source / "launcher" / "rankings_page.cpp");
    CHECK(!page.empty());
    for (const char* settings_row : {"ui.Segmented", "ui.Row(", "ui.InfoGrid", "ui.Choice", "ui.Combo("}) {
        CHECK(page.find(settings_row) == std::string::npos);
    }
}

int main() {
    const fs::path source(ALN_SOURCE_DIR);
    SetLobby(kClosedLobby);
    TestOpenPlacement();
    TestTracker();
    TestSettingsRoundTrip();
    TestHostingPreferences();
    TestHostingStart();
    TestPlacementLines();
    TestScaledSizes();
    TestDescriptionKeepsTypedText();
    TestHeldEscapeIsOnePress();
    TestEscapeClosesOnlyThePopup();
    TestQuitPolicy(source);
    TestPlayLifecycle(source);
    TestUnlockUnxAssignmentsEarly(source);
    TestStartupOrder(source);
    TestSidebarScrollRange();
    TestSidebarScrollFrames();
    TestFirstInteraction();
    TestSidebarLabelsFit();
    TestBugReportLoadsItsLogsOffTheUiThread();
    TestNewReplyOpensItsOwnReportFirst();
    TestAnAnswerThatCannotBeSentIsNotKept();
    TestStillHappeningLeadsToANewReport();
    TestClosingWithWorkInFlight();
    TestCheatsPage();
    TestCountryFlags();
    TestCountryFlagPixels();
    TestRankingsReadOnlyAndStatisticsSync(source);
    TestRankingsPage(source);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
