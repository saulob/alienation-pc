// What the port wrote into a folder of its own, and the removal of exactly that: anything else there is the player's.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <system_error>

#include "game_profile.h"

namespace aln {

struct FileStamp {
    uint64_t size = 0;
    int64_t time = 0; // of the last change, in seconds since 1970
};
// Nothing for a folder or a file that cannot be read.
std::optional<FileStamp> StampOf(const std::filesystem::path& file);

std::string JsonQuote(const std::string& text);
// The name of `file` in `dir`, separated by '/'.
std::string NameIn(const std::filesystem::path& dir, const std::filesystem::path& file);

// The files of a folder by their names in it.
using FileList = std::map<std::string, FileStamp>;

// The list as members of a JSON object, with a checksum; empty when the folder cannot be read or holds too many files.
std::string FileListText(const std::filesystem::path& dir);
// The list in a file that FileListText was written to. Empty unless every entry is whole, unique and inside the folder.
FileList ReadFileList(const std::filesystem::path& file);

// The files of an installed game that are the installer's: by the list in its marker, or, where versions up to 0.3.0
// installed it or the list is damaged, by the names and sizes known of the build.
class GameInventory {
public:
    // `image` is the boot image built from the game: switching versions renews the marker's time, but not the image's.
    GameInventory(const std::filesystem::path& app0, const GameBuild& build, const std::filesystem::path& image = {});
    // The game has a file of this name.
    bool Names(const std::string& name) const;
    // The installer wrote this file, and it has not changed since.
    bool Wrote(const std::string& name, const std::filesystem::path& file) const;

private:
    const GameBuild& build_;
    FileList list_;
    std::optional<FileStamp> finished_;
};

// The file is as it was listed.
bool Unchanged(const FileList& list, const std::string& name, const std::filesystem::path& file);
// The file has not changed since the port finished the folder with `marker`.
bool NotNewer(const FileStamp& file, const std::optional<FileStamp>& marker);
bool SameContent(const std::filesystem::path& a, const std::filesystem::path& b);
// Written by file managers into any folder they show.
bool IsDesktopFile(const std::filesystem::path& name);

// Removes a temporary folder whole. A link is removed itself, never followed, and nothing below a mount is touched: it may
// be the player's own folder.
bool RemoveOwnedTree(const std::filesystem::path& path, std::error_code& ec);

// Removes the files of `dir` that `own` takes for the port's, then the folder. Anything else, links included, stays in it,
// and it becomes `keep_as`, or the next free name after it. The marker goes last, so a removal that stops can go on.
struct Retired {
    bool done = false;
    std::filesystem::path kept; // empty when nothing was left
};
using OwnFile = std::function<bool(const std::string& name, const std::filesystem::path& file)>;
Retired RetireFolder(const std::filesystem::path& dir, const char* marker, const OwnFile& own,
                     const std::filesystem::path& keep_as, std::error_code& ec);

} // namespace aln
