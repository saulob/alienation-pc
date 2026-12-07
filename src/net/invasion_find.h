// Which public squads an invader may enter (docs/ONLINE.md, Invasion): one judgement for the launcher's Invade and its Find
// Invasion. Only what the lobby's rooms.list proves is judged here, with Invade Mission's
// per-build squad size; the Worker judges again at admission (character, game mode, 1.06 host level) and the game's
// own Join_Invite checks its game mode and world level.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace aln::net {

struct InvasionRoom {
    std::string session; // its NP session; empty when it cannot be entered
    std::string host;
    int players = 0, slots = 0;
    bool joinable = false;
    std::vector<std::pair<uint32_t, uint32_t>> ints; // the searchable room attributes
    std::string invasion; // "allowed", "disabled", "active"; empty when the host's game does not say
    bool invadable = false;
};

inline constexpr uint32_t kGameModeAttr = 0x4d, kWorldLevelAttr = 0x4f;
inline constexpr int kSmallSquadLimit = 3;

// 1.00 and CUSA04430 offer Invade Mission only for a squad of fewer than three.
bool small_squad_build(const std::string& build);
// Why a player of `build` may not invade this squad, or empty when it may.
std::string invasion_blocker(const InvasionRoom& room, const std::string& build);

} // namespace aln::net
