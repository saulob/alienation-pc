#include "test_temp_dir.h"
// Install game and Install update without a window: package identity and kind, the title and version gates, staging,
// failure rollback, version detection and update removal, on synthetic folders and metadata-only packages in a temporary
// folder this test owns. ALN_TEST_PACKAGES names a folder with the player's real packages, which are only read.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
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

#include "addon_install.h"
#include "aln_image_format.h"
#include "install_fixtures.h"
#include "aln_launcher.h"
#include "crypto.h"
#include "dlc_catalog.h"
#include "dlc_view.h"
#include "game_files.h"
#include "game_install.h"
#include "install_source.h"
#include "pkg_extract.h"
#include "utf8.h"

using namespace aln;
using namespace install_fixtures;
namespace fs = std::filesystem;

namespace {

int checks = 0;
int failures = 0;

void RemoveFixtureTree(const fs::path& path, std::error_code& ec) {
    AssertIsolatedTestPath(path);
    if (!RemoveTestSubtree(IsolatedScratchRoot(), path))
        ec = std::make_error_code(std::errc::operation_not_permitted);
}

template <typename... Args>
void RemoveFixtureFile(const fs::path& path, Args&... args) {
    if (path.filename().empty() || HasForbiddenTestSegment(path.filename())) {
        std::fputs("FAIL: unsafe fixture file removal\n", stderr);
        std::exit(2);
    }
    AssertIsolatedTestPath(path.parent_path());
    fs::remove(path, args...);
}

void RenameFixture(const fs::path& source, const fs::path& target) {
    AssertIsolatedTestPath(source);
    AssertIsolatedTestPath(target);
    fs::rename(source, target);
}

#define CHECK(condition) \
    do { \
        ++checks; \
        if (!(condition)) { \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
            ++failures; \
        } \
    } while (0)

const GameBuild& Build(std::string_view folder, std::span<const GameBuild> builds = SupportedBuilds()) {
    for (const GameBuild& build : builds) {
        if (folder == build.folder) return build;
    }
    std::printf("FAIL: no build %.*s\n", int(folder.size()), folder.data());
    std::exit(1);
}

void TestProfile() {
    const auto builds = SupportedBuilds();
    CHECK(builds.size() == 3);
    const GameBuild& eu100 = Build("CUSA00062-1.00");
    const GameBuild& eu106 = Build("CUSA00062-1.06");
    const GameBuild& kr100 = Build("CUSA04430-1.00");
    CHECK(&builds[0] == &eu100);
    CHECK(!IsUpdateBuild(eu100) && !IsUpdateBuild(kr100) && IsUpdateBuild(eu106));
    CHECK(BaseBuildOf(eu106) == &eu100);
    CHECK(BaseBuildOf(eu100) == nullptr && BaseBuildOf(kr100) == nullptr);
    CHECK(BuildKey(eu106) == "CUSA00062-1.06");
    CHECK(std::string(eu106.label) == "CUSA00062 1.06");
    CHECK(std::string(eu106.content_id) == eu100.content_id);
    CHECK(std::string(eu106.folder) != eu100.folder);
    CHECK(std::string(eu106.eboot_sha256) == "c65c18865691d7288055cae70af983aa86898d59936976ef12f5eb033eda7243");
    CHECK(std::string(eu106.eboot_sha256) != eu100.eboot_sha256);
    CHECK(BuildMetadataText(eu106) == "APP_VER 1.06 \xC2\xB7 VERSION 1.00");
    CHECK(BuildMetadataText(eu100) == "APP_VER 1.00 \xC2\xB7 VERSION 1.00");
    // 1.06 has its own verified sites, never 1.00's offsets.
    CHECK(eu106.resolution_sites.size() == 4 && eu106.frame_rate != nullptr);
    CHECK(eu106.frame_rate->offset != eu100.frame_rate->offset);
    CHECK(eu106.resolution_sites[2].offset != eu100.resolution_sites[2].offset);
    CHECK(!RestrictedToNativeResolution(&eu106));
    CHECK(!RestrictedToNativeResolution(&eu100) && eu100.frame_rate != nullptr);
    CHECK(!RestrictedToNativeResolution(&kr100) && kr100.frame_rate != nullptr);
    CHECK(SupportedBuildsText() == "CUSA00062 1.00 \xC2\xB7 EUR, CUSA00062 1.06 \xC2\xB7 EUR and CUSA04430 1.00 \xC2\xB7 ASIA/KR");
    CHECK(BuildDisplayName(kr100) == "CUSA04430 1.00 \xC2\xB7 ASIA/KR");
    for (const GameBuild& build : builds) {
        CHECK(std::string_view(build.region).find("USA") == std::string_view::npos);
    }
    CHECK(SupportedBuildsText().find(" USA") == std::string::npos);
    CHECK(SupportedBuildsText().find("CUSA04181") == std::string::npos);
    // Only 1.06 has a complete package, and it carries no executable of its own: the build's eboot.bin is the proof.
    CHECK(eu100.package_aliases.empty() && kr100.package_aliases.empty() && eu106.package_aliases.size() == 1);
    CHECK(BuildMetadataText(eu106, &eu106.package_aliases[0]) == "APP_VER 1.00 \xC2\xB7 VERSION 1.06");
}

void TestIdentity() {
    const GameBuild& eu100 = Build("CUSA00062-1.00");
    const GameBuild& eu106 = Build("CUSA00062-1.06");
    const GameCheck update = CheckPackageIdentity(PackageSfo(kEurope, kEuropeContent, "gp", "01.06", "01.00"));
    CHECK(update.state == GameFileState::kValid && update.build == &eu106 && update.layer == 1);
    const GameCheck base = CheckPackageIdentity(PackageSfo(kEurope, kEuropeContent, "gd", "01.00", "01.00"));
    CHECK(base.state == GameFileState::kValid && base.build == &eu100 && base.layer == 0);
    // An update must not pass as a base with the same numbers, nor a base as an update.
    CHECK(CheckPackageIdentity(PackageSfo(kEurope, kEuropeContent, "gd", "01.06", "01.00")).state != GameFileState::kValid);
    CHECK(CheckPackageIdentity(PackageSfo(kEurope, kEuropeContent, "gp", "01.00", "01.00")).state != GameFileState::kValid);
    const GameCheck unknown = CheckPackageIdentity(PackageSfo(kEurope, kEuropeContent, "gp", "01.07", "01.00"));
    CHECK(unknown.state == GameFileState::kDifferentVersion && unknown.build == &eu100);
    CHECK(unknown.detail.find("is not part of a supported build") != std::string::npos);
    CHECK(CheckPackageIdentity(PackageSfo(kEurope, "HP9000-CUSA04430_00-ALIENATIONGAMEKR", "gp", "01.06", "01.00")).state !=
          GameFileState::kValid);
    CHECK(CheckPackageIdentity(PackageSfo("CUSA04430", "HP9000-CUSA04430_00-ALIENATIONGAMEKR", "gp", "01.06", "01.00"))
              .state != GameFileState::kValid);

    // The installed game's version comes from its param.sfo, never from a file name.
    CHECK(CheckSfoIdentity(FinishedSfo(eu106)).build == &eu106);
    CHECK(CheckSfoIdentity(FinishedSfo(eu100)).build == &eu100);
    CHECK(CheckSfoIdentity(FinishedSfo(Build("CUSA04430-1.00"))).build == &Build("CUSA04430-1.00"));
    CHECK(CheckSfoIdentity(PackageSfo(kEurope, kEuropeContent, "gp", "01.05", "01.00")).state != GameFileState::kValid);
    CHECK(CheckSfoIdentity(FinishedSfo(eu106)).alias == nullptr);
}

// The complete 1.06 package (gd, APP_VER 01.00, VERSION 01.06) is recognized by its metadata only as
// a candidate: the installer and the readiness check then require 1.06's eboot.bin.
void TestCompletePackageIdentity() {
    const GameBuild& eu106 = Build("CUSA00062-1.06");
    const std::string complete = PackageSfo(kEurope, kEuropeContent, "gd", "01.00", "01.06");
    const GameCheck package = CheckPackageIdentity(complete);
    CHECK(package.state == GameFileState::kValid && package.build == &eu106 && package.layer == 0);
    CHECK(package.alias == &eu106.package_aliases[0]);
    const GameCheck installed = CheckSfoIdentity(complete);
    CHECK(installed.build == &eu106 && installed.alias == &eu106.package_aliases[0]);
    // Only that exact identity: other categories, versions or titles stay unknown.
    CHECK(CheckPackageIdentity(PackageSfo(kEurope, kEuropeContent, "gp", "01.00", "01.06")).state != GameFileState::kValid);
    CHECK(CheckPackageIdentity(PackageSfo(kEurope, kEuropeContent, "gd", "01.00", "01.07")).state != GameFileState::kValid);
    CHECK(CheckPackageIdentity(PackageSfo(kEurope, kEuropeContent, "gd", "01.06", "01.06")).state != GameFileState::kValid);
    CHECK(CheckPackageIdentity(PackageSfo("CUSA04430", "HP9000-CUSA04430_00-ALIENATIONGAMEKR", "gd", "01.00", "01.06"))
              .state != GameFileState::kValid);
    CHECK(CheckPackageIdentity(PackageSfo(kEurope, "EP9000-CUSA00062_00-SOMEOTHERCONTENT", "gd", "01.00", "01.06")).state !=
          GameFileState::kValid);
    CHECK(BuildKey(*package.build) == "CUSA00062-1.06");
}

// The loader's view of a boot image: each build gets its own patch sites; a complete package's image is the build's.
void TestLoaderBuild(const fs::path& scratch) {
    const auto image = [&](const char* name, const char* title, const char* app_ver, const char* sha) {
        const fs::path dir = scratch / "images" / name;
        Write(dir / "image.json", std::string("{\"title_id\": \"") + title + "\", \"app_ver\": \"" + app_ver +
                                      "\", \"eboot_sha256\": \"" + sha + "\"}");
        return Utf8(dir);
    };
    const GameBuild& eu100 = Build("CUSA00062-1.00");
    const GameBuild& eu106 = Build("CUSA00062-1.06");
    AlnGameBuild found{};
    CHECK(aln_game_build(image("106", kEurope, "01.06", eu106.eboot_sha256).c_str(), &found) == 1);
    CHECK(std::string(found.label) == "CUSA00062 1.06" && std::string(found.version) == "1.06");
    CHECK(found.resolution_site_count == 4 && found.frame_rate == eu106.frame_rate);
    CHECK(found.resolution_sites == eu106.resolution_sites.data());
    found = {};
    CHECK(aln_game_build(image("complete", kEurope, "01.00", eu106.eboot_sha256).c_str(), &found) == 1);
    CHECK(std::string(found.version) == "1.06" && found.frame_rate == eu106.frame_rate);
    found = {};
    CHECK(aln_game_build(image("100", kEurope, "01.00", eu100.eboot_sha256).c_str(), &found) == 1);
    CHECK(std::string(found.version) == "1.00" && found.resolution_site_count == 4 && found.frame_rate != nullptr);
    CHECK(found.frame_rate == eu100.frame_rate);
    // A 1.00 executable named as 1.06 is no supported build, so nothing is patched; the executable decides.
    CHECK(aln_game_build(image("mixed", kEurope, "01.06", eu100.eboot_sha256).c_str(), &found) == 0);
    CHECK(aln_game_build(image("other", kEurope, "01.07", eu106.eboot_sha256).c_str(), &found) == 0);
}

void TestStageUpdateKeepsBase(const fs::path& scratch) {
    const fs::path base = scratch / "stage" / "base", update = scratch / "stage" / "update",
                   staged = scratch / "stage" / "staged";
    Write(base / "eboot.bin", "base eboot");
    Write(base / "video" / "intro.mp4", "base video");
    Write(base / "stream.dat", "base stream");
    Write(base / "sce_sys" / "param.sfo", "base sfo");
    Write(update / "eboot.bin", "update eboot");
    Write(update / "stream.dat", "update stream");
    Write(update / "Navmeshes" / "a.navmesh", "update navmesh");
    Write(update / "sce_sys" / "param.sfo", "update sfo");

    CHECK(StageUpdate(base, update, staged).ok());
    CHECK(Read(staged / "eboot.bin") == "update eboot");
    CHECK(Read(staged / "stream.dat") == "update stream");
    CHECK(Read(staged / "Navmeshes" / "a.navmesh") == "update navmesh");
    CHECK(Read(staged / "video" / "intro.mp4") == "base video");
    CHECK(Read(staged / "sce_sys" / "param.sfo") == "update sfo");
    // The staged files are links into the base: a replaced one must not have written through.
    CHECK(Read(base / "eboot.bin") == "base eboot");
    CHECK(Read(base / "stream.dat") == "base stream");
    CHECK(Read(base / "sce_sys" / "param.sfo") == "base sfo");
    CHECK(!fs::exists(base / "Navmeshes"));
}

// Install update and Install game refuse, from the package's param.sfo and before anything is written, the wrong kind,
// another title's update, a foreign or unknown package and malformed metadata.
void TestPackageGates(const fs::path& scratch) {
    const fs::path root = scratch / "gates";
    const GameRoots roots{root / "prepared", root / "image"};
    const fs::path packages = root / "packages";
    const GameBuild& eu100 = Build("CUSA00062-1.00");
    const GameBuild& eu106 = Build("CUSA00062-1.06");
    const GameBuild& kr100 = Build("CUSA04430-1.00");
    InstallStandIn(roots, eu100);
    InstallStandIn(roots, kr100);
    Write(root / "user" / "savedata" / "CUSA00062" / "SAVE0000" / "data.bin", "save");
    Write(root / "user" / "alienation.ini", "[launcher]\n");
    MakeActive(roots, kr100, 1);
    MakeActive(roots, eu100, 2);

    // Package names say nothing: identity comes from the metadata alone.
    const fs::path update = packages / "random-name-a.pkg", base = packages / "random-name-b.pkg";
    WriteSfoOnlyPackage(update, FinishedSfo(eu106));
    WriteSfoOnlyPackage(base, FinishedSfo(eu100));
    const auto attempt = [&](const fs::path& file, PackageKind kind) {
        InstallHooks hooks;
        hooks.expected = kind;
        return InstallFromPackage(file, roots, hooks);
    };
    std::map<std::string, fs::file_time_type> prepared_before, image_before, user_before;
    const auto snapshot = [&] {
        prepared_before = Tree(roots.prepared);
        image_before = Tree(roots.image);
        user_before = Tree(root / "user");
    };
    snapshot();
    const auto unchanged = [&](const GameBuild* active) {
        CHECK(Tree(roots.prepared) == prepared_before);
        CHECK(Tree(roots.image) == image_before);
        CHECK(Tree(root / "user") == user_before);
        CHECK(LastPreparedBuild(roots) == active);
        CHECK(!fs::exists(BuildPaths(roots, eu106).app0));
        CHECK(!AnyStaging(roots.prepared) && !AnyStaging(roots.image));
    };

    // The matching update passes every gate and reaches the base check (the stand-in base is not a real game).
    InstallResult result = attempt(update, PackageKind::kUpdate);
    CHECK(result.status == InstallStatus::kUpdateNeedsBase);
    CHECK(result.recognition.find("is CUSA00062 1.06 (update, APP_VER 1.06") != std::string::npos);
    CHECK(result.recognition.find("laid over CUSA00062 1.00") != std::string::npos);
    CHECK(result.recognition.find("random-name-a.pkg") != std::string::npos);
    unchanged(&eu100);

    CHECK(attempt(base, PackageKind::kUpdate).status == InstallStatus::kExpectedUpdatePackage);
    CHECK(attempt(update, PackageKind::kBase).status == InstallStatus::kExpectedBasePackage);
    CHECK(attempt(update, PackageKind::kAny).status == InstallStatus::kUpdateNeedsBase);
    unchanged(&eu100);

    // The complete 1.06 package is a complete game: Install update refuses it as such, and Install game reaches its executable
    // check (this stand-in carries no files, so it stops there with nothing written).
    const fs::path complete_package = packages / "Alienation-1.06-complete.pkg";
    WriteSfoOnlyPackage(complete_package, PackageSfo(kEurope, kEuropeContent, "gd", "01.00", "01.06"));
    result = attempt(complete_package, PackageKind::kUpdate);
    CHECK(result.status == InstallStatus::kExpectedUpdatePackage && result.complete_package);
    CHECK(DescribeInstall(result).title == "This is a complete game package");
    CHECK(result.recognition.find("is CUSA00062 1.06 \xC2\xB7 EUR (complete package, APP_VER 1.00 \xC2\xB7 VERSION 1.06") !=
          std::string::npos);
    CHECK(result.recognition.find(eu106.eboot_sha256) != std::string::npos);
    result = attempt(complete_package, PackageKind::kBase);
    CHECK(!result.ok() && result.complete_package && result.build == nullptr);
    unchanged(&eu100);

    // An update of another title than the active game's is refused, even when its base is installed too.
    MakeActive(roots, kr100, 3);
    snapshot();
    result = attempt(update, PackageKind::kUpdate);
    CHECK(result.status == InstallStatus::kUpdateForOtherTitle);
    CHECK(result.update_title_id == "CUSA00062" && result.installed_title_id == "CUSA04430");
    CHECK(DescribeInstall(result).title == "This update is for CUSA00062, but the installed game is CUSA04430");
    unchanged(&kr100);
    MakeActive(roots, eu100, 4);
    snapshot();

    const fs::path other = packages / "other.pkg", unknown = packages / "unknown.pkg", truncated = packages / "short.pkg",
                   garbage = packages / "garbage.pkg", bad_sfo = packages / "bad-sfo.pkg";
    WriteSfoOnlyPackage(other, PackageSfo("CUSA00001", "UP0000-CUSA00001_00-OTHERGAME0000000", "gp", "01.06", "01.00"));
    WriteSfoOnlyPackage(unknown, PackageSfo(kEurope, kEuropeContent, "gp", "01.07", "01.00"));
    WriteSfoOnlyPackage(truncated, FinishedSfo(eu106), 4096);
    WriteSfoOnlyPackage(bad_sfo, "not a param.sfo");
    Write(garbage, std::string(0x2000, 'x'));
    CHECK(attempt(other, PackageKind::kUpdate).status == InstallStatus::kWrongGame);
    result = attempt(unknown, PackageKind::kUpdate);
    CHECK(result.status == InstallStatus::kWrongVersion);
    CHECK(DescribeInstall(result).text.find("CUSA00062 1.06") != std::string::npos);
    CHECK(attempt(truncated, PackageKind::kUpdate).status == InstallStatus::kIncomplete);
    CHECK(attempt(bad_sfo, PackageKind::kUpdate).status == InstallStatus::kWrongGame);
    CHECK(attempt(garbage, PackageKind::kUpdate).status == InstallStatus::kNotPackage);
    CHECK(attempt(packages / "absent.pkg", PackageKind::kUpdate).status == InstallStatus::kSourceMissing);
    unchanged(&eu100);

    // A package inside the port's own game folders is refused before it is read.
    const fs::path inside = BuildPaths(roots, eu100).app0 / "copy.pkg";
    WriteSfoOnlyPackage(inside, FinishedSfo(eu106));
    CHECK(attempt(inside, PackageKind::kUpdate).status == InstallStatus::kOverlapping);
    RemoveFixtureFile(inside);

    CHECK(RefusedPackageKind(InstallStatus::kExpectedBasePackage) && RefusedPackageKind(InstallStatus::kExpectedUpdatePackage));
    CHECK(!RefusedPackageKind(InstallStatus::kUpdateForOtherTitle) && !RefusedPackageKind(InstallStatus::kInstalled));
    CHECK(DescribeInstall(InstallStatus::kUpdateNeedsBase).text.find("same title ID") != std::string::npos);
    std::error_code ec;
    RemoveFixtureTree(root, ec);
}

// Install update never goes back to an older update than the active one.
void TestOlderUpdate(const fs::path& scratch) {
    const TestBuilds test;
    const auto builds = test.span();
    const fs::path root = scratch / "older";
    const GameRoots roots{root / "prepared", root / "image"};
    for (const GameBuild& build : builds) InstallStandIn(roots, build);
    const auto attempt = [&](const GameBuild& build) {
        const fs::path file = root / "packages" / (std::string(build.folder) + ".pkg");
        WriteSfoOnlyPackage(file, FinishedSfo(build));
        InstallHooks hooks;
        hooks.expected = PackageKind::kUpdate;
        return InstallFromPackage(file, roots, hooks, builds);
    };
    MakeActive(roots, builds[0], 1);
    MakeActive(roots, builds[1], 2);
    MakeActive(roots, builds[2], 3);
    const auto before = Tree(roots.prepared);
    InstallResult result = attempt(builds[1]);
    CHECK(result.status == InstallStatus::kOlderUpdate);
    CHECK(result.installed_label == "CUSA99999 1.08");
    CHECK(DescribeInstall(result).title == "A newer update is installed: CUSA99999 1.08");
    CHECK(Tree(roots.prepared) == before && LastPreparedBuild(roots, builds) == &builds[2]);
    // Newer than or the same as the active update, or over the base, it passes on (to the base check here).
    CHECK(attempt(builds[2]).status == InstallStatus::kUpdateNeedsBase);
    MakeActive(roots, builds[1], 4);
    CHECK(attempt(builds[2]).status == InstallStatus::kUpdateNeedsBase);
    MakeActive(roots, builds[0], 5);
    CHECK(attempt(builds[1]).status == InstallStatus::kUpdateNeedsBase);
    std::error_code ec;
    RemoveFixtureTree(root, ec);
}

// A failed or cancelled installation leaves the installed game, its boot image and the user's files exactly as they
// were, and no staging folder behind.
void TestFailedInstallKeepsGame(const fs::path& scratch) {
    const TestBuilds test;
    const auto builds = test.span();
    const fs::path root = scratch / "failed";
    const GameRoots roots{root / "prepared", root / "image"};
    const GameBuild& base = builds[0];
    const GameBuild& update = builds[1];
    WritePrepared(roots, base);
    const GamePaths target = BuildPaths(roots, update);
    Write(target.app0 / kPreparedMarker, "{\"version\": \"1.06\", \"scope\": \"full\"}");
    Write(target.app0 / "keep.txt", "the installed game");
    Write(target.image_dir / "boot.bin", "the installed image");
    Write(root / "user" / "savedata" / "CUSA99999" / "SAVE0000" / "data.bin", "save");
    MakeActive(roots, base, 1);
    MakeActive(roots, update, 2);
    const fs::path source = root / "source";
    WriteGameFolder(source, update);
    const auto prepared_before = Tree(roots.prepared), image_before = Tree(roots.image), user_before = Tree(root / "user"),
               source_before = Tree(source);
    const auto unchanged = [&] {
        CHECK(Read(target.app0 / "keep.txt") == "the installed game");
        CHECK(Read(target.image_dir / "boot.bin") == "the installed image");
        CHECK(Tree(roots.prepared) == prepared_before);
        CHECK(Tree(roots.image) == image_before);
        CHECK(Tree(root / "user") == user_before);
        CHECK(Tree(source) == source_before);
        CHECK(!AnyStaging(roots.prepared) && !AnyStaging(roots.image));
    };

    InstallHooks hooks;
    hooks.expected = PackageKind::kUpdate;
    hooks.replace_active = true;
    // The synthetic executable is no real program, so the boot image cannot be built: the last step before the swap.
    InstallResult result = InstallFromFolder(source, roots, hooks, builds);
    CHECK(result.status == InstallStatus::kPrepareFailed);
    unchanged();

    hooks.progress = [](uint64_t, uint64_t) { return false; };
    result = InstallFromFolder(source, roots, hooks, builds);
    CHECK(result.status == InstallStatus::kCancelled);
    unchanged();

    // A folder of its own files that the installer did not write is never replaced.
    RemoveFixtureFile(target.app0 / kPreparedMarker);
    hooks.progress = nullptr;
    CHECK(InstallFromFolder(source, roots, hooks, builds).status == InstallStatus::kForeignFolder);
    CHECK(Read(target.app0 / "keep.txt") == "the installed game");
    std::error_code ec;
    RemoveFixtureTree(root, ec);
}

// Selecting an installed version activates it; the active build and its version come from the installed metadata; Remove
// update returns to the base without touching it or the user's files.
void TestVersionRefreshAndRemoval(const fs::path& scratch) {
    const TestBuilds test;
    const auto builds = test.span();
    const fs::path root = scratch / "refresh";
    const GameRoots roots{root / "prepared", root / "image"};
    const GameBuild& base = builds[0];
    const GameBuild& update = builds[1];
    WritePrepared(roots, base);
    WritePrepared(roots, update);
    const GamePaths base_paths = BuildPaths(roots, base), update_paths = BuildPaths(roots, update);
    Write(base_paths.app0 / "stream.dat", "base data");
    std::error_code ec;
    fs::create_hard_link(base_paths.app0 / "stream.dat", update_paths.app0 / "stream.dat", ec);
    const bool linked = !ec;
    Write(root / "user" / "savedata" / "CUSA99999" / "SAVE0000" / "data.bin", "save");
    Write(root / "user" / "alienation.ini", "[launcher]\n");
    const auto user_before = Tree(root / "user");
    const fs::path dlc = root / "addcont" / "CUSA99999" / "ANTESTADDON00001";
    Write(dlc / "sce_sys" / "param.sfo", "dlc metadata");
    Write(dlc / ".aln_addon", "EP9000-CUSA99999_00-ANTESTADDON00001\n");
    const auto dlc_before = Tree(root / "addcont");
    MakeActive(roots, update, 1);
    MakeActive(roots, base, 2);
    CHECK(CheckGameFiles(base_paths, builds).state == GameFileState::kValid);
    CHECK(CheckGameFiles(update_paths, builds).state == GameFileState::kValid);
    CHECK(LastPreparedBuild(roots, builds) == &base);

    const fs::path update_source = root / "source-106", base_source = root / "source-100";
    WriteGameFolder(update_source, update);
    WriteGameFolder(base_source, base);
    InstallHooks hooks;
    hooks.expected = PackageKind::kUpdate;
    hooks.replace_active = true;
    InstallResult result = InstallFromFolder(update_source, roots, hooks, builds);
    CHECK(result.status == InstallStatus::kActivated && result.build == &update);
    CHECK(LastPreparedBuild(roots, builds) == &update);
    const GamePaths active = ActiveBuildPaths(roots, builds);
    const GameCheck check = CheckGameFiles(active, builds);
    CHECK(check.state == GameFileState::kValid && check.build == &update);
    CHECK(BuildMetadataText(*check.build) == "APP_VER 1.06 \xC2\xB7 VERSION 1.00");
    CHECK(Tree(root / "addcont") == dlc_before);
    CHECK(InstalledGameName(check.state, check.build) == "PS4 CUSA99999 1.06 \xC2\xB7 Test");

    hooks.replace_active = false;
    CHECK(InstallFromFolder(update_source, roots, hooks, builds).status == InstallStatus::kUpToDate);
    // The base stays detectable and can be made active again with Install game.
    hooks.expected = PackageKind::kBase;
    result = InstallFromFolder(base_source, roots, hooks, builds);
    CHECK(result.status == InstallStatus::kActivated && result.build == &base);
    CHECK(LastPreparedBuild(roots, builds) == &base);
    hooks.expected = PackageKind::kUpdate;
    CHECK(InstallFromFolder(update_source, roots, hooks, builds).status == InstallStatus::kActivated);

    CHECK(InstalledUpdatesOf(roots, kTestTitle, builds).size() == 1);
    CHECK(RemoveInstalledUpdate(roots, base, builds).status == RemoveStatus::kNotUpdate);
    const RemoveAllResult removed = RemoveInstalledUpdatesOf(roots, kTestTitle, builds);
    CHECK(removed.ok() && removed.removed == 1 && removed.base_selected);
    CHECK(!fs::exists(update_paths.app0) && !fs::exists(update_paths.image_dir));
    CHECK(LastPreparedBuild(roots, builds) == &base);
    CHECK(CheckGameFiles(base_paths, builds).state == GameFileState::kValid);
    CHECK(Read(base_paths.app0 / "stream.dat") == "base data");
    CHECK(Tree(root / "user") == user_before);
    CHECK(Tree(root / "addcont") == dlc_before && Read(dlc / ".aln_addon") == "EP9000-CUSA99999_00-ANTESTADDON00001\n");
    CHECK(InstalledUpdatesOf(roots, kTestTitle, builds).empty());
    CHECK(RemoveInstalledUpdate(roots, update, builds).status == RemoveStatus::kNotInstalled);
    if (!linked) {
        std::printf("skipped: hard links unavailable in %s\n", Utf8(scratch).c_str());
    }

    // What an interrupted removal left aside never counts as installed and is finished later.
    const fs::path aside = roots.prepared / (std::string(update.folder) + ".removing");
    Write(aside / "sce_sys" / "param.sfo", FinishedSfo(update));
    Write(aside / kPreparedMarker, "{\"version\": \"1.06\", \"scope\": \"full\"}");
    CHECK(InstalledUpdatesOf(roots, kTestTitle, builds).empty());
    CHECK(FinishInterruptedRemovals(roots, builds));
    CHECK(!fs::exists(aside));

    // A folder that holds another build is not removed as this update.
    WritePrepared(roots, update);
    Write(update_paths.app0 / "sce_sys" / "param.sfo", FinishedSfo(builds[2]));
    CHECK(RemoveInstalledUpdate(roots, update, builds).status == RemoveStatus::kForeignFolder);
    CHECK(fs::exists(update_paths.app0 / "eboot.bin"));
    RemoveFixtureTree(root, ec);
}

// A complete package folder installs with Install game as the build it completes, only with that build's executable; installed, it is
// the build itself, not an update laid over a base, so Remove update leaves it alone.
void TestCompletePackageInstall(const fs::path& scratch) {
    const TestBuilds test;
    const auto builds = test.span();
    const fs::path root = scratch / "complete_package";
    const GameRoots roots{root / "prepared", root / "image"};
    const GameBuild& update = builds[1];
    const std::string complete_sfo = PackageSfo(kTestTitle, kTestContent, "gd", "01.00", "01.06");
    const fs::path source = root / "source";
    WriteGameFolder(source, update);
    Write(source / "sce_sys" / "param.sfo", complete_sfo);
    const GameCheck tree = CheckGameTree(source, builds);
    CHECK(tree.state == GameFileState::kValid && tree.build == &update && tree.alias == &update.package_aliases[0]);

    InstallHooks hooks;
    hooks.expected = PackageKind::kUpdate;
    InstallResult result = InstallFromFolder(source, roots, hooks, builds);
    CHECK(result.status == InstallStatus::kExpectedUpdatePackage && result.complete_package);
    // Install game takes it; the synthetic executable cannot become a boot image, the last step before the swap.
    hooks.expected = PackageKind::kBase;
    result = InstallFromFolder(source, roots, hooks, builds);
    CHECK(result.status == InstallStatus::kPrepareFailed);
    CHECK(!fs::exists(BuildPaths(roots, update).app0) && !AnyStaging(roots.prepared));

    // The same metadata with another executable is an unknown complete package, refused with its identity.
    Write(source / "eboot.bin", TestBuilds::Eboot("1.00"));
    CHECK(CheckGameTree(source, builds).state == GameFileState::kDifferentVersion);
    result = InstallFromFolder(source, roots, hooks, builds);
    CHECK(result.status == InstallStatus::kUnsupportedBuild);
    const auto logged = [&](const std::string& text) {
        return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                           [&](const std::string& line) { return line.find(text) != std::string::npos; });
    };
    CHECK(!result.diagnostics.empty() && result.diagnostics.front() == "UNSUPPORTED ALIENATION BUILD DIAGNOSTICS BEGIN" &&
          result.diagnostics.back() == "UNSUPPORTED ALIENATION BUILD DIAGNOSTICS END");
    CHECK(logged("APP_VER: 01.00 | VERSION: 01.06 | CATEGORY: gd"));
    CHECK(logged("received eboot.bin SHA-256: " + Sha256(TestBuilds::Eboot("1.00"))));
    CHECK(logged("verdict: same metadata as CUSA99999 1.06"));
    CHECK(!fs::exists(BuildPaths(roots, update).app0));

    // Installed from the complete package: valid as the build, with the complete package's own metadata in its boot image report.
    const GamePaths paths = BuildPaths(roots, update);
    WritePrepared(roots, update);
    Write(paths.app0 / "sce_sys" / "param.sfo", complete_sfo);
    Write(paths.image_dir / "image.json", std::string("{\"title_id\": \"") + kTestTitle +
                                              "\", \"app_ver\": \"01.00\", \"eboot_sha256\": \"" + update.eboot_sha256 + "\"}");
    const GameCheck installed = CheckGameFiles(paths, builds);
    CHECK(installed.state == GameFileState::kValid && installed.build == &update && installed.alias != nullptr);
    CHECK(InstalledPackageAlias(paths.app0, update) == &update.package_aliases[0]);
    CHECK(InstalledUpdatesOf(roots, kTestTitle, builds).empty());
    CHECK(RemoveInstalledUpdate(roots, update, builds).status == RemoveStatus::kNotUpdate);
    const RemoveAllResult removed = RemoveInstalledUpdatesOf(roots, kTestTitle, builds);
    CHECK(removed.ok() && removed.removed == 0);
    CHECK(fs::exists(paths.app0 / "eboot.bin") && fs::exists(paths.image_dir / "boot.bin"));
    // Installed over the official packages instead, it is an update again.
    Write(paths.app0 / "sce_sys" / "param.sfo", FinishedSfo(update));
    CHECK(InstalledPackageAlias(paths.app0, update) == nullptr);
    CHECK(InstalledUpdatesOf(roots, kTestTitle, builds).size() == 1);
    std::error_code ec;
    RemoveFixtureTree(root, ec);
}

// The installation's provenance decides the update actions, whatever the runtime build: an update laid over its base is
// up to date when applied again and can be removed; a complete package of the same build already contains it, refuses it
// before anything is written and has no update to remove. The launcher asks every installation to replace a ready game.
void TestInstallLineage(const fs::path& scratch) {
    const TestBuilds test;
    const auto builds = test.span();
    const fs::path root = scratch / "lineage";
    const GameRoots roots{root / "prepared", root / "image"};
    const GameBuild& base = builds[0];
    const GameBuild& update = builds[1];
    const std::string complete_sfo = PackageSfo(kTestTitle, kTestContent, "gd", "01.00", "01.06");
    const fs::path update_source = root / "source-106", complete_source = root / "source-complete";
    WriteGameFolder(update_source, update);
    WriteGameFolder(complete_source, update);
    Write(complete_source / "sce_sys" / "param.sfo", complete_sfo);
    const auto attempt = [&](const fs::path& source, PackageKind kind, bool replace) {
        InstallHooks hooks;
        hooks.expected = kind;
        hooks.replace_active = replace;
        return InstallFromFolder(source, roots, hooks, builds);
    };
    const auto snapshot = [&] { return std::make_pair(Tree(roots.prepared), Tree(roots.image)); };

    // Official base, then the official update: it passes every gate (the synthetic executable stops at the boot image).
    WritePrepared(roots, base);
    MakeActive(roots, base, 1);
    CHECK(InstalledProvenance(BuildPaths(roots, base).app0, base) == InstallProvenance::kBasePackage);
    CHECK(attempt(update_source, PackageKind::kUpdate, true).status == InstallStatus::kPrepareFailed);

    // The update laid over the base and active: the same update again is up to date, nothing is re-applied.
    const GamePaths paths = BuildPaths(roots, update);
    WritePrepared(roots, update);
    MakeActive(roots, update, 2);
    CHECK(InstalledProvenance(paths.app0, update) == InstallProvenance::kUpdateLayers);
    auto before = snapshot();
    InstallResult result = attempt(update_source, PackageKind::kUpdate, true);
    CHECK(result.status == InstallStatus::kUpToDate && snapshot() == before);
    CHECK(InstalledUpdatesOf(roots, kTestTitle, builds).size() == 1);

    // The complete package in the build's folder: the official update is already contained, refused as such and not as older.
    Write(paths.app0 / "sce_sys" / "param.sfo", complete_sfo);
    CHECK(InstalledProvenance(paths.app0, update) == InstallProvenance::kCompletePackage);
    CHECK(CheckGameFiles(paths, builds).state == GameFileState::kValid);
    before = snapshot();
    result = attempt(update_source, PackageKind::kUpdate, true);
    CHECK(result.status == InstallStatus::kAlreadyContainsUpdate && result.contained_version == "1.06");
    CHECK(DescribeInstall(result).title == "This game already contains version 1.06");
    CHECK(snapshot() == before);
    // With the base active, the ready complete package is activated as it is: nothing copied, nothing refused.
    MakeActive(roots, base, 3);
    result = attempt(update_source, PackageKind::kUpdate, true);
    CHECK(result.status == InstallStatus::kActivated && result.installed_complete_package && result.build == &update);
    CHECK(DescribeInstall(result).title == "Version 1.06 activated");
    CHECK(LastPreparedBuild(roots, builds) == &update);
    CHECK(snapshot().first.size() == before.first.size());
    MakeActive(roots, update, 4);

    // No update layer to remove, so no way back to the base through Remove update: the complete package stays the build.
    CHECK(InstalledUpdatesOf(roots, kTestTitle, builds).empty());
    const RemoveAllResult removed = RemoveInstalledUpdatesOf(roots, kTestTitle, builds);
    CHECK(removed.ok() && removed.removed == 0 && LastPreparedBuild(roots, builds) == &update);
    CHECK(CheckGameFiles(paths, builds).state == GameFileState::kValid);

    // Install game with the complete package again: up to date, or the launcher's reinstall, which leaves it as it was on failure.
    CHECK(attempt(complete_source, PackageKind::kBase, false).status == InstallStatus::kUpToDate);
    CHECK(attempt(complete_source, PackageKind::kBase, true).status == InstallStatus::kPrepareFailed);
    CHECK(InstalledProvenance(paths.app0, update) == InstallProvenance::kCompletePackage);
    CHECK(LastPreparedBuild(roots, builds) == &update && !AnyStaging(roots.prepared));

    // Another title's game is refused before anything is written.
    const fs::path foreign = root / "source-foreign";
    WriteGameFolder(foreign, update);
    Write(foreign / "sce_sys" / "param.sfo",
          PackageSfo("CUSA99998", "EP9000-CUSA99998_00-ALIENATIONTEST00", "gp", "01.06", "01.00"));
    before = snapshot();
    CHECK(!attempt(foreign, PackageKind::kUpdate, true).ok() && snapshot() == before);
    std::error_code ec;
    RemoveFixtureTree(root, ec);
}

void WriteCompletePackage(const GameRoots& roots, const GameBuild& build) {
    const GamePaths paths = BuildPaths(roots, build);
    WritePrepared(roots, build);
    Write(paths.app0 / "sce_sys" / "param.sfo", PackageSfo(kTestTitle, kTestContent, "gd", "01.00", "01.06"));
    Write(paths.image_dir / "image.json", std::string("{\"title_id\": \"") + kTestTitle +
                                              "\", \"app_ver\": \"01.00\", \"eboot_sha256\": \"" + build.eboot_sha256 + "\"}");
}

fs::path Suffixed(const fs::path& dir, const char* suffix) {
    return dir.parent_path() / (Utf8(dir.filename()) + suffix);
}

// ALN-R8P4L: 1.00 active with a ready complete 1.06 in the update's folder (the reported state), and every way between the
// versions: activate without copying, replace only when confirmed, go back, refusals, and DLC following the active
// version. Saves, settings and DLC files are never touched.
void TestVersionManagement(const fs::path& scratch) {
    const TestBuilds test;
    const auto builds = test.span();
    const fs::path root = scratch / "versions";
    const GameRoots roots{root / "prepared", root / "image"};
    const GameBuild& base = builds[0];
    const GameBuild& update = builds[1];
    const GamePaths base_paths = BuildPaths(roots, base), update_paths = BuildPaths(roots, update);
    const fs::path update_source = root / "source-106", update_package = root / "update.pkg";
    WriteGameFolder(update_source, update);
    WriteSfoOnlyPackage(update_package, FinishedSfo(update));
    Write(root / "user" / "savedata" / "CUSA99999" / "SAVE0000" / "data.bin", "save");
    Write(root / "user" / "alienation.ini", "[launcher]\n");
    const DlcProfile& dlc = *std::find_if(DlcCatalog().begin(), DlcCatalog().end(),
                                          [](const DlcProfile& profile) { return !profile.bundle; });
    const fs::path addon_root = AddonRoot(roots, dlc.title_id);
    CHECK(!addon_root.empty());
    if (addon_root.empty()) {
        return;
    }
    const fs::path dlc_dir = addon_root / dlc.label;
    Write(dlc_dir / "sce_sys" / "param.sfo", Sfo({{"CATEGORY", "ac"}, {"TITLE_ID", dlc.title_id}, {"CONTENT_ID", dlc.content_id},
                                                  {"TITLE", dlc.friendly_name}, {"VERSION", "01.00"}}));
    Write(dlc_dir / ".aln_addon", std::string(dlc.content_id) + "\n");
    const auto user_before = Tree(root / "user");
    const auto dlc_before = Tree(root / "addcont");
    const auto attempt = [&](const fs::path& source, bool replace_complete_package, bool cancel = false) {
        InstallHooks hooks;
        hooks.expected = PackageKind::kUpdate;
        hooks.replace_active = true;
        hooks.replace_complete_package = replace_complete_package;
        if (cancel) {
            hooks.progress = [](uint64_t, uint64_t) { return false; };
        }
        return InstallGame(source, roots, hooks, builds);
    };
    const auto snapshot = [&] { return std::make_pair(Tree(roots.prepared), Tree(roots.image)); };
    const auto dlc_row = [&](const DlcPageView& view) {
        const auto row = std::find_if(view.rows.begin(), view.rows.end(), [&](const DlcRowView& r) { return r.profile == &dlc; });
        return row == view.rows.end() ? DlcItemState::kNotInstalled : row->state;
    };
    // The test table's versions are the real CUSA00062 ones, so the DLC page is asked about the real build of that version.
    const auto dlc_view = [&] {
        const GameCheck check = CheckGameFiles(ActiveBuildPaths(roots, builds), builds);
        const GameBuild& real = Build("CUSA00062-" + std::string(check.build ? check.build->version : "none"));
        return BuildDlcPageView(check.state, &real, roots);
    };

    // 1. Base 1.00 without update.
    WritePrepared(roots, base);
    MakeActive(roots, base, 1);
    std::vector<InstalledBuild> installed = InstalledBuilds(roots, builds);
    CHECK(installed.size() == 1 && installed[0].build == &base && installed[0].active && installed[0].has_image &&
          installed[0].provenance == InstallProvenance::kBasePackage);
    CHECK(InstalledUpdatesOf(roots, kTestTitle, builds).empty());
    CHECK(ActivateInstalledBuild(roots, base, builds).status == InstallStatus::kUpToDate);
    CHECK(ActivateInstalledBuild(roots, update, builds).status == InstallStatus::kIncomplete);
    CHECK(LastPreparedBuild(roots, builds) == &base);
    DlcPageView view = dlc_view();
    CHECK(!view.can_install && dlc_row(view) == DlcItemState::kInactive && view.card_detail == "DLC requires game update 1.06");

    // 2. The reported state: a ready complete 1.06 prepared earlier, 1.00 active.
    WriteCompletePackage(roots, update);
    MakeActive(roots, update, 2);
    MakeActive(roots, base, 3);
    installed = InstalledBuilds(roots, builds);
    CHECK(installed.size() == 2 && installed[1].build == &update && !installed[1].active && installed[1].has_image &&
          installed[1].provenance == InstallProvenance::kCompletePackage);
    CHECK(InstalledUpdatesOf(roots, kTestTitle, builds).empty());

    // 3. Install update activates the installed 1.06: only its marker's time changes, nothing is copied.
    auto before = snapshot();
    InstallResult result = attempt(update_source, false);
    CHECK(result.status == InstallStatus::kActivated && result.installed_complete_package && result.build == &update);
    CHECK(LastPreparedBuild(roots, builds) == &update);
    auto after = snapshot();
    const std::string marker = std::string(update.folder) + "/" + kPreparedMarker;
    CHECK(after.second == before.second && after.first.size() == before.first.size());
    for (const auto& [name, time] : before.first) {
        CHECK(after.first.count(name) == 1 && (name == marker || after.first[name] == time));
    }
    CHECK(InstalledProvenance(update_paths.app0, update) == InstallProvenance::kCompletePackage);
    view = dlc_view();
    CHECK(view.can_install && view.active_in_runtime && dlc_row(view) == DlcItemState::kInstalled);

    // An active complete package already contains the update: refused, nothing to remove.
    before = snapshot();
    result = attempt(update_package, false);
    CHECK(result.status == InstallStatus::kAlreadyContainsUpdate && result.installed_complete_package);
    CHECK(snapshot() == before);
    const RemoveAllResult kept = RemoveInstalledUpdatesOf(roots, kTestTitle, builds);
    CHECK(kept.ok() && kept.removed == 0 && LastPreparedBuild(roots, builds) == &update && snapshot() == before);

    // Switching back to 1.00 and to 1.06 again copies nothing; DLC goes inactive with its files kept, then active again.
    CHECK(ActivateInstalledBuild(roots, base, builds).status == InstallStatus::kActivated);
    CHECK(LastPreparedBuild(roots, builds) == &base);
    view = dlc_view();
    CHECK(!view.can_install && !view.active_in_runtime && dlc_row(view) == DlcItemState::kInactive);
    CHECK(Tree(root / "addcont") == dlc_before);
    result = ActivateInstalledBuild(roots, update, builds);
    CHECK(result.status == InstallStatus::kActivated && result.installed_complete_package);
    CHECK(DescribeInstall(result).title == "Version 1.06 activated");
    CHECK(dlc_row(dlc_view()) == DlcItemState::kInstalled);
    // The ASIA/KR base never gets European DLC.
    CHECK(!BuildDlcPageView(GameFileState::kValid, &Build("CUSA04430-1.00"), roots).can_install);

    // 5. Replacing the complete package needs the confirmation flag; it passes every gate and stages, and a failure in
    // the staged build (the synthetic executable cannot become a boot image), a cancellation or a missing base leaves
    // the complete package as it was.
    before = snapshot();
    result = attempt(update_source, true);
    CHECK(result.status == InstallStatus::kPrepareFailed);
    CHECK(snapshot() == before && !AnyStaging(roots.prepared) && !AnyStaging(roots.image));
    CHECK(attempt(update_source, true, true).status == InstallStatus::kCancelled);
    CHECK(snapshot() == before && !AnyStaging(roots.prepared) && !AnyStaging(roots.image));
    CHECK(!attempt(update_package, true).ok() && snapshot() == before);
    CHECK(InstalledProvenance(update_paths.app0, update) == InstallProvenance::kCompletePackage);
    CHECK(LastPreparedBuild(roots, builds) == &update);

    // A complete package that is not ready is never activated or silently replaced.
    CHECK(ActivateInstalledBuild(roots, base, builds).status == InstallStatus::kActivated);
    RemoveFixtureFile(update_paths.image_dir / "boot.bin");
    installed = InstalledBuilds(roots, builds);
    CHECK(installed.size() == 2 && !installed[1].has_image);
    before = snapshot();
    result = attempt(update_source, false);
    CHECK(result.status == InstallStatus::kCompletePackageNeedsReplace && result.installed_complete_package);
    CHECK(DescribeInstall(result).title == "The installed complete package is not ready");
    CHECK(!ActivateInstalledBuild(roots, update, builds).ok());
    CHECK(snapshot() == before && LastPreparedBuild(roots, builds) == &base);

    // 11/12. Another title's update and an update with an unknown executable are refused before any change.
    const fs::path foreign = root / "source-foreign", invalid = root / "source-invalid";
    WriteGameFolder(foreign, update);
    Write(foreign / "sce_sys" / "param.sfo", PackageSfo("CUSA99998", "EP9000-CUSA99998_00-ALIENATIONTEST00", "gp", "01.06", "01.00"));
    WriteGameFolder(invalid, update);
    Write(invalid / "eboot.bin", "some other executable");
    CHECK(!attempt(foreign, false).ok() && !attempt(invalid, false).ok() && !attempt(invalid, true).ok());
    CHECK(snapshot() == before);

    // 6/7. An update laid over the base is removed only while the base can be returned to, then the base is active.
    WritePrepared(roots, update);
    MakeActive(roots, update, 11);
    CHECK(InstalledUpdatesOf(roots, kTestTitle, builds).size() == 1);
    RenameFixture(base_paths.image_dir / "boot.bin", root / "boot.bin.aside");
    before = snapshot();
    RemoveAllResult removed = RemoveInstalledUpdatesOf(roots, kTestTitle, builds);
    CHECK(removed.base_missing && !removed.ok() && removed.removed == 0 && snapshot() == before);
    RenameFixture(root / "boot.bin.aside", base_paths.image_dir / "boot.bin");
    const std::string own_sfo = Read(update_paths.app0 / "sce_sys" / "param.sfo");
    const auto sfo_time = fs::last_write_time(update_paths.app0 / "sce_sys" / "param.sfo");
    Write(update_paths.app0 / "sce_sys" / "param.sfo", "another game's");
    before = snapshot();
    removed = RemoveInstalledUpdatesOf(roots, kTestTitle, builds);
    CHECK(!removed.ok() && removed.foreign && removed.removed == 0 && snapshot() == before);
    Write(update_paths.app0 / "sce_sys" / "param.sfo", own_sfo);
    fs::last_write_time(update_paths.app0 / "sce_sys" / "param.sfo", sfo_time);
    removed = RemoveInstalledUpdatesOf(roots, kTestTitle, builds);
    CHECK(removed.ok() && !removed.foreign && removed.removed == 1 && removed.base_selected);
    CHECK(!fs::exists(update_paths.app0) && !fs::exists(update_paths.image_dir));
    CHECK(CheckGameFiles(base_paths, builds).state == GameFileState::kValid && LastPreparedBuild(roots, builds) == &base);
    CHECK(dlc_row(dlc_view()) == DlcItemState::kInactive);

    // 18. Saves, settings and DLC files are untouched by all of it.
    CHECK(Tree(root / "user") == user_before && Tree(root / "addcont") == dlc_before);
    std::error_code ec;
    RemoveFixtureTree(root, ec);
}

// ALN-R8P4L: an installation stopped during its swap leaves the previous installation, or the finished new one, never a mix.
void TestInterruptedInstallRecovery(const fs::path& scratch) {
    const TestBuilds test;
    const auto builds = test.span();
    const fs::path root = scratch / "interrupted";
    const GameRoots roots{root / "prepared", root / "image"};
    const GameBuild& base = builds[0];
    const GamePaths paths = BuildPaths(roots, base);
    const fs::path app0_backup = Suffixed(paths.app0, ".install-backup"), app0_stage = Suffixed(paths.app0, ".install-temp");
    const fs::path image_backup = Suffixed(paths.image_dir, ".install-backup");
    const fs::path image_stage = Suffixed(paths.image_dir, ".install-temp");
    Write(root / "other" / "keep.txt", "not managed");
    const auto ready = [&] {
        return CheckGameFiles(paths, builds).state == GameFileState::kValid && !AnyStaging(roots.prepared) &&
               !AnyStaging(roots.image) && Read(root / "other" / "keep.txt") == "not managed";
    };

    // Stopped after the installed game was moved aside: it is put back.
    WritePrepared(roots, base);
    Write(paths.app0 / "stream.dat", "old");
    RenameFixture(paths.app0, app0_backup);
    WriteGameFolder(app0_stage, base);
    CHECK(FinishInterruptedInstalls(roots, builds));
    CHECK(ready() && Read(paths.app0 / "stream.dat") == "old");

    // The new game in place but not its image: the previous installation is put back whole.
    RenameFixture(paths.app0, app0_backup);
    WriteGameFolder(paths.app0, base);
    Write(paths.app0 / "stream.dat", "new");
    Write(image_stage / "boot.bin", "new image");
    CHECK(FinishInterruptedInstalls(roots, builds));
    CHECK(ready() && Read(paths.app0 / "stream.dat") == "old" && Read(paths.image_dir / "boot.bin") == "boot");

    // Both swapped, only the backups left: the new installation stays.
    RenameFixture(paths.app0, app0_backup);
    RenameFixture(paths.image_dir, image_backup);
    WritePrepared(roots, base);
    Write(paths.app0 / "stream.dat", "new");
    CHECK(FinishInterruptedInstalls(roots, builds));
    CHECK(ready() && Read(paths.app0 / "stream.dat") == "new");

    // Extraction leftovers alone are cleared; the installation is not touched.
    const auto prepared_before = Tree(paths.app0);
    Write(Suffixed(paths.app0, ".install-update") / "eboot.bin", "partial");
    Write(app0_stage / "eboot.bin", "partial");
    CHECK(FinishInterruptedInstalls(roots, builds));
    CHECK(ready() && Tree(paths.app0) == prepared_before && !fs::exists(Suffixed(paths.app0, ".install-update")));
    std::error_code ec;
    RemoveFixtureTree(root, ec);
}

// ALN-R8P4L: files held open by another program stop a removal, a staging or an activation before anything changes.
void TestLockedFiles(const fs::path& scratch) {
#ifdef _WIN32
    const TestBuilds test;
    const auto builds = test.span();
    const fs::path root = scratch / "locked";
    const GameRoots roots{root / "prepared", root / "image"};
    const GameBuild& base = builds[0];
    const GameBuild& update = builds[1];
    const auto lock = [](const fs::path& file) {
        return CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    };
    const auto snapshot = [&] { return std::make_pair(Tree(roots.prepared), Tree(roots.image)); };
    WritePrepared(roots, base);
    WritePrepared(roots, update);
    MakeActive(roots, base, 1);
    MakeActive(roots, update, 2);

    auto before = snapshot();
    HANDLE held = lock(BuildPaths(roots, update).app0 / "eboot.bin");
    CHECK(held != INVALID_HANDLE_VALUE);
    const RemoveAllResult removed = RemoveInstalledUpdatesOf(roots, kTestTitle, builds);
    CloseHandle(held);
    CHECK(!removed.ok() && !removed.foreign && removed.removed == 0 && snapshot() == before && LastPreparedBuild(roots, builds) == &update);

    WriteCompletePackage(roots, update);
    MakeActive(roots, update, 3);
    const fs::path source = root / "source-106";
    WriteGameFolder(source, update);
    Write(Suffixed(BuildPaths(roots, update).app0, ".install-temp") / "held.bin", "held");
    before = snapshot();
    held = lock(Suffixed(BuildPaths(roots, update).app0, ".install-temp") / "held.bin");
    InstallHooks hooks;
    hooks.expected = PackageKind::kUpdate;
    hooks.replace_complete_package = true;
    const InstallResult staged = InstallFromFolder(source, roots, hooks, builds);
    CloseHandle(held);
    CHECK(staged.status == InstallStatus::kWriteFailed && snapshot() == before);
    CHECK(InstalledProvenance(BuildPaths(roots, update).app0, update) == InstallProvenance::kCompletePackage);

    held = lock(BuildPaths(roots, base).app0 / kPreparedMarker);
    const InstallResult activated = ActivateInstalledBuild(roots, base, builds);
    CloseHandle(held);
    CHECK(!activated.ok() && LastPreparedBuild(roots, builds) == &update);
    std::error_code ec;
    RemoveFixtureTree(root, ec);
#else
    (void)scratch;
    std::printf("skipped: locked files are a Windows sharing mode\n");
#endif
}

// Install game and Reinstall game share the same dropdown for PKG and extracted folder sources.
void TestInstallSource() {
    int files = 0, folders = 0;
    std::string file_title, folder_title, patterns;
    SourceChoosers choosers;
    choosers.file = [&](const std::string& title, const std::vector<trg::FileFilter>& filters) {
        ++files;
        file_title = title;
        patterns = filters.empty() ? std::string() : filters.front().patterns;
        return std::string("C:/games/alienation.pkg");
    };
    choosers.folder = [&](const std::string& title) {
        ++folders;
        folder_title = title;
        return std::string("E:/Alienation-extracted");
    };
    CHECK(ChooseInstallSource(InstallSource::kPackage, choosers) == "C:/games/alienation.pkg");
    CHECK(files == 1 && folders == 0 && patterns == "*.pkg;*.PKG");
    CHECK(file_title == "Select your Alienation base game package");
    CHECK(ChooseInstallSource(InstallSource::kFolder, choosers) == "E:/Alienation-extracted");
    CHECK(files == 1 && folders == 1);
    CHECK(folder_title == "Select your Alienation extracted game folder");
    choosers.file = [](const std::string&, const std::vector<trg::FileFilter>&) { return std::string(); };
    choosers.folder = [](const std::string&) { return std::string(); };
    CHECK(ChooseInstallSource(InstallSource::kPackage, choosers).empty());
    CHECK(ChooseInstallSource(InstallSource::kFolder, choosers).empty());
    CHECK(ChooseInstallSource(InstallSource::kFolder, {}).empty() && ChooseInstallSource(InstallSource::kPackage, {}).empty());
    CHECK(std::string(InstallSourceLabel(InstallSource::kPackage)) == "From PKG...");
    CHECK(std::string(InstallSourceLabel(InstallSource::kFolder)) == "From extracted folder...");
    CHECK(std::string(kInstallStartLabel) == "Checking the game files...");
    CHECK(DescribeInstall(InstallStatus::kOverlapping).text.find("extracted game folder") != std::string::npos);

    const fs::path launcher_dir = fs::path(ALN_SOURCE_DIR) / "launcher";
    const std::string launcher = Read(launcher_dir / "launcher.cpp");
    const auto count = [](const std::string& text, const std::string& part) {
        size_t found = 0;
        for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++found;
        return found;
    };
    CHECK(count(launcher, "Tr(\"Reinstall game...\")") == 1 && count(launcher, "ui.AccentButton(\"Install game...\")") == 1);
    CHECK(count(launcher, "InstallSourceMenu(clicked);") == 1);
    CHECK(launcher.find("for (const InstallSource source : {InstallSource::kPackage, InstallSource::kFolder})") !=
          std::string::npos);
    CHECK(launcher.find("BrowseAndInstall(PackageKind::kBase, *chosen);") != std::string::npos);
    CHECK(launcher.find("BrowseAndInstall(PackageKind::kUpdate)") != std::string::npos);
    CHECK(launcher.find("trg::BrowseForFile(title, filters)") != std::string::npos);
    CHECK(launcher.find("trg::BrowseForFolder(title)") != std::string::npos);
    CHECK(launcher.find("browser_.Open(paths_.app0.parent_path().parent_path().parent_path(), source);") != std::string::npos);
    CHECK(launcher.find("StartInstall(ChooseInstallSource(source, choosers), kind);") != std::string::npos);
    CHECK(launcher.find("kInstallStartLabel,") != std::string::npos);
    CHECK(launcher.find("\"Checking the package...\"") == std::string::npos);
    CHECK(count(launcher, "InstallGame(source, roots, hooks)") == 1);
    CHECK(launcher.find("hooks.expected = kind;") != std::string::npos);
    CHECK(launcher.find("const InstallMessage message = DescribeInstall(*outcome);") != std::string::npos);
    CHECK(launcher.find("DescribeInstall(outcome->status)") == std::string::npos);
    CHECK(launcher.find("RemoveInstalledUpdatesOf(") != std::string::npos);
    CHECK(launcher.find("SetStatus(DescribeRemoval(removed)") != std::string::npos);
    CHECK(launcher.find("FinishInterruptedRemovals(") != std::string::npos);
    CHECK(launcher.find("FinishInterruptedInstalls(") != std::string::npos);
    CHECK(launcher.find("ActivateInstalledBuild(") != std::string::npos);
    CHECK(launcher.find("hooks.replace_complete_package = replace_complete_package;") != std::string::npos);
    CHECK(launcher.find("installed_builds_ = InstalledBuilds(") != std::string::npos);
    CHECK(launcher.find("OtherProcessRunning(") != std::string::npos);

    const std::string browser = Read(launcher_dir / "package_browser.cpp");
    CHECK(browser.find("Select this folder") != std::string::npos && browser.find("kFolderTitle") != std::string::npos);
    const size_t help_at = launcher.find("std::string GameFilesHelp()");
    CHECK(help_at != std::string::npos);
    const std::string help = launcher.substr(help_at, 700);
    for (const char* part : {"PKG", "extracted game folder", "eboot.bin, sce_module and sce_sys",
                             "Reinstalling keeps your saves and settings"}) {
        CHECK(help.find(part) != std::string::npos);
    }
}

void TestExtractedFolderInstallAndReinstall(const fs::path& scratch) {
    const TestBuilds test;
    const auto builds = test.span();
    const GameBuild& base = builds[0];
    const GameBuild& update = builds[1];

    const fs::path root = scratch / "folder-install";
    const GameRoots roots{root / "prepared", root / "image"};
    const fs::path user = root / "user";
    Write(user / "savedata" / kTestTitle / "SAVE0000" / "data.bin", "save-data");
    Write(user / "profile" / "player.dat", "profile-data");
    Write(user / "trophies" / "trophies.json", "{\"unlocked\": [1]}");
    Write(user / "alienation.ini", "[launcher]\nlanguage=en\n");
    Write(user / "gamecontrollerdb.txt", "03000000,TestPad,a:b0,\n");
    Write(user / "online.ini", "identity=test-id\n");
    Write(root / "cache" / "shaders.bin", "shader-cache");

    const fs::path source = root / "extracted-base";
    WriteGameFolder(source, base);
    const auto source_before = Tree(source);
    const auto user_before = Tree(user);
    const auto cache_before = Tree(root / "cache");
    const auto untouched = [&] {
        return Tree(user) == user_before && Tree(root / "cache") == cache_before && !AnyStaging(roots.prepared) &&
               !AnyStaging(roots.image);
    };

    const auto install = [&](const fs::path& from, const InstallHooks& hooks = {}) {
        return InstallGame(from, roots, hooks, builds);
    };

    // Directory dispatches to InstallFromFolder, file to InstallFromPackage.
    fs::create_directories(root / "empty-dir");
    CHECK(install(root / "empty-dir").status == InstallStatus::kNotGameFolder);
    Write(root / "bad.pkg", "not a package");
    CHECK(install(root / "bad.pkg").status == InstallStatus::kNotPackage);

    // Initial install from extracted folder: stages, hard-links on same drive, cleans staging when boot image fails.
    std::vector<std::string> phases;
    uintmax_t most_links = 0;
    InstallHooks watch;
    watch.expected = PackageKind::kBase;
    watch.phase = [&](const char* text) { phases.emplace_back(text); };
    watch.progress = [&](uint64_t, uint64_t) {
        std::error_code ec;
        most_links = std::max(most_links, fs::hard_link_count(source / "sce_discmap.plt", ec));
        return true;
    };
    CHECK(install(source, watch).status == InstallStatus::kPrepareFailed);
    CHECK(phases.size() >= 2 && phases[0] == "Checking the game folder..." && phases[1] == "Copying the game files...");
    CHECK(untouched() && Tree(source) == source_before);
    Write(root / "link-probe", "x");
    std::error_code link_ec;
    fs::create_hard_link(root / "link-probe", root / "link-probe-2", link_ec);
    if (!link_ec) {
        CHECK(most_links == 2);
        CHECK(fs::hard_link_count(source / "sce_discmap.plt") == 1);
    }

    // Cancellation mid-copy leaves nothing behind.
    InstallHooks cancel;
    cancel.expected = PackageKind::kBase;
    cancel.progress = [](uint64_t, uint64_t) { return false; };
    CHECK(install(source, cancel).status == InstallStatus::kCancelled);
    CHECK(untouched());

    // Merged 1.06 extracted folder (complete game tree) is accepted by Install game (kBase).
    const fs::path merged_106 = root / "extracted-106";
    WriteGameFolder(merged_106, update);
    InstallHooks base_hooks;
    base_hooks.expected = PackageKind::kBase;
    CHECK(install(merged_106, base_hooks).status == InstallStatus::kPrepareFailed);
    CHECK(untouched());

    // Supported regional versions (EUR 1.00, EUR 1.06, ASIA/KR 1.00) validate their own required files.
    const GameBuild& kr = Build("CUSA04430-1.00");
    const std::string kr_eboot = "synthetic-kr-eboot";
    const std::string kr_sha = Sha256(kr_eboot);
    const std::vector<GameBuild> kr_builds = {{
        kr.title_id, kr.content_id, kr.version, kr.folder, kr_sha.c_str(), kr.data_files, kr.label, kr.region, kr.layers,
        kr.resolution_sites, kr.frame_rate, kr.package_aliases,
    }};
    const fs::path kr_source = root / "extracted-kr";
    WriteGameFolder(kr_source, kr_builds[0]);
    for (const char* name : kr_builds[0].data_files) {
        Write(kr_source / name, std::string("data ") + name);
    }
    Write(kr_source / "eboot.bin", kr_eboot);
    CHECK(InstallGame(kr_source, roots, base_hooks, kr_builds).status == InstallStatus::kPrepareFailed);
    RemoveFixtureFile(kr_source / "video" / "splash_SIE.mp4");
    CHECK(InstallGame(kr_source, roots, base_hooks, kr_builds).status == InstallStatus::kIncomplete);

    // Invalid extracted folders: missing eboot, missing param.sfo, missing module, missing data, foreign eboot,
    // unsupported title ID, wrong game, unsupported version.
    const std::string saved_eboot = Read(source / "eboot.bin");
    const std::string saved_sfo = Read(source / "sce_sys" / "param.sfo");
    RemoveFixtureFile(source / "eboot.bin");
    CHECK(install(source, base_hooks).status == InstallStatus::kNotGameFolder);
    Write(source / "eboot.bin", saved_eboot);
    RemoveFixtureFile(source / "sce_sys" / "param.sfo");
    CHECK(install(source, base_hooks).status == InstallStatus::kNotGameFolder);
    Write(source / "sce_sys" / "param.sfo", saved_sfo);
    RemoveFixtureFile(source / "sce_module" / "libc.prx");
    CHECK(install(source, base_hooks).status == InstallStatus::kIncomplete);
    Write(source / "sce_module" / "libc.prx", "module");
    RemoveFixtureFile(source / "sce_discmap.plt");
    CHECK(install(source, base_hooks).status == InstallStatus::kIncomplete);
    Write(source / "sce_discmap.plt", "discmap");
    Write(source / "eboot.bin", "modified-eboot");
    const InstallStatus bad_eboot = install(source, base_hooks).status;
    CHECK(bad_eboot == InstallStatus::kUnsupportedBuild || bad_eboot == InstallStatus::kWrongVersion);
    Write(source / "eboot.bin", saved_eboot);
    Write(source / "sce_sys" / "param.sfo",
          PackageSfo("CUSA04181", "UP9000-CUSA04181_00-ALIENATIONGAMEUS", "gd", "01.00", "01.00"));
    const InstallStatus usa = install(source, base_hooks).status;
    CHECK(usa == InstallStatus::kWrongGame || usa == InstallStatus::kUnsupportedBuild);
    Write(source / "sce_sys" / "param.sfo",
          PackageSfo("CUSA00001", "UP0000-CUSA00001_00-OTHERGAME0000000", "gd", "01.00", "01.00"));
    CHECK(install(source, base_hooks).status == InstallStatus::kWrongGame);
    Write(source / "sce_sys" / "param.sfo", PackageSfo(kTestTitle, kTestContent, "gd", "01.07", "01.00"));
    const InstallStatus wrong_ver = install(source, base_hooks).status;
    CHECK(wrong_ver == InstallStatus::kWrongVersion || wrong_ver == InstallStatus::kUnsupportedBuild);
    Write(source / "sce_sys" / "param.sfo", saved_sfo);
    CHECK(untouched());

    // Staging, backup, removal, image, nested-subdirectory and ancestor folders are refused before reading.
    const GamePaths target = BuildPaths(roots, base);
    const fs::path nested = target.app0 / "nested";
    const auto refuse = [&](const fs::path& unsafe, InstallStatus expected) {
        Write(unsafe / "eboot.bin", saved_eboot);
        Write(unsafe / "sce_sys" / "param.sfo", saved_sfo);
        CHECK(install(unsafe, base_hooks).status == expected);
        std::error_code rm_ec;
        RemoveFixtureFile(unsafe / "eboot.bin", rm_ec);
        RemoveFixtureTree(unsafe / "sce_sys", rm_ec);
    };
    for (const fs::path& temporary : {Suffixed(target.app0, ".install-temp"), Suffixed(target.app0, ".install-backup"),
                                      Suffixed(target.app0, ".install-update"), Suffixed(target.app0, ".removing"),
                                      Suffixed(target.image_dir, ".install-temp"), Suffixed(target.image_dir, ".install-backup")}) {
        refuse(temporary, InstallStatus::kTemporarySource);
    }
    for (const fs::path& own : {target.image_dir, roots.prepared, roots.image, root, nested}) {
        refuse(own, InstallStatus::kOverlapping);
    }
    std::error_code rm_ec;
    for (const fs::path& leftover : {Suffixed(target.app0, ".install-temp"), Suffixed(target.app0, ".install-backup"),
                                     Suffixed(target.app0, ".install-update"), Suffixed(target.app0, ".removing"),
                                     target.image_dir, Suffixed(target.image_dir, ".install-temp"),
                                     Suffixed(target.image_dir, ".install-backup"), nested, target.app0}) {
        RemoveFixtureTree(leftover, rm_ec);
    }

    // A symlink source is refused.
    const fs::path symlink_source = root / "symlink-source";
    fs::create_directory_symlink(source, symlink_source, rm_ec);
    if (!rm_ec) {
        CHECK(install(symlink_source, base_hooks).status == InstallStatus::kSourceLink);
        RemoveFixtureFile(symlink_source, rm_ec);
    }

    // Installation from a complete folder inside game/extracted succeeds up to boot image build.
    const fs::path extracted_in_game = root / "extracted" / base.folder;
    WriteGameFolder(extracted_in_game, base);
    CHECK(install(extracted_in_game, base_hooks).status == InstallStatus::kPrepareFailed);
    CHECK(untouched());

    // Reinstallation from external folder, exact current prepared directory, canonical alias, and another prepared build.
    WritePrepared(roots, base);
    Write(target.app0 / kPreparedMarker, "{\"version\": \"1.00\", \"scope\": \"full\"}");
    Write(target.app0 / "sentinel.bin", "sentinel-payload-100");
    const std::string sentinel_hash = Sha256(Read(target.app0 / "sentinel.bin"));
    Write(root / "addcont" / kTestTitle / "ANTESTADDON00001" / ".aln_addon", "EP9000-CUSA99999_00-ANTESTADDON00001\n");
    const auto dlc_before = Tree(root / "addcont");
    MakeActive(roots, base, 1);
    auto game_before = Tree(target.app0);
    auto image_before = Tree(target.image_dir);
    CHECK(install(source, base_hooks).status == InstallStatus::kUpToDate);

    InstallHooks reinstall = base_hooks;
    reinstall.replace_active = true;
    CHECK(install(source, reinstall).status == InstallStatus::kPrepareFailed);
    CHECK(Tree(target.app0) == game_before && Tree(target.image_dir) == image_before);
    CHECK(Sha256(Read(target.app0 / "sentinel.bin")) == sentinel_hash && Tree(root / "addcont") == dlc_before);
    CHECK(untouched());

    // Reinstallation using the exact current prepared directory (and canonical alias) stages, hard-links, and preserves
    // the working installation on failure or cancellation.
    std::vector<std::string> self_phases;
    uintmax_t self_links = 0;
    InstallHooks self_watch = reinstall;
    self_watch.phase = [&](const char* text) { self_phases.emplace_back(text); };
    self_watch.progress = [&](uint64_t, uint64_t) {
        std::error_code ec;
        self_links = std::max(self_links, fs::hard_link_count(target.app0 / "sentinel.bin", ec));
        return true;
    };
    CHECK(install(target.app0, self_watch).status == InstallStatus::kPrepareFailed);
    CHECK(self_phases.size() >= 2 && self_phases[0] == "Checking the game folder..." &&
          self_phases[1] == "Copying the game files...");
    if (!link_ec) {
        CHECK(self_links == 2);
        CHECK(fs::hard_link_count(target.app0 / "sentinel.bin") == 1);
    }
    CHECK(Tree(target.app0) == game_before && Tree(target.image_dir) == image_before);
    CHECK(Sha256(Read(target.app0 / "sentinel.bin")) == sentinel_hash && Tree(root / "addcont") == dlc_before);
    CHECK(untouched());

    InstallHooks self_cancel = reinstall;
    self_cancel.progress = [](uint64_t, uint64_t) { return false; };
    CHECK(install(target.app0, self_cancel).status == InstallStatus::kCancelled);
    CHECK(Tree(target.app0) == game_before && Tree(target.image_dir) == image_before);
    CHECK(Sha256(Read(target.app0 / "sentinel.bin")) == sentinel_hash);
    CHECK(untouched());

    // Canonical path alias to the exact current prepared directory (prepared/./CUSA99999-1.00 and prepared/x/../CUSA99999-1.00).
    CHECK(install(roots.prepared / "." / base.folder, reinstall).status == InstallStatus::kPrepareFailed);
    fs::create_directory(roots.prepared / "alias-dir");
    CHECK(install(roots.prepared / "alias-dir" / ".." / base.folder, reinstall).status == InstallStatus::kPrepareFailed);
    CHECK(Tree(target.app0) == game_before && Tree(target.image_dir) == image_before && untouched());

    // Pending staging leftovers are recovered before reinstalling from the current prepared directory.
    Write(Suffixed(target.app0, ".install-temp") / "stale.tmp", "stale");
    CHECK(install(target.app0, reinstall).status == InstallStatus::kPrepareFailed);
    CHECK(!fs::exists(Suffixed(target.app0, ".install-temp")));
    CHECK(Tree(target.app0) == game_before && Tree(target.image_dir) == image_before && untouched());

    // Selecting another supported prepared build inside game/prepared activates it without copying and preserves both builds.
    const GamePaths other_target = BuildPaths(roots, update);
    WritePrepared(roots, update);
    MakeActive(roots, update, 0);
    const InstallResult switched = install(other_target.app0, reinstall);
    CHECK(switched.status == InstallStatus::kActivated && switched.build == &update);
    CHECK(LastPreparedBuild(roots, builds) == &update);
    CHECK(Tree(target.app0) == game_before && Tree(root / "addcont") == dlc_before && untouched());
    MakeActive(roots, update, 2);
    MakeActive(roots, base, 3);
    game_before = Tree(target.app0);
    image_before = Tree(target.image_dir);

    // Reinstallation from PKG with replace_active also preserves the existing installation and user data on failure.
    const fs::path pkg = root / "base.pkg";
    WriteSfoOnlyPackage(pkg, FinishedSfo(base));
    CHECK(!install(pkg, reinstall).ok());
    CHECK(Tree(target.app0) == game_before && Tree(target.image_dir) == image_before);
    CHECK(untouched());

    RemoveFixtureTree(root, rm_ec);
}

void TestUnsafeDestinationPaths(const fs::path& scratch) {
    const TestBuilds test;
    const auto builds = test.span();
    const GameBuild& base = builds[0];
    const GameBuild& update = builds[1];

    const fs::path root = scratch / "unsafe-dest";
    const fs::path source_dir = root / "source";
    const fs::path source_pkg = root / "source.pkg";
    WriteGameFolder(source_dir, base);
    WriteSfoOnlyPackage(source_pkg, FinishedSfo(base));

    const fs::path fake_repo = root / "fake-repo";
    fs::create_directories(fake_repo / ".git");
    const fs::path fake_claude = root / "fake-claude";
    fs::create_directories(fake_claude / ".claude");
    const fs::path valid_image = root / "valid-image";
    const fs::path valid_prepared = root / "valid-prepared";
    const fs::path nested_image = valid_prepared / "nested-image";

    const std::vector<GameRoots> bad_roots = {
        {{}, valid_image},
        {valid_prepared, {}},
        {fs::path("."), valid_image},
        {scratch.root_path(), valid_image},
        {valid_prepared, scratch.root_path()},
        {valid_prepared, valid_prepared},
        {valid_prepared, nested_image},
        {fake_repo, valid_image},
        {fake_repo / ".git" / "prepared", valid_image},
        {fake_claude, valid_image},
        {valid_prepared, fake_claude / ".claude" / "image"},
    };
    for (const GameRoots& bad : bad_roots) {
        CHECK(InstallFromFolder(source_dir, bad, {}, builds).status == InstallStatus::kUnsafeDestination);
        CHECK(InstallFromPackage(source_pkg, bad, {}, builds).status == InstallStatus::kUnsafeDestination);
        CHECK(ActivateInstalledBuild(bad, base, builds).status == InstallStatus::kUnsafeDestination);
        CHECK(RemoveInstalledUpdate(bad, update, builds).status == RemoveStatus::kForeignFolder);
    }

    // Relative roots resolve against the process working directory, so that directory is an isolated fixture and any
    // folder a refused install created would be caught here instead of landing in the repository.
    const fs::path relative_cwd = root / "relative-cwd";
    fs::create_directories(relative_cwd);
    const fs::path previous_cwd = fs::current_path();
    fs::current_path(relative_cwd);
    for (const GameRoots& bad : {GameRoots{fs::path("relative-prepared"), valid_image},
                                 GameRoots{valid_prepared, fs::path("relative-image")}}) {
        CHECK(InstallFromFolder(source_dir, bad, {}, builds).status == InstallStatus::kUnsafeDestination);
        CHECK(InstallFromPackage(source_pkg, bad, {}, builds).status == InstallStatus::kUnsafeDestination);
        CHECK(ActivateInstalledBuild(bad, base, builds).status == InstallStatus::kUnsafeDestination);
        CHECK(RemoveInstalledUpdate(bad, update, builds).status == RemoveStatus::kForeignFolder);
    }
    CHECK(!fs::exists(relative_cwd / "relative-prepared"));
    CHECK(!fs::exists(relative_cwd / "relative-image"));
    fs::current_path(previous_cwd);
    std::error_code ec;
    const fs::path linked_parent = root / "linked-parent";
#ifdef _WIN32
    const bool linked = CreateJunction(linked_parent, root);
    CHECK(linked);
#else
    fs::create_directory_symlink(root, linked_parent, ec);
    const bool linked = !ec;
#endif
    if (linked) {
        const GameRoots linked_destination{linked_parent / valid_prepared.filename(), valid_image};
        CHECK(InstallGame(source_dir, linked_destination, {}, builds).status == InstallStatus::kUnsafeDestination);
        // Issue #27: a link above the player's own files belongs to their system (/home on Fedora Atomic), so the source is
        // read behind it; the port's own folder is still recognized there, and a source that is a link itself is refused.
        const fs::path beside = linked_parent / "through-link";
        const GameRoots own{root / "through-link" / "prepared", root / "through-link" / "image"};
        fs::create_directories(own.prepared);
        CHECK(InstallGame(linked_parent / source_dir.filename(), own, {}, builds).status == InstallStatus::kPrepareFailed);
        CHECK(InstallFromFolder(linked_parent / source_dir.filename(), own, {}, builds).status == InstallStatus::kPrepareFailed);
        CHECK(InstallFromPackage(linked_parent / source_pkg.filename(), own, {}, builds).status == InstallStatus::kUnsupportedPackage);
        CHECK(InstallGame(beside, own, {}, builds).status == InstallStatus::kOverlapping);
        CHECK(InstallGame(beside / "prepared", own, {}, builds).status == InstallStatus::kOverlapping);
        CHECK(InstallGame(linked_parent, own, {}, builds).status == InstallStatus::kSourceLink);
#ifdef _WIN32
        AssertIsolatedTestPath(linked_parent.parent_path());
        CHECK(RemoveDirectoryW(linked_parent.c_str()));
#else
        RemoveFixtureFile(linked_parent, ec);
        CHECK(!ec);
#endif
    } else {
        std::puts("skipped: cannot create an installer ancestor symlink fixture");
    }
    // A reparse point where the installer stages or backs up is unlinked, never followed: its target survives.
    const fs::path junction_dest = root / "junction-dest";
    const GameRoots junction_roots{junction_dest / "prepared", junction_dest / "image"};
    WritePrepared(junction_roots, base);
    const fs::path junction_build = junction_roots.prepared / PathFromUtf8(base.folder);
    const fs::path junction_stage =
        fs::path(junction_build.native() + PathFromUtf8(".install-temp").native());
    const fs::path junction_backup =
        fs::path(junction_build.native() + PathFromUtf8(".install-backup").native());
    const fs::path junction_target = root / "junction-target";
    Write(junction_target / "sentinel.bin", "keep");
    bool staged_link = false;
#ifdef _WIN32
    staged_link = CreateJunction(junction_stage, junction_target) &&
                  CreateJunction(junction_backup, junction_target);
#else
    fs::create_directory_symlink(junction_target, junction_stage, ec);
    staged_link = !ec;
    if (staged_link) {
        fs::create_directory_symlink(junction_target, junction_backup, ec);
        staged_link = !ec;
    }
#endif
    if (staged_link) {
        CHECK(FinishInterruptedInstalls(junction_roots, builds));
        CHECK(!fs::exists(junction_stage) && !fs::exists(junction_backup));
        CHECK(fs::is_regular_file(junction_target / "sentinel.bin"));
#ifdef _WIN32
        CHECK(CreateJunction(junction_stage, junction_target));
#else
        fs::create_directory_symlink(junction_target, junction_stage, ec);
        CHECK(!ec);
#endif
        InstallHooks repair;
        repair.replace_active = true;
        CHECK(InstallFromFolder(source_dir, junction_roots, repair, builds).status == InstallStatus::kPrepareFailed);
        CHECK(!fs::exists(junction_stage) && !fs::exists(junction_backup));
        CHECK(fs::is_regular_file(junction_target / "sentinel.bin"));
    } else {
        std::puts("skipped: cannot create an installer staging junction fixture");
    }
    CHECK(!fs::exists(valid_prepared) && !fs::exists(valid_image) && !fs::exists(nested_image));
    AssertIsolatedTestPath(fake_repo);
    AssertIsolatedTestPath(fake_claude);
    CHECK(fs::remove(fake_repo / ".git"));
    CHECK(fs::remove(fake_claude / ".claude"));
    RemoveFixtureTree(root, ec);
}

// The player's real packages, only read: each is recognized from its metadata whatever its file name, and the update's
// executable is the 1.06 one.
void TestRealPackages(const fs::path& scratch) {
    const char* folder = std::getenv("ALN_TEST_PACKAGES");
    if (!folder || !*folder) {
        std::printf("skipped: ALN_TEST_PACKAGES is not set (real packages)\n");
        return;
    }
    const fs::path root = scratch / "real";
    const GameRoots roots{root / "prepared", root / "image"};
    const GameBuild& eu100 = Build("CUSA00062-1.00");
    const GameBuild& eu106 = Build("CUSA00062-1.06");
    const GameBuild& kr100 = Build("CUSA04430-1.00");
    InstallStandIn(roots, kr100);
    size_t seen = 0;
    std::error_code ec;
    for (fs::directory_iterator it(PathFromUtf8(folder), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".pkg") continue;
        Package package;
        if (!package.Open(it->path()).ok()) continue;
        const GameCheck identity = CheckPackageIdentity(package.sfo());
        if (identity.state != GameFileState::kValid) continue;
        ++seen;
        std::printf("real package: %s is %s, layer %zu\n", Utf8(it->path().filename()).c_str(), identity.build->label,
                    identity.layer);
        if (identity.build == &eu106) {
            const bool complete_package = identity.alias != nullptr;
            CHECK(complete_package ? identity.layer == 0 && SfoString(package.sfo(), "CATEGORY") == "gd"
                         : identity.layer == 1 && SfoString(package.sfo(), "CATEGORY") == "gp");
            std::vector<uint8_t> eboot;
            CHECK(package.LoadFiles().ok() && package.ReadFile("eboot.bin", 512ull << 20, eboot).ok());
            CHECK(Sha256(std::string(eboot.begin(), eboot.end())) == eu106.eboot_sha256);
            InstallHooks hooks;
            hooks.expected = PackageKind::kUpdate;
            const auto before = Tree(root);
            const InstallResult refused = InstallFromPackage(it->path(), roots, hooks);
            CHECK(refused.status == (complete_package ? InstallStatus::kExpectedUpdatePackage : InstallStatus::kUpdateForOtherTitle));
            CHECK(Tree(root) == before);
            if (!complete_package) {
                // With the complete 1.06 package installed as 1.06, the official update is already contained.
                const GamePaths complete = BuildPaths(roots, eu106);
                Write(complete.app0 / "sce_sys" / "param.sfo", PackageSfo(kEurope, kEuropeContent, "gd", "01.00", "01.06"));
                Write(complete.app0 / kPreparedMarker, "{\"version\": \"1.06\", \"scope\": \"full\"}");
                const auto with_complete = Tree(root);
                CHECK(InstallFromPackage(it->path(), roots, hooks).status == InstallStatus::kAlreadyContainsUpdate);
                CHECK(Tree(root) == with_complete);
                RemoveFixtureTree(complete.app0, ec);
            }
        } else {
            CHECK(identity.layer == 0 && (identity.build == &eu100 || identity.build == &kr100));
        }
    }
    CHECK(seen > 0);
    RemoveFixtureTree(root, ec);
}

} // namespace

// --issue27 runs what issue #27 touches: sources, destinations, recovery and the source menu.
int main(int argc, char** argv) {
    const TestTempDir fixture("aln-game-install");
    const auto& scratch = fixture.path;
    SetIsolatedScratchRoot(scratch);
    const bool all = argc < 2 || std::string_view(argv[1]) != "--issue27";
    if (all) {
        TestProfile();
        TestIdentity();
        TestCompletePackageIdentity();
        TestLoaderBuild(scratch);
        TestPackageGates(scratch);
        TestOlderUpdate(scratch);
        TestVersionRefreshAndRemoval(scratch);
        TestCompletePackageInstall(scratch);
        TestInstallLineage(scratch);
        TestVersionManagement(scratch);
        TestRealPackages(scratch);
    }
    TestStageUpdateKeepsBase(scratch);
    TestFailedInstallKeepsGame(scratch);
    TestInterruptedInstallRecovery(scratch);
    TestLockedFiles(scratch);
    TestInstallSource();
    TestExtractedFolderInstallAndReinstall(scratch);
    TestUnsafeDestinationPaths(scratch);
    std::printf("%s, %d checks\n", failures ? "FAILED" : "game install tests passed", checks);
    return failures ? 1 : 0;
}
