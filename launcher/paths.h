#pragma once

#include <filesystem>
#include <string>

#include "game_files.h"

namespace aln {

// Empty strings ask for the default.
struct PathRequest {
    std::string boot;
    std::string content_profile;
    std::string app0;
    std::string user_dir;
    std::string logs_dir;
};

struct Paths {
    std::filesystem::path boot;
    std::filesystem::path content_profile;
    std::filesystem::path app0;
    std::filesystem::path image_dir;
    std::filesystem::path user_dir;
    std::filesystem::path logs_dir;
    std::string error; // set when ALN_GAME_BUILD names a build that cannot be used; the paths are then not usable
};

// Explicit paths win; ALN_GAME_BUILD replaces the active build. The rest are next to the executable: game\prepared\<build>, game\image\<build>, user and logs; or,
// for an executable in build\cmake\<toolchain>\bin, the repository's game\prepared\<build>, build\image\<build>, user
// and build\logs. <build> is the active build's folder (ActiveBuildPaths). Every returned path is absolute and
// lexically normalized; an explicit relative path is resolved against the current working directory.
Paths ResolvePaths(const PathRequest& request, const std::filesystem::path& exe_dir);

// Why `folder` cannot hold the game's files, for the player; empty when it can. `long_paths`: long_paths_enable (long_path.h).
std::string FolderPathProblem(const std::filesystem::path& folder, const char* what, bool long_paths);

// The game\prepared and game\image folders ResolvePaths uses for this folder.
GameRoots DefaultGameRoots(const std::filesystem::path& exe_dir);

bool ExecutableDirectory(std::filesystem::path& dir);

// The folder ResolvePaths lays game, user and logs out in: RecompLauncher's data folder when it started the program
// (launcher/recomplauncher.h); on Linux ALN_PORTABLE_DIR or the AppImage's folder; else the executable's folder.
struct DataFolder {
    std::filesystem::path root; // physical (PinnedRoot); empty when RecompLauncher named a folder that cannot be used
    std::string error;          // the reason `root` is empty
    const char* kind = "";      // which of them it is, for the log
};
DataFolder FindDataFolder(const std::filesystem::path& exe_dir);
std::filesystem::path DataRoot(const std::filesystem::path& exe_dir, std::string& error);

// This process's data folder for the log, without its path: its kind, AppImage or plain executable, links in it.
std::string DataFolderSummary();

} // namespace aln
