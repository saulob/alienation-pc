/* Invasion (docs/ONLINE.md, Invasion): the game's own invader join. The trap at the store of join_game_invader
 * (script_hook.cpp) reports every join the game starts; the launcher's Invade turns the join of its room into an invader
 * join, at that trap or, when an invitation never passes it, at the room.join. The trap at the store of is_invader in the
 * Join_Invite request then makes the request to the host an invader request; an invitation into a running mission gets
 * the game's own Invade flag at the menu manager's run_game, so its request, spawn and results are the invader's. The decision follows the squad's NP session id through the game's session join and its room lookup to the
 * room.join, which carries the role. An invasion that fails stays failed for that squad until an explicit cooperative
 * join of it; it is never joined cooperatively by a retry. */
#ifndef ALN_RUNTIME_INVASION_H
#define ALN_RUNTIME_INVASION_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { INVASION_FLAG_ABSENT = -1, INVASION_FLAG_FALSE = 0, INVASION_FLAG_TRUE = 1 };
enum { INVASION_ROLE_COOPERATIVE = 0, INVASION_ROLE_INVADER = 1, INVASION_ROLE_REFUSED = 2 };

/* Whether the game's invader join is trapped (the loader's script patches); an Invade needs it. */
void runtime_invasion_set_available(int available);
int runtime_invasion_available(void);
/* The launcher's Invade of the squad of NP session `session` (NULL or empty: none). Replaces an earlier intent. */
void runtime_invasion_set_intent(const char *session);
int runtime_invasion_pending(void);
/* The Invade's join event has been handed to the game: the intent now lives for a bounded time. */
void runtime_invasion_dispatched(void);
/* Explicit cancellation of the launcher's intent (logged with `why`). */
void runtime_invasion_cancel(const char *why);
/* Why this process may not invade (NULL: it may): a cheat took effect, the character is not verified. */
void runtime_invasion_set_blocker(const char *(*blocker)(void));
/* Millisecond clock, for tests; NULL restores the steady clock. */
void runtime_invasion_set_clock(uint64_t (*now_ms)(void));

/* At the game's store of join_game_invader: `session` is the join message's join_game (NULL when unreadable) and `flag`
 * its join_invader (INVASION_FLAG_*; ABSENT for the join of an invitation, which carries none). Returns the flag to
 * store: 1 invader, 0 cooperative. Only the launcher's own session is turned into an invader join. */
int runtime_invasion_join(const char *session, int flag);
/* NpWebApi session join of `session`: 0 refuses it. Refused only for a squad whose invasion failed or is refused; the
 * join that precedes the game's own invader join is let through and waits for it. */
int runtime_invasion_session_join(const char *session);
/* The room `session`'s session data names. */
void runtime_invasion_session_room(const char *session, uint64_t room);
/* The role of the room.join of `room`, once (INVASION_ROLE_*). Refused: the join must not be sent. */
int runtime_invasion_take_role(uint64_t room);
/* At the store of is_invader in the Join_Invite request to the host (`native`: the game already stores true): 1 when the
 * game is in, or joining, a room as the invader, so the request carries the flag the mission list's join sends. */
int runtime_invasion_request(int native);
/* At the menu manager's run_game copy of the mission (`invited`: its is_invited is true; `invade`: its invade,
 * INVASION_FLAG_*). 1 when it must become the game's own Invade mission: an invitation's mission without invade while
 * this process holds an admitted invader room. `mode`: the game mode the menu manager reads, for the log. Logged once
 * per room. */
int runtime_invasion_mission(int invited, int invade, const char *mode);

enum {
    INVASION_NATIVE_REQUEST = 0,     /* the menu manager's join request: is_invader */
    INVASION_NATIVE_GAME_INIT,       /* Game_Init: selected_mission.invade, which becomes extra_params.invade */
    INVASION_NATIVE_HOST_ADMISSION,  /* host: the request's is_invader */
    INVASION_NATIVE_HOST_PRESENT,    /* host: refused, the squad already has an invader */
    INVASION_NATIVE_HOST_DISABLED,   /* host: refused, invasion is not allowed */
    INVASION_NATIVE_PERMISSION,      /* joining player: the host's host_permission result */
    INVASION_NATIVE_KILLED_INVADER,  /* inc_killed_invaders */
    INVASION_NATIVE_KILLED_DEFENDER, /* inc_killed_defenders */
    INVASION_NATIVE_INVADER_DIED,    /* invader_killed */
    INVASION_NATIVE_DEFENDER_DIED,   /* host: a defender died to the invader */
    INVASION_NATIVE_COUNT
};
/* A step of the game's own invasion code ran (`flag`: the value it read, INVASION_FLAG_*). Logged, bounded per step;
 * the cooperative values of every ordinary join are logged only while this process is an admitted invader. */
void runtime_invasion_native(int event, int flag);
/* How many times `event` ran since the last reset. */
unsigned runtime_invasion_native_count(int event);

/* The lobby's answer to the invader room.join of `room`: code is NULL when admitted. */
void runtime_invasion_room_result(uint64_t room, int admitted, const char *code);
/* While a failed invader join is still refused, logs `what` the game did next with the time since the failure (the
 * failed-join screen's evidence); 0 otherwise. */
int runtime_invasion_after_failure(const char *what);
/* The game left (or lost) room `room`. */
void runtime_invasion_room_left(uint64_t room);
/* A message for the player about an invasion that did not start, once; 0 when there is none. */
int runtime_invasion_take_notice(char *text, size_t size);
/* The player-facing reason for a refused invader join, or NULL for a code that is not an invasion refusal. */
const char *runtime_invasion_refusal(const char *code);
void runtime_invasion_reset(void);

#ifdef __cplusplus
}
#endif

#endif
