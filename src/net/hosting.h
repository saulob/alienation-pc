// Hosting Preferences (Online settings): the player's starting choice for who may join a new mission and whether it may
// be invaded. "game" keeps whatever the game's own mission screen holds; the other values are only an initial choice,
// the game's options stay changeable in the game.
#pragma once

#include <string>
#include <string_view>

namespace aln::net {

inline constexpr char kHostingGame[] = "game";
inline constexpr char kHostingPublic[] = "public";
inline constexpr char kHostingFriends[] = "friends";
inline constexpr char kHostingInvite[] = "invite";
inline constexpr char kHostingOn[] = "on";
inline constexpr char kHostingOff[] = "off";

enum class HostVisibility { kGame, kPublic, kFriendsOnly, kInviteOnly };
enum class HostInvasion { kGame, kOn, kOff };

inline HostVisibility ParseHostVisibility(std::string_view value) {
    if (value == kHostingPublic) return HostVisibility::kPublic;
    if (value == kHostingFriends) return HostVisibility::kFriendsOnly;
    if (value == kHostingInvite) return HostVisibility::kInviteOnly;
    return HostVisibility::kGame;
}

inline HostInvasion ParseHostInvasion(std::string_view value) {
    if (value == kHostingOn) return HostInvasion::kOn;
    if (value == kHostingOff) return HostInvasion::kOff;
    return HostInvasion::kGame;
}

// A saved value that is not one of the choices (a damaged or newer file) is the game's own setting, never a guess.
inline std::string NormalizeHostVisibility(std::string_view value) {
    switch (ParseHostVisibility(value)) {
    case HostVisibility::kPublic: return kHostingPublic;
    case HostVisibility::kFriendsOnly: return kHostingFriends;
    case HostVisibility::kInviteOnly: return kHostingInvite;
    case HostVisibility::kGame: break;
    }
    return kHostingGame;
}

inline std::string NormalizeHostInvasion(std::string_view value) {
    switch (ParseHostInvasion(value)) {
    case HostInvasion::kOn: return kHostingOn;
    case HostInvasion::kOff: return kHostingOff;
    case HostInvasion::kGame: break;
    }
    return kHostingGame;
}

// The game mode a new mission starts in: the mission screen's Data.game_mode ("normal" or another string for Hardcore).
enum class HostMode { kUnknown, kNormal, kHardcore };

// What a new mission starts with: the game's fields behind the three visibilities (friends_only, is_private) and the
// invasion switch. `*_set` false: the preference leaves that option to the game.
struct HostingStart {
    bool visibility_set = false, friends_only = false, is_private = false;
    bool invasion_set = false, invasion_allowed = true;
};

// Hardcore always allows invasion (the game offers no switch for it), so an explicit choice there starts it allowed. The
// game's Invite Only option clears invasion, so Invite Only starts with it off. A mode that is not known never starts
// invasion off.
inline HostingStart HostingStartOf(HostVisibility visibility, HostInvasion invasion, HostMode mode) {
    HostingStart start;
    switch (visibility) {
    case HostVisibility::kPublic: start.visibility_set = true; break;
    case HostVisibility::kFriendsOnly:
        start.visibility_set = true;
        start.friends_only = true;
        break;
    case HostVisibility::kInviteOnly:
        start.visibility_set = true;
        start.is_private = true;
        break;
    case HostVisibility::kGame: break;
    }
    if (invasion == HostInvasion::kOn || (invasion == HostInvasion::kOff && mode != HostMode::kUnknown)) {
        start.invasion_set = true;
        start.invasion_allowed = invasion == HostInvasion::kOn || mode == HostMode::kHardcore;
    }
    if (mode == HostMode::kNormal && start.is_private) {
        start.invasion_set = true;
        start.invasion_allowed = false;
    }
    return start;
}

} // namespace aln::net
