/* The controller shortcut that opens and closes the in-game Options menu: alienation.ini `controller_options_menu`,
 * chosen in the launcher, read once at game start. F1 always works; Off leaves every controller button to the game.
 * Shared by the launcher, the video core's settings reader, the overlay and runtime_pad.c. */
#ifndef ALN_OPTIONS_SHORTCUT_H
#define ALN_OPTIONS_SHORTCUT_H

#include <stdint.h>
#include <string.h>

#include <SDL3/SDL_gamepad.h>

#define ALN_OPTIONS_SHORTCUT_KEY "controller_options_menu"

enum {
    ALN_OPTIONS_SHORTCUT_L3_R3,
    ALN_OPTIONS_SHORTCUT_BACK_DPAD_UP,
    ALN_OPTIONS_SHORTCUT_L1_DPAD_UP,
    ALN_OPTIONS_SHORTCUT_R1_DPAD_UP,
    ALN_OPTIONS_SHORTCUT_OFF,
    ALN_OPTIONS_SHORTCUT_COUNT,
    ALN_OPTIONS_SHORTCUT_DEFAULT = ALN_OPTIONS_SHORTCUT_L3_R3
};

typedef struct {
    const char *key;     /* the alienation.ini value */
    const char *label;   /* the launcher's choice */
    const char *buttons_text; /* the in-game Controls page; NULL for Off */
    uint32_t buttons;    /* bit N: SDL_GamepadButton N */
} AlnOptionsShortcut;

#define ALN_PAD_BIT(button) (1u << (unsigned)(button))

/* Out-of-range indices give the default. */
static inline const AlnOptionsShortcut *aln_options_shortcut(int index) {
    static const AlnOptionsShortcut shortcuts[ALN_OPTIONS_SHORTCUT_COUNT] = {
        {"l3+r3", "L3 + R3 (Original)", "L3 + R3",
         ALN_PAD_BIT(SDL_GAMEPAD_BUTTON_LEFT_STICK) | ALN_PAD_BIT(SDL_GAMEPAD_BUTTON_RIGHT_STICK)},
        {"back+dpad_up", "View / Back + D-pad Up", "View + D-pad Up",
         ALN_PAD_BIT(SDL_GAMEPAD_BUTTON_BACK) | ALN_PAD_BIT(SDL_GAMEPAD_BUTTON_DPAD_UP)},
        {"l1+dpad_up", "L1 + D-pad Up", "L1 + D-pad Up",
         ALN_PAD_BIT(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) | ALN_PAD_BIT(SDL_GAMEPAD_BUTTON_DPAD_UP)},
        {"r1+dpad_up", "R1 + D-pad Up", "R1 + D-pad Up",
         ALN_PAD_BIT(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) | ALN_PAD_BIT(SDL_GAMEPAD_BUTTON_DPAD_UP)},
        {"off", "Off", NULL, 0},
    };
    return &shortcuts[index >= 0 && index < ALN_OPTIONS_SHORTCUT_COUNT ? index : ALN_OPTIONS_SHORTCUT_DEFAULT];
}

/* The index of an alienation.ini value, or -1 for anything else. */
static inline int aln_options_shortcut_from_key(const char *key) {
    for (int i = 0; key && i < ALN_OPTIONS_SHORTCUT_COUNT; ++i) {
        if (!strcmp(key, aln_options_shortcut(i)->key)) return i;
    }
    return -1;
}

/* What the game must not see from one controller: once every button of `shortcut` is held there, each of them stays
 * hidden until it is released, so neither the press that opens the menu nor a partial release reaches the game. */
typedef struct {
    uint32_t hidden;
} AlnShortcutLatch;

static inline uint32_t aln_options_shortcut_hide(AlnShortcutLatch *latch, uint32_t shortcut, uint32_t held) {
    if (shortcut && (held & shortcut) == shortcut) latch->hidden = shortcut;
    latch->hidden &= held & shortcut;
    return latch->hidden;
}

#endif
