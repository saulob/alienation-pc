/* The cheat state shared by the in-game menus (video core), the loader and the game hooks. Values are those of
 * aln_cheats.h; every reader gets Off while Online Play is on or the cheat has no verified hook on this build. */
#ifndef ALN_RUNTIME_CHEATS_H
#define ALN_RUNTIME_CHEATS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The effective Online Play setting (alienation.ini and ALN_ONLINE): on locks every cheat Off for the whole process.
 * Called before runtime_cheats_start; turning it on also drops whatever is already set. */
void runtime_cheats_set_online(int online);
int runtime_cheats_online_locked(void);

/* The start of a game session: the saved values (one per cheat, aln_saved_cheats) and the cheats this build has
 * verified hooks for. Every change the F10 menu made is dropped. */
void runtime_cheats_start(const int *saved, size_t count, unsigned supported);
unsigned runtime_cheats_supported(void);
/* The cheats whose game hooks went in; anything else stays Off. */
void runtime_cheats_set_supported(unsigned supported);

/* The effective value of a cheat (an aln::cheats::Cheat), as every hook must read it. */
int runtime_cheat_value(int cheat);
/* 1 when the F10 menu changed the cheat away from its saved value this session. */
int runtime_cheat_overridden(int cheat);

/* The F10 menu: 0 moves to the next value and wraps, -1 and 1 step. Only this session changes; nothing is saved.
 * Returns the new effective value; nothing changes while the cheat is locked. */
int runtime_cheat_change(int cheat, int direction);

/* The F10 / F1 action rows (an aln::cheats::Action): one press is one request, which the game hook takes once. Nothing
 * is requested while Online Play is on or the action has no verified hook; closing the menu drops what was not taken. */
void runtime_cheat_action(int action);
int runtime_cheat_action_pending(int action);
int runtime_cheat_take_action(int action);
void runtime_cheat_clear_actions(void);
int runtime_cheat_action_usable(int action);

/* The "Cheats:" log lines; returns how many cheats are effectively on. */
int runtime_cheats_log_state(void);

/* DEBUG_SAULO: called after every F10 / F1 change, so the log shows what the game hooks did so far. */
void runtime_cheats_debug_observer(void (*observer)(void));

/* The verified hooks of a game build ("CUSA00062-1.06"), aln::cheats::Bit of each cheat and action; 0 for an unknown
 * build. */
unsigned runtime_cheats_supported_for(const char *build);

#ifdef __cplusplus
}
#endif

#endif
