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
#include "pkg_extract.h"
#include "utf8.h"

using namespace aln;
using namespace install_fixtures;
namespace fs = std::filesystem;

namespace {

int failures = 0;

#define CHECK(condition) \
    do { \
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
    CHECK(attempt(packages / "absent.pkg", PackageKind::kUpdate).status == InstallStatus::kNotPackage);
    unchanged(&eu100);

    // A package inside the port's own game folders is refused before it is read.
    const fs::path inside = BuildPaths(roots, eu100).app0 / "copy.pkg";
    WriteSfoOnlyPackage(inside, FinishedSfo(eu106));
    CHECK(attempt(inside, PackageKind::kUpdate).status == InstallStatus::kOverlapping);
    fs::remove(inside);

    CHECK(RefusedPackageKind(InstallStatus::kExpectedBasePackage) && RefusedPackageKind(InstallStatus::kExpectedUpdatePackage));
    CHECK(!RefusedPackageKind(InstallStatus::kUpdateForOtherTitle) && !RefusedPackageKind(InstallStatus::kInstalled));
    CHECK(DescribeInstall(InstallStatus::kUpdateNeedsBase).text.find("same title ID") != std::string::npos);
    std::error_code ec;
    fs::remove_all(root, ec);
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
    fs::remove_all(root, ec);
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
    fs::remove(target.app0 / kPreparedMarker);
    hooks.progress = nullptr;
    CHECK(InstallFromFolder(source, roots, hooks, builds).status == InstallStatus::kForeignFolder);
    CHECK(Read(target.app0 / "keep.txt") == "the installed game");
    std::error_code ec;
    fs::remove_all(root, ec);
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
    fs::remove_all(root, ec);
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
    fs::remove_all(root, ec);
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
    fs::remove_all(root, ec);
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
    const fs::path dlc_dir = AddonRoot(roots, dlc.title_id) / dlc.label;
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
    fs::remove(update_paths.image_dir / "boot.bin");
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
    fs::rename(base_paths.image_dir / "boot.bin", root / "boot.bin.aside");
    before = snapshot();
    RemoveAllResult removed = RemoveInstalledUpdatesOf(roots, kTestTitle, builds);
    CHECK(removed.base_missing && !removed.ok() && removed.removed == 0 && snapshot() == before);
    fs::rename(root / "boot.bin.aside", base_paths.image_dir / "boot.bin");
    removed = RemoveInstalledUpdatesOf(roots, kTestTitle, builds);
    CHECK(removed.ok() && removed.removed == 1 && removed.base_selected);
    CHECK(!fs::exists(update_paths.app0) && !fs::exists(update_paths.image_dir));
    CHECK(CheckGameFiles(base_paths, builds).state == GameFileState::kValid && LastPreparedBuild(roots, builds) == &base);
    CHECK(dlc_row(dlc_view()) == DlcItemState::kInactive);

    // 18. Saves, settings and DLC files are untouched by all of it.
    CHECK(Tree(root / "user") == user_before && Tree(root / "addcont") == dlc_before);
    std::error_code ec;
    fs::remove_all(root, ec);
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
    fs::rename(paths.app0, app0_backup);
    WriteGameFolder(app0_stage, base);
    CHECK(FinishInterruptedInstalls(roots, builds));
    CHECK(ready() && Read(paths.app0 / "stream.dat") == "old");

    // The new game in place but not its image: the previous installation is put back whole.
    fs::rename(paths.app0, app0_backup);
    WriteGameFolder(paths.app0, base);
    Write(paths.app0 / "stream.dat", "new");
    Write(image_stage / "boot.bin", "new image");
    CHECK(FinishInterruptedInstalls(roots, builds));
    CHECK(ready() && Read(paths.app0 / "stream.dat") == "old" && Read(paths.image_dir / "boot.bin") == "boot");

    // Both swapped, only the backups left: the new installation stays.
    fs::rename(paths.app0, app0_backup);
    fs::rename(paths.image_dir, image_backup);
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
    fs::remove_all(root, ec);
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
    CHECK(!removed.ok() && removed.removed == 0 && snapshot() == before && LastPreparedBuild(roots, builds) == &update);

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
    fs::remove_all(root, ec);
#else
    (void)scratch;
    std::printf("skipped: locked files are a Windows sharing mode\n");
#endif
}

// The launcher drives both actions through these entry points.
void TestLauncherWiring() {
    std::ifstream file(fs::path(ALN_SOURCE_DIR) / "launcher" / "launcher.cpp", std::ios::binary);
    const std::string launcher((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    CHECK(launcher.find("BrowseAndInstall(PackageKind::kUpdate)") != std::string::npos);
    CHECK(launcher.find("BrowseAndInstall(PackageKind::kBase)") != std::string::npos);
    CHECK(launcher.find("hooks.expected = kind;") != std::string::npos);
    CHECK(launcher.find("const InstallMessage message = DescribeInstall(*outcome);") != std::string::npos);
    CHECK(launcher.find("DescribeInstall(outcome->status)") == std::string::npos);
    CHECK(launcher.find("RemoveInstalledUpdatesOf(") != std::string::npos);
    CHECK(launcher.find("FinishInterruptedRemovals(") != std::string::npos);
    CHECK(launcher.find("FinishInterruptedInstalls(") != std::string::npos);
    CHECK(launcher.find("ActivateInstalledBuild(") != std::string::npos);
    CHECK(launcher.find("hooks.replace_complete_package = replace_complete_package;") != std::string::npos);
    CHECK(launcher.find("installed_builds_ = InstalledBuilds(") != std::string::npos);
    CHECK(launcher.find("OtherProcessRunning(") != std::string::npos);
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
                fs::remove_all(complete.app0, ec);
            }
        } else {
            CHECK(identity.layer == 0 && (identity.build == &eu100 || identity.build == &kr100));
        }
    }
    CHECK(seen > 0);
    fs::remove_all(root, ec);
}

} // namespace

int main() {
    const fs::path scratch = fs::temp_directory_path() / "aln-game-install-tests";
    std::error_code ec;
    fs::remove_all(scratch, ec);
    fs::create_directories(scratch);
    TestProfile();
    TestIdentity();
    TestCompletePackageIdentity();
    TestLoaderBuild(scratch);
    TestStageUpdateKeepsBase(scratch);
    TestPackageGates(scratch);
    TestOlderUpdate(scratch);
    TestFailedInstallKeepsGame(scratch);
    TestVersionRefreshAndRemoval(scratch);
    TestCompletePackageInstall(scratch);
    TestInstallLineage(scratch);
    TestVersionManagement(scratch);
    TestInterruptedInstallRecovery(scratch);
    TestLockedFiles(scratch);
    TestLauncherWiring();
    TestRealPackages(scratch);
    fs::remove_all(scratch, ec);
    std::printf("%s\n", failures ? "FAILED" : "game install tests passed");
    return failures ? 1 : 0;
}
