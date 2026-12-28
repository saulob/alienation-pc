// The bridge between game builds that share a save folder: which characters a build gets, and what stays beside them.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "runtime.h"
#include "unx/save_heroes.h"

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using aln::unx::HeroesError;

uint32_t g_reader = 0;

Bytes Read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool Write(const fs::path& file, const Bytes& bytes) {
    const fs::path temp = file.string() + ".aln-tmp";
    std::error_code ec;
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        out.flush();
        if (!out) return out.close(), fs::remove(temp, ec), false;
    }
    fs::rename(temp, file, ec);
    if (!ec) return true;
    fs::remove(temp, ec);
    return false;
}

// Nothing can read the save: it stays as it is beside the one the game starts next.
void KeepUnreadable(const fs::path& dir) {
    fs::path base = dir;
    const std::string leaf = dir.filename().string(), work = ".aln-work";
    if (leaf.size() > work.size() && leaf.ends_with(work)) base = dir.parent_path() / leaf.substr(0, leaf.size() - work.size());
    const fs::path kept = base.string() + ".not-readable-when-opened.aln-kept";
    std::error_code ec;
    if (fs::exists(kept, ec)) return;
    fs::copy(dir, kept, fs::copy_options::recursive, ec);
    if (!ec) std::printf("Save: '%s' cannot be read; a copy of it is kept\n", base.filename().string().c_str());
}

int Settle(const char* folder, int step) {
    const fs::path dir = folder, save = dir / "savedata.dat", beside = dir / aln::unx::kHeroesFile;
    std::error_code ec;
    if (!fs::is_regular_file(save, ec)) return 0;
    const Bytes heroes = Read(beside);
    const bool opening = step != RUNTIME_SAVE_REST;
    aln::unx::HeroesResult made = aln::unx::settle_heroes(Read(save), heroes, opening ? aln::unx::kNewSlotVersion : g_reader,
                                                          opening ? g_reader : aln::unx::kNewSlotVersion);
    if (made.error == HeroesError::NewerPort) {
        std::printf("Save: %s was written by a newer version of Alienation PC; the save is not touched\n", aln::unx::kHeroesFile);
        return -1;
    }
    if (step == RUNTIME_SAVE_ASK) return made.save_changed ? 1 : 0;
    if (made.error != HeroesError::None) {
        if (!opening) return 0;
        KeepUnreadable(dir);
        const Bytes later = aln::unx::forget_shown(heroes);
        return later == heroes ? 0 : Write(beside, later) ? 1 : -1;
    }
    if (made.heroes_damaged) std::printf("Save: %s was damaged and is made again from the save\n", aln::unx::kHeroesFile);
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
    runtime_savedata_set_bridge(g_reader ? Settle : nullptr);
}
