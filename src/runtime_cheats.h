/* The cheat state shared by the in-game menus (video core), the loader and the game hooks. Values are those of
 * aln_cheats.h; every reader gets Off while Online Play is on or the cheat has no verified hook on this build. */
#ifndef ALN_RUNTIME_CHEATS_H
#define ALN_RUNTIME_CHEATS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The effective Online Play setting (alienation.ini and ALN_ONLINE): on locks every cheat Off for the whole process.
 * Called before runtime_cheats_start; turning it on also drops whatever is already set. */
void runtime_cheats_set_online(int online);
int runtime_cheats_online_locked(void);
/* The gameplay step rate the game was started with (30 or 60): the game advances one fixed step per frame. */
void runtime_cheats_set_gameplay_fps(int fps);
int runtime_cheats_gameplay_fps(void);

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

/* Level Up and Add XP Multiplier are delivered once to every local human slot: a press makes a round whose pending
 * slots are those seen recently (runtime_cheat_observe_slot, called by each local human's player code). Each slot takes
 * its own turn once, in any order. runtime_cheat_take_action does not serve these two. */
void runtime_cheat_observe_slot(int slot);
unsigned runtime_cheat_action_slots(int action);
int runtime_cheat_action_pending_slot(int action, int slot);
int runtime_cheat_take_action_slot(int action, int slot);
/* Replaces the clock of the stale-slot rule and No Clip (tests). */
void runtime_cheats_set_clock(int64_t (*now_ms)(void));
int64_t runtime_cheats_now_ms(void);

/* Whether a gameplay cheat may change a player machine of this aln::cheats::UnitKind: only a local human, never under
 * Online Play. Every game hook asks here; nothing else decides who is local. */
int runtime_cheat_unit_applies(int kind);
/* The one-shot actions: only the local human in aln::cheats::kActionSlot (Player 1), never under Online Play. */
int runtime_cheat_action_target(int kind, int slot);

/* The ability points the Add Ability Points action granted this session, per tree; 0 under Online Play. */
int runtime_cheat_points_bonus(void);
void runtime_cheat_points_bonus_add(int points);

/* Whether the cheat hooks go into a game build at all: a build with verified sites, and Online Play off. */
int runtime_cheats_hooks_wanted(const char *build);

/* The "Cheats:" log lines; returns how many cheats are effectively on. */
int runtime_cheats_log_state(void);

/* The verified hooks of a game build ("CUSA00062-1.06"), aln::cheats::Bit of each cheat and action; 0 for an unknown
 * build. */
unsigned runtime_cheats_supported_for(const char *build);

#ifdef __cplusplus
}
#endif

#endif
