#include "video_side_fill.h"

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "aln_ultrawide.h"

#define PLAYERS 4

typedef struct {
    atomic_uintptr_t player;
    atomic_int policy;
} Slot;

static atomic_int g_enabled;
static Slot g_known[PLAYERS];
static Slot g_showing[PLAYERS];

static int same_name(const char *name, const char *expected) {
    for (; *name && *expected; ++name, ++expected) {
        const char c = (*name >= 'A' && *name <= 'Z') ? (char)(*name + 'a' - 'A') : *name;
        if (c != *expected) return 0;
    }
    return !*name && !*expected;
}

VideoFillPolicy video_side_fill_policy(const char *path) {
    if (!path) return VIDEO_FILL_NONE;
    const char *name = path;
    for (const char *c = path; *c; ++c)
        if (*c == '/' || *c == '\\') name = c + 1;
    if (same_name(name, "title.mp4")) return VIDEO_FILL_TITLE;
    if (same_name(name, "intro.mp4")) return VIDEO_FILL_INTRO;
    return VIDEO_FILL_NONE;
}

static void clear_slot(Slot *slots, uintptr_t player) {
    for (int i = 0; i < PLAYERS; ++i) {
        uintptr_t expected = player;
        atomic_compare_exchange_strong(&slots[i].player, &expected, 0);
    }
}

static void add_slot(Slot *slots, uintptr_t player, VideoFillPolicy policy) {
    for (int i = 0; i < PLAYERS; ++i)
        if (atomic_load(&slots[i].player) == player) return;
    for (int i = 0; i < PLAYERS; ++i) {
        uintptr_t expected = 0;
        if (atomic_compare_exchange_strong(&slots[i].player, &expected, player)) {
            atomic_store(&slots[i].policy, (int)policy);
            return;
        }
    }
}

static VideoFillPolicy slot_policy(Slot *slots, uintptr_t player) {
    for (int i = 0; i < PLAYERS; ++i)
        if (atomic_load(&slots[i].player) == player) return (VideoFillPolicy)atomic_load(&slots[i].policy);
    return VIDEO_FILL_NONE;
}

void video_side_fill_enable(int enabled) {
    atomic_store(&g_enabled, enabled ? 1 : 0);
}

void video_side_fill_added(const void *player, const char *path) {
    if (!player || !path) return;
    clear_slot(g_showing, (uintptr_t)player);
    clear_slot(g_known, (uintptr_t)player);
    const VideoFillPolicy policy = video_side_fill_policy(path);
    if (policy != VIDEO_FILL_NONE) add_slot(g_known, (uintptr_t)player, policy);
}

void video_side_fill_frame(const void *player) {
    const VideoFillPolicy policy = slot_policy(g_known, (uintptr_t)player);
    if (player && policy != VIDEO_FILL_NONE) add_slot(g_showing, (uintptr_t)player, policy);
}

void video_side_fill_stopped(const void *player) {
    if (!player) return;
    clear_slot(g_showing, (uintptr_t)player);
    clear_slot(g_known, (uintptr_t)player);
}

VideoFillPolicy video_side_fill_showing(void) {
    for (int i = 0; i < PLAYERS; ++i)
        if (atomic_load(&g_showing[i].player)) return (VideoFillPolicy)atomic_load(&g_showing[i].policy);
    return VIDEO_FILL_NONE;
}

float video_side_fill_half_extent(int width, int height) {
    if (!atomic_load(&g_enabled) || !aln_ultrawide_active(width, height) || video_side_fill_showing() == VIDEO_FILL_NONE)
        return 0.0f;
    return aln_ultrawide_video_half_extent(width, height);
}
