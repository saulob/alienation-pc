/* Cheat hooks inside the game's Stated bytecode. Verified instructions of the player machine are marked in the
 * guest's copy of the bytecode with an opcode the compiler never emits; the interpreter's jump table entry for that
 * opcode runs script_trap_handler, which applies the cheat to the VM state and resumes the original instruction.
 * Names in the VM are heap strings (type 0x1c), not the machine handles 0x0e / 0x10: identity checks compare them as
 * the interpreter does. */
#ifndef ALN_SCRIPT_HOOK_H
#define ALN_SCRIPT_HOOK_H

#include <stddef.h>
#include <stdint.h>

#include "guest_hook.h"
#include "site_locate.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SCRIPT_ACTION_HEALTH_FLOOR = 1, /* setf hitpoints: the player's own health component never goes down */
    SCRIPT_ACTION_RUSH_KEEP,        /* setv rush_cooldown_timer: the timer never goes up */
    SCRIPT_ACTION_MAGAZINE_KEEP,    /* setf current_ammo: a player-owned weapon's magazine is not used up */
    SCRIPT_ACTION_MOVE_SPEED,       /* the player's locomotion speed multiplier on top, before it is returned */
    SCRIPT_ACTION_COOLDOWN_GRENADE, /* an equipment slot's per-frame refill on top: it fills faster */
    SCRIPT_ACTION_COOLDOWN_ABILITY, /* the "charging" ability's ready check: its charge_phase fills a step per frame */
    SCRIPT_ACTION_XP_TICK,          /* the player's per-tick XP credit: where the one-shot actions are carried out */
    SCRIPT_ACTION_LEVEL_CHECK,      /* the game's level-up check: a pending Level Up meets the threshold once */
    SCRIPT_ACTION_POINTS_PLAYER,    /* the player's unused ability point count starts with the session bonus */
    SCRIPT_ACTION_POINTS_MENU,      /* the talent menu's copy of that count */
    SCRIPT_ACTION_DAMAGE_SCALE,     /* setf hitpoints of an enemy's health step: a local player's hit removes N times */
    SCRIPT_ACTION_NOCLIP_TOGGLE,    /* the player's free-movement toggle test: No Clip switches the game's own mode */
    SCRIPT_ACTION_NOCLIP_PLACE,     /* setv wallhack_marker_pos: where free movement places the player this frame */
    SCRIPT_ACTION_NOCLIP_GROUND,    /* the free-movement ground probe's `hit` branch: only ground near the character's */
    SCRIPT_ACTION_NOCLIP_ENTRY,     /* the free-movement block's `wallhack == true` branch: counted, never changed */
    SCRIPT_ACTION_NOCLIP_RESUME,    /* the first instruction after the toggle branch: counted, never changed */
    SCRIPT_ACTION_NOCLIP_STEP,      /* the instructions between it and the block's test: counted, never changed */
    SCRIPT_ACTION_NOCLIP_FALL,      /* free movement's fall_through branch (1.06, KR): its drop skipped while No Clip moves */
    SCRIPT_ACTION_STEALTH,          /* the player's stealth `invisible` store: enemies skip local humans */
    SCRIPT_ACTION_AIM_PLAYER,       /* the player's script takes this frame's controls, which it does not while a menu of the
                                       game is open: observed for mouse aiming; not a cheat */
    SCRIPT_ACTION_MISSION_BEGAN,    /* the main machine enters Game_Init: a mission or its next level begins: observed */
    SCRIPT_ACTION_MISSION_ENDED,    /* ... and Shutdown_Game, which every mission ends with: observed */
    SCRIPT_ACTION_INVADER_REQUEST,  /* setf is_invader of the Join_Invite client_join_game_request: Invasion, online only */
    SCRIPT_ACTION_INVADER_CHOICE,   /* setf join_invader of the stop_scan a mission screen sends: the player's role
                                       (runtime_invasion.h); not a cheat */
    SCRIPT_ACTION_INVADER_MISSION,  /* the menu manager's run_game copy of the mission: an admitted invader's invitation
                                       mission gets the game's own Invade flag (selected_mission.invade = true) */
    SCRIPT_ACTION_INVADER_REQUEST_MENU,     /* setf is_invader of the menu manager's join requests: observed */
    SCRIPT_ACTION_INVADER_GAME_INIT,        /* Game_Init's selected_mission.invade test: observed */
    SCRIPT_ACTION_INVADER_HOST_ADMISSION,   /* the host's request.is_invader test: observed */
    SCRIPT_ACTION_INVADER_HOST_PRESENT,     /* the host refuses a second invader: observed */
    SCRIPT_ACTION_INVADER_HOST_DISABLED,    /* the host refuses an invader while invasion is off (1.06, KR): observed */
    SCRIPT_ACTION_INVADER_PERMISSION,       /* the joining player's host_permission result: observed */
    SCRIPT_ACTION_INVASION_KILLED_INVADER,  /* the game counts a killed invader: observed */
    SCRIPT_ACTION_INVASION_KILLED_DEFENDER, /* the game counts a defender killed by the invader: observed */
    SCRIPT_ACTION_INVASION_INVADER_DIED,    /* the invader died: observed */
    SCRIPT_ACTION_INVASION_DEFENDER_DIED,   /* a defender died to the invader (host side): observed */
    SCRIPT_ACTION_INVITE_TIMEOUT,           /* the Join_Invite screen's join timeout test: taken at once for its failed
                                               invader join */
    SCRIPT_ACTION_ONLINE_MISSION_ADDED,     /* Network_Manager adds a searched room to the map's missions: observed */
    SCRIPT_ACTION_ONLINE_MISSION_LISTED,    /* Data adds an online mission to the Battles map's list: observed */
    SCRIPT_ACTION_ONLINE_MISSION_TOO_MANY,  /* Data refuses one past its 50: observed */
    SCRIPT_ACTION_ONLINE_MISSION_PSN_REFUSED, /* Data refuses a Matching2 room while UNX is connected: observed */
    SCRIPT_ACTION_ONLINE_MISSION_BROKEN,    /* the UNX event helper refuses a server record: observed */
    SCRIPT_ACTION_HOSTING_RESTORE_INVASION, /* the mission screen's restore of its saved options: invasion_allowed */
    SCRIPT_ACTION_HOSTING_RESTORE_PRIVATE,  /* ... is_private */
    SCRIPT_ACTION_HOSTING_RESTORE_FRIENDS,  /* ... friends_only */
    SCRIPT_ACTION_HOSTING_SQUAD_PRIVATE,    /* the squad message built from the saved options: is_private */
    SCRIPT_ACTION_HOSTING_SQUAD_FRIENDS,    /* ... friends_only */
    SCRIPT_ACTION_HOSTING_SQUAD_INVASION,   /* ... invasion_allowed */
    SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, /* the player picks a visibility in the mission screen */
    SCRIPT_ACTION_HOSTING_TOUCH_INVASION,   /* the player switches invasion in the mission screen */
    /* The UNX online-mission event path, observed only: each reports the operands the game's own instruction is about
     * to read, per stage (runtime_invasion_unx_stage). */
    SCRIPT_ACTION_UNX_RECV_MESSAGE,         /* the receive loop's `Event` test of a server message */
    SCRIPT_ACTION_UNX_EVENT_NAME,           /* an event-name comparison of the event chain */
    SCRIPT_ACTION_UNX_EVENT_TABLE,          /* is_table(Data) of onlineMissionAvailable / Created */
    SCRIPT_ACTION_UNX_EVENT_USER,           /* user_idx == 0 gate of that handler (1.06 only) */
    SCRIPT_ACTION_UNX_HELPER_ENTRY,         /* the event helper's entry: the record as the game decoded it */
    SCRIPT_ACTION_UNX_BASE_TYPE,            /* the helper's presence test of base_type */
    SCRIPT_ACTION_UNX_BASE_ID,              /* ... of base_id */
    SCRIPT_ACTION_UNX_PLATFORM,             /* host_platform == platform() */
    SCRIPT_ACTION_UNX_TEST_PROP,            /* global_settings.test_mode of this machine */
    SCRIPT_ACTION_UNX_TEST_META,            /* metadata.test_mode of the record */
    SCRIPT_ACTION_UNX_DROP_RECORD,          /* the helper's printed refusal: not a table or no id */
    SCRIPT_ACTION_UNX_DROP_TEST,            /* the helper drops the record: test_mode differs */
    SCRIPT_ACTION_UNX_DROP_PLATFORM,        /* ... host_platform differs */
    SCRIPT_ACTION_UNX_DROP_BASE,            /* ... base_type or base_id missing */
    SCRIPT_ACTION_UNX_TO_DATA,              /* the helper sends add_online_mission to Data */
    SCRIPT_ACTION_UNX_DATA_ENTRY,           /* Data's add_online_mission handler starts */
    SCRIPT_ACTION_UNX_DATA_DUPLICATE,       /* Data ignores a mission whose id is already listed */
    SCRIPT_ACTION_UNX_MAP_NEW,              /* the Battles map receives new_mission */
    SCRIPT_ACTION_UNX_MAP_NO_TYPE,          /* ... and refuses a mission without a type */
    SCRIPT_ACTION_UNX_DATA_NO_BASE,         /* Data finds no base mission with the record's base_id: observed */
} ScriptAction;

/* The bit of the Invasion sites in the masks of script_sites_verify and script_sites_apply; no aln_cheats.h bit. */
#define SCRIPT_INVASION_BIT (1u << 30)
/* The bit of the Hosting Preferences sites (runtime_hosting.h); no aln_cheats.h bit. */
#define SCRIPT_HOSTING_BIT (1u << 29)
/* The bit of the observe-only UNX online-mission sites: verified and trapped on their own, so a failed one never
 * withholds the invasion sites. */
#define SCRIPT_UNX_DIAG_BIT (1u << 28)
/* The player's position for mouse aiming; no aln_cheats.h bit, and read online too. */
#define SCRIPT_AIM_BIT (1u << 27)
/* When a mission begins and ends (unx/mission_clock.h); no aln_cheats.h bit. */
#define SCRIPT_MISSION_BIT (1u << 26)

typedef struct {
    ScriptAction action;
    uint32_t offset;     /* from the code base */
    uint8_t opcode;      /* the instruction's own opcode */
    uint8_t before;      /* bytes of `window` before the instruction */
    const char *window;  /* hex, unique in the build's code */
} ScriptSite;

typedef struct {
    const char *build;
    uint32_t dispatch, table, trap_handler; /* eboot image offsets */
    uint32_t code_base, code_size;          /* bytecode header words 5 and 6 */
    uint16_t player_const;                  /* constant of "AN.Player.Player_Character" */
    const ScriptSite *sites;
    size_t site_count;
    uint32_t interpreter, resolver;         /* eboot image offsets */
    uint16_t charging_const;                /* constant of the ability state "charging" */
    uint16_t enemy_tag_const;               /* constant of the enemy tag "alien" */
    uint32_t transform_native;              /* eboot image offset of the rigidbody_set_transform native */
} ScriptBuild;

typedef enum {
    SCRIPT_OWNER_UNKNOWN = 0, /* a reference that does not resolve, a cycle or a chain too long */
    SCRIPT_OWNER_OTHER,       /* the chain ends at a machine that is not a player */
    SCRIPT_OWNER_PLAYER,      /* the machine is AN.Player.Player_Character */
    SCRIPT_OWNER_PLAYER_OWNED /* its owner chain reaches AN.Player.Player_Character */
} ScriptOwnership;

enum { SCRIPT_OWNER_MAX_DEPTH = 4 };

enum {
    SCRIPT_TRAP_OPCODE = 0x44,
    SCRIPT_OPCODE_COUNT = 0x75,
};

const ScriptBuild *script_hook_build(const char *build);

/* The aln::cheats::Cheat bits a site serves. */
unsigned script_site_cheat_bit(ScriptAction action);
/* The cheats all of whose sites are in the build's table. */
unsigned script_build_cheats(const ScriptBuild *build);
/* SCRIPT_INVASION_BIT when the build has the invader-join sites, else 0. */
unsigned script_build_invasion(const ScriptBuild *build);
/* SCRIPT_HOSTING_BIT when the build has the Hosting Preferences sites, else 0. */
unsigned script_build_hosting(const ScriptBuild *build);
/* SCRIPT_UNX_DIAG_BIT when the build has UNX online-mission observer sites, else 0. */
unsigned script_build_unx_diag(const ScriptBuild *build);
/* SCRIPT_AIM_BIT when the build has the site mouse aiming reads the player's position at. */
unsigned script_build_aim(const ScriptBuild *build);
/* SCRIPT_MISSION_BIT when the build has the sites a mission begins and ends at, else 0. */
unsigned script_build_mission(const ScriptBuild *build);

/* Checks the inflated bytecode: header, names, an instruction sweep (every site on an instruction boundary, the trap
 * opcode never emitted), each window exact and unique, sites distinct. Returns the cheats of `wanted` whose every site
 * verifies; `why` names the first failure. */
unsigned script_sites_verify(const uint8_t *bytecode, size_t size, const ScriptBuild *build, unsigned wanted,
                             const char **why);

/* Writes the trap opcode at the sites of `cheats` (their windows are checked again first) and makes them the active
 * traps of the handler. Returns the cheats trapped. */
unsigned script_sites_apply(uint8_t *bytecode, size_t size, const ScriptBuild *build, unsigned cheats);

/* 1.00 builds no squad message of its own: the port's code at bytecode + from does (PARITY_SQUADS). Traps its three stores
 * like those of the later builds, all or none, once the Hosting sites are active. Returns whether they are trapped. */
int script_squad_sites_add(uint8_t *bytecode, size_t size, const ScriptBuild *build, size_t from);
unsigned script_traps_active(void);
/* No Clip's phase for Player 1 (an aln::noclip::Phase); 0 is Off. */
int script_noclip_phase(void);
/* The cheats the verified interpreter supports: those that follow `owner` need the resolver to have verified. */
unsigned script_owner_cheats(void);
/* Whether owner checks may run: script_hook_install sets it from script_resolver_verify. */
void script_resolver_set_verified(int verified);
void script_traps_reset(void);

/* Checks the interpreter of the eboot image and points the trap opcode's table entry at the handler. */
int script_interpreter_verify(const uint8_t *image, uint64_t size, const ScriptBuild *build, const char **why);
size_t script_hook_stub_bytes(void);
int script_hook_install(uint8_t *image, uint64_t size, const char *build, uint8_t *stubs, size_t stubs_size);

void GUEST_HOOK_ABI script_trap_handler(GuestRegs *regs);

/* Checks the game's machine reference resolver and the interpreter context it reads; the cheats that follow
 * `owner` need it. */
int script_resolver_verify(const uint8_t *image, uint64_t size, const ScriptBuild *build, const char **why);

/* Checks the game's rigidbody_set_transform native and remembers the rigid body type it accepts (a global of `image`,
 * read at run time), so No Clip's snapshots can read the placement request it stores. Read only; No Clip works without. */
int script_body_verify(const uint8_t *image, uint64_t size, const ScriptBuild *build, const char **why);
void script_body_reset(void);
/* The game's script loader walks the code once at load with these instruction lengths (64 opcodes; any other opcode
 * is one byte) and rewrites each native call of an intrinsic in place. */
const uint8_t *script_loader_lengths(void);
#define SCRIPT_LOADER_NATIVE_CALL 0x1f
/* How many trapped sites wait for the first trap the game runs (they would move the loader's walk), and whether they
 * are in the live code yet. */
unsigned script_traps_deferred(void);
/* The active traps whose site serves `bit`; `deferred` (may be NULL) gets those written after the loader's walk. */
unsigned script_traps_of(unsigned bit, unsigned *deferred);
int script_traps_deferred_live(void);

/* Player 1's No Clip: asks the next free-movement frame to place the character on the ground under it. 1 when No Clip
 * is moving freely and the request was queued, 0 otherwise. */
int script_noclip_request_ground_reset(void);
/* The stage the last No Clip snapshot named (an aln::noclip::Stage), or -1 before any. */
int script_noclip_snapshot_stage(void);
/* No Clip's flow counts since it went on: aln::noclip::Flow's ints from frames to accepted, the five steps,
 * test_unreadable, has_live, live_matches and trace_len; returns how many were written. */
int script_noclip_flow(int *counts, int count);

/* Finds the interpreter's dispatch, the machine resolver and the interpreter context by the fingerprints the two verify
 * functions check; only the eboot fields of *build are set. 1 with the candidate; 0 with *why otherwise. Reads only. */
int script_interpreter_locate(const uint8_t *image, uint64_t size, ScriptBuild *build, AlnSiteScan *scan, const char **why);

/* The game's resolver, read-only: the self table (as a VM value) of the machine a table or machine-handle value names,
 * from the interpreter context at rbp - 0xf0; 0 for anything it would refuse. */
uint64_t script_resolve(uint64_t context, uint64_t value);

/* The one classifier of a player machine's self table: an aln::cheats::UnitKind (Other when the machine is not
 * `player_name`'s player), and the slot (`player_idx`, -1 when unreadable). Only a local human with a slot 0..3 is
 * LocalHuman; an unreadable flag or slot is Unknown. */
int script_classify_player(uint64_t self_table, uint64_t player_name, int *slot);

/* Follows `owner` from a self table, at most SCRIPT_OWNER_MAX_DEPTH steps, to AN.Player.Player_Character, whose
 * state_machine must equal `player`. */
ScriptOwnership script_classify_owner(uint64_t context, uint64_t self_table, uint64_t player);

#ifdef __cplusplus
}
#endif

#endif
