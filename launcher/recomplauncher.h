// RecompLauncher (recomplauncher.json): its data folder, its setup step and its ownership of release updates.
#pragma once

#include <cstdio>
#include <filesystem>
#include <functional>
#include <span>
#include <string>

#include "game_files.h"

namespace aln {

struct RecompLauncherData {
    bool requested = false;       // RECOMPLAUNCHER=1 and RECOMPLAUNCHER_DATA set
    std::filesystem::path root;   // set when requested and usable
    std::string error;            // requested but unusable: the program must not fall back to another folder
};

// The data folder must be an existing absolute folder that is neither the program's folder nor one holding it.
RecompLauncherData RecompLauncherDataOf(const std::string& marker, const std::filesystem::path& data,
                                        const std::filesystem::path& exe_dir);
RecompLauncherData RecompLauncherDataFromEnvironment(const std::filesystem::path& exe_dir);

// RECOMPLAUNCHER=1: RecompLauncher installs the releases, so the built-in updater stays off.
bool RecompLauncherManagesUpdates();

enum PrepareExit : int {
    kPrepareOk = 0,
    kPrepareUsage = 2,
    kPrepareNoDataRoot = 3,
    kPrepareRejected = 4,
    kPrepareFailed = 5,
    kPrepareCancelled = 6,
};

struct PrepareRequest {
    std::filesystem::path game;
    std::filesystem::path update; // empty: no update
};

// The arguments after --aln-prepare: --game=PATH and an optional --update=PATH, both absolute. Empty when valid.
std::string ParsePrepareArguments(std::span<const std::string> args, PrepareRequest& request);

// Installs the game, then the update, with the launcher's own installer (InstallGame) into `roots`, and writes
// "progress <0-1> <text>" lines to `out`, with the reason of a failure on the last line. A copy that is already
// installed is only activated. Returns a PrepareExit.
int RunPrepare(const PrepareRequest& request, const GameRoots& roots, const std::function<bool()>& cancelled,
               std::FILE* out, std::span<const GameBuild> builds = SupportedBuilds());

} // namespace aln
