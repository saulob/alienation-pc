#include "installed_files.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <string_view>
#include <vector>

#include "crypto.h"
#include "path_links.h"
#include "utf8.h"

namespace aln {
namespace {

namespace fs = std::filesystem;

constexpr size_t kMaxListText = 3u << 20; // the readiness check reads markers up to 4 MiB
constexpr int64_t kClockStep = 2;         // FAT keeps even seconds only
constexpr std::string_view kListBegin = "\"files\": [";
constexpr std::string_view kListEnd = "\n  ],\n  \"files_sha256\": \"";

std::string Digest(std::string_view text) {
    static const char digits[] = "0123456789abcdef";
    uint8_t digest[32];
    std::string hex;
    if (crypto::Sha256(reinterpret_cast<const uint8_t*>(text.data()), text.size(), digest)) {
        for (const uint8_t byte : digest) {
            hex += digits[byte >> 4];
            hex += digits[byte & 15];
        }
    }
    return hex;
}

bool NamesFileInside(const std::string& name) {
    const fs::path path = PathFromUtf8(name);
    const std::u8string plain = path.lexically_normal().generic_u8string();
    return path.has_filename() && !path.has_root_path() && *path.begin() != ".." && name != "." &&
           name == std::string(plain.begin(), plain.end());
}

std::optional<FileList> ParseEntries(std::string_view text) {
    const auto take = [&text](std::string_view expected) {
        const bool found = text.starts_with(expected);
        text.remove_prefix(found ? expected.size() : 0);
        return found;
    };
    const auto number = [&text](auto& out) {
        const std::from_chars_result read = std::from_chars(text.data(), text.data() + text.size(), out);
        text.remove_prefix(size_t(read.ptr - text.data()));
        return read.ec == std::errc();
    };
    FileList files;
    while (!text.empty()) {
        std::string name;
        FileStamp stamp;
        if (!take(files.empty() ? "\n    [\"" : ",\n    [\"")) {
            return std::nullopt;
        }
        while (!text.empty() && text.front() != '"') {
            text.remove_prefix(text.front() == '\\' && text.size() > 1 ? 1 : 0);
            name += text.front();
            text.remove_prefix(1);
        }
        if (!take("\", ") || !number(stamp.size) || !take(", ") || !number(stamp.time) || !take("]")) {
            return std::nullopt;
        }
        if (!NamesFileInside(name)) {
            return std::nullopt;
        }
        if (!files.emplace(name, stamp).second) {
            return std::nullopt;
        }
    }
    return files;
}

bool RemoveReparsePoint(const fs::path& path, std::error_code& ec) {
#ifdef _WIN32
    if (RemoveDirectoryW(path.c_str()) || DeleteFileW(path.c_str())) {
        return true;
    }
    ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
    return false;
#else
    return fs::remove(path, ec);
#endif
}

std::vector<fs::path> EntriesOf(const fs::path& dir, std::error_code& ec) {
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        entries.push_back(it->path());
    }
    return entries;
}

#ifdef _WIN32
// libc++'s remove_all recurses into a junction and empties the folder it leads to.
bool RemoveTree(const fs::path& path, std::error_code& ec) {
    const bool link = IsLinkOrJunction(path);
    if (!link && fs::is_directory(path, ec)) {
        const std::vector<fs::path> entries = EntriesOf(path, ec);
        if (ec || !std::all_of(entries.begin(), entries.end(), [&](const fs::path& entry) { return RemoveTree(entry, ec); })) {
            return false;
        }
    }
    return link ? RemoveReparsePoint(path, ec) : fs::remove(path, ec) || !ec;
}
#endif

// False when a file could not be removed. `rest` is set when something is not the port's.
bool RemoveOwnFiles(const fs::path& top, const fs::path& dir, const fs::path& marker, const OwnFile& own, bool& rest,
                    std::error_code& ec) {
    const std::vector<fs::path> entries = EntriesOf(dir, ec);
    if (ec) {
        return false;
    }
    for (const fs::path& entry : entries) {
        if (IsLinkOrJunction(entry)) {
            rest = true;
        } else if (fs::is_directory(entry, ec)) {
            if (!RemoveOwnFiles(top, entry, marker, own, rest, ec)) {
                return false;
            }
            std::error_code not_empty;
            fs::remove(entry, not_empty);
        } else if (entry != marker) {
            if (!IsDesktopFile(entry.filename()) && !own(NameIn(top, entry), entry)) {
                rest = true;
            } else if (fs::remove(entry, ec); ec) {
                return false;
            }
        }
    }
    return !ec;
}

} // namespace

std::optional<FileStamp> StampOf(const fs::path& file) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &data) || (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        return std::nullopt;
    }
    const uint64_t time = uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32 | data.ftLastWriteTime.dwLowDateTime;
    return FileStamp{uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow, int64_t(time / 10000000) - 11644473600};
#else
    struct stat info;
    if (lstat(file.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
        return std::nullopt;
    }
    return FileStamp{uint64_t(info.st_size), int64_t(info.st_mtime)};
#endif
}

std::string JsonQuote(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out + "\"";
}

std::string NameIn(const fs::path& dir, const fs::path& file) {
    const std::u8string name = file.lexically_relative(dir).generic_u8string();
    return {name.begin(), name.end()};
}

std::string FileListText(const fs::path& dir) {
    std::error_code ec;
    std::string entries;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (const std::optional<FileStamp> stamp = StampOf(it->path())) {
            entries += std::string(entries.empty() ? "" : ",") + "\n    [" + JsonQuote(NameIn(dir, it->path())) + ", " +
                       std::to_string(stamp->size) + ", " + std::to_string(stamp->time) + "]";
        }
    }
    if (ec || entries.size() > kMaxListText) {
        return {};
    }
    return std::string(kListBegin) + entries + std::string(kListEnd) + Digest(entries) + "\"";
}

FileList ReadFileList(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const size_t begin = text.find(kListBegin), end = text.rfind(kListEnd);
    if (begin == std::string::npos || end == std::string::npos || end < begin + kListBegin.size()) {
        return {};
    }
    const std::string_view entries = std::string_view(text).substr(begin + kListBegin.size(), end - begin - kListBegin.size());
    const std::string digest = Digest(entries);
    if (digest.empty() || text.compare(end + kListEnd.size(), digest.size() + 1, digest + "\"") != 0) {
        return {};
    }
    return ParseEntries(entries).value_or(FileList());
}

bool Unchanged(const FileList& list, const std::string& name, const fs::path& file) {
    const auto listed = list.find(name);
    const std::optional<FileStamp> now = StampOf(file);
    return listed != list.end() && now && now->size == listed->second.size &&
           now->time >= listed->second.time - kClockStep && now->time <= listed->second.time + kClockStep;
}

GameInventory::GameInventory(const fs::path& app0, const GameBuild& build, const fs::path& image)
    : build_(build), list_(ReadFileList(app0 / kPreparedMarker)), finished_(StampOf(app0 / kPreparedMarker)) {
    if (const std::optional<FileStamp> built = StampOf(image / "boot.bin"); finished_ && built) {
        finished_->time = std::min(finished_->time, built->time);
    }
}

bool GameInventory::Names(const std::string& name) const {
    if (!list_.empty()) {
        return list_.contains(name);
    }
    return build_.known_files.empty() || std::any_of(build_.known_files.begin(), build_.known_files.end(), [&](const auto& files) {
        return std::any_of(files.begin(), files.end(), [&](const KnownFile& known) { return name == known.name; });
    });
}

bool GameInventory::Wrote(const std::string& name, const fs::path& file) const {
    if (!list_.empty()) {
        return Unchanged(list_, name, file);
    }
    const std::optional<FileStamp> now = StampOf(file);
    return now && NotNewer(*now, finished_) && std::any_of(build_.known_files.begin(), build_.known_files.end(), [&](const auto& files) {
        return std::any_of(files.begin(), files.end(),
                           [&](const KnownFile& known) { return now->size == known.size && name == known.name; });
    });
}

bool NotNewer(const FileStamp& file, const std::optional<FileStamp>& marker) {
    return marker && file.time <= marker->time + kClockStep;
}

bool SameContent(const fs::path& a, const fs::path& b) {
    const std::optional<FileStamp> first = StampOf(a), second = StampOf(b);
    if (!first || !second || first->size != second->size) {
        return false;
    }
    std::ifstream in_a(a, std::ios::binary), in_b(b, std::ios::binary);
    std::vector<char> block_a(1u << 20), block_b(1u << 20);
    uint64_t left = first->size;
    while (left > 0) {
        const auto part = std::streamsize(std::min<uint64_t>(left, block_a.size()));
        if (!in_a.read(block_a.data(), part) || !in_b.read(block_b.data(), part) ||
            !std::equal(block_a.begin(), block_a.begin() + part, block_b.begin())) {
            return false;
        }
        left -= uint64_t(part);
    }
    return true;
}

bool IsDesktopFile(const fs::path& name) {
    return name == ".directory" || name == ".DS_Store" || name == "Thumbs.db" || name == "desktop.ini";
}

bool RemoveOwnedTree(const fs::path& path, std::error_code& ec) {
    ec.clear();
    if (IsLinkOrJunction(path)) {
        return RemoveReparsePoint(path, ec);
    }
    if (HoldsMount(path)) {
        ec = std::make_error_code(std::errc::device_or_resource_busy);
        return false;
    }
#ifdef _WIN32
    return RemoveTree(path, ec);
#else
    fs::remove_all(path, ec);
    return !ec;
#endif
}

Retired RetireFolder(const fs::path& dir, const char* marker, const OwnFile& own, const fs::path& keep_as, std::error_code& ec) {
    ec.clear();
    if (IsLinkOrJunction(dir) || !fs::exists(dir, ec)) {
        return {!ec && RemoveOwnedTree(dir, ec), {}};
    }
    if (HoldsMount(dir)) {
        ec = std::make_error_code(std::errc::device_or_resource_busy);
        return {};
    }
    bool rest = !fs::is_directory(dir, ec);
    if (ec || (!rest && !RemoveOwnFiles(dir, dir, dir / marker, own, rest, ec))) {
        return {};
    }
    std::error_code absent;
    if (!rest) {
        fs::remove(dir / marker, absent);
        return {fs::remove(dir, ec), {}};
    }
    fs::path kept = keep_as;
    for (int n = 2; fs::exists(fs::symlink_status(kept, absent)); ++n) {
        kept = keep_as.parent_path() / PathFromUtf8(Utf8(keep_as.filename()) + "-" + std::to_string(n));
    }
    fs::rename(dir, kept, ec);
    if (ec) {
        return {};
    }
    fs::remove(kept / marker, absent);
    return {true, kept};
}

} // namespace aln
