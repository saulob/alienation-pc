#include "paths.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "aln_launcher.h"
#include "game_files.h"
#include "long_path.h"
#include "path_links.h"
#include "recomplauncher.h"
#include "utf8.h"

namespace fs = std::filesystem;

namespace aln {
namespace {

struct Defaults {
    GameRoots roots;
    fs::path user_dir;
    fs::path logs_dir;
};

Defaults DefaultsFor(const fs::path& exe_dir) {
    const fs::path build = exe_dir.parent_path().parent_path().parent_path();
    const bool in_build_tree = exe_dir.filename() == "bin" && exe_dir.parent_path().parent_path().filename() == "cmake" &&
                               build.filename() == "build";
    if (in_build_tree) {
        const fs::path root = build.parent_path();
        return {{root / "game" / "prepared", build / "image"}, root / "user", build / "logs"};
    }
    return {{exe_dir / "game" / "prepared", exe_dir / "game" / "image"}, exe_dir / "user", exe_dir / "logs"};
}

fs::path OrDefault(const std::string& given, const fs::path& fallback) {
    return given.empty() ? fallback : PathFromUtf8(given);
}

bool Copy(char (&out)[4096], const fs::path& path) {
    const std::string text = Utf8(path);
    if (text.size() >= sizeof(out)) {
        return false;
    }
    std::memcpy(out, text.c_str(), text.size() + 1);
    return true;
}

// Room for the longest name a save, its lock and its copies add to the user folder.
constexpr size_t kLongestAdded = 100, kShortPath = 259;

} // namespace

std::string FolderPathProblem(const fs::path& folder, const char* what, bool long_paths) {
    const size_t length = Utf8(folder).size();
    if (length > ALN_FOLDER_PATH_MAX) {
        return std::string("The path of the ") + what + " folder is too long (" + std::to_string(length) + " bytes, at most " +
               std::to_string(ALN_FOLDER_PATH_MAX) + "). Move Alienation PC to a folder with a shorter path.";
    }
    if (!long_paths && folder.native().size() + kLongestAdded > kShortPath) {
        return std::string("The path of the ") + what + " folder is too long for this version of Windows. "
               "Move Alienation PC to a folder with a shorter path.";
    }
    return {};
}

Paths ResolvePaths(const PathRequest& request, const fs::path& exe_dir) {
    const Defaults defaults = DefaultsFor(exe_dir);
    const PinnedBuild pin = PinnedBuildFromEnvironment(defaults.roots);
    const GamePaths active = pin.build ? BuildPaths(defaults.roots, *pin.build) : ActiveBuildPaths(defaults.roots);
    Paths paths;
    paths.error = pin.error;
    if (request.boot.empty()) {
        paths.image_dir = active.image_dir;
        paths.boot = paths.image_dir / "boot.bin";
    } else {
        paths.boot = PathFromUtf8(request.boot);
        paths.image_dir = paths.boot.has_parent_path() ? paths.boot.parent_path() : fs::path(".");
    }
    paths.content_profile = request.content_profile.empty() ? paths.image_dir / "content.bin"
                                                            : PathFromUtf8(request.content_profile);
    paths.app0 = OrDefault(request.app0, active.app0);
    paths.user_dir = OrDefault(request.user_dir, defaults.user_dir);
    paths.logs_dir = OrDefault(request.logs_dir, defaults.logs_dir);
    // Paths are compared and passed to the installer as absolute: relative explicit paths and ALN_PORTABLE_DIR are
    // resolved against the current directory here.
    for (fs::path* path : {&paths.boot, &paths.content_profile, &paths.image_dir, &paths.app0, &paths.user_dir,
                           &paths.logs_dir}) {
        std::error_code ec;
        const fs::path absolute = fs::absolute(*path, ec);
        if (!ec) {
            *path = absolute.lexically_normal();
        }
    }
    return paths;
}

GameRoots DefaultGameRoots(const fs::path& exe_dir) { return DefaultsFor(exe_dir).roots; }

#ifdef _WIN32
bool ExecutableDirectory(fs::path& dir) {
    std::wstring module(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (length == 0 || length >= module.size()) {
        return false;
    }
    dir = fs::path(module.substr(0, length)).parent_path();
    return true;
}
#else
bool ExecutableDirectory(fs::path& dir) {
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    if (ec || !exe.has_parent_path()) {
        return false;
    }
    dir = exe.parent_path();
    return true;
}
#endif

namespace {

#ifndef _WIN32
bool Writable(const fs::path& dir) { return access(dir.c_str(), W_OK | X_OK) == 0; }

// The portable folder (game, user, logs): ALN_PORTABLE_DIR, else the folder holding the AppImage (the AppImage's own
// mount is read-only), else next to the executable. An AppImage in a read-only folder keeps its data under
// $XDG_DATA_HOME/AlienationPC.
DataFolder PortableRoot(const fs::path& exe_dir) {
    if (const char* given = std::getenv("ALN_PORTABLE_DIR"); given && *given) {
        return {PathFromUtf8(given), {}, "ALN_PORTABLE_DIR"};
    }
    const char* image = std::getenv("APPIMAGE");
    if (!image || !*image) {
        return {exe_dir, {}, "executable folder"};
    }
    const fs::path beside = fs::path(PathFromUtf8(image)).parent_path();
    if (Writable(beside)) {
        return {beside, {}, "AppImage folder"};
    }
    const char* data = std::getenv("XDG_DATA_HOME");
    const char* home = std::getenv("HOME");
    if (data && *data) {
        return {fs::path(data) / "AlienationPC", {}, "XDG_DATA_HOME"};
    }
    return {fs::path(home ? home : ".") / ".local" / "share" / "AlienationPC", {}, "HOME"};
}
#endif

} // namespace

DataFolder FindDataFolder(const fs::path& exe_dir) {
    const RecompLauncherData recomp = RecompLauncherDataFromEnvironment(exe_dir);
    if (recomp.requested) {
        return {recomp.root, recomp.error, "RecompLauncher"};
    }
#ifdef _WIN32
    DataFolder folder{exe_dir, {}, "executable folder"};
#else
    DataFolder folder = PortableRoot(exe_dir);
#endif
    folder.root = PinnedRoot(folder.root);
    return folder;
}

fs::path DataRoot(const fs::path& exe_dir, std::string& error) {
    const DataFolder folder = FindDataFolder(exe_dir);
    error = folder.error;
    return folder.root;
}

std::string DataFolderSummary() {
    fs::path exe_dir;
    if (!ExecutableDirectory(exe_dir)) {
        return "unknown";
    }
    const DataFolder folder = FindDataFolder(exe_dir);
#ifdef _WIN32
    const bool image = false;
#else
    const char* appimage = std::getenv("APPIMAGE");
    const bool image = appimage && *appimage;
#endif
    return std::string(folder.kind) + (image ? ", AppImage" : ", plain executable") +
           (folder.root.empty() ? ", unusable" : HasLinkedComponent(folder.root) ? ", unresolved link" : ", physical path");
}

} // namespace aln

extern "C" int aln_logs_directory(const char* logs_dir, const char* log_file, char* out, size_t size) {
    if (!out || size == 0) {
        return 0;
    }
    fs::path directory = logs_dir && *logs_dir ? aln::PathFromUtf8(logs_dir) : fs::path();
    if (log_file && *log_file) {
        std::error_code ec;
        const fs::path file = aln::PathFromUtf8(log_file);
        const fs::path absolute = fs::absolute(file, ec);
        directory = (ec ? file : absolute).parent_path();
    }
    if (directory.empty()) {
        return 0;
    }
    const std::string text = aln::Utf8(directory);
    if (text.size() >= size) {
        return 0;
    }
    std::memcpy(out, text.c_str(), text.size() + 1);
    return 1;
}

extern "C" int aln_resolve_paths(const AlnPathRequest* request, AlnPaths* out) {
    fs::path exe_dir;
    if (!aln::ExecutableDirectory(exe_dir)) {
        return 0;
    }
    std::string error;
    exe_dir = aln::DataRoot(exe_dir, error);
    if (!error.empty()) {
        std::snprintf(out->error, sizeof(out->error), "%s", error.c_str());
        return 0;
    }
    const bool long_paths = long_paths_enable() != 0;
    const auto text = [](const char* value) { return std::string(value ? value : ""); };
    const aln::PathRequest asked{text(request->boot), text(request->content_profile), text(request->app0),
                                 text(request->user_dir), text(request->logs_dir)};
    aln::Paths paths = aln::ResolvePaths(asked, exe_dir);
    if (paths.error.empty()) {
        paths.error = aln::FolderPathProblem(paths.user_dir, "user", long_paths);
    }
    if (paths.error.empty()) {
        paths.error = aln::FolderPathProblem(paths.app0, "game", true);
    }
    std::snprintf(out->error, sizeof(out->error), "%s", paths.error.c_str());
    if (!paths.error.empty()) {
        return 0;
    }
    return aln::Copy(out->boot, paths.boot) && aln::Copy(out->content_profile, paths.content_profile) &&
           aln::Copy(out->app0, paths.app0) && aln::Copy(out->image_dir, paths.image_dir) &&
           aln::Copy(out->user_dir, paths.user_dir) && aln::Copy(out->logs_dir, paths.logs_dir);
}
