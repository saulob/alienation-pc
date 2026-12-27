// Where Player 1 stands, for mouse aiming: script_hook.cpp notes it from the game's thread, aim_camera.cpp reads it.
// No link dependency between the two.
#pragma once

#include <chrono>
#include <cstring>
#include <mutex>

namespace aln::aim {

// The game hands Player 1 the controls every frame; this long without it, no character is in play.
inline constexpr std::chrono::milliseconds kPlayerFresh{250};

struct PlayerSpot {
    std::mutex mutex;
    float at[3] = {};
    std::chrono::steady_clock::time_point noted{};
    std::chrono::steady_clock::time_point appeared{}; // when this character came into play
    int seat = -1;
    int left = -1; // the seat before this one
    bool observed = false; // the game's script reports positions in this session
};
inline PlayerSpot g_player_spot;

inline void SetObserved(bool observed) {
    std::scoped_lock lock{g_player_spot.mutex};
    g_player_spot.observed = observed;
}

// `local`: a player this computer controls; `controller`: the one the game reads for them, 0 is Player 1's; `seat`: their
// place in the session. After a change of seat a character still running in the old one no longer counts.
inline void NotePlayer(bool local, int controller, int seat, float x, float y, float z,
                       std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
    if (!local || controller != 0) return;
    std::scoped_lock lock{g_player_spot.mutex};
    PlayerSpot &spot = g_player_spot;
    const bool in_play = spot.seat >= 0 && now - spot.noted <= kPlayerFresh;
    if (in_play && seat == spot.left) return;
    if (!in_play || seat != spot.seat) {
        spot.appeared = now;
        spot.left = in_play ? spot.seat : -1;
    }
    spot.at[0] = x, spot.at[1] = y, spot.at[2] = z;
    spot.seat = seat;
    spot.noted = now;
}

// False while no character of Player 1 is in play. `appeared`: a camera last moved before then showed something else.
inline bool ReadPlayer(float at[3], std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now(),
                       std::chrono::steady_clock::time_point *appeared = nullptr) {
    std::scoped_lock lock{g_player_spot.mutex};
    const PlayerSpot &spot = g_player_spot;
    if (spot.seat < 0 || now - spot.noted > kPlayerFresh) return false;
    std::memcpy(at, spot.at, sizeof(spot.at));
    if (appeared) *appeared = spot.appeared;
    return true;
}

inline void ForgetPlayers() {
    std::scoped_lock lock{g_player_spot.mutex};
    g_player_spot.seat = -1;
}

} // namespace aln::aim
