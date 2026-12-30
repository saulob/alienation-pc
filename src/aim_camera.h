/* The mission's camera for mouse aiming. The game's scripts move every camera through one function, which works out the
 * camera's world to clip matrix. Hooks: camera_new notes the camera created as game_camera; the end of that function
 * copies the matrix of this camera only. Nothing in the game is changed. */
#ifndef ALN_AIM_CAMERA_H
#define ALN_AIM_CAMERA_H

#include <stddef.h>
#include <stdint.h>

#include "aln_aim_world.h"
#include "guest_hook.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 1 with the camera's last matrix and the local player's position; 0, *out unchanged, without a mission camera or when the
 * player has not been seen for a moment (menus, loading). Callable from any thread. */
int aim_world_read(AlnAimWorld *out);

/* 0 while no local player is in play; always 1 when this session cannot tell. */
int aim_in_play(void);
/* Whether the game's script reports positions; forgets the ones it reported. */
void aim_observer_set(int observed);

/* 0 with *why naming the failed check when the build's code is not the known one. */
int aim_camera_verify(const uint8_t *image, uint64_t size, const char *build, const char **why);

size_t aim_camera_stub_bytes(void);

/* Verifies the build, then installs both hooks or none. */
int aim_camera_install(uint8_t *image, uint64_t size, const char *build, uint8_t *stubs, size_t stubs_size);

void aim_camera_note(uintptr_t camera, const char *name, size_t length);
void aim_camera_moved(uintptr_t camera, const float *clip);
void aim_camera_reset(void);

void GUEST_HOOK_ABI aim_camera_new_hook(GuestRegs *regs);
void GUEST_HOOK_ABI aim_camera_moved_hook(GuestRegs *regs);

#ifdef __cplusplus
}
#endif

#endif
