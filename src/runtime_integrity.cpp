// Per-character integrity bookkeeping of the running game (docs/UNX.md): a cheat that took effect marks the characters the
// next commit of a save changed, and the UNX login reports what this PC knows of the character it logs in with.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>

#include "aln_cheats.h"
#include "runtime.h"
#include "runtime_invasion.h"
#include "runtime_unx.h"
#include "unx/cheat_listener.h"
#include "unx/save_heroes.h"
#include "unx/save_preview.h"
#include "unx/unx_integrity.h"
#include "unx/whole_file.h"

namespace {

std::unique_ptr<aln::unx::IntegrityStore> g_store;
std::unique_ptr<aln::unx::SessionTracker> g_tracker;
std::mutex g_mutex;

constexpr size_t kMaxSave = 2u << 20;

// A save that does not exist yet is an empty list: the characters made in it later are new. One that exists but cannot be
// understood is nullopt with the reason.
std::optional<std::vector<aln::unx::SaveCharacter>> ReadCharacters(const char* host, std::string& problem) {
    if (!host) return std::nullopt;
    std::error_code ec;
    std::filesystem::path folder = host;
    const std::string name = host; // a finished save that could not take its place yet is what the game wrote
    if (std::filesystem::is_regular_file(name + ".aln-commit", ec) && std::filesystem::is_directory(name + ".aln-work", ec)) folder = name + ".aln-work";
    const std::filesystem::path file = folder / "savedata.dat";
    if (!std::filesystem::exists(file, ec)) return std::vector<aln::unx::SaveCharacter>{};
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        problem = "the file cannot be opened";
        return std::nullopt;
    }
    std::ostringstream text;
    text << in.rdbuf();
    const std::string bytes = text.str();
    if (bytes.empty() || bytes.size() > kMaxSave) {
        problem = bytes.empty() ? "the file is empty" : "the file is too large";
        return std::nullopt;
    }
    const auto heroes = aln::unx::ReadWhole(folder / aln::unx::kHeroesFile);
    if (!heroes) {
        problem = std::string(aln::unx::kHeroesFile) + " cannot be read";
        return std::nullopt;
    }
    return aln::unx::stored_characters({bytes.begin(), bytes.end()}, *heroes, &problem, aln::unx::g_save_reader);
}

aln::unx::SessionTracker* Tracker() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_tracker.get();
}

// The setting of the cheat a hook belongs to. The hooks of the F1 menu's one-shot actions serve several of them.
const char* CauseOf(uint32_t cheats) {
    for (const aln::cheats::CheatInfo& info : aln::cheats::kCheats)
        if (cheats == aln::cheats::Bit(info.cheat)) return info.key;
    return "menu_action";
}

void CheatApplied(uint32_t cheats) {
    aln::unx::SessionTracker* tracker = Tracker();
    if (!tracker || tracker->cheated()) return;
    const char* cause = CauseOf(cheats);
    tracker->cheat_used(cause);
    std::printf("Integrity: a cheat took effect (%s); the characters this session changes are marked\n", cause);
}

int SessionCheated() {
    aln::unx::SessionTracker* tracker = Tracker();
    return tracker && tracker->cheated() ? 1 : 0;
}

// Saves written while the retired assignment preview existed may hold its entries (unx/save_preview.h); they are removed when the
// folder is mounted, once, with a copy of the original beside it.
int NormalizeSave(const char* dir) {
    if (!dir) return 0;
    const std::filesystem::path file = std::filesystem::path(dir) / "savedata.dat";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec) || std::filesystem::file_size(file, ec) > kMaxSave) return 0;
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    const std::string bytes = text.str();
    const auto stripped = aln::unx::strip_preview_assignments(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    if (!stripped || stripped->removed == 0) return 0;
    const std::filesystem::path temp = file.string() + ".aln-tmp", backup = file.string() + ".aln-preview-backup";
    if (!std::filesystem::exists(backup, ec)) std::filesystem::copy_file(file, backup, ec);
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(stripped->bytes.data()), std::streamsize(stripped->bytes.size()));
        if (!out) {
            out.close();
            std::filesystem::remove(temp, ec);
            return 0;
        }
    }
    std::filesystem::rename(temp, file, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        return 0;
    }
    std::printf("Save: %d preview assignment entries removed from %s\n", stripped->removed, file.string().c_str());
    return 1;
}

void SaveMounted(const char* host) {
    if (aln::unx::SessionTracker* tracker = Tracker()) {
        std::string problem;
        auto characters = ReadCharacters(host, problem);
        tracker->mounted(host, std::move(characters), problem);
    }
}

void SaveCommitted(const char* host) {
    if (aln::unx::SessionTracker* tracker = Tracker()) {
        std::string problem;
        auto characters = ReadCharacters(host, problem);
        tracker->saved(host, std::move(characters), problem);
    }
}

constexpr int kNoLogin = -2;
int g_login_flags = kNoLogin;

// The character of the last UNX login is the one the game plays; an invasion needs it verified (docs/ONLINE.md, Invasion).
const char* InvasionBlocker() {
    if (SessionCheated()) return "a cheat took effect in this session";
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_login_flags == -1 || g_login_flags == aln::unx::kIntegrityUnknown) return "the selected character is not verified (this PC did not see it created)";
    if (g_login_flags > 0) return "the selected character was marked as modified by a cheat";
    return nullptr;
}

int FlagsOf(const std::string& character) {
    int flags;
    std::string origin, mark;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_store) g_store->retry();
        flags = g_store ? g_store->flags(character) : -1;
        if (g_store) origin = g_store->origin(character), mark = g_store->mark_kind(character);
        g_login_flags = flags;
    }
    const bool unknown = flags < 0 || flags == aln::unx::kIntegrityUnknown;
    std::string state = unknown ? "unknown (this PC did not see it created)" : flags == 0 ? "verified" : "modified";
    if (mark == aln::unx::kMarkCheat) state += " (" + origin + ")";
    if (mark == aln::unx::kMarkLegacy) state += " (a mark of version 0.3.0, which also marked without a cheat; it waits for its one recovery)";
    if (mark == aln::unx::kMarkLate) state += " (marked by version 0.3.0 again after its one recovery)";
    std::printf("Integrity: character %s is sent to the Worker as %s\n", aln::unx::short_id(character).c_str(), state.c_str());
    return flags;
}

std::string MarkOf(const std::string& character) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_store ? g_store->mark_kind(character) : std::string();
}

void RecoveryDecided(const std::string& character, const aln::net::Json& recovery) {
    const std::string tag = "Integrity: character " + aln::unx::short_id(character), state = recovery["state"].as_string();
    const bool verified = recovery["verified"].as_bool();
    if (state == "recovered") {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_store || !g_store->recover(character, verified)) return;
        g_login_flags = g_store->flags(character);
        std::printf("%s was recovered from its mark of version 0.3.0, once, and is %s\n", tag.c_str(),
                    g_login_flags == aln::unx::kIntegrityClean ? "verified" : g_login_flags == aln::unx::kIntegrityUnknown ? "unknown" : "still modified by an editor");
    } else if (state == "unsettled") {
        std::printf("%s keeps a mark of version 0.3.0 made after its recovery: its missions are not counted from this PC\n", tag.c_str());
    } else if (state == "refused") {
        std::printf("%s keeps its mark: the server cannot tell that it was made before the recovery began\n", tag.c_str());
    }
}

} // namespace

extern "C" void runtime_integrity_flush(int on) { aln::unx::g_flush_records = on != 0; }

extern "C" void runtime_integrity_finish(void) {
    const std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
    if (lock && g_store) g_store->finish();
}

extern "C" void runtime_integrity_configure(const char* user_dir) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_store = std::make_unique<aln::unx::IntegrityStore>(std::filesystem::path(user_dir ? user_dir : "user") / "unx_integrity.json");
    g_tracker = std::make_unique<aln::unx::SessionTracker>(*g_store, [](const std::string& line) { std::printf("%s\n", line.c_str()); });
    aln::unx::set_cheat_listener(CheatApplied);
    runtime_invasion_set_blocker(InvasionBlocker);
    runtime_savedata_set_listener(SaveMounted, SaveCommitted);
    runtime_savedata_set_normalizer(NormalizeSave);
    aln::online::unx_set_integrity_source(FlagsOf);
    aln::online::unx_set_integrity_recovery(MarkOf, RecoveryDecided);
    if (!g_store->writable()) std::printf("Integrity: unx_integrity.json cannot be read by this version; it is left alone\n");
}
