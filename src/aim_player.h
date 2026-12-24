// Where player 1 stands, for mouse aiming: script_hook.cpp notes it from the game's thread, aim_camera.cpp reads it. No link
// dependency between the two.
#pragma once

#include <chrono>
#include <mutex>

namespace aln::aim {

struct PlayerSpot {
    std::mutex mutex;
    float at[3] = {};
    bool known = false;
    std::chrono::steady_clock::time_point noted{};
};
inline PlayerSpot g_player_spot;

inline void NotePlayer(float x, float y, float z) {
    const auto now = std::chrono::steady_clock::now();
    std::scoped_lock lock{g_player_spot.mutex};
    g_player_spot.at[0] = x;
    g_player_spot.at[1] = y;
    g_player_spot.at[2] = z;
    g_player_spot.known = true;
    g_player_spot.noted = now;
}

} // namespace aln::aim
