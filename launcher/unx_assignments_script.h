/* The world level the game's scripts require before UNX ASSIGNMENTS ("bounties") exist for a character: the Assignments
 * tab of the Battles screens, the entry to its screen (1.06) and the network machine's getBounties request and
 * bountiesUpdated event each compare the character's world_level with a constant. The patch lowers only those constants; no character, save or other world level
 * check is touched. */
#ifndef ALN_UNX_ASSIGNMENTS_SCRIPT_H
#define ALN_UNX_ASSIGNMENTS_SCRIPT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UNX_GATE_MENU,    /* `int8 1; lt` over the main screens: the Bounties tab only exists from world level 1 */
    UNX_GATE_NETWORK, /* `int8 0; gt` before getBounties: the request is only sent above world level 0 */
    UNX_GATE_ENTRY,   /* `int8 1; lt` before "player world level too low to access bounties" (1.06 only) */
    UNX_GATE_PUSH     /* `int8 0; gt` before the bountiesUpdated event's new_bounties message: the event is dropped at world level 0 */
} UnxAssignmentsGateRole;

typedef struct {
    UnxAssignmentsGateRole role;
    uint32_t offset;    /* from the code base, of the `int8` op */
    const char *window; /* hex, the 10 bytes before the op and 12 from it, unique in the build's code */
} UnxAssignmentsGate;

enum { UNX_ASSIGNMENTS_GATES_MAX = 4 };

typedef struct {
    const char *build;
    uint32_t code_base, code_size;                 /* bytecode header words 5 and 6 */
    uint16_t bounties, get_bounties, level_too_low, new_bounties; /* constants "Bounties", "getBounties", the entry error (0: none) and "new_bounties" */
    int gate_count;
    UnxAssignmentsGate gates[UNX_ASSIGNMENTS_GATES_MAX];
} UnxAssignmentsBuild;

const UnxAssignmentsBuild *unx_assignments_script_build(const char *build);

/* The constant a gate holds in the game and the one the patch writes. */
int unx_assignments_gate_original(UnxAssignmentsGateRole role);
int unx_assignments_gate_patched(UnxAssignmentsGateRole role);

/* Verifies every gate of the build's bytecode (name constants, op bytes, jump targets, a unique window), then writes the
 * lowered constants. 1 on success; 0 with `why` set and nothing written. */
int unx_assignments_script_patch(uint8_t *bytecode, size_t size, const char *build, const char **why);

/* The 1.06 network machine hands a pushed bountiesUpdated list to the Data machine with `var .user; get .idx`, but no script and
 * not the engine ever sets a `user` variable: the read fails, the VM ends the handler silently and the list is dropped. The
 * getBounties answer path of the same machine reads `var .user_idx`, which the patch uses instead (1.00 and KR send no user, and
 * are left alone). 1 on success (also when the build has nothing to fix); 0 with `why` set and nothing written. */
int unx_assignments_event_patch(uint8_t *bytecode, size_t size, const char *build, const char **why);

#ifdef __cplusplus
}
#endif

#endif
