// The cheats: one list for the launcher page, the in-game menus, the saved settings and the runtime, the session layer
// the F10 menu changes, and the arithmetic a game hook applies. Logic only: no game memory, no window.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string_view>

namespace aln::cheats {

enum class Cheat : uint8_t {
    InfiniteHealth,
    InfiniteAmmo,
    InfiniteRush,
    FastCooldowns,
    MovementSpeed,
    DamageMultiplier,
    NoClip,
    Stealth,
};
inline constexpr size_t kCheatCount = 8;

constexpr size_t Index(Cheat cheat) {
    return static_cast<size_t>(cheat);
}

constexpr uint32_t Bit(Cheat cheat) {
    return uint32_t{1} << Index(cheat);
}

// A saved value and its label. The first choice of every cheat is its Off value and its default.
struct Choice {
    int value;
    const char* saved;
    const char* label;
};

inline constexpr Choice kOffOn[] = {{0, "0", "Off"}, {1, "1", "On"}};
inline constexpr Choice kMovementSpeedChoices[] = {{1, "1", "Off"}, {2, "2", "2x"}, {4, "4", "4x"}};
inline constexpr Choice kMultiplierChoices[] = {
    {1, "1", "Off"}, {2, "2", "2x"}, {4, "4", "4x"}, {6, "6", "6x"}, {10, "10", "10x"}, {100, "100", "100x"}};

struct CheatInfo {
    Cheat cheat;
    const char* key; ///< the alienation.ini line
    const char* label;
    const char* help;
    std::span<const Choice> choices;
    bool session_only = false; ///< F10 / Options only: never read from or written to alienation.ini

    bool toggle() const { return choices.data() == kOffOn; }
};

inline constexpr CheatInfo kCheats[] = {
    {Cheat::InfiniteHealth, "cheat_infinite_health", "Infinite Health", "Local players' health does not go down",
     kOffOn},
    {Cheat::InfiniteAmmo, "cheat_infinite_ammo", "Infinite Ammo", "Local players' guns never empty or need reloading",
     kOffOn},
    {Cheat::InfiniteRush, "cheat_infinite_rush", "Infinite Rush", "Rush is always ready for local players", kOffOn},
    {Cheat::FastCooldowns, "cheat_fast_cooldowns", "Fast Cooldowns",
     "Local players' grenades and class abilities recharge almost at once", kOffOn},
    {Cheat::MovementSpeed, "cheat_movement_speed", "Movement Speed", "Multiplies local players' normal movement speed",
     kMovementSpeedChoices},
    {Cheat::DamageMultiplier, "cheat_damage_multiplier", "Damage Multiplier",
     "Multiplies the damage local players deal to enemies", kMultiplierChoices},
    {Cheat::NoClip, "cheat_no_clip", "No Clip", "Walk through walls and obstacles without falling. Press LB + RB on your controller or Home on your keyboard to return to ground level. Only active for this session.", kOffOn, true},
    {Cheat::Stealth, "cheat_stealth", "Stealth Mode", "Local players are ignored by enemy sight and targeting",
     kOffOn},
};
static_assert(std::size(kCheats) == kCheatCount);

constexpr bool CheatsInOrder() {
    for (size_t i = 0; i < kCheatCount; ++i) {
        if (Index(kCheats[i].cheat) != i) {
            return false;
        }
    }
    return true;
}
static_assert(CheatsInOrder());

constexpr const CheatInfo& Info(Cheat cheat) {
    return kCheats[Index(cheat)];
}

constexpr int OffValue(Cheat cheat) {
    return Info(cheat).choices[0].value;
}

constexpr bool Persisted(Cheat cheat) {
    return !Info(cheat).session_only;
}

constexpr const char* OffSaved(Cheat cheat) {
    return Info(cheat).choices[0].saved;
}

constexpr int ChoiceIndex(Cheat cheat, int value) {
    const std::span<const Choice> choices = Info(cheat).choices;
    for (size_t i = 0; i < choices.size(); ++i) {
        if (choices[i].value == value) {
            return int(i);
        }
    }
    return -1;
}

constexpr bool IsListed(Cheat cheat, int value) {
    return ChoiceIndex(cheat, value) >= 0;
}

constexpr int Listed(Cheat cheat, int value) {
    return IsListed(cheat, value) ? value : OffValue(cheat);
}

// A saved text as a value: anything that is not one of the cheat's choices is Off. A toggle also takes the spellings
// the launcher's boolean settings accept. A session-only cheat always starts Off.
constexpr int ValueFromSaved(Cheat cheat, std::string_view saved) {
    if (!Persisted(cheat)) {
        return OffValue(cheat);
    }
    for (const Choice& choice : Info(cheat).choices) {
        if (saved == choice.saved) {
            return choice.value;
        }
    }
    if (Info(cheat).toggle() && (saved == "true" || saved == "on" || saved == "yes")) {
        return 1;
    }
    return OffValue(cheat);
}

constexpr const char* SavedText(Cheat cheat, int value) {
    const int index = ChoiceIndex(cheat, value);
    return Info(cheat).choices[size_t(index < 0 ? 0 : index)].saved;
}

constexpr const char* Label(Cheat cheat, int value) {
    const int index = ChoiceIndex(cheat, value);
    return Info(cheat).choices[size_t(index < 0 ? 0 : index)].label;
}

// The value one press away: 0 goes to the next choice and wraps (Enter, A), -1 and 1 step and stop at the ends
// (left and right). A value that is not listed counts as Off.
constexpr int ChangedValue(Cheat cheat, int value, int direction) {
    const std::span<const Choice> choices = Info(cheat).choices;
    const int count = int(choices.size());
    const int index = ChoiceIndex(cheat, value) < 0 ? 0 : ChoiceIndex(cheat, value);
    int next = index;
    if (direction == 0) {
        next = (index + 1) % count;
    } else if (direction < 0) {
        next = index > 0 ? index - 1 : 0;
    } else {
        next = index + 1 < count ? index + 1 : count - 1;
    }
    return choices[size_t(next)].value;
}

constexpr bool IsOff(Cheat cheat, int value) {
    return Listed(cheat, value) == OffValue(cheat);
}

// What the F10 menu changed. Only a difference from the saved value is kept, so the saved value is never altered and a
// cheat changed back follows the launcher again.
class Session {
public:
    Session() { Reset(); }

    int Effective(Cheat cheat, int saved) const {
        const int changed = changed_[Index(cheat)].load(std::memory_order_relaxed);
        return changed == kFollowsSaved ? Listed(cheat, saved) : changed;
    }

    // Returns the new value.
    int Change(Cheat cheat, int saved, int direction) {
        const int next = ChangedValue(cheat, Effective(cheat, saved), direction);
        changed_[Index(cheat)].store(next == Listed(cheat, saved) ? kFollowsSaved : next, std::memory_order_relaxed);
        return next;
    }

    bool Overridden(Cheat cheat) const {
        return changed_[Index(cheat)].load(std::memory_order_relaxed) != kFollowsSaved;
    }

    void Reset() {
        for (std::atomic<int>& changed : changed_) {
            changed.store(kFollowsSaved, std::memory_order_relaxed);
        }
    }

private:
    static constexpr int kFollowsSaved = -1;
    std::array<std::atomic<int>, kCheatCount> changed_;
};

// One-shot commands of the in-game menu. They are not cheats: nothing is saved or kept On.
enum class Action : uint8_t { AddAbilityPoints, LevelUp, AddXpMultiplier };
inline constexpr size_t kActionCount = 3;

struct ActionInfo {
    Action action;
    Cheat after; ///< the menu lists the action right below this cheat
    const char* label;
    const char* verb;
};

inline constexpr ActionInfo kActions[] = {
    {Action::AddAbilityPoints, Cheat::FastCooldowns, "Add 10 Ability Points", "Add"},
    {Action::LevelUp, Cheat::FastCooldowns, "Level Up (+1 Level)", "Add"},
    {Action::AddXpMultiplier, Cheat::FastCooldowns, "Add XP Multiplier (+1x)", "Add"},
};
static_assert(std::size(kActions) == kActionCount);

inline constexpr int kAbilityPointsAdded = 10;

// Local players: the game's `player_idx` runs 0..3 and `is_local_player` is true for every local human (Player 1 and
// the co-op guests). Only a LocalHuman changes gameplay; anything not proven local stays untouched.
inline constexpr int kLocalPlayerSlots = 4;
// The one-shot actions change this player only: the shared menu cannot tell which player opened it.
inline constexpr int kActionSlot = 0;

enum class UnitKind : uint8_t {
    Unknown,        ///< a player machine whose ownership or slot is not readable
    Other,          ///< not a player machine
    Enemy,
    NonLocalPlayer, ///< a remote human or an AI-driven player machine
    LocalHuman,
};

enum class Ownership : uint8_t { Unknown, Local, NonLocal };

constexpr bool ValidSlot(int slot) {
    return slot >= 0 && slot < kLocalPlayerSlots;
}

// A player machine: not local is never local, and a local flag without a valid slot is not trusted.
constexpr UnitKind ClassifyPlayer(Ownership ownership, int slot) {
    switch (ownership) {
    case Ownership::Local: return ValidSlot(slot) ? UnitKind::LocalHuman : UnitKind::Unknown;
    case Ownership::NonLocal: return UnitKind::NonLocalPlayer;
    case Ownership::Unknown: break;
    }
    return UnitKind::Unknown;
}

constexpr bool IsLocalHuman(UnitKind kind) {
    return kind == UnitKind::LocalHuman;
}

constexpr bool IsActionTarget(UnitKind kind, int slot) {
    return IsLocalHuman(kind) && slot == kActionSlot;
}


constexpr size_t Index(Action action) {
    return static_cast<size_t>(action);
}

// Actions share the verified-hook mask with the cheats, above the cheat bits.
inline constexpr size_t kActionBitBase = 16;
static_assert(kCheatCount <= kActionBitBase);

constexpr uint32_t Bit(Action action) {
    return uint32_t{1} << (kActionBitBase + Index(action));
}

// Presses of a menu action that the game has not carried out yet; one press is one request.
class ActionRequests {
public:
    void Request(Action action) { counts_[Index(action)].fetch_add(1, std::memory_order_relaxed); }
    void Clear() {
        for (std::atomic<uint32_t>& count : counts_) {
            count.store(0, std::memory_order_relaxed);
        }
    }
    bool Pending(Action action) const { return counts_[Index(action)].load(std::memory_order_relaxed) != 0; }

    // True once per request.
    bool Take(Action action) {
        std::atomic<uint32_t>& count = counts_[Index(action)];
        uint32_t seen = count.load(std::memory_order_relaxed);
        while (seen != 0 && !count.compare_exchange_weak(seen, seen - 1, std::memory_order_relaxed)) {
        }
        return seen != 0;
    }

private:
    std::array<std::atomic<uint32_t>, kActionCount> counts_{};
};

// The actions that reach every local human once (the others change Player 1 only).
constexpr bool DeliversPerSlot(Action action) {
    return action == Action::LevelUp || action == Action::AddXpMultiplier;
}

inline constexpr int64_t kSlotStaleMs = 500;

// When each local slot last ran its player code; a slot silent for kSlotStaleMs has left.
class ObservedSlots {
public:
    ObservedSlots() { Clear(); }

    void Seen(int slot, int64_t now_ms) {
        if (ValidSlot(slot)) seen_[size_t(slot)].store(now_ms, std::memory_order_relaxed);
    }
    uint32_t Active(int64_t now_ms) const { return Mask(now_ms, true); }
    uint32_t Stale(int64_t now_ms) const { return Mask(now_ms, false); }
    void Clear() {
        for (std::atomic<int64_t>& seen : seen_) seen.store(kNever, std::memory_order_relaxed);
    }

private:
    static constexpr int64_t kNever = INT64_MIN;
    uint32_t Mask(int64_t now_ms, bool active) const {
        uint32_t mask = 0;
        for (int slot = 0; slot < kLocalPlayerSlots; ++slot) {
            const int64_t seen = seen_[size_t(slot)].load(std::memory_order_relaxed);
            if (seen != kNever && (now_ms - seen <= kSlotStaleMs) == active) mask |= 1u << slot;
        }
        return mask;
    }
    std::array<std::atomic<int64_t>, kLocalPlayerSlots> seen_;
};

// One action's delivery: a press is one application per local slot, each slot taking its own once.
class ActionRound {
public:
    // Presses count per slot; returns the pending slots.
    uint32_t Request(uint32_t slots) {
        if (Pending() == 0) served_.store(0, std::memory_order_relaxed);
        for (int slot = 0; slot < kLocalPlayerSlots; ++slot) {
            if (slots & (1u << slot)) counts_[size_t(slot)].fetch_add(1, std::memory_order_relaxed);
        }
        return Pending();
    }
    // A slot first seen while the round is open joins it, unless it already took its turn.
    void Learn(int slot) {
        if (!ValidSlot(slot) || Pending() == 0 || (served_.load(std::memory_order_relaxed) & (1u << slot))) return;
        uint32_t none = 0;
        counts_[size_t(slot)].compare_exchange_strong(none, 1, std::memory_order_relaxed);
    }
    void Drop(uint32_t slots) {
        for (int slot = 0; slot < kLocalPlayerSlots; ++slot) {
            if (slots & (1u << slot)) counts_[size_t(slot)].store(0, std::memory_order_relaxed);
        }
    }
    uint32_t Pending() const {
        uint32_t mask = 0;
        for (int slot = 0; slot < kLocalPlayerSlots; ++slot) {
            if (counts_[size_t(slot)].load(std::memory_order_relaxed) != 0) mask |= 1u << slot;
        }
        return mask;
    }
    bool Pending(int slot) const { return ValidSlot(slot) && (Pending() & (1u << slot)) != 0; }

    // True once per press and slot.
    bool Take(int slot) {
        if (!ValidSlot(slot)) return false;
        std::atomic<uint32_t>& count = counts_[size_t(slot)];
        uint32_t seen = count.load(std::memory_order_relaxed);
        while (seen != 0 && !count.compare_exchange_weak(seen, seen - 1, std::memory_order_relaxed)) {
        }
        if (seen != 0) served_.fetch_or(1u << slot, std::memory_order_relaxed);
        return seen != 0;
    }
    void Clear() {
        Drop(~0u);
        served_.store(0, std::memory_order_relaxed);
    }

private:
    std::array<std::atomic<uint32_t>, kLocalPlayerSlots> counts_{};
    std::atomic<uint32_t> served_{0};
};

// The single gate every reader passes: Online Play, or a cheat without a verified hook on this build, is Off.
constexpr int GatedValue(Cheat cheat, int value, bool online_locked, uint32_t supported) {
    return online_locked || (supported & Bit(cheat)) == 0 ? OffValue(cheat) : Listed(cheat, value);
}

// The builds with script sites in src/script_hook.cpp; each cheat is still offered only once its sites verified
// against the user's own files.
constexpr const char* kSupportedBuilds[] = {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"};

constexpr uint32_t kHookedEverywhere = Bit(Cheat::InfiniteHealth) | Bit(Cheat::InfiniteAmmo) | Bit(Cheat::InfiniteRush) |
                                       Bit(Cheat::FastCooldowns) | Bit(Cheat::MovementSpeed) |
                                       Bit(Cheat::DamageMultiplier) | Bit(Cheat::NoClip) | Bit(Cheat::Stealth) |
                                       Bit(Action::AddAbilityPoints) | Bit(Action::LevelUp) | Bit(Action::AddXpMultiplier);

constexpr uint32_t SupportedCheats(std::string_view build) {
    for (const char* supported : kSupportedBuilds) {
        if (build == supported) {
            return kHookedEverywhere;
        }
    }
    return 0;
}
inline constexpr char kLauncherPageSubtitle[] = "Optional gameplay modifiers";
inline constexpr char kLauncherHelp[] =
    "Press F10 while playing to open the Cheats menu. Changes made there apply only to the current session. Meant for "
    "offline and local play.";
inline constexpr char kOnlineLockoutText[] = "Cheats are disabled while Online Play is enabled";
inline constexpr char kSessionOnlyNote[] =
    "Only for the game started from this launcher: never saved, Off again the next time";
// The launcher gives a separate game process its session-only cheats as `--aln-session-cheat=<key>`; the game takes
// the argument only together with --aln-game (ALN_SESSION_CHEAT_ARGUMENT in launcher/aln_launcher.h is the same text).
inline constexpr char kSessionCheatArgument[] = "--aln-session-cheat=";

constexpr bool SessionOnlyCheatsAreToggles() {
    for (const CheatInfo& info : kCheats) {
        if (info.session_only && (info.choices.data() != kOffOn || info.choices[0].value != 0)) {
            return false;
        }
    }
    return true;
}
static_assert(SessionOnlyCheatsAreToggles());

} // namespace aln::cheats
