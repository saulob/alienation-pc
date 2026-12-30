#include "test_temp_dir.h"
// ALN-ISSUE15: RecompLauncher's data folder, its setup step through the production installer, the settings it writes and
// its ownership of release updates. Synthetic folders and packages in a temporary folder this test owns; no window, no
// game files, no network.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "aln_frame_rate.h"
#include "aln_launcher.h"
#include "game_files.h"
#include "install_fixtures.h"
#include "online_settings.h"
#include "paths.h"
#include "recomplauncher.h"
#include "settings.h"
#include "utf8.h"

using namespace aln;
using namespace install_fixtures;
namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                 \
    do {                                                            \
        ++g_checks;                                                 \
        if (!(cond)) {                                              \
            ++g_failures;                                           \
            std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                           \
    } while (0)

void SetEnv(const char* name, const fs::path& value) {
#ifdef _WIN32
    SetEnvironmentVariableW(fs::path(name).wstring().c_str(), value.wstring().c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

void UnsetEnv(const char* name) {
#ifdef _WIN32
    SetEnvironmentVariableW(fs::path(name).wstring().c_str(), nullptr);
#else
    unsetenv(name);
#endif
}

void ClearEnvironment() {
    for (const char* name : {"RECOMPLAUNCHER", "RECOMPLAUNCHER_DATA", "ALN_PORTABLE_DIR", "APPIMAGE", "ALN_GAME_BUILD"}) {
        UnsetEnv(name);
    }
}

bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string SourceFile(const char* relative) { return Read(fs::path(ALN_SOURCE_DIR) / relative); }

std::vector<std::string> Lines(const std::string& text) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < text.size()) {
        const size_t end = text.find('\n', start);
        lines.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        start = end == std::string::npos ? text.size() : end + 1;
    }
    return lines;
}

void TestDataRootValidation(const fs::path& scratch) {
    std::printf("data root validation\n");
    const fs::path release = scratch / "release";
    const fs::path data = release / "recompdata";
    fs::create_directories(data);
    fs::create_directories(release / "x");
    Write(scratch / "a-file", "x");

    RecompLauncherData found = RecompLauncherDataOf("1", data, release);
    CHECK(found.requested && found.error.empty() && found.root == data);
    CHECK(RecompLauncherDataOf("1", release / "x" / ".." / "recompdata", release).root == data);
    CHECK(!RecompLauncherDataOf("", data, release).requested);
    CHECK(!RecompLauncherDataOf("0", data, release).requested);
    CHECK(!RecompLauncherDataOf("true", data, release).requested);
    CHECK(!RecompLauncherDataOf("1", fs::path(), release).requested);

    const auto refused = [&](const fs::path& path, const char* why) {
        const RecompLauncherData result = RecompLauncherDataOf("1", path, release);
        return result.requested && result.root.empty() && Contains(result.error, why) &&
               Contains(result.error, "RECOMPLAUNCHER_DATA");
    };
    CHECK(refused("recompdata", "absolute"));
    CHECK(refused(scratch / "missing", "existing folder"));
    CHECK(refused(scratch / "a-file", "existing folder"));
    CHECK(refused(release, "program's folder"));
    CHECK(refused(scratch, "program's folder"));
#ifndef _WIN32
    std::error_code ec;
    fs::create_directory_symlink(release, scratch / "link-to-release", ec);
    CHECK(!ec && refused(scratch / "link-to-release", "program's folder"));
    if (!ec) CHECK(fs::remove(scratch / "link-to-release"));
#endif

    // Issue #27: a folder named through a link above it is used by its physical path, which the installer accepts.
    const fs::path linked = scratch / "linked-home";
#ifdef _WIN32
    CHECK(CreateJunction(linked, release));
#else
    fs::create_directory_symlink(release, linked, ec);
    CHECK(!ec);
#endif
    found = RecompLauncherDataOf("1", linked / "recompdata", release);
    CHECK(found.requested && found.error.empty() && found.root == data);
#ifdef _WIN32
    CHECK(RemoveDirectoryW(linked.c_str()));
#else
    CHECK(fs::remove(linked));
#endif
}

void TestResolvedFolders(const fs::path& scratch) {
    std::printf("resolved folders\n");
    ClearEnvironment();
    fs::path exe_dir;
    CHECK(ExecutableDirectory(exe_dir));
    const Paths native = ResolvePaths({}, exe_dir);
    std::string error;
    CHECK(DataRoot(exe_dir, error) == exe_dir && error.empty());
    AlnPaths out{};
    const AlnPathRequest none{};
    CHECK(aln_resolve_paths(&none, &out) == 1);
    CHECK(PathFromUtf8(out.user_dir) == native.user_dir && PathFromUtf8(out.logs_dir) == native.logs_dir);
    CHECK(PathFromUtf8(out.app0) == native.app0);

    // RECOMPLAUNCHER_DATA alone, or RECOMPLAUNCHER without it, is no RecompLauncher start.
    const fs::path data = scratch / "install" / "recompdata";
    fs::create_directories(data);
    SetEnv("RECOMPLAUNCHER_DATA", data);
    CHECK(aln_resolve_paths(&none, &out) == 1 && PathFromUtf8(out.user_dir) == native.user_dir);
    UnsetEnv("RECOMPLAUNCHER_DATA");
    SetEnv("RECOMPLAUNCHER", "1");
    CHECK(aln_resolve_paths(&none, &out) == 1 && PathFromUtf8(out.user_dir) == native.user_dir);

    SetEnv("RECOMPLAUNCHER_DATA", data);
#ifndef _WIN32
    SetEnv("ALN_PORTABLE_DIR", scratch / "portable");
#endif
    out = {};
    CHECK(aln_resolve_paths(&none, &out) == 1);
    CHECK(PathFromUtf8(out.user_dir) == data / "user");
    CHECK(PathFromUtf8(out.logs_dir) == data / "logs");
    CHECK(PathFromUtf8(out.app0).parent_path() == data / "game" / "prepared");
    CHECK(PathFromUtf8(out.image_dir).parent_path() == data / "game" / "image");
    CHECK(DefaultGameRoots(data).prepared == data / "game" / "prepared");
    CHECK(DefaultGameRoots(data).image == data / "game" / "image");
    CHECK(!fs::exists(data / "user") && !fs::exists(data / "game"));
    // Explicit paths still win, and every resolved path is absolute and lexically normalized.
    const std::string relative_user = "elsewhere-user";
    const AlnPathRequest explicit_user{nullptr, nullptr, nullptr, relative_user.c_str(), nullptr};
    CHECK(aln_resolve_paths(&explicit_user, &out) == 1);
    CHECK(PathFromUtf8(out.user_dir) == fs::absolute(relative_user).lexically_normal());
    CHECK(PathFromUtf8(out.user_dir).is_absolute());

    const fs::path absolute_user = scratch / "absolute-user";
    const fs::path absolute_logs = scratch / "absolute-logs";
    const std::string absolute_user_text = absolute_user.string();
    const std::string absolute_logs_text = absolute_logs.string();
    const AlnPathRequest explicit_absolute{nullptr, nullptr, nullptr, absolute_user_text.c_str(),
                                           absolute_logs_text.c_str()};
    CHECK(aln_resolve_paths(&explicit_absolute, &out) == 1);
    CHECK(PathFromUtf8(out.user_dir) == absolute_user.lexically_normal());
    CHECK(PathFromUtf8(out.logs_dir) == absolute_logs.lexically_normal());

    const std::string relative_app0 = "elsewhere-app0";
    const AlnPathRequest explicit_relative_app0{nullptr, nullptr, relative_app0.c_str(), nullptr, nullptr};
    CHECK(aln_resolve_paths(&explicit_relative_app0, &out) == 1);
    CHECK(PathFromUtf8(out.app0) == fs::absolute(relative_app0).lexically_normal());
    CHECK(PathFromUtf8(out.app0).is_absolute());
    CHECK(PathFromUtf8(out.image_dir).is_absolute());

    const fs::path absolute_app0 = scratch / "absolute-app0";
    const std::string absolute_app0_text = absolute_app0.string();
    const AlnPathRequest explicit_absolute_app0{nullptr, nullptr, absolute_app0_text.c_str(), nullptr, nullptr};
    CHECK(aln_resolve_paths(&explicit_absolute_app0, &out) == 1);
    CHECK(PathFromUtf8(out.app0) == absolute_app0.lexically_normal());

    // A folder RecompLauncher names but that cannot be used stops the start; no other folder is used instead.
    SetEnv("RECOMPLAUNCHER_DATA", scratch / "absent");
    out = {};
    CHECK(aln_resolve_paths(&none, &out) == 0);
    CHECK(Contains(out.error, "RECOMPLAUNCHER_DATA") && out.user_dir[0] == '\0');
    CHECK(DataRoot(exe_dir, error).empty() && Contains(error, "existing folder"));
    ClearEnvironment();
    CHECK(aln_resolve_paths(&none, &out) == 1 && PathFromUtf8(out.user_dir) == native.user_dir);
}

void TestUpdaterOwnership() {
    std::printf("updater ownership\n");
    ClearEnvironment();
    CHECK(!RecompLauncherManagesUpdates());
    SetEnv("RECOMPLAUNCHER", "0");
    CHECK(!RecompLauncherManagesUpdates());
    SetEnv("RECOMPLAUNCHER", "1");
    CHECK(RecompLauncherManagesUpdates());
    ClearEnvironment();

    const std::string launcher = SourceFile("launcher/launcher.cpp");
    const size_t gate = launcher.find("if (RecompLauncherManagesUpdates()) {");
    const size_t created = launcher.find("std::make_unique<trg::update::UpdateController>");
    const size_t otherwise = launcher.find("} else {", gate);
    CHECK(gate != std::string::npos && created != std::string::npos && gate < otherwise && otherwise < created);
    CHECK(launcher.find("std::make_unique<trg::update::UpdateController>", created + 1) == std::string::npos);
    CHECK(Contains(launcher, "if (updater_ && result == trg::Result::kNone"));
    CHECK(launcher.find("updater_->StartCheck();") > otherwise);
}

void TestPrepareArguments(const fs::path& scratch) {
    std::printf("prepare arguments\n");
    const std::string game = Utf8(scratch / "Alienation.pkg"), update = Utf8(scratch / "update.pkg");
    PrepareRequest request;
    const auto parse = [&](std::vector<std::string> args) { return ParsePrepareArguments(args, request); };
    CHECK(parse({"--game=" + game}).empty() && request.game == PathFromUtf8(game) && request.update.empty());
    CHECK(parse({"--game=" + game, "--update=" + update}).empty() && request.update == PathFromUtf8(update));
    CHECK(parse({"--game", game, "--update", update}).empty() && request.game == PathFromUtf8(game));
    CHECK(Contains(parse({}), "required"));
    CHECK(Contains(parse({"--update=" + update}), "required"));
    CHECK(Contains(parse({"--game=Alienation.pkg"}), "absolute"));
    CHECK(Contains(parse({"--game="}), "absolute"));
    CHECK(Contains(parse({"--game=" + game, "--game=" + update}), "twice"));
    CHECK(Contains(parse({"--game=" + game, "--launcher"}), "unknown"));
    CHECK(Contains(parse({"--gamex=" + game}), "unknown"));
    CHECK(Contains(parse({"--game"}), "unknown"));

    const std::string loader = SourceFile("src/loader.c");
    const size_t prepare = loader.find("if (argc >= 2 && !strcmp(argv[1], \"--aln-prepare\")) return aln_recomplauncher_prepare");
    CHECK(prepare != std::string::npos && prepare < loader.find("runtime_memory_reserve();") &&
          prepare < loader.find("aln_launcher_run(&launcher)"));
}

struct Prepared {
    int exit_code = -1;
    std::vector<std::string> lines;
};

Prepared Prepare(const fs::path& scratch, const PrepareRequest& request, const GameRoots& roots,
                 std::span<const GameBuild> builds, bool cancel = false) {
    const fs::path log = scratch / "prepare-output.txt";
    std::FILE* out = std::fopen(Utf8(log).c_str(), "w+b");
    Prepared result;
    if (!out) {
        CHECK(out != nullptr);
        return result;
    }
    result.exit_code = RunPrepare(request, roots, [cancel] { return cancel; }, out, builds);
    std::fclose(out);
    result.lines = Lines(Read(log));
    fs::remove(log);
    return result;
}

// Progress lines RecompLauncher can show: "progress <0-1> <text>", never going back, and few of them.
bool WellFormedProgress(const Prepared& prepared) {
    static const std::regex line("^progress (0\\.[0-9]{2}|1\\.00) .*$");
    double last = 0.0;
    int count = 0;
    for (const std::string& text : prepared.lines) {
        if (text.rfind("progress ", 0) != 0) {
            continue;
        }
        if (!std::regex_match(text, line)) {
            return false;
        }
        const double value = std::stod(text.substr(9));
        if (value < last) {
            return false;
        }
        last = value;
        ++count;
    }
    return count > 0 && count < 400;
}

void TestPrepare(const fs::path& scratch) {
    std::printf("headless preparation\n");
    const TestBuilds test;
    const auto builds = test.span();
    const GameBuild& base = builds[0];
    const GameBuild& update = builds[1];
    const fs::path release = scratch / "prepare" / "release";
    const fs::path data = release / "recompdata";
    const GameRoots roots = DefaultGameRoots(data);
    const fs::path copies = scratch / "prepare" / "copies";
    Write(release / "alienation.exe", "program");
    Write(data / "user" / "savedata" / "1" / "CUSA99999" / "SAVE0000" / "data.bin", "save");
    const auto release_files = [&] {
        std::set<std::string> names;
        for (fs::directory_iterator it(release), end; it != end; ++it) names.insert(Utf8(it->path().filename()));
        return names;
    };
    const std::set<std::string> release_before = release_files();
    const auto user_before = Tree(data / "user");

    // A base folder that is already the active installation: nothing is copied, the game stays as it is.
    WritePrepared(roots, base);
    MakeActive(roots, base, 1);
    WriteGameFolder(copies / "base", base);
    auto prepared_before = Tree(roots.prepared);
    Prepared run = Prepare(scratch, {copies / "base", {}}, roots, builds);
    CHECK(run.exit_code == kPrepareOk && WellFormedProgress(run));
    CHECK(!run.lines.empty() && run.lines.back() == "progress 1.00 Already installed");
    CHECK(Tree(roots.prepared) == prepared_before && LastPreparedBuild(roots, builds) == &base);

    // Base and the optional update: both prepared already, the update ends active.
    WritePrepared(roots, update);
    MakeActive(roots, update, 2);
    MakeActive(roots, base, 3);
    WriteSfoOnlyPackage(copies / "update.pkg", FinishedSfo(update));
    run = Prepare(scratch, {copies / "base", copies / "update.pkg"}, roots, builds);
    CHECK(run.exit_code == kPrepareOk && WellFormedProgress(run));
    CHECK(LastPreparedBuild(roots, builds) == &update);
    CHECK(!run.lines.empty() && run.lines.back() == "progress 1.00 Already installed");
    CHECK(std::any_of(run.lines.begin(), run.lines.end(), [](const std::string& l) { return Contains(l, "progress 0.5"); }));

    // The complete package (as an extracted folder) of an installed build only activates it.
    MakeActive(roots, base, 4);
    WriteGameFolder(copies / "complete", update);
    Write(copies / "complete" / "sce_sys" / "param.sfo", PackageSfo(kTestTitle, kTestContent, "gd", "01.00", "01.06"));
    run = Prepare(scratch, {copies / "complete", {}}, roots, builds);
    CHECK(run.exit_code == kPrepareOk && LastPreparedBuild(roots, builds) == &update);

    // Rejected copies change nothing and say why on the last line.
    prepared_before = Tree(roots.prepared);
    const auto image_before = Tree(roots.image);
    const auto rejected = [&](const PrepareRequest& request, int code, const char* last) {
        const Prepared r = Prepare(scratch, request, roots, builds);
        const bool ok = r.exit_code == code && !r.lines.empty() && r.lines.back().rfind(last, 0) == 0;
        if (!ok) {
            std::printf("    exit %d, last line: %s\n", r.exit_code, r.lines.empty() ? "" : r.lines.back().c_str());
        }
        return ok && Tree(roots.prepared) == prepared_before && Tree(roots.image) == image_before &&
               LastPreparedBuild(roots, builds) == &update && !AnyStaging(roots.prepared) && !AnyStaging(roots.image);
    };
    Write(copies / "garbage.pkg", std::string(0x2000, 'x'));
    Write(copies / "not-a-game" / "readme.txt", "x");
    WriteSfoOnlyPackage(copies / "usa.pkg",
                        PackageSfo("CUSA04181", "UP9000-CUSA04181_00-ALIENATIONGAMEUS", "gd", "01.00", "01.00"));
    WriteSfoOnlyPackage(copies / "base.pkg", FinishedSfo(base));
    CHECK(rejected({copies / "update.pkg", {}}, kPrepareRejected, "Game not installed: This is an update package"));
    CHECK(rejected({copies / "garbage.pkg", {}}, kPrepareRejected, "Game not installed: Not a PS4 package"));
    CHECK(rejected({copies / "absent.pkg", {}}, kPrepareRejected, "Game not installed: Package or folder not found"));
    CHECK(rejected({copies / "not-a-game", {}}, kPrepareRejected, "Game not installed: Not a game folder"));
    CHECK(rejected({copies / "usa.pkg", {}}, kPrepareRejected, "Game not installed: Wrong game"));
    // A supported title ID with an unknown executable is never accepted.
    WriteGameFolder(copies / "unknown-eboot", base);
    Write(copies / "unknown-eboot" / "eboot.bin", "some other executable");
    CHECK(rejected({copies / "unknown-eboot", {}}, kPrepareRejected, "Game not installed:"));

    // A refused update leaves the game the first step made ready: the base, never a mix of the two copies.
    const auto update_refused = [&](const fs::path& file, const char* last) {
        MakeActive(roots, update, 5);
        const Prepared r = Prepare(scratch, {copies / "base", file}, roots, builds);
        return r.exit_code == kPrepareRejected && !r.lines.empty() && r.lines.back().rfind(last, 0) == 0 &&
               LastPreparedBuild(roots, builds) == &base && Tree(roots.image) == image_before &&
               !AnyStaging(roots.prepared);
    };
    CHECK(update_refused(copies / "base.pkg", "Update not installed: This is the base game package"));
    CHECK(update_refused(copies / "usa.pkg", "Update not installed: Wrong game"));
    MakeActive(roots, update, 6);

    // A copy that must be installed and fails, or is cancelled, leaves the installed builds exactly as they were.
    WriteGameFolder(copies / "base-again", base);
    CHECK(RemoveTestSubtree(scratch, roots.prepared / base.folder));
    CHECK(RemoveTestSubtree(scratch, roots.image / base.folder));
    prepared_before = Tree(roots.prepared);
    run = Prepare(scratch, {copies / "base-again", {}}, roots, builds);
    CHECK(run.exit_code == kPrepareFailed && WellFormedProgress(run));
    CHECK(!run.lines.empty() && run.lines.back().rfind("Game not installed:", 0) == 0);
    CHECK(Tree(roots.prepared) == prepared_before && !AnyStaging(roots.prepared) && !AnyStaging(roots.image));
    run = Prepare(scratch, {copies / "base-again", {}}, roots, builds, true);
    CHECK(run.exit_code == kPrepareCancelled);
    CHECK(!run.lines.empty() && run.lines.back().rfind("Game cancelled: Installation cancelled", 0) == 0);
    CHECK(Tree(roots.prepared) == prepared_before && !AnyStaging(roots.prepared) && !AnyStaging(roots.image));
    CHECK(LastPreparedBuild(roots, builds) == &update);

    // ALN-R8P4L: base active and a ready complete package in the update's folder: the update step activates it unchanged.
    WritePrepared(roots, base);
    const GamePaths complete = BuildPaths(roots, update);
    Write(complete.app0 / "sce_sys" / "param.sfo", PackageSfo(kTestTitle, kTestContent, "gd", "01.00", "01.06"));
    Write(complete.image_dir / "image.json", std::string("{\"title_id\": \"") + kTestTitle +
                                                 "\", \"app_ver\": \"01.00\", \"eboot_sha256\": \"" + update.eboot_sha256 +
                                                 "\"}");
    MakeActive(roots, update, 7);
    MakeActive(roots, base, 8);
    const auto image_before_complete = Tree(roots.image);
    run = Prepare(scratch, {copies / "base", copies / "update.pkg"}, roots, builds);
    CHECK(run.exit_code == kPrepareOk && LastPreparedBuild(roots, builds) == &update);
    CHECK(!run.lines.empty() && run.lines.back() == "progress 1.00 Already installed");
    CHECK(InstalledProvenance(complete.app0, update) == InstallProvenance::kCompletePackage);
    CHECK(Tree(roots.image) == image_before_complete && !AnyStaging(roots.prepared));

    // Game data stays in the data folder: the release folder and the saves are untouched.
    CHECK(release_files() == release_before);
    CHECK(Tree(data / "user") == user_before);
}

// The settings recomplauncher.json offers: real alienation.ini keys and values, the launcher's defaults, nothing private.
using IniPairs = std::vector<std::pair<std::string, std::string>>;

IniPairs PairsOf(const std::string& object) {
    static const std::regex pair("\"([a-z_]+)\": \"([^\"]*)\"");
    IniPairs pairs;
    for (std::sregex_iterator it(object.begin(), object.end(), pair), end; it != end; ++it) {
        pairs.emplace_back((*it)[1], (*it)[2]);
    }
    return pairs;
}

std::vector<IniPairs> ObjectsAfter(const std::string& manifest, const char* name) {
    const std::regex object(std::string("\"") + name + "\": \\{ ([^}]*) \\}");
    std::vector<IniPairs> objects;
    for (std::sregex_iterator it(manifest.begin(), manifest.end(), object), end; it != end; ++it) {
        objects.push_back(PairsOf((*it)[1]));
    }
    return objects;
}

void TestManifestSettings() {
    std::printf("manifest settings\n");
    const std::string manifest = SourceFile("recomplauncher.json");
    std::set<std::string> keys;
    std::set<IniPairs> choices;
    for (const IniPairs& set : ObjectsAfter(manifest, "set")) {
        choices.insert(set);
        for (const auto& [key, value] : set) {
            keys.insert(key);
            CHECK(IsValidSetting(key, value));
        }
    }
    CHECK(keys == std::set<std::string>({"display_mode", "render_resolution", "aspect_ratio", "vsync", "frame_rate",
                                         "gameplay_frame_rate", "controller_prompts", "skip_intro"}));
    for (const std::string& key : keys) {
        bool managed = false;
        for (const ManagedSetting& setting : ManagedSettings()) {
            managed = managed || setting.key == key;
        }
        CHECK(managed && !IsOnlineSetting(key) && !IsLauncherPlacementSetting(key));
    }
    size_t defaults = 0;
    for (const IniPairs& pairs : ObjectsAfter(manifest, "defaults")) {
        for (const auto& [key, value] : pairs) {
            ++defaults;
            for (const ManagedSetting& setting : ManagedSettings()) {
                if (setting.key == key) {
                    CHECK(setting.default_value == value);
                }
            }
        }
        CHECK(choices.count(pairs) == 1);
    }
    CHECK(defaults == keys.size());

    // ALN-FPS-UI: one Frame rate setting whose choices store both keys, as the launcher's choices do.
    CHECK(!Contains(manifest, "\"id\": \"gameplay_frame_rate\"") && !Contains(manifest, "Gameplay frame rate"));
    CHECK(Contains(manifest, "\"defaults\": { \"gameplay_frame_rate\": \"30\", \"frame_rate\": \"60\" }"));
    for (const aln::frame_rate::Choice& choice : aln::frame_rate::kChoices) {
        const std::string gameplay = std::to_string(choice.gameplay);
        const std::string presented = std::to_string(choice.presented);
        CHECK(choices.count({{"gameplay_frame_rate", gameplay}, {"frame_rate", presented}}) == 1);
        CHECK(Contains(manifest, std::string("{ \"label\": \"") + choice.label +
                                     "\", \"set\": { \"gameplay_frame_rate\": \"" + gameplay + "\", \"frame_rate\": \"" +
                                     presented + "\" } }"));
    }
    size_t frame_rate_choices = 0;
    for (const IniPairs& set : choices) {
        frame_rate_choices += set.size() == 2;
        CHECK(set.size() == 1 || (set[0].first == "gameplay_frame_rate" && set[1].first == "frame_rate"));
    }
    CHECK(frame_rate_choices == std::size(aln::frame_rate::kChoices));
    CHECK(!Contains(manifest, "60 FPS (Original)"));
}

// RecompLauncher edits alienation.ini line by line: the game and the launcher read its values, unrelated lines survive,
// and a launcher save keeps what RecompLauncher wrote.
void TestSettingsRoundTrip(const fs::path& scratch) {
    std::printf("settings round trip\n");
    const fs::path file = scratch / "settings" / "alienation.ini";
    CHECK(aln_gameplay_frame_rate(Utf8(file).c_str()) == ALN_GAMEPLAY_FPS_ORIGINAL);
    Write(file, "# Alienation user settings\nonline_name = Someone\n# a comment of the player\nfsr1 = 1\n"
                "gameplay_frame_rate=60\nframe_rate=120\nskip_intro=1\ncontroller_prompts=xbox\n");
    CHECK(aln_gameplay_frame_rate(Utf8(file).c_str()) == ALN_GAMEPLAY_FPS_ENHANCED);
    CHECK(aln_skip_intro(Utf8(file).c_str()) == 1);
    LauncherSettings settings(file);
    CHECK(settings.Get(kFrameRateKey) == "120");
    CHECK(aln::frame_rate::ChoiceOf(SavedFrameRate(settings)) == aln::frame_rate::Find("120"));
    CHECK(settings.Get(kControllerPromptsKey, kDefaultControllerPrompts) == "xbox");
    settings.Set(kVSyncKey, "0");
    CHECK(settings.Save());
    const std::string saved = Read(file);
    for (const char* line : {"online_name = Someone", "# a comment of the player", "fsr1 = 1", "gameplay_frame_rate=60",
                             "frame_rate=120", "skip_intro=1", "controller_prompts=xbox", "vsync = 0"}) {
        CHECK(Contains(saved, line));
    }
    CHECK(aln_gameplay_frame_rate(Utf8(file).c_str()) == ALN_GAMEPLAY_FPS_ENHANCED);
    Write(file, "gameplay_frame_rate=120\n");
    CHECK(aln_gameplay_frame_rate(Utf8(file).c_str()) == ALN_GAMEPLAY_FPS_ORIGINAL);
}

// ALN-FPS-UI: RecompLauncher shows the choice whose "set" equals the file's two values, a missing key taken from the
// setting's "defaults". For every valid older file that is the choice the launcher shows, or no choice for both.
void TestFrameRateInterpretation(const fs::path& scratch) {
    std::printf("frame rate interpretation\n");
    const std::string manifest = SourceFile("recomplauncher.json");
    static const std::regex labelled("\\{ \"label\": \"([^\"]+)\", \"set\": \\{ ([^}]*) \\} \\}");
    std::vector<std::pair<std::string, IniPairs>> frame_rate_choices;
    for (std::sregex_iterator it(manifest.begin(), manifest.end(), labelled), end; it != end; ++it) {
        IniPairs set = PairsOf((*it)[2]);
        if (set.size() == 2) {
            frame_rate_choices.emplace_back((*it)[1], std::move(set));
        }
    }
    IniPairs defaults;
    for (const IniPairs& pairs : ObjectsAfter(manifest, "defaults")) {
        if (pairs.size() == 2) {
            defaults = pairs;
        }
    }
    CHECK(frame_rate_choices.size() == std::size(aln::frame_rate::kChoices) && defaults.size() == 2);

    const fs::path file = scratch / "interpretation" / "alienation.ini";
    for (const char* text : {"", "skip_intro=1\n", "gameplay_frame_rate=60\n", "gameplay_frame_rate=30\n",
                             "frame_rate=60\n", "frame_rate=30\n", "frame_rate=120\n", "frame_rate=0\n",
                             "gameplay_frame_rate=60\nframe_rate=90\n", "gameplay_frame_rate=60\nframe_rate=30\n",
                             "gameplay_frame_rate=30\nframe_rate=144\n", "frame_rate=240\ngameplay_frame_rate=60\n"}) {
        Write(file, text);
        const trg::TextFileSettings stored(Utf8(file));
        IniPairs view = defaults;
        for (auto& [key, value] : view) {
            if (stored.Has(key)) {
                value = stored.Get(key);
            }
        }
        std::string shown_by_recomplauncher;
        for (const auto& [label, set] : frame_rate_choices) {
            if (set == view) {
                shown_by_recomplauncher = label;
            }
        }
        const aln::frame_rate::Choice* launcher = aln::frame_rate::ChoiceOf(SavedFrameRate(LauncherSettings(file)));
        CHECK(shown_by_recomplauncher == (launcher ? launcher->label : ""));
        if (shown_by_recomplauncher != (launcher ? launcher->label : "")) {
            std::printf("  file \"%s\": RecompLauncher \"%s\", launcher \"%s\"\n", text, shown_by_recomplauncher.c_str(),
                        launcher ? launcher->label : "Custom");
        }
    }
}

} // namespace

// --issue27 runs what issue #27 touches: the data folder and the setup step.
int main(int argc, char** argv) {
    std::srand(unsigned(std::random_device{}()));
    const TestTempDir fixture("aln-recomplauncher");
    const auto& scratch = fixture.path;
    TestDataRootValidation(scratch);
    TestResolvedFolders(scratch);
    TestPrepareArguments(scratch);
    TestPrepare(scratch);
    if (argc < 2 || std::string_view(argv[1]) != "--issue27") {
        TestUpdaterOwnership();
        TestManifestSettings();
        TestSettingsRoundTrip(scratch);
        TestFrameRateInterpretation(scratch);
    }
    ClearEnvironment();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    std::printf("%s\n", g_failures ? "FAILED" : "RecompLauncher tests passed");
    return g_failures ? 1 : 0;
}
