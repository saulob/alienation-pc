// ALN-AWMHBY: the Gameplay frame rate setting as the game start reads it (launcher settings), as the launcher and the
// in-game Options menu offer it, and its default. Settings files live in a guarded folder inside the build tree.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "aln_frame_rate.h"
#include "aln_launcher.h"
#include "aln_options_menu.h"
#include "settings.h"
#include "test_root_guard.h"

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
constexpr char kLeaf[] = "gameplay-frame-rate-tests";

AlnSettings::Entries g_saved;

std::string RootPath() {
    return std::string(ALN_TEST_BUILD_DIR) + "/" + kLeaf;
}

bool PrepareRoot() {
    const std::string root = RootPath();
    if (!aln_test_root_safe(root.c_str(), kLeaf, ALN_TEST_BUILD_DIR, ALN_SOURCE_DIR)) {
        return false;
    }
    std::error_code error;
    fs::remove_all(root, error);
    fs::create_directories(root, error);
    return !error;
}

std::string WriteSettings(const std::string& name, const std::string& text) {
    const std::string path = RootPath() + "/" + name;
    std::ofstream(path, std::ios::binary) << text;
    return path;
}

void TestGameStartReadsTheSetting() {
    CHECK(aln_gameplay_frame_rate(nullptr) == ALN_GAMEPLAY_FPS_ORIGINAL);
    CHECK(aln_gameplay_frame_rate("") == ALN_GAMEPLAY_FPS_ORIGINAL);
    CHECK(aln_gameplay_frame_rate((RootPath() + "/missing.ini").c_str()) == ALN_GAMEPLAY_FPS_ORIGINAL);
    CHECK(aln_gameplay_frame_rate(WriteSettings("old.ini", "frame_rate=90\nskip_intro=1\n").c_str()) ==
          ALN_GAMEPLAY_FPS_ORIGINAL);
    CHECK(aln_gameplay_frame_rate(WriteSettings("sixty.ini", "frame_rate=90\ngameplay_frame_rate=60\n").c_str()) ==
          ALN_GAMEPLAY_FPS_ENHANCED);
    CHECK(aln_gameplay_frame_rate(WriteSettings("thirty.ini", "gameplay_frame_rate=30\n").c_str()) ==
          ALN_GAMEPLAY_FPS_ORIGINAL);
    for (const char* bad : {"45", "0", "59.94", "sixty", ""}) {
        const std::string text = std::string("gameplay_frame_rate=") + bad + "\n";
        CHECK(aln_gameplay_frame_rate(WriteSettings("bad.ini", text).c_str()) == ALN_GAMEPLAY_FPS_ORIGINAL);
    }
}

void TestLauncherOffersBothRates() {
    using namespace aln;
    CHECK(IsValidSetting(kGameplayFrameRateKey, "30") && IsValidSetting(kGameplayFrameRateKey, "60"));
    for (const char* bad : {"45", "0", "90", "", "60 "}) {
        CHECK(!IsValidSetting(kGameplayFrameRateKey, bad));
    }
    const auto managed = ManagedSettings();
    const auto it = std::find_if(managed.begin(), managed.end(),
                                 [](const ManagedSetting& s) { return s.key == kGameplayFrameRateKey; });
    CHECK(it != managed.end() && it->default_value == "30");
    CHECK(aln_parse_gameplay_frame_rate(kDefaultGameplayFrameRate) == ALN_GAMEPLAY_FPS_ORIGINAL);
    CHECK(GameplayFrameRateLabel(30) == "30 FPS (Original)" && GameplayFrameRateLabel(60) == "60 FPS");
    CHECK(FrameRateLabel(60) == "60 FPS" && FrameRateLabel(30) == "30 FPS" && FrameRateLabel(0) == "Unlimited");
}

// The menu shows the same two choices with the launcher's labels; a choice waits for the next game start and is saved
// under the launcher's key at once.
void TestOptionsMenuRow() {
    using namespace AlnOptions;
    const Setting& row = SettingOf(Id::GameplayFrameRate);
    CHECK(std::string(row.key) == aln::kGameplayFrameRateKey && row.apply == Apply::Restart && row.page == Page::Gameplay);
    CHECK(row.choices.size() == 2 && row.choices[0].value == std::string("30") && row.choices[1].value == std::string("60"));
    CHECK(aln::GameplayFrameRateLabel(30) == row.choices[0].label && aln::GameplayFrameRateLabel(60) == row.choices[1].label);
    CHECK(row.feature == 0);
    CHECK(std::string(SettingOf(Id::FrameRate).choices[1].label) == "60 FPS");

    AlnSettings::Values values;
    CHECK(Current(values, Id::GameplayFrameRate) == "30");
    Options options(values);
    g_saved.clear();
    const Outcome chosen = options.Choose(Id::GameplayFrameRate, "60");
    CHECK(chosen.changed && chosen.saved && options.Pending(Id::GameplayFrameRate));
    CHECK(options.Shown(Id::GameplayFrameRate) == "60" && values.gameplay_frame_rate == 30);
    CHECK(g_saved.size() == 1 && g_saved[0].first == "gameplay_frame_rate" && g_saved[0].second == "60");
    CHECK(!options.Choose(Id::GameplayFrameRate, "45").changed);
    CHECK(options.Choose(Id::GameplayFrameRate, "30").changed && !options.Pending(Id::GameplayFrameRate));
    const int before = values.frame_rate;
    options.Choose(Id::GameplayFrameRate, "60");
    CHECK(values.frame_rate == before);
}

} // namespace

namespace AlnSettings {
bool SaveEntries(const Entries& entries) {
    g_saved = entries;
    return true;
}
} // namespace AlnSettings

int main() {
    CHECK(PrepareRoot());
    if (!g_failures) {
        TestGameStartReadsTheSetting();
        std::error_code error;
        fs::remove_all(RootPath(), error);
    }
    TestLauncherOffersBothRates();
    TestOptionsMenuRow();
    if (g_failures) {
        std::printf("%d of %d check(s) failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("gameplay frame rate tests passed (%d checks)\n", g_checks);
    return 0;
}
