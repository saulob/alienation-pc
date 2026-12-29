// The bridge between game builds that share a save folder: which characters a build gets, and what stays beside them.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "runtime.h"
#include "unx/save_heroes.h"
#include "unx/whole_file.h"

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using aln::unx::HeroesError;

uint32_t g_reader = 0;

// Not flushed: the save library flushes the work copy before it swaps it in.
bool Write(const fs::path& file, const Bytes& bytes) {
    return aln::unx::ReplaceWhole(file, file.string() + ".aln-tmp", bytes.data(), bytes.size(), false);
}

// Before one of the folder's files that nothing can read is replaced. False when no copy of the folder could be kept.
bool KeepUnreadable(const fs::path& dir, const char* unreadable, const char* reason) {
    fs::path base = dir;
    const std::string leaf = dir.filename().string(), work = ".in-use.aln-work"; // the copy a mount works on
    if (leaf.size() > work.size() && leaf.ends_with(work)) base = dir.parent_path() / leaf.substr(0, leaf.size() - work.size());
    const std::string save = base.filename().string();
    bool made = false;
    if (!aln::unx::KeepCopy(dir, unreadable, base.string() + reason, {"savedata.dat", aln::unx::kHeroesFile}, &made)) {
        std::printf("Save: %s of '%s' cannot be read and no copy of it could be kept (no room, or no right to write there); the save is not touched\n", unreadable, save.c_str());
        return false;
    }
    if (made) std::printf("Save: %s of '%s' cannot be read; a copy of it is kept beside it (%s%s, the first and the latest ones)\n", unreadable, save.c_str(), save.c_str(), reason);
    return true;
}

int Settle(const char* folder, int step) {
    const fs::path dir = folder, save = dir / "savedata.dat", beside = dir / aln::unx::kHeroesFile;
    std::error_code ec;
    if (!fs::is_regular_file(save, ec)) return 0;
    const std::optional<Bytes> bytes = aln::unx::ReadWhole(save), kept = aln::unx::ReadWhole(beside);
    if (!bytes || !kept) {
        if (step == RUNTIME_SAVE_ASK) return 0;
        std::printf("Save: the files in '%s' cannot be read now; the save is not touched\n", dir.filename().string().c_str());
        return -1;
    }
    const Bytes& heroes = *kept;
    const bool opening = step != RUNTIME_SAVE_REST;
    aln::unx::HeroesResult made = aln::unx::settle_heroes(*bytes, heroes, opening ? aln::unx::kNewSlotVersion : g_reader,
                                                          opening ? g_reader : aln::unx::kNewSlotVersion);
    if (made.error == HeroesError::NewerPort) {
        std::printf("Save: %s was written by a newer version of Alienation PC; the save is not touched\n", aln::unx::kHeroesFile);
        return -1;
    }
    if (step == RUNTIME_SAVE_ASK) return made.save_changed ? 1 : 0;
    if (made.error != HeroesError::None) {
        if (!opening) return 0;
        if (!KeepUnreadable(dir, "savedata.dat", ".not-readable-when-opened")) return -1;
        const Bytes later = aln::unx::forget_shown(heroes);
        return later == heroes ? 0 : Write(beside, later) ? 1 : -1;
    }
    if (made.heroes_damaged) {
        if (!KeepUnreadable(dir, aln::unx::kHeroesFile, ".characters-not-readable")) return -1;
        std::printf("Save: %s was damaged and is made again from the save\n", aln::unx::kHeroesFile);
    }
    if (made.heroes_changed && !Write(beside, made.heroes)) return -1;
    if (made.save_changed && !Write(save, made.save)) return -1;
    if (!opening || made.save_changed)
        for (const std::string& note : made.notes) std::printf("Save: %s\n", note.c_str());
    if (opening && made.save_changed && made.notes.empty()) std::printf("Save: this game version gets its own state of the characters\n");
    return made.save_changed || made.heroes_changed ? 1 : 0;
}

}  // namespace

extern "C" void runtime_save_builds_configure(const char* build) {
    g_reader = !build || !*build ? 0 : std::strcmp(build, "CUSA00062-1.06") == 0 ? aln::unx::kNewSlotVersion : aln::unx::kOldSlotVersion;
    aln::unx::g_save_reader = g_reader;
    runtime_savedata_set_bridge(g_reader ? Settle : nullptr);
}
