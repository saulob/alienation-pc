// What a client tells the lobby about itself (docs/ONLINE.md): the online protocol that decides who can play together,
// and the port version and platform players see.
#pragma once

#include <string>
#include <string_view>

namespace aln::net {

// Raise it when a change stops this build from playing with the previous one. Builds with the same value play together
// whatever their port version; a client that sends none (older builds) counts as 0 and is never compatible.
inline constexpr int kOnlineProtocolVersion = 1;
// CUSA00062 1.00 and CUSA04430 since the port gives them the difficulty levels and corrections of 1.06: a port before that
// would give the same enemies another level.
inline constexpr int kCompletedBuildProtocolVersion = 2;
// A game that got only one of the two parts simulates like neither of the versions above and meets only its like. The next
// version is 5.
inline constexpr int kCorrectionsOnlyProtocolVersion = 3;
inline constexpr int kLevelsOnlyProtocolVersion = 4;

// The parts of the port's completion of a build that change the simulation, as far as this game's scripts have them.
struct Simulation {
    bool corrections = true;
    bool levels = true;
};
int online_protocol(std::string_view game_build, Simulation simulation = {});

// The lobby's game key. Players meet only with the same online protocol and the same game build (hello `build`): the
// game's lockstep simulation needs both peers to run the same executable.
inline constexpr char kOnlineGame[] = "Alienation";

// Whether two players of `game_build` can play together; only the same game build ever does.
bool online_compatible(int remote_protocol, std::string_view game_build);

// The CMake project VERSION ("0.8.0").
const std::string& port_version();

// "Windows", "Linux", or "Steam Deck" when the DMI identity is Valve's Jupiter (LCD) or Galileo (OLED).
std::string platform_name(bool windows, const std::string& dmi_vendor, const std::string& dmi_product);
const std::string& host_platform();

// "Windows · v0.8.0"; the platform alone without a version.
std::string system_type_text(const std::string& platform, const std::string& version);

} // namespace aln::net
