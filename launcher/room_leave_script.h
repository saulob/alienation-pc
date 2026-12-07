/* The squad host's room description after a member leaves. Network_Manager republishes the description (invasion allowed,
 * invader count, members) only when it receives its own update_room_filters message, which it sends when a member's info
 * arrives but not when a member leaves: the departed invader stays in the description and the squad looks invaded until
 * something else republishes it. The patch makes the host's Leave branch send the same message through the same helper
 * as the join path, so the game recomputes the description from its own member list. Clients are left alone. The sites
 * are found by their code, the same in every supported build. */
#ifndef ALN_ROOM_LEAVE_SCRIPT_H
#define ALN_ROOM_LEAVE_SCRIPT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t base;        /* the code base, header word 5 */
    uint32_t leave_jump;  /* from the code base: the Leave branch's `jump` back to the player-event loop */
    uint32_t loop;        /* its target */
    uint32_t join_send;   /* the join path's `self; "update_room_filters"; {}; call helper` */
    uint32_t helper;      /* the machine's send-message helper that call goes to */
    uint16_t update_room_filters; /* constant */
} RoomLeaveSites;

/* Bytes the patch appends. */
size_t room_leave_script_extra(void);

/* Finds and checks every site; NULL on success, otherwise why not. Reads only. */
const char *room_leave_script_sites(const uint8_t *sdat, size_t size, RoomLeaveSites *out);

/* Patches the decompressed block (`size` bytes, already patched by others) and appends the new code; `capacity` must hold
 * size + room_leave_script_extra(). Returns the new size, or 0 with *why set and nothing written. */
size_t room_leave_script_patch(uint8_t *sdat, size_t size, size_t capacity, const char **why);

/* The online server's missions after its connection is reset. The game's reset forgets the connection but leaves the
 * missions it listed on the Battles map, where no removal event can reach them, and the Matching2 fallback then lists the
 * same squad a second time under its owner's name. The patch makes a reset of a logged-in connection send Data the
 * remove_all_online_missions that a login already sends. */
typedef struct {
    uint32_t base;       /* the code base */
    uint32_t store;      /* from the code base: the reset's `online = false` store */
    uint32_t login_send; /* the login path's `"Data"; "remove_all_online_missions"; {}; call helper` */
    uint32_t helper;     /* the send-message helper that call goes to */
    uint16_t data, remove_all; /* constants */
} StaleMissionsSites;

size_t stale_missions_script_extra(void);
const char *stale_missions_script_sites(const uint8_t *sdat, size_t size, StaleMissionsSites *out);
size_t stale_missions_script_patch(uint8_t *sdat, size_t size, size_t capacity, const char **why);

#ifdef __cplusplus
}
#endif

#endif
