// Per-character competitive integrity (docs/UNX.md). The host never edits or judges a save: it reads the saved characters
// after the game commits, notes which of them a cheating session touched, and keeps those marks beside the profile. Marks
// are only ever added; one of version 0.3.0 goes once, when the Worker says so. A character this PC never saw being
// created is UNKNOWN, never clean. This is bookkeeping for competitive services, not anti-cheat: a player who edits files
// outside the game defeats it.
#pragma once

#include <cstdint>
#include <functional>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "net/json.h"

namespace aln::unx {

// The flags the Worker stores (server/lobby/src/unx.js INTEGRITY).
enum : int { kIntegrityClean = 0, kIntegrityCheat = 1, kIntegrityUnknown = 4 };

// Counted up whenever what makes a mark changes. Version 0.3.0 was 1: it kept no cause and also marked characters no cheat
// had touched, so a mark without a record proves nothing either way.
inline constexpr int kMarkRevision = 2;
// The cause of a mark that a cheating session left on every verified character, its save being unreadable.
inline constexpr char kUnreadableSave[] = "unreadable_save";

// What a login says of a mark: one with a cause, one of version 0.3.0, or one that version made after this record knew of
// the recovery.
inline constexpr char kMarkCheat[] = "cheat", kMarkLegacy[] = "legacy", kMarkLate[] = "late";

struct SaveCharacter {
    std::string id;          // the character's id string, "<number>-<ISO time>-<online name>"
    std::string fingerprint; // SHA-256 (hex) of every byte of the character's slot, so any change of it differs
};

// The characters of a savedata.dat ("AYE!" header with a CRC, then the game's tagged payload). nullopt for anything it
// does not fully understand: a wrong CRC, an unknown tag, a truncated or oversized value.
std::optional<std::vector<SaveCharacter>> parse_save(const uint8_t* data, size_t size, std::string* why = nullptr);

// Eight hex digits that name a character in logs on both sides (the Worker computes the same value).
std::string short_id(const std::string& character);

class IntegrityStore {
public:
    // `path` is the profile's unx_integrity.json. A missing file is an empty store; an unreadable one or one from a newer
    // version is kept as it is (nothing is ever written over it): no character is called clean, and a cheat mark is
    // still kept in unx_integrity_history.json beside it.
    explicit IntegrityStore(std::filesystem::path path);

    // -1 for a character this store holds no mark for (UNKNOWN), else its flags.
    int flags(const std::string& character) const;
    // True when the mark is new. The first cause seen is kept beside it, also for a mark that came without one.
    bool mark_cheat(const std::string& character, const std::string& cause);
    // The cause kept with a mark and the version that made it; empty when there is none. Never decides anything.
    std::string origin(const std::string& character) const;
    // kMarkCheat, kMarkLegacy or kMarkLate; empty for a character without a mark.
    std::string mark_kind(const std::string& character) const;
    // The Worker recovered the character, now or long ago: a mark of version 0.3.0 goes, and it is verified or unknown as the
    // Worker says, or still modified by an editor. The record keeps that it knows, in a form that version preserves.
    // False when there was no such mark: a cheat of this session since the login keeps its own.
    bool recover(const std::string& character, bool verified);
    // A character seen being created while this PC watched: clean until a mark says otherwise. A known one is unchanged.
    // True when the character was not known before.
    bool observe_new(const std::string& character);
    // Every character the store knows gets the cheat mark: a cheating session whose save could not be read.
    void mark_all_known_cheat();
    // Takes in what another game of this profile wrote, and writes again what an earlier write could not (a full disk).
    void retry();
    // The game ends: one last try at what is not written, for no longer than one turn.
    void finish();
    bool writable() const { return writable_; }
    size_t size() const;

private:
    struct Turn;
    struct OnlyRead {};
    enum class History { Known, Damaged, Newer };

    IntegrityStore(std::filesystem::path path, OnlyRead);
    bool mark(const std::string& character, const std::string& cause);
    std::string kind_of(const std::string& character) const;
    void save();
    void read_record();
    void read_history();
    void read_aside();
    bool write_history();
    void settle_causes();
    void keep_aside();
    bool apply_history();
    void take_in();

    std::filesystem::path path_;
    mutable std::mutex mutex_;
    std::map<std::string, int> flags_;
    std::map<std::string, net::Json> causes_;
    std::set<std::string> recovered_;
    std::map<std::string, net::Json> past_causes_;
    std::string history_; // what unx_integrity_history.json has
    History history_state_ = History::Known;
    std::map<std::string, net::Json> unkept_;  // causes of this game that no file has yet
    std::vector<std::filesystem::path> aside_; // unx_integrity_pending-*.json: causes a game could not write in its turn
    bool waiting_ = false; // no turn: another game has the files, or the folder takes no lock
    bool lock_missing_told_ = false;
    bool writable_ = true;
    bool unsaved_ = false;
};

// Follows one process's saves: what each mounted save looked like, and whether a cheat ran since.
class SessionTracker {
public:
    explicit SessionTracker(IntegrityStore& store, std::function<void(const std::string&)> reporter = {})
        : store_(store), reporter_(std::move(reporter)) {}
    // `cause` counts for the first cheat of the session only.
    void cheat_used(const std::string& cause);
    bool cheated() { std::lock_guard<std::mutex> lock(mutex_); return cheated_; }
    // A save was mounted: its characters as they are now (an absent save is an empty list; nullopt when the file exists but
    // the parser does not understand it, with the reason in `problem`). A failed read keeps the earlier baseline.
    void mounted(const std::string& save, std::optional<std::vector<SaveCharacter>> characters, const std::string& problem = {});
    // The game committed the save: its characters now.
    void saved(const std::string& save, std::optional<std::vector<SaveCharacter>> characters, const std::string& problem = {});

private:
    void say(const std::string& line);
    void unreadable(const std::string& save, const std::string& problem);
    void mark_cheated(const std::vector<SaveCharacter>* before, const std::vector<SaveCharacter>& now);

    IntegrityStore& store_;
    std::function<void(const std::string&)> reporter_;
    std::map<std::string, std::string> unreadable_;
    std::mutex mutex_;
    std::map<std::string, std::vector<SaveCharacter>> before_;
    std::set<std::string> unseen_; // written with a cheat, and not readable then
    bool cheated_ = false;
    std::string cause_;
};

} // namespace aln::unx
