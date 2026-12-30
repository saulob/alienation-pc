/* Mouse bindings: the inputs, the actions they can take and the saved names, shared by the launcher, the video core and
 * the runtime pad. */
#ifndef ALN_MOUSE_BINDS_H
#define ALN_MOUSE_BINDS_H

#include <string.h>

typedef enum {
    ALN_MOUSE_LEFT, ALN_MOUSE_RIGHT, ALN_MOUSE_MIDDLE, ALN_MOUSE_X1, ALN_MOUSE_X2, ALN_MOUSE_WHEEL_UP,
    ALN_MOUSE_WHEEL_DOWN, ALN_MOUSE_INPUTS
} AlnMouseInputId;

typedef enum {
    ALN_MOUSE_NONE, ALN_MOUSE_CROSS, ALN_MOUSE_CIRCLE, ALN_MOUSE_SQUARE, ALN_MOUSE_TRIANGLE, ALN_MOUSE_L1,
    ALN_MOUSE_R1, ALN_MOUSE_L2, ALN_MOUSE_R2, ALN_MOUSE_L3, ALN_MOUSE_R3, ALN_MOUSE_OPTIONS, ALN_MOUSE_TOUCHPAD,
    ALN_MOUSE_TOUCHPAD_RIGHT, ALN_MOUSE_UP, ALN_MOUSE_DOWN, ALN_MOUSE_LEFT_PAD, ALN_MOUSE_RIGHT_PAD,
    ALN_MOUSE_ACTIONS
} AlnMouseActionId;

#ifdef __cplusplus
#define ALN_MOUSE_TABLE inline constexpr
#else
#define ALN_MOUSE_TABLE static
#endif

ALN_MOUSE_TABLE const char *const aln_mouse_input_keys[ALN_MOUSE_INPUTS] = {
    "mouse_left", "mouse_right", "mouse_middle", "mouse_x1", "mouse_x2", "mouse_wheel_up", "mouse_wheel_down"};
ALN_MOUSE_TABLE const char *const aln_mouse_input_labels[ALN_MOUSE_INPUTS] = {
    "Left button", "Right button", "Middle button", "Side button 1", "Side button 2", "Wheel up", "Wheel down"};
ALN_MOUSE_TABLE const int aln_mouse_input_defaults[ALN_MOUSE_INPUTS] = {
    ALN_MOUSE_R2, ALN_MOUSE_R1, ALN_MOUSE_NONE, ALN_MOUSE_NONE, ALN_MOUSE_NONE, ALN_MOUSE_NONE, ALN_MOUSE_NONE};

ALN_MOUSE_TABLE const char *const aln_mouse_action_names[ALN_MOUSE_ACTIONS] = {
    "none", "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "l3", "r3", "options", "touchpad",
    "touchpad_right", "up", "down", "left", "right"};
ALN_MOUSE_TABLE const char *const aln_mouse_action_labels[ALN_MOUSE_ACTIONS] = {
    "None", "Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2", "L3", "R3", "Options", "Touch pad left",
    "Touch pad right", "D-pad up", "D-pad down", "D-pad left", "D-pad right"};

/* The action a saved name stands for, or -1. */
static inline int aln_mouse_action_from_name(const char *name) {
    for (int action = 0; name && action < ALN_MOUSE_ACTIONS; ++action)
        if (!strcmp(name, aln_mouse_action_names[action])) return action;
    return -1;
}

#endif
