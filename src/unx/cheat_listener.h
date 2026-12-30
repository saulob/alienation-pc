// The one place a cheat that took effect is announced (docs/UNX.md): script_hook.cpp calls note_cheat_applied() from the
// game's thread, and the integrity bookkeeping listens. No link dependency between the two.
#pragma once

#include <atomic>
#include <cstdint>

namespace aln::unx {

// `cheats`: the aln_cheats.h bits of the hook that changed the game.
using CheatListener = void (*)(uint32_t cheats);
inline std::atomic<CheatListener> g_cheat_listener{nullptr};
inline void set_cheat_listener(CheatListener listener) { g_cheat_listener.store(listener); }
inline void note_cheat_applied(uint32_t cheats) {
    if (const CheatListener listener = g_cheat_listener.load()) listener(cheats);
}

} // namespace aln::unx
