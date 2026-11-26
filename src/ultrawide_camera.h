/* True Ultrawide menu FOV: every FOV the game stores into menu_camera is scaled so the engine's perspective projection
 * keeps its 16:9 vertical extent. Hooks: camera_new notes the camera by name; the camera_set_fov native's two stores
 * (float and integer argument) pass the stored value through the compensation for that camera only. */
#ifndef ALN_ULTRAWIDE_CAMERA_H
#define ALN_ULTRAWIDE_CAMERA_H

#include <stddef.h>
#include <stdint.h>

#include "guest_hook.h"
#include "site_locate.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *build;
    uint32_t camera_new;      /* after the camera constructor: `mov rdi, r15; mov [rbp-0x38], r13` */
    uint32_t fov_float_store; /* camera_set_fov: `vmovss [r8+0xe0], xmm0; ret` of the float argument */
    uint32_t fov_int_store;   /* the same store for an integer argument */
} UltrawideCameraSite;

const UltrawideCameraSite *ultrawide_camera_site(const char *build);

/* 0 with *why naming the failed check when the build's code is not the verified one. */
int ultrawide_camera_verify(const uint8_t *image, uint64_t size, const UltrawideCameraSite *site, const char **why);
/* Finds the camera constructor call and camera_set_fov by the fingerprints ultrawide_camera_verify checks. 1 with the
 * candidate in *site; 0 with *why otherwise. Reads only. */
int ultrawide_camera_locate(const uint8_t *image, uint64_t size, UltrawideCameraSite *site, AlnSiteScan *scan, const char **why);

size_t ultrawide_camera_stub_bytes(void);

/* Verifies the build, then installs all hooks or none. `multiplier` is tan(fov / 2)'s factor, above 1. */
int ultrawide_camera_install(uint8_t *image, uint64_t size, const char *build, double multiplier, uint8_t *stubs,
                             size_t stubs_size);

/* new_fov = 2 * atan(multiplier * tan(fov / 2)); fov unchanged when it is not a usable angle. */
float ultrawide_camera_fov(float fov, double multiplier);

void ultrawide_camera_note(uintptr_t camera, const char *name, size_t length);
int ultrawide_camera_is_menu(uintptr_t camera);
void ultrawide_camera_reset(void);
void ultrawide_camera_set_multiplier(double multiplier);

void GUEST_HOOK_ABI ultrawide_camera_new_hook(GuestRegs *regs);
void GUEST_HOOK_ABI ultrawide_camera_fov_hook(GuestRegs *regs);

#ifdef __cplusplus
}
#endif

#endif
