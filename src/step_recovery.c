#include "step_recovery.h"

#include <math.h>

static const float kStallSteps = 6.0f;
/* However slow the steps are, those of one frame leave the game about 15 frames a second. */
static const float kBudgetMs = 58.0f;
static const float kMostCostSteps = 2.0f;
static const float kCostWeight = 0.25f;
static const float kMostLeadSteps = 8.0f;
static const unsigned kFirstTrial = 6, kLastTrial = 120, kTrialFrames = 4;
/* At 30 FPS a frame needs 1.998 steps: a step put off finds its place after 500 frames. */
static const unsigned kTrialWhileOwed = 600;
/* The guest's vblank is 60.000 Hz and the step 1 / 59.94: the clock gains 1 ms a second. */
static const double kLeadPaidBack = 0.0015;

static void pay_back_lead(uint64_t now, uint64_t *clock, uint64_t elapsed, uint64_t step_ticks) {
    const int64_t lead = (int64_t)(*clock - now);
    if (lead <= 0) return;
    const double most = (double)step_ticks * kMostLeadSteps;
    double kept = (double)lead < most ? (double)lead : most;
    kept -= (double)elapsed * kLeadPaidBack;
    *clock = now + (kept > 0.0 ? (uint64_t)kept : 0);
}

static void give_up_owed(StepRecovery *recovery) {
    recovery->given_up += recovery->owed != 0;
    recovery->owed = 0;
}

/* The steps the stepper will find due: it looks at the time after its first one. */
static int steps_due(const StepRecovery *recovery, uint64_t now, uint64_t clock, float step_seconds) {
    const double late = (double)(int64_t)(now - clock) / (double)recovery->step_ticks;
    const double due = late + recovery->step_ms / (step_seconds * 1000.0f);
    return due > 1.0 ? (int)due : 1;
}

int step_recovery_begin(StepRecovery *recovery, uint64_t now, uint64_t *clock, float frame_seconds, float step_seconds) {
    const uint64_t last = recovery->last_now;
    recovery->last_now = now;
    recovery->state = STEP_RECOVERY_STALL;
    if (!last || now <= last || !(step_seconds > 0.0f) || !(frame_seconds > 0.0f) ||
        !(frame_seconds <= kStallSteps * step_seconds)) {
        give_up_owed(recovery);
        recovery->trial_of = 0;
        return 0;
    }
    recovery->step_ticks = (uint64_t)((double)(now - last) / frame_seconds * step_seconds) + 1;
    *clock -= recovery->owed;
    pay_back_lead(now, clock, now - last, recovery->step_ticks);
    *clock += recovery->owed;
    int extra = STEP_RECOVERY_MOST_EXTRA;
    while (extra > 0 && (float)(extra + 1) * recovery->step_ms > kBudgetMs) --extra;
    if (recovery->step_ms > step_seconds * 1000.0f) extra = 0;
    recovery->state = extra > 0 ? STEP_RECOVERY_READY : STEP_RECOVERY_OVERLOAD;
    const int last_extra = recovery->last_extra;
    if (last_extra <= 0 || last_extra > extra || recovery->trial_of) return extra;

    const int due = steps_due(recovery, now, *clock, step_seconds);
    if (recovery->owed && due <= last_extra) {
        *clock -= recovery->owed;
        recovery->owed = 0;
        return last_extra;
    }
    /* The extra steps can be what keeps the frames long: a computer that makes 60 with one step would stay at 30 with two. */
    unsigned *const after = &recovery->trial_after[last_extra - 1];
    if (*after < kFirstTrial) *after = kFirstTrial;
    if (due > last_extra && recovery->recovering >= *after && (!recovery->owed || recovery->recovering >= kTrialWhileOwed)) {
        give_up_owed(recovery);
        recovery->recovering = 0;
        recovery->fewer = 0;
        recovery->trial_of = last_extra;
        *after = *after * 2 < kLastTrial ? *after * 2 : kLastTrial;
        recovery->owed = recovery->step_ticks;
        *clock += recovery->owed;
        recovery->state = STEP_RECOVERY_TRIAL;
    }
    return extra;
}

int32_t step_recovery_end(StepRecovery *recovery, int32_t steps, int32_t dropped, float update_ms, float step_seconds) {
    if (steps < 1 || !isfinite(update_ms) || update_ms < 0.0f || !(step_seconds > 0.0f)) return dropped;
    const float cost_ms = fminf(update_ms / (float)steps, kMostCostSteps * step_seconds * 1000.0f);
    recovery->step_ms += (cost_ms - recovery->step_ms) * kCostWeight;
    recovery->last_extra = steps - 1;
    recovery->recovering = steps > 1 ? recovery->recovering + 1 : 0;
    if (recovery->trial_of && recovery->last_extra >= recovery->trial_of) {
        recovery->trial_of = 0;
    } else if (recovery->trial_of && ++recovery->fewer > kTrialFrames) {
        recovery->trial_after[recovery->trial_of - 1] = kFirstTrial;
        recovery->trial_of = 0;
        recovery->state = STEP_RECOVERY_TRIAL;
        give_up_owed(recovery);
    }
    /* What the stepper drops, it adds to its clock: one of those steps can still be run later. */
    if (dropped > 0 && !recovery->owed && recovery->state != STEP_RECOVERY_STALL) {
        recovery->owed = recovery->step_ticks;
        --dropped;
    }
    dropped += recovery->given_up;
    recovery->given_up = 0;
    return dropped;
}
