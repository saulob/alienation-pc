#include "net/invasion_find.h"

namespace aln::net {
namespace {

uint32_t room_int(const InvasionRoom& room, uint32_t attr, uint32_t fallback) {
    for (const auto& [id, value] : room.ints)
        if (id == attr) return value;
    return fallback;
}

} // namespace

bool small_squad_build(const std::string& build) {
    return build == "CUSA00062-1.00" || build == "CUSA04430-1.00";
}

std::string invasion_blocker(const InvasionRoom& room, const std::string& build) {
    if (room.session.empty()) return "This squad cannot be entered from the launcher.";
    if (room.invasion.empty()) return "The host's game does not say whether it allows invasion.";
    if (room.invasion == "disabled") return "The host does not allow invasion.";
    if (room.invasion == "active") return "The squad already has an invader.";
    if (room_int(room, kGameModeAttr, 0) & 1) return "Hardcore squads cannot be invaded.";
    if (!room.joinable) return "The squad is full or closed.";
    if (small_squad_build(build) && room.players >= kSmallSquadLimit)
        return "This game version lets an invader enter only a squad of one or two players.";
    if (!room.invadable) return "This squad cannot be invaded now.";
    return {};
}

} // namespace aln::net
