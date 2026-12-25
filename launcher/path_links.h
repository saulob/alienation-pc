// Links, aliases and access of the folders and files the installer reads and writes.
#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace aln {

// A symbolic link, a junction or a reparse point of an unknown kind. Files Windows compresses, deduplicates or keeps in
// the cloud are ordinary files.
bool IsLinkOrJunction(const std::filesystem::path& path);

// Like IsLinkOrJunction, but a folder a Windows volume is mounted in is an ordinary place, as a Linux mount point is.
bool RedirectsPath(const std::filesystem::path& path);

// True when any component of the path redirects it, and for a path that cannot be made absolute.
bool HasLinkedComponent(const std::filesystem::path& path);

// The path behind every link in it; a part that does not exist yet is kept. Nothing for a broken link, a cycle or an
// unreadable folder.
std::optional<std::filesystem::path> PhysicalPath(const std::filesystem::path& path, std::error_code& ec);

// A folder the player chose, as its physical path: on Fedora Atomic systems /home itself is a link. A path without
// links, or one that cannot be resolved, is returned as it is; the installer then refuses the latter.
std::filesystem::path PinnedRoot(const std::filesystem::path& root);

struct MountPoint {
    int id = 0, parent = 0;
    std::string device; // of the file system
    std::string root;   // the folder of that file system that is mounted
    std::string at;     // where it is mounted
};
// The lines of /proc/self/mountinfo.
std::vector<MountPoint> ParseMounts(std::string_view text);

// A folder by its file system, which is the same behind every bind mount.
struct DiskPlace {
    std::string device, path;
};
std::optional<DiskPlace> PlaceOnDisk(const std::vector<MountPoint>& mounts, const std::string& path);

// The file this process reads its mounts from; empty on Windows, whose mounts are reparse points.
std::filesystem::path& MountList();
// The system does not tell where the folder lies on disk, so nothing in it may be replaced.
bool MountsUnknown(const std::filesystem::path& folder);
// Something is mounted at the folder or below it. Also true when that cannot be told.
bool HoldsMount(const std::filesystem::path& folder);

// The topmost folder of the network share `path` is on, empty for a local path. Always empty on Linux, whose shares are
// mounts.
std::function<std::filesystem::path(const std::filesystem::path& path)>& ShareRoot();

// `path` is `folder` or lies inside it, by its name or as the same folder on disk under another name. Also true when
// `path` is on a share that does not tell which folder it is.
bool HoldsPath(const std::filesystem::path& folder, const std::filesystem::path& path);

enum class PathProblem { kNone, kMissing, kDenied, kFull, kCycle, kOther };
PathProblem ProblemOf(const std::error_code& ec);

// No error when the file or folder can be opened for reading.
std::error_code ReadAccess(const std::filesystem::path& path);
// No error when entries can be created in the folder, or in the nearest one above it that exists.
std::error_code WriteAccess(const std::filesystem::path& dir);

} // namespace aln
