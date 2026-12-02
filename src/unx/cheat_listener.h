// The one place a cheat that took effect is announced (docs/UNX.md): script_hook.cpp calls note_cheat_applied() from the
// game's thread, and the integrity bookkeeping listens. No link dependency between the two.
#pragma once

#include <atomic>

namespace aln::unx {

using CheatListener = void (*)();
inline std::atomic<CheatListener> g_cheat_listener{nullptr};
inline void set_cheat_listener(CheatListener listener) { g_cheat_listener.store(listener); }
inline void note_cheat_applied() {
    if (const CheatListener listener = g_cheat_listener.load()) listener();
}

} // namespace aln::unx
