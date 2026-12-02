// Per-character integrity bookkeeping of the running game (docs/UNX.md): a cheat that took effect marks the characters the
// next commit of a save changed, and the UNX login reports what this PC knows of the character it logs in with.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>

#include "runtime.h"
#include "runtime_unx.h"
#include "unx/cheat_listener.h"
#include "unx/unx_integrity.h"

namespace {

std::unique_ptr<aln::unx::IntegrityStore> g_store;
std::unique_ptr<aln::unx::SessionTracker> g_tracker;
std::mutex g_mutex;

constexpr size_t kMaxSave = 2u << 20;

// A save that does not exist yet is an empty list: the characters made in it later are new. One that exists but cannot be
// understood is nullopt with the reason.
std::optional<std::vector<aln::unx::SaveCharacter>> ReadCharacters(const char* host, std::string& problem) {
    if (!host) return std::nullopt;
    const std::filesystem::path file = std::filesystem::path(host) / "savedata.dat";
    std::error_code ec;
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
    return aln::unx::parse_save(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), &problem);
}

aln::unx::SessionTracker* Tracker() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_tracker.get();
}

void CheatApplied() {
    if (aln::unx::SessionTracker* tracker = Tracker()) {
        const bool first = !tracker->cheated();
        tracker->cheat_used();
        if (first) std::printf("Integrity: a cheat took effect; the characters this session changes are marked\n");
    }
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

int FlagsOf(const std::string& character) {
    int flags;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        flags = g_store ? g_store->flags(character) : -1;
    }
    const char* state = flags < 0 ? "unknown (this PC did not see it created)" : flags == 0 ? "verified" : "modified";
    std::printf("Integrity: character %s is sent to the Worker as %s\n", aln::unx::short_id(character).c_str(), state);
    return flags;
}

} // namespace

extern "C" void runtime_integrity_configure(const char* user_dir) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_store = std::make_unique<aln::unx::IntegrityStore>(std::filesystem::path(user_dir ? user_dir : "user") / "unx_integrity.json");
    g_tracker = std::make_unique<aln::unx::SessionTracker>(*g_store, [](const std::string& line) { std::printf("%s\n", line.c_str()); });
    aln::unx::set_cheat_listener(CheatApplied);
    runtime_savedata_set_listener(SaveMounted, SaveCommitted);
    aln::online::unx_set_integrity_source(FlagsOf);
    if (!g_store->writable()) std::printf("Integrity: unx_integrity.json cannot be read by this version; it is left alone\n");
}
