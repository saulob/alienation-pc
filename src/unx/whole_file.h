// Files a game cannot make again: read whole or not at all, replaced whole or not at all, and copied before a damaged one goes.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "disk_sync.h"
#include "file_lock.h"
#ifdef _WIN32
#include <fcntl.h>
#endif

namespace aln::unx {

// The game sets it: a record that a power loss cut short is never written again.
inline std::atomic<bool> g_flush_records{false};
// Tests: false makes the named step ("read", "write", "flush", "close", "replace") of a file fail as the system would.
inline std::function<bool(const char* step, const std::filesystem::path& file)> g_file_step;
// Tests: what the system answers to a flush (0, or -1 with errno).
inline DiskSyncCall g_sync_call = nullptr;

namespace {

[[maybe_unused]] bool StepWorks(const char* step, const std::filesystem::path& file) { return !g_file_step || g_file_step(step, file); }

[[maybe_unused]] bool FlushToDisk(const std::filesystem::path& file) {
    if (!StepWorks("flush", file)) return false;
#ifdef _WIN32
    const int handle = _wopen(file.c_str(), _O_WRONLY | _O_BINARY | _O_NOINHERIT);
#else
    const int handle = open(file.c_str(), O_RDONLY | O_CLOEXEC);
#endif
    if (handle < 0) return false;
    const bool flushed = disk_sync_with(g_sync_call ? g_sync_call : disk_sync_call, handle) == 0;
#ifdef _WIN32
    _close(handle);
#else
    close(handle);
#endif
    return flushed;
}

// The new name itself; Windows keeps names in its journal.
[[maybe_unused]] void FlushFolder(const std::filesystem::path& folder) {
#ifdef _WIN32
    (void)folder;
#else
    if (!FlushToDisk(folder.empty() ? std::filesystem::path{"."} : folder))
        std::printf("Files: the disk did not confirm a new name in '%s'\n", folder.filename().string().c_str());
#endif
}

// Empty without the file; nullopt when it is there and cannot be read whole.
[[maybe_unused]] std::optional<std::vector<uint8_t>> ReadWhole(const std::filesystem::path& file) {
    std::error_code ec;
    if (std::filesystem::status(file, ec).type() == std::filesystem::file_type::not_found) return std::vector<uint8_t>{};
    const uintmax_t size = std::filesystem::file_size(file, ec);
    if (ec || !StepWorks("read", file)) return std::nullopt;
    std::vector<uint8_t> bytes(size);
    std::ifstream in(file, std::ios::binary);
    if (!in || (size && !in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(size)))) return std::nullopt;
    return bytes;
}

[[maybe_unused]] std::error_code RenameWhenFree(const std::filesystem::path& from, const std::filesystem::path& to) {
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
#ifdef _WIN32
    // A virus scanner or a backup has one of the two open for a moment.
    for (int tries = 1; ec == std::errc::permission_denied && tries < 25; ++tries) {
        Sleep(20);
        ec.clear();
        std::filesystem::rename(from, to, ec);
    }
#endif
    return ec;
}

// In `temp` first, then over `file`: whoever reads it sees the old one or the new one.
[[maybe_unused]] bool ReplaceWhole(const std::filesystem::path& file, const std::filesystem::path& temp, const void* data, size_t size, bool durable) {
    std::error_code ec;
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(static_cast<const char*>(data), std::streamsize(size));
        if (!StepWorks("write", temp)) out.setstate(std::ios::badbit);
        out.close();
        if (!out || !StepWorks("close", temp)) return std::filesystem::remove(temp, ec), false;
    }
    if (durable && !FlushToDisk(temp)) return std::filesystem::remove(temp, ec), false;
    if (StepWorks("replace", file)) ec = RenameWhenFree(temp, file);
    else ec = std::make_error_code(std::errc::permission_denied);
    if (ec) {
        std::filesystem::remove(temp, ec);
        return false;
    }
    if (durable) FlushFolder(file.parent_path());
    return true;
}

constexpr size_t kKeptCopies = 4; // the first, which may be all that is left of a good time, and the latest ones

// <base>.aln-kept, <base>-2.aln-kept and so on, by number.
[[maybe_unused]] std::vector<std::pair<unsigned long, std::filesystem::path>> CopiesOf(const std::filesystem::path& base) {
    const std::string name = base.filename().string(), end = ".aln-kept";
    std::vector<std::pair<unsigned long, std::filesystem::path>> copies;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(base.has_parent_path() ? base.parent_path() : std::filesystem::path{"."}, ec), last; !ec && it != last; it.increment(ec)) {
        const std::string leaf = it->path().filename().string();
        if (leaf.size() < name.size() + end.size() || !leaf.starts_with(name) || !leaf.ends_with(end)) continue;
        const std::string number = leaf.substr(name.size(), leaf.size() - name.size() - end.size());
        if (number.empty()) copies.emplace_back(1, it->path());
        else if (number.size() > 1 && number.size() < 9 && number[0] == '-' && number.find_first_not_of("0123456789", 1) == std::string::npos)
            copies.emplace_back(std::strtoul(number.c_str() + 1, nullptr, 10), it->path());
    }
    std::sort(copies.begin(), copies.end());
    return copies;
}

// Nothing but plain files whose names begin as the port's own do: a folder a player put something in is not one of its copies.
[[maybe_unused]] bool IsOwnCopy(const std::filesystem::path& copy, const std::filesystem::path& part, const std::vector<std::string>& own) {
    std::error_code ec;
    if (part.empty()) return std::filesystem::is_regular_file(std::filesystem::symlink_status(copy, ec));
    if (!std::filesystem::is_directory(std::filesystem::symlink_status(copy, ec)) || !std::filesystem::exists(copy / part, ec)) return false;
    for (std::filesystem::directory_iterator it(copy, ec), last; !ec && it != last; it.increment(ec)) {
        const std::string leaf = it->path().filename().string();
        if (!std::filesystem::is_regular_file(it->symlink_status(ec)) ||
            std::none_of(own.begin(), own.end(), [&](const std::string& name) { return leaf.starts_with(name); })) return false;
    }
    return !ec;
}

// A whole copy of `from`, a file or a folder whose `part` is the damaged file, beside the ones kept before. The same damage
// is kept once; past kKeptCopies the oldest but the first makes room, only once the new copy is there.
// False when there is no copy: what is damaged must not be replaced then.
[[maybe_unused]] bool KeepCopy(const std::filesystem::path& from, const std::filesystem::path& part, const std::filesystem::path& base, const std::vector<std::string>& own, bool* made) {
    const std::optional<std::vector<uint8_t>> damaged = ReadWhole(part.empty() ? from : from / part);
    if (!damaged) return false;
    std::vector<std::pair<unsigned long, std::filesystem::path>> copies = CopiesOf(base);
    for (const auto& [number, copy] : copies)
        if (std::error_code ec; std::filesystem::exists(part.empty() ? copy : copy / part, ec) && ReadWhole(part.empty() ? copy : copy / part) == damaged) return true;
    const unsigned long number = copies.empty() ? 1 : copies.back().first + 1;
    const std::filesystem::path kept = base.string() + (number > 1 ? "-" + std::to_string(number) : "") + ".aln-kept", temp = kept.string() + ".aln-tmp";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::copy(from, temp, std::filesystem::copy_options::recursive, ec);
    bool whole = !ec && StepWorks("write", temp) && ReadWhole(part.empty() ? temp : temp / part) == damaged;
    if (whole && g_flush_records) {
        if (part.empty()) whole = FlushToDisk(temp);
        else
            for (const auto& file : std::filesystem::directory_iterator(temp, ec)) whole = whole && (!file.is_regular_file(ec) || FlushToDisk(file.path()));
    }
    if (whole && StepWorks("replace", kept)) std::filesystem::rename(temp, kept, ec);
    else whole = false;
    if (!whole || ec) {
        std::filesystem::remove_all(temp, ec);
        return false;
    }
    if (g_flush_records) FlushFolder(kept.parent_path());
    *made = true;
    std::erase_if(copies, [&](const auto& copy) { return !IsOwnCopy(copy.second, part, own); });
    for (size_t i = 1; i + kKeptCopies <= copies.size() + 1; ++i) std::filesystem::remove_all(copies[i].second, ec);
    return true;
}

} // namespace
} // namespace aln::unx
