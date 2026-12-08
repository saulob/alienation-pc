/* Invasion (docs/ONLINE.md, Invasion): the game's own invader join. The trap where a mission screen stores join_invader
 * (script_hook.cpp) reports the player's choice; the game's own Invade Mission joins its room-list entry directly, so
 * that decision binds the next room.join. The launcher's Invade is an invitation, which passes no mission screen: it is
 * decided at the room.join of its squad, which the NP session's join and room lookup name. The trap at the store of
 * is_invader in the Join_Invite request then makes the request to the host an invader request; an invitation into a
 * running mission gets the game's own Invade flag at the menu manager's run_game, so its request, spawn and results are
 * the invader's. An invasion that fails stays failed for that squad until the player's own new join of it (every session
 * invitation event is one; the game's retries make none); it is never joined cooperatively by a retry. */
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

/* A mission screen's join choice (1 Invade Mission, 0 Enter Mission); it names its room later, not a session. */
void runtime_invasion_choose(int invade);
/* The player asked to join the squad of NP session `session` cooperatively (an accepted invitation or a Join), before
 * the game is told: it supersedes an unfinished or failed Invade of that squad. */
void runtime_invasion_cooperative_request(const char *session);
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
/* 1 while the player and the game still wait for the answer to the invader room.join sent for `room`. */
int runtime_invasion_join_wanted(uint64_t room);
/* The game left `room` (0: any) or went offline before that answer: no notice, and its retries stay refused. */
void runtime_invasion_join_abandoned(uint64_t room);
/* While a failed invader join is still refused, logs `what` the game did next with the time since the failure (the
 * failed-join screen's evidence); 0 otherwise. */
int runtime_invasion_after_failure(const char *what);
/* At the Join_Invite screen's join timeout test (`session`: the screen's session_id): 1 while the invader join of that
 * session has failed, so the screen takes its own timeout branch now instead of waiting out its 45 s. */
int runtime_invasion_invite_failed(const char *session);
/* The Battles map started (1) or stopped (0) showing online missions, with the world level the game sent (-1: none): its
 * startViewingOnlineMissions and stopViewingOnlineMissions. Logged with the room searches made meanwhile. */
void runtime_invasion_map_viewing(int viewing, int64_t world_level);
/* The world level the game's own room search asks for. */
void runtime_invasion_map_world(int64_t world_level);
/* The game issued a Matching2 room search of its own (a join code's search is not one). */
void runtime_invasion_map_searched(void);
/* A room search of the game's own answered with `rooms` rooms. */
void runtime_invasion_map_search_done(unsigned rooms);
/* Network_Manager listed a searched room among the map's missions: its owner, the mission's level and its
 * invasion_allowed (INVASION_FLAG_*); NULL for what could not be read. Logged once per room and mission while shown. */
void runtime_invasion_map_listed(const char *owner, const char *level, int invasion);
/* Data's add_online_mission listed mission `id` (a UNX record's number, a Matching2 room's owner) with its host_id.login
 * and level; psn INVASION_FLAG_TRUE for a Matching2 room. Logged once per mission while shown. */
void runtime_invasion_map_mission(const char *id, const char *host, const char *level, int psn);
enum {
    INVASION_MISSION_TOO_MANY = 0, /* more than 50 of the same base mission already listed */
    INVASION_MISSION_PSN_REFUSED,  /* a Matching2 room while UNX is connected */
    INVASION_MISSION_BROKEN,       /* the UNX event helper's broken-record branch */
    INVASION_MISSION_REFUSAL_COUNT
};
/* The game refused an online mission (INVASION_MISSION_*): the first of each kind is logged, all are counted. */
void runtime_invasion_map_mission_refused(int why);

enum {
    INVASION_UNX_RECV_EVENT = 0,   /* the game's script read an event message the receive thread decoded */
    INVASION_UNX_RECV_RESPONSE,    /* it read a response (seq) message */
    INVASION_UNX_DISPATCH,         /* an event-name comparison of the dispatcher matched */
    INVASION_UNX_DATA_TABLE,       /* the dispatcher's is_table(Data) test */
    INVASION_UNX_USER,             /* the user_idx == 0 gate (1.06) */
    INVASION_UNX_HELPER,           /* the mission conversion helper was entered with an event record */
    INVASION_UNX_PLATFORM,         /* host_platform compared with the game's platform() */
    INVASION_UNX_TEST_PROP,        /* property_set_get_value("test_mode") */
    INVASION_UNX_TEST_META,        /* the record's metadata.test_mode */
    INVASION_UNX_BASE_ID,          /* presence of base_id */
    INVASION_UNX_BASE_TYPE,        /* presence of base_type */
    INVASION_UNX_DROP_RECORD,      /* silent drop: the record is not a table */
    INVASION_UNX_DROP_TEST,        /* silent drop: test_mode mismatch */
    INVASION_UNX_DROP_PLATFORM,    /* silent drop: host_platform mismatch */
    INVASION_UNX_DROP_BASE,        /* silent drop: base_type or base_id missing */
    INVASION_UNX_TO_DATA,          /* the helper sends add_online_mission to Data */
    INVASION_UNX_DATA_ENTRY,       /* Data's add_online_mission handler ran */
    INVASION_UNX_DATA_DUPLICATE,   /* Data already lists a mission with this id: the new one is ignored */
    INVASION_UNX_DATA_NO_BASE,     /* Data's "unknown base mission": no base mission has the record's base_id */
    INVASION_UNX_MAP_NEW,          /* the Battles map's new_mission screen message */
    INVASION_UNX_MAP_NO_TYPE,      /* the map's "target type missing" refusal */
    INVASION_UNX_COUNT
};
/* A step of the game's own online-mission event path ran for `mission` (NULL: unknown); `detail` is what it read there.
 * Counted per stage; logged when the mission or detail differs from the stage's last logged one, bounded per stage. */
void runtime_invasion_unx_stage(int stage, const char *mission, const char *detail);
unsigned runtime_invasion_unx_stage_count(int stage);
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
