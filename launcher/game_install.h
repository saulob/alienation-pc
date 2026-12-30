// Installs the game from the player's own fake PKG (or an already extracted game folder): checks it, unpacks or lays
// it out in staging folders next to the prepared game, builds the boot image, checks the result and only then swaps it
// in. Settings, saves, logs and the shader cache live elsewhere and are never touched.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "game_files.h"

namespace aln {

enum class InstallStatus {
    kInstalled,
    kActivated,
    kCancelled,
    kNotPackage,
    kUnsupportedPackage,
    kNotGameFolder,
    kWrongGame,
    kWrongVersion,
    kIncomplete,
    kReadFailed,
    kSourceMissing,
    kSourceDenied,
    kSourceLink,      // the source is a link, or holds links that cannot be installed
    kSourceNameCut,   // the file dialog could not pass the whole name on
    kTemporarySource, // the source is a folder an installation or removal uses while it runs
    kOverlapping,
    kForeignFolder,
    kUnsafeDestination, // the port's own folders are links or lie in a protected place
    kMountedFolder,     // something is mounted in the port's own folders, or took their place
    kDestinationDenied,
    kInterruptedInstall,
    kNoSpace,
    kWriteFailed,
    kPrepareFailed,
    kUpdateNeedsBase,
    kUpToDate,
    kUnsupportedBuild,
    kUnsupportedDlc,
    kExpectedBasePackage,
    kExpectedUpdatePackage,
    kUpdateForOtherTitle,
    kOlderUpdate,
    kAlreadyContainsUpdate,
    kCompletePackageNeedsReplace,
};

// What the player asked to install. An update and a base package are refused for each other's action.
enum class PackageKind { kAny, kBase, kUpdate, kAddon };

struct InstallResult {
    InstallStatus status = InstallStatus::kInstalled;
    std::string detail; // for the log, not the UI
    std::vector<std::string> diagnostics; // kUnsupportedBuild: the package's identity, for the log
    std::string reason; // the exact refusal, as a code for the log
    std::error_code error; // what the file system answered, when that is the reason
    std::vector<std::string> trace; // InstallGame: how a failed installation stood, for the log and without paths
    std::string recognition; // a recognized package: its file, build, kind and layer, for the log
    std::string update_title_id, installed_title_id; // kUpdateForOtherTitle
    std::string installed_label; // kOlderUpdate: the newer installed build
    std::string contained_version; // kAlreadyContainsUpdate: the version the installed complete package already is
    bool complete_package = false;         // the package is one of the build's PackageAlias complete packages
    bool installed_complete_package = false; // the build's own folder holds a complete package (reused or in the way)
    bool dlc_bundle = false;               // kUnsupportedDlc: a catalog bundle, refused because the game never uses it
    uint64_t bytes = 0;
    size_t files = 0, linked = 0;
    std::vector<std::filesystem::path> kept; // folders with files of the player's found in the replaced installation
    const GameBuild* build = nullptr; // the build that was installed
    const GameBuild* source_build = nullptr; // the build the source was identified as
    bool ok() const {
        return status == InstallStatus::kInstalled || status == InstallStatus::kActivated || status == InstallStatus::kUpToDate;
    }
};

struct InstallHooks {
    std::function<void(const char* phase)> phase;
    // Returns false to cancel. Cancelling is possible until the new files are activated.
    std::function<bool(uint64_t done, uint64_t total)> progress;
    bool replace_active = false; // install the package even when its build is the active, ready one
    // Install update only, confirmed by the player: lay the update over the base in place of a complete package that
    // occupies the update's folder.
    bool replace_complete_package = false;
    PackageKind expected = PackageKind::kAny;
};

// The build is the one the source identifies as; it is installed into BuildPaths(roots, build). An update is laid over the
// installed base build of its title (kUpdateNeedsBase when that is not installed). Install update (expected kUpdate)
// refuses, before anything is written, an update of another title than the active build's (kUpdateForOtherTitle), one
// older than the active update of its title (kOlderUpdate) and one an active complete package already contains
// (kAlreadyContainsUpdate); the active update itself is up to date, never re-applied. A ready complete package in the
// update's folder that is not active is activated as it is (kActivated, installed_complete_package); one that is not
// ready is refused (kCompletePackageNeedsReplace). With replace_complete_package either is replaced by the update laid
// over the base. On any failure or cancellation that build's current installation is left as it was. The source is a
// .pkg file or a game folder; links above it are resolved once and only the physical path is used, while a source that
// is a link itself is refused. The roots must be physical paths already (PinnedRoot).
InstallResult InstallGame(const std::filesystem::path& source, const GameRoots& roots, const InstallHooks& hooks = {},
                          std::span<const GameBuild> builds = SupportedBuilds());
InstallResult InstallFromPackage(const std::filesystem::path& package, const GameRoots& roots,
                                 const InstallHooks& hooks = {}, std::span<const GameBuild> builds = SupportedBuilds());
InstallResult InstallFromFolder(const std::filesystem::path& source, const GameRoots& roots,
                                const InstallHooks& hooks = {}, std::span<const GameBuild> builds = SupportedBuilds());

// Lays an unpacked update over an installed base game in `staged_app0`, which must not exist yet. The base game is not
// changed: its files, or those `wanted` names, are linked, and the update's files replace the links.
InstallResult StageUpdate(const std::filesystem::path& base_app0, const std::filesystem::path& update_dir,
                          const std::filesystem::path& staged_app0,
                          const std::function<bool(const std::string& name)>& wanted = {});

enum class RemoveStatus { kRemoved, kNotUpdate, kNotInstalled, kForeignFolder, kInUse };

struct RemoveResult {
    RemoveStatus status = RemoveStatus::kRemoved;
    std::string detail; // for the log, not the UI
    std::vector<std::filesystem::path> kept; // folders with files of the player's found in the update's
    bool ok() const { return status == RemoveStatus::kRemoved; }
};

// Removes an installed update build: its game folder and boot image, nothing else. The base build, saves, trophies and
// settings live elsewhere and are not touched; the update's files that are links into the base only lose that link. Both
// folders are first renamed aside, so a removal that cannot start changes nothing and one that stops halfway leaves no
// folder that passes as installed.
RemoveResult RemoveInstalledUpdate(const GameRoots& roots, const GameBuild& build,
                                   std::span<const GameBuild> builds = SupportedBuilds());

// The prepared updates of one title, in table order.
std::vector<const GameBuild*> InstalledUpdatesOf(const GameRoots& roots, std::string_view title_id,
                                                 std::span<const GameBuild> builds = SupportedBuilds());

struct RemoveAllResult {
    size_t removed = 0;
    size_t failed = 0;
    std::string detail;         // for the log, not the UI
    std::vector<std::filesystem::path> kept;
    bool base_selected = false; // the title's base build is the active build afterwards
    bool foreign = false;       // an update was kept for what is in its folder, not for being in use
    bool base_missing = false;  // nothing was removed: the title's base is not ready to return to
    bool ok() const { return failed == 0 && !base_missing; }
};

// Removes every installed update of one title, never the base, a complete package or another title, then makes the
// title's prepared base the active build. Nothing is removed unless that base passes the readiness check. A failure on
// one update does not stop the others.
RemoveAllResult RemoveInstalledUpdatesOf(const GameRoots& roots, std::string_view title_id,
                                         std::span<const GameBuild> builds = SupportedBuilds());

// Deletes what an interrupted removal left aside. True when nothing is left. `kept` gets the folders with the player's
// files found there.
bool FinishInterruptedRemovals(const GameRoots& roots, std::span<const GameBuild> builds = SupportedBuilds(),
                               std::vector<std::filesystem::path>* kept = nullptr);

// Puts back what an installation stopped during its swap left: the previous installation when the new one was not
// fully in place, else the new one, and clears staging leftovers. True when nothing is left.
bool FinishInterruptedInstalls(const GameRoots& roots, std::span<const GameBuild> builds = SupportedBuilds(),
                               std::vector<std::filesystem::path>* kept = nullptr);

struct InstalledBuild {
    const GameBuild* build = nullptr;
    InstallProvenance provenance = InstallProvenance::kNone;
    bool active = false;
    bool has_image = false; // the boot image exists; the full readiness check runs when it is activated
};

// The builds with a complete preparation in their own folder, in table order. Only small files are read.
std::vector<InstalledBuild> InstalledBuilds(const GameRoots& roots, std::span<const GameBuild> builds = SupportedBuilds());

// Makes an installed build the active one without copying anything: kActivated, kUpToDate when it already is, or a
// failure (the active build unchanged) when its files do not pass the readiness check.
InstallResult ActivateInstalledBuild(const GameRoots& roots, const GameBuild& build,
                                     std::span<const GameBuild> builds = SupportedBuilds());

// True when the package was chosen in the wrong action: an update in Install game, or a base in Install update.
bool RefusedPackageKind(InstallStatus status);

struct InstallMessage {
    std::string title;
    std::string text;
};
const char* InstallStatusName(InstallStatus status); // for the log
InstallMessage DescribeInstall(InstallStatus status);
InstallMessage DescribeInstall(const InstallResult& result);
// Tells where the player's files are, empty when there were none.
std::string DescribeKeptFiles(const std::vector<std::filesystem::path>& kept);
std::string DescribeRemoval(const RemoveAllResult& result);

} // namespace aln
