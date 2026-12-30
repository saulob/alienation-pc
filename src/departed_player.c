#include "departed_player.h"

#include "guest_hook.h"

#include <string.h>

typedef struct {
    const char *build;
    uint32_t leaves; /* the function that forgets a player's objects */
    uint32_t find;   /* the list's own lookup by id */
    uint8_t last_call[5];
} Site;

static const Site sites[] = {
    {"CUSA00062-1.00", 0x2bf330, 0x2af130, {0xe8, 0x8e, 0x27, 0x22, 0x01}},
    {"CUSA04430-1.00", 0x2c0930, 0x2b0730, {0xe8, 0xfe, 0x31, 0x22, 0x01}},
};

#define LAST_CALL 0x3adu
#define FRAME_OBJECTS 0xf0u
#define FRAME_PLAYER 0xdcu
#define OBJECTS_LIST 0x60u

typedef struct {
    uint32_t at;
    uint8_t length, bytes[13];
} Piece;
static const Piece leaves_pieces[] = {
    {0x00, 13, {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53}},
    {0x0d, 7, {0x48, 0x81, 0xec, 0x18, 0x01, 0x00, 0x00}},
    {0x1e, 7, {0x48, 0x89, 0xb5, 0x10, 0xff, 0xff, 0xff}},
    {0x32, 7, {0x44, 0x89, 0xad, 0x24, 0xff, 0xff, 0xff}},
    {0x3b9, 5, {0x4d, 0x85, 0xff, 0x74, 0x22}},
};
static const Piece find_pieces[] = {
    {0x00, 13, {0x4c, 0x8b, 0x47, 0x60, 0x48, 0x8b, 0x47, 0x68, 0x31, 0xc9, 0x4c, 0x29, 0xc0}},
    {0x30, 4, {0x39, 0x30, 0x74, 0x0d}},
    {0x37, 4, {0x48, 0x83, 0xc0, DEPARTED_ENTRY_BYTES}},
};

size_t departed_player_clear(DepartedList *list, int32_t player) {
    if (!list->begin || list->end < list->begin || (size_t)(list->end - list->begin) % DEPARTED_ENTRY_BYTES) return 0;
    uint8_t *kept = list->begin;
    for (const uint8_t *at = list->begin; at != list->end; at += DEPARTED_ENTRY_BYTES) {
        uint32_t id;
        memcpy(&id, at, sizeof(id));
        if ((int32_t)(0u - id) >> 24 == player) continue; /* an id is negative, its owner in the top byte */
        if (kept != at) memcpy(kept, at, DEPARTED_ENTRY_BYTES);
        kept += DEPARTED_ENTRY_BYTES;
    }
    const size_t gone = (size_t)(list->end - kept) / DEPARTED_ENTRY_BYTES;
    list->end = kept;
    return gone;
}

static void GUEST_HOOK_ABI player_left(GuestRegs *regs) {
    const uintptr_t frame = (uintptr_t)regs->rbp;
    uint64_t objects;
    int32_t player;
    memcpy(&objects, (const void *)(frame - FRAME_OBJECTS), sizeof(objects));
    memcpy(&player, (const void *)(frame - FRAME_PLAYER), sizeof(player));
    DepartedList list;
    memcpy(&list, (const void *)(uintptr_t)(objects + OBJECTS_LIST), sizeof(list));
    if (departed_player_clear(&list, player))
        memcpy((void *)(uintptr_t)(objects + OBJECTS_LIST + offsetof(DepartedList, end)), &list.end, sizeof(list.end));
}

static const Site *site_of(const char *build) {
    for (size_t i = 0; build && i < sizeof(sites) / sizeof(*sites); ++i)
        if (!strcmp(build, sites[i].build)) return &sites[i];
    return NULL;
}

static int pieces_match(const uint8_t *image, uint64_t size, uint32_t at, const Piece *pieces, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        const uint64_t from = (uint64_t)at + pieces[i].at;
        if (from + pieces[i].length > size || memcmp(image + from, pieces[i].bytes, pieces[i].length)) return 0;
    }
    return 1;
}

size_t departed_player_stub_bytes(const char *build) { return site_of(build) ? guest_hook_stub_size() : 0; }

int departed_player_install(uint8_t *image, uint64_t size, const char *build, uint8_t *stubs, size_t stubs_size, const char **why) {
    const Site *site = site_of(build);
    *why = "";
    if (!site) return 0;
    if (!pieces_match(image, size, site->leaves, leaves_pieces, sizeof(leaves_pieces) / sizeof(*leaves_pieces)) ||
        !pieces_match(image, size, site->find, find_pieces, sizeof(find_pieces) / sizeof(*find_pieces))) {
        *why = "the game's code differs";
        return 0;
    }
    GuestHook hook = {"player left", site->leaves + LAST_CALL, sizeof(site->last_call), {0}, player_left};
    memcpy(hook.original, site->last_call, sizeof(site->last_call));
    size_t bad = 0;
    const GuestHookStatus status = guest_hooks_install(image, size, 0, NULL, &hook, 1, stubs, stubs_size, &bad);
    if (status != GUEST_HOOK_OK) {
        *why = guest_hook_status_text(status);
        return 0;
    }
    return 1;
}
