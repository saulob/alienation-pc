/* Player 1's manual No Clip ground reset: LB + RB together on the controller, or Home on the keyboard. A press asks
 * once; another press needs every reset input released first, so holding the chord never repeats. */
#ifndef ALN_NOCLIP_INPUT_H
#define ALN_NOCLIP_INPUT_H

#include <stdbool.h>
#include <stdint.h>

#include <SDL3/SDL_gamepad.h>

#define ALN_NOCLIP_RESET_BUTTONS \
    ((1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) | (1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER))

typedef struct {
    bool armed;
    bool hide_chord; /* the chord was accepted: keep LB/RB from the game until both are released */
} AlnNoClipReset;

static inline void aln_noclip_reset_init(AlnNoClipReset *reset) {
    reset->armed = true;
    reset->hide_chord = false;
}

/* 1 on the first sample of a press; `held` is the controller's reset buttons (bit N: SDL button N). A partial release
 * keeps the press spent, so only releasing every reset input arms another. The caller sets hide_chord when accepted. */
static inline int aln_noclip_reset_pressed(AlnNoClipReset *reset, uint32_t held, bool home) {
    const uint32_t chord_held = held & ALN_NOCLIP_RESET_BUTTONS;
    if (!chord_held && !home) {
        reset->armed = true;
        return 0;
    }
    if (!reset->armed || (chord_held != ALN_NOCLIP_RESET_BUTTONS && !home)) return 0;
    reset->armed = false;
    return 1;
}

#endif
