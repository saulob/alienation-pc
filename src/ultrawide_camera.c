#include "ultrawide_camera.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define NAME_LENGTH_OFFSET 0x10
#define NAME_CHARS_OFFSET 0x20
#define NAME_MAX 64
#define CAMERA_NEW_HOOK_LENGTH 7
#define FOV_STORE_HOOK_LENGTH 10
#define MENU_CAMERAS 4
#define PI 3.14159265358979323846

static const char kMenuCamera[] = "menu_camera";

static const UltrawideCameraSite kSites[] = {
    {"CUSA00062-1.00", 0x241407u, 0x241760u, 0x24176eu},
    {"CUSA00062-1.06", 0x244937u, 0x244c90u, 0x244c9eu},
    {"CUSA04430-1.00", 0x242017u, 0x242370u, 0x24237eu},
};

/* ?? is a relative operand that differs between builds. */
#define CAMERA_NEW_BEFORE 0x40
static const char kCameraNew[] =
    "48b8ffffffffffffff00bf600400004821c3e8????????4989c58b43104c8d7dc0488d73204c89ff488d540320e8????????"
    "4c89ef4c89f64c89fae8c9f6ffff4c89ff4c896dc8e8";
#define FOV_BEFORE 0x70
static const char kCameraSetFov[] =
    "488b4f28488d15????????488b014889c648c1ee393b32756f48beffffffffffffff004889c24531c04821f274074883c2f84989d048ffc6"
    "4885c6755748"
    "8b490848b800000000000000fe48ba00000000000000064821c84839d0741d48ba000000000000000a4839d0752f"
    "c5f96ec1c4c17a1180e0000000c3c5fa2ac1c4c17a1180e0000000c3";

static _Atomic uintptr_t g_cameras[MENU_CAMERAS];
static _Atomic double g_multiplier = 1.0;

const UltrawideCameraSite *ultrawide_camera_site(const char *build) {
    for (size_t i = 0; build && i < sizeof(kSites) / sizeof(*kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

static int hex_digit(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static int matches(const uint8_t *image, uint64_t size, uint32_t start, const char *pattern) {
    const size_t length = strlen(pattern) / 2;
    if ((uint64_t)start + length > size) return 0;
    for (size_t i = 0; i < length; ++i) {
        if (pattern[2 * i] == '?') continue;
        if (image[start + i] != (hex_digit(pattern[2 * i]) << 4 | hex_digit(pattern[2 * i + 1]))) return 0;
    }
    return 1;
}

int ultrawide_camera_verify(const uint8_t *image, uint64_t size, const UltrawideCameraSite *site, const char **why) {
    if (!site) return *why = "not a supported build", 0;
    if (site->camera_new < CAMERA_NEW_BEFORE || !matches(image, size, site->camera_new - CAMERA_NEW_BEFORE, kCameraNew))
        return *why = "the camera constructor call differs", 0;
    if (site->fov_float_store < FOV_BEFORE || site->fov_int_store != site->fov_float_store + 14 ||
        !matches(image, size, site->fov_float_store - FOV_BEFORE, kCameraSetFov))
        return *why = "the camera_set_fov stores differ", 0;
    return 1;
}

static int prefix_matches(const uint8_t *image, uint64_t size, uint64_t start, const char *pattern, size_t length) {
    if (start > size || size - start < length) return 0;
    for (size_t i = 0; i < length; ++i) {
        if (pattern[2 * i] == '?') continue;
        if (image[start + i] != (hex_digit(pattern[2 * i]) << 4 | hex_digit(pattern[2 * i + 1]))) return 0;
    }
    return 1;
}

static uint32_t count_matches(const uint8_t *image, uint64_t size, const char *pattern, size_t length, uint64_t *first) {
    uint32_t found = 0;
    for (uint64_t at = 0; length <= size && at <= size - length && found < ALN_SITE_COUNT_LIMIT; ++at)
        if (prefix_matches(image, size, at, pattern, length) && !found++ && first) *first = at;
    return found;
}

static void scan_anchor(AlnSiteAnchor *anchor, const uint8_t *image, uint64_t size, const char *pattern) {
    const size_t length = strlen(pattern) / 2;
    anchor->matches = count_matches(image, size, pattern, length, &anchor->first);
    if (!anchor->matches)
        anchor->partial = count_matches(image, size, pattern, length < ALN_SITE_PARTIAL_BYTES ? length : ALN_SITE_PARTIAL_BYTES, NULL);
}

int ultrawide_camera_locate(const uint8_t *image, uint64_t size, UltrawideCameraSite *site, AlnSiteScan *scan, const char **why) {
    memset(site, 0, sizeof(*site));
    site->build = "located";
    scan->count = 0;
    AlnSiteAnchor *camera = aln_site_anchor(scan, "camera constructor call"), *fov = aln_site_anchor(scan, "camera_set_fov");
    scan_anchor(camera, image, size, kCameraNew);
    scan_anchor(fov, image, size, kCameraSetFov);
    if (camera->matches != 1 || fov->matches != 1 || size > UINT32_MAX) {
        *why = camera->matches != 1 ? (camera->matches ? "the camera constructor call is not unique" : "the camera constructor call not found")
                                    : (fov->matches ? "camera_set_fov is not unique" : "camera_set_fov not found");
        return 0;
    }
    site->camera_new = (uint32_t)camera->first + CAMERA_NEW_BEFORE;
    site->fov_float_store = (uint32_t)fov->first + FOV_BEFORE;
    site->fov_int_store = site->fov_float_store + 14;
    return 1;
}

size_t ultrawide_camera_stub_bytes(void) {
    return 3 * guest_hook_stub_size();
}

void ultrawide_camera_reset(void) {
    for (size_t i = 0; i < MENU_CAMERAS; ++i) atomic_store(&g_cameras[i], 0);
}

void ultrawide_camera_set_multiplier(double multiplier) {
    atomic_store(&g_multiplier, multiplier);
}

int ultrawide_camera_is_menu(uintptr_t camera) {
    for (size_t i = 0; camera && i < MENU_CAMERAS; ++i)
        if (atomic_load(&g_cameras[i]) == camera) return 1;
    return 0;
}

/* The game reuses freed memory: a camera created at an address a menu camera once had must not inherit its flag. */
void ultrawide_camera_note(uintptr_t camera, const char *name, size_t length) {
    if (!camera) return;
    for (size_t i = 0; i < MENU_CAMERAS; ++i) {
        uintptr_t expected = camera;
        atomic_compare_exchange_strong(&g_cameras[i], &expected, 0);
    }
    if (length != sizeof(kMenuCamera) - 1 || memcmp(kMenuCamera, name, length)) return;
    for (size_t i = 0; i < MENU_CAMERAS; ++i) {
        uintptr_t expected = 0;
        if (atomic_compare_exchange_strong(&g_cameras[i], &expected, camera)) return;
    }
}

float ultrawide_camera_fov(float fov, double multiplier) {
    if (!(fov > 0.0f) || !(fov < PI - 0.01) || !(multiplier > 1.0) || !isfinite(multiplier)) return fov;
    return (float)(2.0 * atan(multiplier * tan((double)fov / 2.0)));
}

void GUEST_HOOK_ABI ultrawide_camera_new_hook(GuestRegs *regs) {
    const uint8_t *payload = (const uint8_t *)(uintptr_t)regs->rbx;
    uint32_t length;
    memcpy(&length, payload + NAME_LENGTH_OFFSET, sizeof(length));
    if (length > NAME_MAX) length = NAME_MAX;
    ultrawide_camera_note((uintptr_t)regs->r13, (const char *)payload + NAME_CHARS_OFFSET, length);
}

void GUEST_HOOK_ABI ultrawide_camera_fov_hook(GuestRegs *regs) {
    if (!ultrawide_camera_is_menu((uintptr_t)regs->r8)) return;
    float fov;
    memcpy(&fov, regs->xmm[0], sizeof(fov));
    fov = ultrawide_camera_fov(fov, atomic_load(&g_multiplier));
    memcpy(regs->xmm[0], &fov, sizeof(fov));
}

int ultrawide_camera_install(uint8_t *image, uint64_t size, const char *build, double multiplier, uint8_t *stubs,
                             size_t stubs_size) {
    const char *why = "";
    const UltrawideCameraSite *site = ultrawide_camera_site(build);
    if (!(multiplier > 1.0)) return puts("True Ultrawide: menu_camera FOV unchanged: not wider than 16:9"), 0;
    if (!ultrawide_camera_verify(image, size, site, &why)) {
        printf("True Ultrawide: menu_camera FOV unchanged: %s\n", why);
        return 0;
    }
    GuestHook hooks[3] = {
        {"camera_new: name", site->camera_new, CAMERA_NEW_HOOK_LENGTH, {0}, ultrawide_camera_new_hook},
        {"camera_set_fov: float store", site->fov_float_store, FOV_STORE_HOOK_LENGTH, {0}, ultrawide_camera_fov_hook},
        {"camera_set_fov: integer store", site->fov_int_store, FOV_STORE_HOOK_LENGTH, {0}, ultrawide_camera_fov_hook},
    };
    for (size_t i = 0; i < 3; ++i) memcpy(hooks[i].original, image + hooks[i].offset, hooks[i].length);
    size_t bad;
    const GuestHookStatus status = guest_hooks_install(image, size, 0, NULL, hooks, 3, stubs, stubs_size, &bad);
    if (status != GUEST_HOOK_OK) {
        printf("True Ultrawide: menu_camera FOV unchanged: %s\n", guest_hook_status_text(status));
        return 0;
    }
    ultrawide_camera_reset();
    ultrawide_camera_set_multiplier(multiplier);
    puts("True Ultrawide: menu_camera FOV compensation active");
    return 1;
}
