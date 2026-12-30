// The game's Stated bytecode patches in the guest's view of stream.dat: the build's DATS block is read from the user's
// game, checked, patched (Exit Game rows, launcher/exit_game_script.h; the network status box, online_status_script.h;
// the True Ultrawide pause covers, ultrawide_script.h; the PlayStation Store shortcut, store_shortcut_script.h; the early UNX
// Assignments, unx_assignments_script.h; the squad host's description after a member leaves and the missions of a reset server connection,
// room_leave_script.h; what the scripts of 1.00 and CUSA04430 lack of those of 1.06, build_parity_script.h),
// recompressed in place and served through the file overlay.
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { ALN_SCRIPT_EXIT_GAME = 1, ALN_SCRIPT_ONLINE_STATUS = 2, ALN_SCRIPT_CHEATS = 4, ALN_SCRIPT_ULTRAWIDE = 8,
       ALN_SCRIPT_STORE_SHORTCUT = 16, ALN_SCRIPT_UNX_ASSIGNMENTS = 32,
       ALN_SCRIPT_UNX_EVENT = 64, ALN_SCRIPT_INVASION = 128, ALN_SCRIPT_HOSTING = 256, ALN_SCRIPT_ROOM_LEAVE = 512,
       ALN_SCRIPT_STALE_MISSIONS = 1024, ALN_SCRIPT_AIM = 2048, ALN_SCRIPT_MISSION = 4096,
       ALN_SCRIPT_LEAGUE_ROW = 8192, ALN_SCRIPT_LEAGUES = 16384, ALN_SCRIPT_OFFICIAL_FIXES = 32768,
       ALN_SCRIPT_DIFFICULTIES = 65536, ALN_SCRIPT_STATUS = 131072, ALN_SCRIPT_SQUADS = 262144 };

typedef struct {
    int applied; // the ALN_SCRIPT_* patches the registered overlay holds; 0: nothing registered
    char exit_game[160];
    char online_status[160];
    char cheats[160];
    char ultrawide[160];
    char store_shortcut[160];
    char unx_assignments[160];
    char unx_event[160];
    char room_leave[160];
    char stale_missions[160];
    char league_row[160];
    char leagues[160];
    char official_fixes[160];
    char difficulties[160];
    char status[160];
    char squads[160];
    char invasion[160];
    char hosting[160];
    unsigned cheat_mask; // the cheats whose script sites are trapped (aln_cheats.h bits)
} AlnScriptPatches;

// Registers one overlay with every `wanted` patch that applies; each text says what happened to its patch.
void aln_script_stream_install(const char *app0, const char *build_key, int wanted, AlnScriptPatches *out);

// The patches that put the interpreter hook's opcode into the scripts: none while that hook is missing.
static inline int aln_script_traps_wanted(int hooked, int online, int hosting) {
    if (!hooked) return 0;
    return ALN_SCRIPT_AIM | (online ? ALN_SCRIPT_INVASION | ALN_SCRIPT_MISSION | (hosting ? ALN_SCRIPT_HOSTING : 0) : ALN_SCRIPT_CHEATS);
}

#ifdef __cplusplus
}
#endif
