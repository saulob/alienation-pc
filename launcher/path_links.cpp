#include "path_links.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace aln {
namespace {

namespace fs = std::filesystem;

#ifdef _WIN32
std::error_code LastError() {
    return {static_cast<int>(GetLastError()), std::system_category()};
}

HANDLE OpenEntry(const fs::path& path, DWORD access, DWORD flags) {
    return CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                       FILE_FLAG_BACKUP_SEMANTICS | flags, nullptr);
}

std::error_code Opens(const fs::path& path, DWORD access) {
    const HANDLE handle = OpenEntry(path, access, 0);
    if (handle == INVALID_HANDLE_VALUE) {
        return LastError();
    }
    CloseHandle(handle);
    return {};
}

bool HoldsFileData(const fs::path& path) {
    constexpr DWORD kDedup = 0x80000013, kCompressed = 0x80000017, kOneDrive = 0x80000021;
    constexpr DWORD kCloud = 0x9000001A, kCloudMask = 0xFFFF0FFF;
    const HANDLE handle = OpenEntry(path, FILE_READ_ATTRIBUTES, FILE_FLAG_OPEN_REPARSE_POINT);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    FILE_ATTRIBUTE_TAG_INFO info{};
    const bool known = GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info, sizeof(info));
    CloseHandle(handle);
    const DWORD tag = info.ReparseTag;
    return known && (tag == kDedup || tag == kCompressed || tag == kOneDrive || (tag & kCloudMask) == kCloud);
}

bool IsMountedVolume(const fs::path& path) {
    wchar_t volume[64];
    return GetVolumeNameForVolumeMountPointW((path.native() + L"\\").c_str(), volume, 64);
}

fs::path NetworkShareOf(const fs::path& path) {
    std::wstring name = fs::path(path).make_preferred().native();
    if (name.starts_with(L"\\\\?\\UNC\\")) {
        name.replace(0, 7, L"\\");
    } else if (name.starts_with(L"\\\\?\\")) {
        name.erase(0, 4);
    }
    if (name.size() > 1 && name[1] == L':') {
        const std::wstring drive = name.substr(0, 2) + L"\\";
        return GetDriveTypeW(drive.c_str()) == DRIVE_REMOTE ? fs::path(drive) : fs::path();
    }
    const size_t share = name.starts_with(L"\\\\") && !name.starts_with(L"\\\\.\\") ? name.find(L'\\', 2) : std::wstring::npos;
    return share == std::wstring::npos ? fs::path() : fs::path(name.substr(0, name.find(L'\\', share + 1)) + L"\\");
}

struct FolderId {
    uint64_t volume = 0, file = 0;
    bool operator==(const FolderId&) const = default;
};

std::optional<FolderId> IdOf(const fs::path& folder) {
    const HANDLE handle = OpenEntry(folder, FILE_READ_ATTRIBUTES, 0);
    if (handle == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const bool known = GetFileInformationByHandle(handle, &info);
    CloseHandle(handle);
    const FolderId id{info.dwVolumeSerialNumber, uint64_t(info.nFileIndexHigh) << 32 | info.nFileIndexLow};
    return known && id.file ? std::optional(id) : std::nullopt;
}

// A share of a folder inside `folder` has no parent that would lead there, so the folder is searched for the share.
bool HoldsShare(const fs::path& folder, const fs::path& share) {
    const std::optional<FolderId> shared = IdOf(share);
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), end; shared && !ec && it != end; it.increment(ec)) {
        if (IsLinkOrJunction(it->path())) {
            it.disable_recursion_pending();
        } else if (std::error_code unknown; it->is_directory(unknown) && IdOf(it->path()) == shared) {
            return true;
        }
    }
    return !shared || ec;
}
#endif

fs::path NearestExisting(fs::path path) {
    std::error_code ec;
    while (path.has_relative_path() && !fs::exists(path, ec)) {
        path = path.parent_path();
    }
    return path;
}

bool IsWithin(const fs::path& child, const fs::path& parent) {
    const fs::path relative = child.lexically_relative(parent);
    return !relative.empty() && *relative.begin() != "..";
}

bool IsBelow(std::string_view child, std::string_view parent) {
    return child.starts_with(parent) && (child.size() == parent.size() || parent.ends_with('/') || child[parent.size()] == '/');
}

// Spaces, tabs, line ends and backslashes are written as a backslash and three octal digits.
std::string Unescaped(std::string_view text) {
    const auto octal = [](char c) { return c >= '0' && c <= '7'; };
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 3 < text.size() && octal(text[i + 1]) && octal(text[i + 2]) && octal(text[i + 3])) {
            out += static_cast<char>((text[i + 1] - '0') << 6 | (text[i + 2] - '0') << 3 | (text[i + 3] - '0'));
            i += 3;
        } else {
            out += text[i];
        }
    }
    return out;
}

std::vector<MountPoint> ReadMounts() {
    if (MountList().empty()) {
        return {};
    }
    std::ifstream file(MountList(), std::ios::binary);
    return ParseMounts(std::string(std::istreambuf_iterator<char>(file), {}));
}

bool SamePlace(const fs::path& folder, const fs::path& path) {
    const std::vector<MountPoint> mounts = ReadMounts();
    if (mounts.empty()) {
        return false;
    }
    const std::optional<DiskPlace> outer = PlaceOnDisk(mounts, folder.generic_string());
    const std::optional<DiskPlace> inner = PlaceOnDisk(mounts, path.generic_string());
    return outer && inner && inner->device == outer->device && IsBelow(inner->path, outer->path);
}

} // namespace

bool IsLinkOrJunction(const fs::path& path) {
    std::error_code ec;
    if (fs::is_symlink(fs::symlink_status(path, ec))) {
        return true;
    }
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) && !HoldsFileData(path);
#else
    return false;
#endif
}

bool RedirectsPath(const fs::path& path) {
#ifdef _WIN32
    return IsLinkOrJunction(path) && !IsMountedVolume(path);
#else
    return IsLinkOrJunction(path);
#endif
}

bool HasLinkedComponent(const fs::path& path) {
    std::error_code ec;
    const fs::path absolute = fs::absolute(path, ec);
    if (ec || !absolute.is_absolute()) {
        return true;
    }
    fs::path prefix = absolute.root_path();
    for (const auto& part : absolute.relative_path()) {
        if (part.empty() || part == ".") {
            continue;
        }
        prefix /= part;
        if (RedirectsPath(prefix)) {
            return true;
        }
    }
    return false;
}

std::optional<fs::path> PhysicalPath(const fs::path& path, std::error_code& ec) {
    ec.clear();
    const fs::path absolute = fs::absolute(path, ec);
    if (ec || path.empty()) {
        return std::nullopt;
    }
    const fs::path physical = fs::weakly_canonical(absolute, ec).lexically_normal();
    if (ec || HasLinkedComponent(physical)) {
        return std::nullopt;
    }
    return physical;
}

fs::path PinnedRoot(const fs::path& root) {
    if (root.empty() || !HasLinkedComponent(root)) {
        return root;
    }
    std::error_code ec;
    return PhysicalPath(root, ec).value_or(root);
}

std::vector<MountPoint> ParseMounts(std::string_view text) {
    std::vector<MountPoint> mounts;
    while (!text.empty()) {
        std::string_view line = text.substr(0, text.find('\n'));
        text.remove_prefix(std::min(text.size(), line.size() + 1));
        std::string_view fields[5];
        for (std::string_view& field : fields) {
            field = line.substr(0, line.find(' '));
            line.remove_prefix(std::min(line.size(), field.size() + 1));
        }
        MountPoint mount;
        const auto number = [](std::string_view field, int& out) {
            return std::from_chars(field.data(), field.data() + field.size(), out).ec == std::errc();
        };
        if (number(fields[0], mount.id) && number(fields[1], mount.parent) && !fields[4].empty()) {
            mount.device = fields[2];
            mount.root = Unescaped(fields[3]);
            mount.at = Unescaped(fields[4]);
            mounts.push_back(std::move(mount));
        }
    }
    return mounts;
}

std::optional<DiskPlace> PlaceOnDisk(const std::vector<MountPoint>& mounts, const std::string& path) {
    if (!path.starts_with('/')) {
        return std::nullopt;
    }
    const MountPoint* on = nullptr;
    const auto first = [&](const MountPoint& mount) {
        return mount.parent == mount.id ||
               std::none_of(mounts.begin(), mounts.end(), [&](const MountPoint& other) { return other.id == mount.parent; });
    };
    // A mount counts only on top of the one the way has led to: a later mount above it hides it.
    const auto enter = [&](std::string_view at) {
        for (size_t left = mounts.size(); left > 0; --left) {
            const MountPoint* next = nullptr;
            for (const MountPoint& mount : mounts) {
                if (mount.at == at && &mount != on && (on ? mount.parent == on->id : first(mount))) {
                    next = &mount;
                }
            }
            if (!next) {
                return;
            }
            on = next;
        }
    };
    enter("/");
    for (size_t end = 0; path.size() > 1 && end != std::string::npos;) {
        end = path.find('/', end + 1);
        enter(std::string_view(path).substr(0, end));
    }
    if (!on) {
        return std::nullopt;
    }
    const std::string below = on->at == "/" ? path.substr(1) : path.substr(std::min(path.size(), on->at.size() + 1));
    const std::string separator = below.empty() || on->root.ends_with('/') ? "" : "/";
    return DiskPlace{on->device, on->root + separator + below};
}

fs::path& MountList() {
#ifdef _WIN32
    static fs::path list;
#else
    static fs::path list = "/proc/self/mountinfo";
#endif
    return list;
}

std::function<fs::path(const fs::path&)>& ShareRoot() {
#ifdef _WIN32
    static std::function<fs::path(const fs::path&)> share = NetworkShareOf;
#else
    static std::function<fs::path(const fs::path&)> share = [](const fs::path&) { return fs::path(); };
#endif
    return share;
}

bool MountsUnknown(const fs::path& folder) {
    return !MountList().empty() && !PlaceOnDisk(ReadMounts(), folder.generic_string());
}

bool HoldsMount(const fs::path& folder) {
    if (MountList().empty()) {
        return false;
    }
    const std::vector<MountPoint> mounts = ReadMounts();
    const std::string name = folder.generic_string();
    return mounts.empty() ||
           std::any_of(mounts.begin(), mounts.end(), [&](const MountPoint& mount) { return IsBelow(mount.at, name); });
}

bool HoldsPath(const fs::path& folder, const fs::path& path) {
    if (path == folder || IsWithin(path, folder)) {
        return true;
    }
    std::error_code ec;
    if (!fs::exists(folder, ec)) {
        return false;
    }
    for (fs::path at = path;; at = at.parent_path()) {
        if (fs::equivalent(at, folder, ec) && !ec) {
            return true;
        }
        if (at.empty() || at == at.parent_path()) {
            break;
        }
    }
#ifdef _WIN32
    if (const fs::path share = ShareRoot()(path); !share.empty()) {
        return HoldsShare(folder, share);
    }
#endif
    return SamePlace(folder, path);
}

PathProblem ProblemOf(const std::error_code& ec) {
    if (!ec) {
        return PathProblem::kNone;
    }
#ifdef _WIN32
    if (ec.category() == std::system_category()) {
        switch (ec.value()) {
        case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_NOT_READY: case ERROR_INVALID_NAME:
            return PathProblem::kMissing;
        case ERROR_ACCESS_DENIED: case ERROR_WRITE_PROTECT: return PathProblem::kDenied;
        case ERROR_HANDLE_DISK_FULL: case ERROR_DISK_FULL: return PathProblem::kFull;
        case ERROR_CANT_RESOLVE_FILENAME: return PathProblem::kCycle;
        case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: return PathProblem::kOther;
        default: break;
        }
    }
#endif
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) {
        return PathProblem::kMissing;
    }
    if (ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted ||
        ec == std::errc::read_only_file_system) {
        return PathProblem::kDenied;
    }
#ifdef EDQUOT
    if (ec == std::error_code(EDQUOT, std::generic_category())) {
        return PathProblem::kFull;
    }
#endif
    if (ec == std::errc::no_space_on_device) {
        return PathProblem::kFull;
    }
    return ec == std::errc::too_many_symbolic_link_levels ? PathProblem::kCycle : PathProblem::kOther;
}

std::error_code ReadAccess(const fs::path& path) {
#ifdef _WIN32
    return Opens(path, GENERIC_READ);
#else
    const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (file < 0) {
        return {errno, std::generic_category()};
    }
    close(file);
    std::error_code ec;
    if (fs::is_directory(path, ec) && access(path.c_str(), X_OK) != 0) {
        return {errno, std::generic_category()};
    }
    return {};
#endif
}

std::error_code WriteAccess(const fs::path& dir) {
    const fs::path existing = NearestExisting(dir);
#ifdef _WIN32
    return Opens(existing, FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY);
#else
    return access(existing.c_str(), W_OK | X_OK) == 0 ? std::error_code() : std::error_code(errno, std::generic_category());
#endif
}

} // namespace aln
