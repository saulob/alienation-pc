/* The keyboard key that turns Visual Diagnostics On and Off during gameplay: alienation.ini `visual_diagnostics_key`,
 * chosen on the launcher's Controls page, read once at game start. A missing or unknown value is F3. Shared by the
 * launcher, the video core's settings reader and the overlay. */
#ifndef ALN_VISUAL_DIAG_KEY_H
#define ALN_VISUAL_DIAG_KEY_H

#include <stdlib.h>

#include <SDL3/SDL_scancode.h>

#define ALN_VISUAL_DIAG_KEY_KEY "visual_diagnostics_key"
#define ALN_VISUAL_DIAG_KEY_DEFAULT "f3"
#define ALN_VISUAL_DIAG_KEY_OFF "off"
/* Fixed game keys, never offered: F1 the Options menu, F2 the frame counter. */
#define ALN_OPTIONS_MENU_SCANCODE SDL_SCANCODE_F1
#define ALN_FRAME_COUNTER_SCANCODE SDL_SCANCODE_F2
/* F9 starts and stops the developer's pad recording while ALN_PAD_RECORD names a file (runtime_pad.c). */
#define ALN_PAD_RECORD_SCANCODE SDL_SCANCODE_F9

typedef struct {
    const char *key;   /* the alienation.ini value, as aln_key_name writes the key */
    const char *label; /* the launcher's choice */
    int scancode;      /* 0 for Off */
} AlnVisualDiagKey;

enum { ALN_VISUAL_DIAG_KEY_COUNT = 14 };

static inline const AlnVisualDiagKey *aln_visual_diag_keys(void) {
    static const AlnVisualDiagKey keys[ALN_VISUAL_DIAG_KEY_COUNT] = {
        {"f3", "F3 (Default)", SDL_SCANCODE_F3},  {"f4", "F4", SDL_SCANCODE_F4},
        {"f5", "F5", SDL_SCANCODE_F5},            {"f6", "F6", SDL_SCANCODE_F6},
        {"f7", "F7", SDL_SCANCODE_F7},            {"f8", "F8", SDL_SCANCODE_F8},
        {"f9", "F9", SDL_SCANCODE_F9},            {"f12", "F12", SDL_SCANCODE_F12},
        {"insert", "Insert", SDL_SCANCODE_INSERT}, {"home", "Home", SDL_SCANCODE_HOME},
        {"end", "End", SDL_SCANCODE_END},         {"pgup", "Page Up", SDL_SCANCODE_PAGEUP},
        {"pgdown", "Page Down", SDL_SCANCODE_PAGEDOWN}, {ALN_VISUAL_DIAG_KEY_OFF, "Off", 0},
    };
    return keys;
}

/* The choice a saved value names (case-insensitive), or NULL. */
static inline const AlnVisualDiagKey *aln_visual_diag_key_find(const char *value) {
    for (int i = 0; value && i < ALN_VISUAL_DIAG_KEY_COUNT; ++i) {
        const char *a = value, *b = aln_visual_diag_keys()[i].key;
        while (*a && *b && (*a | 0x20) == *b) ++a, ++b;
        if (!*a && !*b) return &aln_visual_diag_keys()[i];
    }
    return 0;
}

/* runtime_pad.c's condition: F9 starts and stops pad recording whenever ALN_PAD_RECORD names a file. */
static inline int aln_pad_record_active(void) {
    const char *file = getenv("ALN_PAD_RECORD");
    return file && *file;
}

/* The scancode of a saved value: 0 for Off, F3 for a missing or unknown value. */
static inline int aln_visual_diag_key_scancode(const char *value) {
    const AlnVisualDiagKey *key = aln_visual_diag_key_find(value);
    return key ? key->scancode : SDL_SCANCODE_F3;
}

#endif
