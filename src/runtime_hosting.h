/* Hosting Preferences (docs/ONLINE.md, Hosting Preferences): the player's starting choice for who may join a new mission
 * and whether it may be invaded. The traps of script_hook.cpp replace the game's own initial values of the mission screen
 * (and of the squad it creates from the saved options) until the player changes that option in the game. */
#ifndef ALN_RUNTIME_HOSTING_H
#define ALN_RUNTIME_HOSTING_H

#ifdef __cplusplus
extern "C" {
#endif

enum { HOSTING_MODE_UNKNOWN = 0, HOSTING_MODE_NORMAL = 1, HOSTING_MODE_HARDCORE = 2 };
enum { HOSTING_FIELD_VISIBILITY = 1, HOSTING_FIELD_INVASION = 2 };

/* What a new mission starts with. `visibility` / `invasion`: 1 while that preference still replaces the game's value. */
typedef struct {
    int visibility, friends_only, is_private;
    int invasion, invasion_allowed;
} AlnHostingStart;

/* The saved choices (src/net/hosting.h names; anything else is Use Game Setting). Resets what the player changed. */
void runtime_hosting_configure(const char *visibility, const char *invasion);
/* Whether any preference is not Use Game Setting: only then are the game's hosting sites trapped. */
int runtime_hosting_wanted(void);
/* The start of a mission in `mode` (HOSTING_MODE_*): returns 1 when it replaces any of the game's values. */
int runtime_hosting_start(int mode, AlnHostingStart *start);
/* The game's value of `field` (HOSTING_FIELD_*) was replaced / the player changed that option in the game. */
void runtime_hosting_applied(int field);
void runtime_hosting_touched(int field);
void runtime_hosting_reset(void);

#ifdef __cplusplus
}
#endif

#endif
