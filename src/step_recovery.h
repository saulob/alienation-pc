/* Automatic recovery of fixed steps while the game draws fewer frames than its simulation rate, 29.97 or 59.94: how many
 * extra steps the engine's own stepper may run this frame. The steps keep their length; only their number changes. */
#ifndef ALN_STEP_RECOVERY_H
#define ALN_STEP_RECOVERY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Three: 15 FPS at 59.94 and 7.5 at 29.97. */
enum { STEP_RECOVERY_MOST_EXTRA = 3 };

typedef enum {
    STEP_RECOVERY_READY,
    STEP_RECOVERY_STALL,    /* the last frame took too long to be a slow one: loading, suspension, a shader */
    STEP_RECOVERY_OVERLOAD, /* the steps cost too much to run more of them */
    STEP_RECOVERY_TRIAL,    /* one step fewer, to see whether the frames become shorter without it */
    STEP_RECOVERY_STATES,
} StepRecoveryState;

typedef struct {
    int enabled;
    StepRecoveryState state;
    float step_ms; /* smoothed cost of one step */
    int last_extra;
    int trial_of;                                   /* the extra steps a trial left, until it is decided; 0 otherwise */
    unsigned recovering, fewer;                     /* frames in a row with extra steps, and with fewer than trial_of */
    unsigned trial_after[STEP_RECOVERY_MOST_EXTRA]; /* recovering frames before the next trial, by the extra steps */
    uint64_t last_now, step_ticks;
    uint64_t owed; /* ticks of the one step put off, by which the engine's clock is ahead; 0 without one */
    int given_up;  /* owed steps lost since the last frame's end */
} StepRecovery;

/* Before the stepper: the extra steps it may run. `clock` is the engine's step clock, in the ticks of `now`; the lead it
 * has gained over the real time is taken back slowly, or it would swallow the first steps of the next slowdown. */
int step_recovery_begin(StepRecovery *recovery, uint64_t now, uint64_t *clock, float frame_seconds, float step_seconds);

/* After the stepper: the steps it ran and dropped, and their time. Returns the steps that are lost for good. */
int32_t step_recovery_end(StepRecovery *recovery, int32_t steps, int32_t dropped, float update_ms, float step_seconds);

#ifdef __cplusplus
}
#endif

#endif
