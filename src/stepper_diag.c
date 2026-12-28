#include "stepper_diag.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

/* The three builds share this code byte for byte except the displacements of globals (??). */
const char stepper_diag_frame_update_pattern[] =
    "554889e5415741564154534883ec304c8b25????????4889fb4c8d73404c89f7498b0424488945d8e8????????e8eee2feff488d"
    "7328488d7dd0488945d0e88de3feffc5fa1143204c89f7488b45d048894328e8????????488b7b08c5fa1043204c8b7b18c5fa10"
    "4f0c488b07c5fa1145c4c5fa114dbcc5f2590d????????c5fa114dc0ff5040c5fa1045c4c5fa104dbcc5fa105dc04c89ff89c6e8"
    "10faffff4c89f7c5fa1145c4e8????????488d05????????803d????????004c8b30498b064c8b7810740ac5fa1005????????eb"
    "19488b7b08c5fa104320488b07c5fa1145c0ff5038c5fa5945c04c89f741ffd7e8????????c5fa1045c4c5fa5905????????c5fa"
    "1145c4e874d9ffff";
const char stepper_diag_stepper_pattern[] =
    "554889e54157415641554154534883ec78488b05????????89b57cffffffc5fa115d90c5fa114d94c5fa11458c4889fb488b0048"
    "8945d0e834e8feffc5fa104d8cc5f857c0803d????????00488945c841b601b001c5fa5fc1c5f057c9c5fa114d8c7411803d????"
    "????00c605????????000f95c0c5fa104d9048895d80884320488d5b184531e44531ed4531ff48899d70ffffffc5fa5dc1c5fa11"
    "856cffffffc5f857c066662e0f1f84000000000041f6c701740a41ffc4e9a7000000669044897d88c5fa1145904589e7e89fe7fe"
    "ff4c8b6580488945c0c5fa104594498b7c2408488b07ff500841807c2420007415488d05????????c5fa104594488b38488b07ff"
    "5018488d05????????4589fc488b384885ff740b488b07c5fa104594ff5058e848e7feff488d7db8488d75c0488945b8e8e7e7fe"
    "ffc5f82e4594448b7d88488b9d70ffffff0f96c0443bad7cffffff0f9cc184c8750341b701c5fa10459041ffc541f6c6017455e8"
    "00e7feff488945b0e8f7e6feff488d7da84889de488945a8e897e7feffc5fa114590e8dde6feff488d7da0488d75b0488945a0e8"
    "7ce7feffc5fa104d8cc5fa58c9c5fa114d8ceb116666662e0f1f840000000000c5fa114590c5fa1045944889dfc5fa114594e869"
    "e7feffc5fa104590c5fa104d944531f6c5fa5cc1c5f82ec10f83befeffff4c8b7580c5fa10856cffffff498b3e488b07ff500841"
    "807e20007418488d05????????c5fa10856cffffff488b38488b07ff5010488d05????????c5fa10856cffffff488b384885ff74"
    "06488b07ff5060e828ddffff4889c74489eee8cddcffffe818ddffff4889c74489e6e8dddcffff";
const char stepper_diag_state_accessor_pattern[] =
    "554889e58a05????????84c07532488d3d????????e8????????85c07422488d3d????????48c705????????0000000048c705????"
    "????00000000e8????????488d05????????5dc3";

enum {
    STEPPER_CALL = 0x9b,          /* frame update: call stepper */
    STATE_CALL = 0x243,           /* stepper: call state accessor; mov rdi,rax; mov esi,r13d; call set steps */
    STEPS_SETTER_CALL = 0x24e,
    SKIPPED_SETTER_CALL = 0x25e,  /* after the accessor again; mov esi,r12d */
    STATE_LEA = 0x40,             /* accessor: lea rax,[rip+state] */
    MAX_STEPS = 64,
    MAX_SKIPPED = 1 << 20,
};
static const uint8_t kSetSteps[] = {0x89, 0x77, STEPPER_DIAG_STEPS, 0xc3};
static const uint8_t kSetSkipped[] = {0x89, 0x77, STEPPER_DIAG_SKIPPED, 0xc3};
static const float kMaxUpdateMs = 60000.0f;

static const StepperDiagSite kSites[] = {
    {"CUSA00062-1.00", 0xf20e0, 0xf1b90, 0x27943c0},
    {"CUSA00062-1.06", 0xf4e40, 0xf48f0, 0x27911e0},
    {"CUSA04430-1.00", 0xf2ca0, 0xf2750, 0x2788630},
};

const StepperDiagSite *stepper_diag_site(const char *build) {
    for (size_t i = 0; build && i < sizeof(kSites) / sizeof(*kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

static int hex_value(char c) {
    return c <= '9' ? c - '0' : c - 'a' + 10;
}

static int matches(const uint8_t *image, uint64_t size, uint64_t at, const char *pattern) {
    const size_t count = strlen(pattern) / 2;
    if (at > size || size - at < count) return 0;
    for (size_t i = 0; i < count; ++i) {
        const char *pair = pattern + 2 * i;
        if (pair[0] != '?' && image[at + i] != (uint8_t)(hex_value(pair[0]) << 4 | hex_value(pair[1]))) return 0;
    }
    return 1;
}

static int64_t rel32_target(const uint8_t *image, uint64_t at, unsigned length) {
    int32_t value;
    memcpy(&value, image + at + length - 4, sizeof(value));
    return (int64_t)at + length + value;
}

static int bytes_at(const uint8_t *image, uint64_t size, int64_t at, const uint8_t *bytes, size_t count) {
    return at >= 0 && (uint64_t)at <= size && size - (uint64_t)at >= count && !memcmp(image + at, bytes, count);
}

static int64_t state_of(const uint8_t *image, uint64_t size, int64_t accessor) {
    if (accessor < 0 || !matches(image, size, (uint64_t)accessor, stepper_diag_state_accessor_pattern)) return -1;
    return rel32_target(image, (uint64_t)accessor + STATE_LEA, 7);
}

int stepper_diag_verify(const uint8_t *image, uint64_t size, const StepperDiagSite *site, const char **why) {
    if (!site) {
        *why = "not a supported build";
        return 0;
    }
    if (!matches(image, size, site->frame_update, stepper_diag_frame_update_pattern)) {
        *why = "frame update differs";
        return 0;
    }
    if (rel32_target(image, site->frame_update + STEPPER_CALL, 5) != site->stepper ||
        !matches(image, size, site->stepper, stepper_diag_stepper_pattern)) {
        *why = "stepper differs";
        return 0;
    }
    const int64_t accessor = rel32_target(image, site->stepper + STATE_CALL, 5);
    if (state_of(image, size, accessor) != site->state ||
        rel32_target(image, site->stepper + SKIPPED_SETTER_CALL - 11, 5) != accessor) {
        *why = "stepper state differs";
        return 0;
    }
    const int64_t state_end = (int64_t)site->state + STEPPER_DIAG_SKIPPED + 4;
    if (!bytes_at(image, size, rel32_target(image, site->stepper + STEPS_SETTER_CALL, 5), kSetSteps, sizeof(kSetSteps)) ||
        !bytes_at(image, size, rel32_target(image, site->stepper + SKIPPED_SETTER_CALL, 5), kSetSkipped,
                  sizeof(kSetSkipped)) ||
        (uint64_t)state_end > size) {
        *why = "stepper counters differ";
        return 0;
    }
    return 1;
}

static int prefix_matches(const uint8_t *image, uint64_t size, uint64_t at, const char *pattern, size_t count) {
    if (at > size || size - at < count) return 0;
    for (size_t i = 0; i < count; ++i) {
        const char *pair = pattern + 2 * i;
        if (pair[0] != '?' && image[at + i] != (uint8_t)(hex_value(pair[0]) << 4 | hex_value(pair[1]))) return 0;
    }
    return 1;
}

static uint32_t count_matches(const uint8_t *image, uint64_t size, const char *pattern, size_t count, uint64_t *first) {
    uint32_t found = 0;
    for (uint64_t at = 0; count <= size && at <= size - count && found < ALN_SITE_COUNT_LIMIT; ++at)
        if (prefix_matches(image, size, at, pattern, count) && !found++ && first) *first = at;
    return found;
}

static void scan_anchor(AlnSiteAnchor *anchor, const uint8_t *image, uint64_t size, const char *pattern) {
    const size_t count = strlen(pattern) / 2;
    anchor->matches = count_matches(image, size, pattern, count, &anchor->first);
    if (!anchor->matches)
        anchor->partial = count_matches(image, size, pattern, count < ALN_SITE_PARTIAL_BYTES ? count : ALN_SITE_PARTIAL_BYTES, NULL);
}

int stepper_diag_locate(const uint8_t *image, uint64_t size, StepperDiagSite *site, AlnSiteScan *scan, const char **why) {
    memset(site, 0, sizeof(*site));
    site->build = "located";
    scan->count = 0;
    AlnSiteAnchor *frame = aln_site_anchor(scan, "frame update"), *stepper = aln_site_anchor(scan, "stepper");
    AlnSiteAnchor *accessor = aln_site_anchor(scan, "state accessor");
    scan_anchor(frame, image, size, stepper_diag_frame_update_pattern);
    scan_anchor(stepper, image, size, stepper_diag_stepper_pattern);
    scan_anchor(accessor, image, size, stepper_diag_state_accessor_pattern);
    if (frame->matches != 1) {
        *why = frame->matches ? "the frame update is not unique" : "frame update not found";
        return 0;
    }
    const int64_t called = rel32_target(image, frame->first + STEPPER_CALL, 5);
    if (called < 0 || (uint64_t)called > size || size - (uint64_t)called < STATE_CALL + 5u) {
        *why = "the frame update's stepper call leaves the image";
        return 0;
    }
    const int64_t state = state_of(image, size, rel32_target(image, (uint64_t)called + STATE_CALL, 5));
    if (state < 0 || (uint64_t)state >= size || size > UINT32_MAX) {
        *why = "the stepper's state accessor not found";
        return 0;
    }
    site->frame_update = (uint32_t)frame->first;
    site->stepper = (uint32_t)called;
    site->state = (uint32_t)state;
    return 1;
}

size_t stepper_diag_stub_bytes(void) {
    return 2 * guest_hook_stub_size();
}

void stepper_window_add(StepperWindow *window, int32_t steps, int32_t skipped, float update_ms, float step_seconds) {
    if (steps < 1 || steps > MAX_STEPS || skipped < 0 || skipped > MAX_SKIPPED || !isfinite(update_ms) ||
        update_ms < 0.0f || update_ms > kMaxUpdateMs) {
        ++window->rejected;
        return;
    }
    ++window->frames;
    window->steps += (uint64_t)steps;
    window->skipped += (uint64_t)skipped;
    window->skipping_frames += skipped > 0;
    window->recovered += (uint64_t)(steps - 1);
    window->recovering_frames += steps > 1;
    if (steps > window->most_steps) window->most_steps = steps;
    window->update_ms_sum += update_ms;
    if (update_ms > window->update_ms_max) window->update_ms_max = update_ms;
    if (isfinite(step_seconds) && step_seconds > 0.0f && step_seconds < 1.0f) window->step_seconds = step_seconds;
}

double stepper_window_game_speed(const StepperWindow *window) {
    const uint64_t elapsed = window->steps + window->skipped;
    return elapsed ? 100.0 * (double)window->steps / (double)elapsed : 0.0;
}

int stepper_window_format(const StepperWindow *window, double seconds, char *line, size_t size) {
    if (!window->frames || seconds <= 0.0 || !size) return 0;
    const double target = window->step_seconds > 0.0f ? 1.0 / window->step_seconds : 0.0;
    snprintf(line, size,
             "Issue5Diag: game steps %.1f/s, target %.2f/s, game speed %.1f%%, dropped %llu steps in %llu of %llu "
             "frames, %.2f steps a frame, stepper avg %.1f ms, max %.1f ms a frame",
             (double)window->steps / seconds, target, stepper_window_game_speed(window),
             (unsigned long long)window->skipped, (unsigned long long)window->skipping_frames,
             (unsigned long long)window->frames, (double)window->steps / (double)window->frames,
             window->update_ms_sum / (double)window->frames, window->update_ms_max);
    return 1;
}

/* The hook runs on the game's thread, the reporter on the vblank thread. */
static atomic_flag g_lock = ATOMIC_FLAG_INIT;
static StepperWindow g_window, g_session;
static const uint8_t *g_state;
/* Only the game's thread uses it, inside the frame update. */
static StepRecovery g_recovery;

static void lock(void) {
    while (atomic_flag_test_and_set_explicit(&g_lock, memory_order_acquire)) {
    }
}

static void unlock(void) {
    atomic_flag_clear_explicit(&g_lock, memory_order_release);
}

/* Never reset: the performance monitor takes differences. */
static _Atomic uint64_t g_total_steps, g_total_skipped, g_total_update_us;

void stepper_diag_record(int32_t steps, int32_t skipped, float update_ms, float step_seconds) {
    lock();
    stepper_window_add(&g_window, steps, skipped, update_ms, step_seconds);
    stepper_window_add(&g_session, steps, skipped, update_ms, step_seconds);
    if (g_recovery.enabled && skipped > 0) {
        ++g_window.dropped_at[g_recovery.state];
        ++g_session.dropped_at[g_recovery.state];
    }
    unlock();
    if (steps > 0) atomic_fetch_add_explicit(&g_total_steps, (uint64_t)steps, memory_order_relaxed);
    if (skipped > 0) atomic_fetch_add_explicit(&g_total_skipped, (uint64_t)skipped, memory_order_relaxed);
    if (update_ms > 0 && update_ms < 1e6f)
        atomic_fetch_add_explicit(&g_total_update_us, (uint64_t)(update_ms * 1000.0f), memory_order_relaxed);
}

void stepper_diag_totals(uint64_t *steps, uint64_t *skipped, uint64_t *update_us) {
    *steps = atomic_load_explicit(&g_total_steps, memory_order_relaxed);
    *skipped = atomic_load_explicit(&g_total_skipped, memory_order_relaxed);
    *update_us = atomic_load_explicit(&g_total_update_us, memory_order_relaxed);
}

StepperWindow stepper_diag_take(void) {
    lock();
    const StepperWindow taken = g_window;
    const float step_seconds = g_window.step_seconds;
    memset(&g_window, 0, sizeof(g_window));
    g_window.step_seconds = step_seconds;
    unlock();
    return taken;
}

int stepper_diag_report(double seconds, char *line, size_t size) {
    const StepperWindow window = stepper_diag_take();
    return stepper_window_format(&window, seconds, line, size);
}

int stepper_recovery_format(const StepperWindow *window, int enabled, double seconds, char *line, size_t size) {
    if (!window->frames || !size) return 0;
    int used = snprintf(line, size,
                        "Step recovery %s: %llu extra steps in %llu of %llu frames, at most %d steps a frame, %llu dropped",
                        enabled ? "on" : "off", (unsigned long long)window->recovered,
                        (unsigned long long)window->recovering_frames, (unsigned long long)window->frames,
                        window->most_steps, (unsigned long long)window->skipped);
    if (enabled && used > 0 && (size_t)used < size)
        used += snprintf(line + used, size - (size_t)used,
                         "; frames that dropped steps: %llu at the limit of %d extra, %llu after a stall, %llu with steps too "
                         "costly to repeat, %llu trying one step fewer",
                         (unsigned long long)window->dropped_at[STEP_RECOVERY_READY], STEP_RECOVERY_MOST_EXTRA,
                         (unsigned long long)window->dropped_at[STEP_RECOVERY_STALL],
                         (unsigned long long)window->dropped_at[STEP_RECOVERY_OVERLOAD],
                         (unsigned long long)window->dropped_at[STEP_RECOVERY_TRIAL]);
    if (seconds > 0.0 && window->step_seconds > 0.0f && used > 0 && (size_t)used < size)
        snprintf(line + used, size - (size_t)used, "; %.1f%% of real time",
                 100.0 * (double)window->steps * (double)window->step_seconds / seconds);
    return 1;
}

int stepper_recovery_report(char *line, size_t size) {
    lock();
    const StepperWindow session = g_session;
    unlock();
    return stepper_recovery_format(&session, g_recovery.enabled, 0.0, line, size);
}

int stepper_recovery_enabled(void) {
    return g_recovery.enabled;
}

void stepper_recovery_enable(int enabled) {
    memset(&g_recovery, 0, sizeof(g_recovery));
    g_recovery.enabled = enabled != 0;
}

/* At the frame update's stepper call: rdi the stepper, whose +0x18 is its clock; rbx + 0x28 the time xmm0 was measured
 * at, both in TSC ticks; xmm1 the step. */
void GUEST_HOOK_ABI stepper_recovery_hook(GuestRegs *regs) {
    float frame_seconds, step_seconds;
    uint64_t now, clock;
    void *const clock_at = (void *)(uintptr_t)(regs->rdi + 0x18);
    memcpy(&frame_seconds, regs->xmm[0], sizeof(frame_seconds));
    memcpy(&step_seconds, regs->xmm[1], sizeof(step_seconds));
    memcpy(&now, (const void *)(uintptr_t)(regs->rbx + 0x28), sizeof(now));
    memcpy(&clock, clock_at, sizeof(clock));
    regs->rsi = (uint64_t)step_recovery_begin(&g_recovery, now, &clock, frame_seconds, step_seconds);
    memcpy(clock_at, &clock, sizeof(clock));
}

/* At the frame update's call to the timeline accessor: the stepper has just returned, xmm0 holds its time in
 * milliseconds and rbx is the frame update's object, whose +8 holds the step configuration (+0xc: 1 / fps). */
void GUEST_HOOK_ABI stepper_diag_hook(GuestRegs *regs) {
    if (!g_state) return;
    int32_t steps, skipped;
    float update_ms, step_seconds = 0.0f;
    uint64_t config;
    memcpy(&steps, g_state + STEPPER_DIAG_STEPS, sizeof(steps));
    memcpy(&skipped, g_state + STEPPER_DIAG_SKIPPED, sizeof(skipped));
    memcpy(&update_ms, regs->xmm[0], sizeof(update_ms));
    memcpy(&config, (const void *)(uintptr_t)(regs->rbx + 8), sizeof(config));
    if (config) memcpy(&step_seconds, (const void *)(uintptr_t)(config + 0xc), sizeof(step_seconds));
    if (g_recovery.enabled) skipped = step_recovery_end(&g_recovery, steps, skipped, update_ms, step_seconds);
    stepper_diag_record(steps, skipped, update_ms, step_seconds);
}

int stepper_diag_install(uint8_t *image, uint64_t size, const char *build, const char *label, uint8_t *stubs,
                         size_t stubs_size) {
    const char *why = "";
    const StepperDiagSite *site = stepper_diag_site(build);
    const char *name = label ? label : build ? build : "an unknown game build";
    if (!stepper_diag_verify(image, size, site, &why)) {
        printf("Issue5Diag: stepper unavailable for %s: %s\n", name, why);
        return 0;
    }
    GuestHook hooks[] = {
        {"frame update: stepper time", site->frame_update + STEPPER_DIAG_HOOK, STEPPER_DIAG_HOOK_LENGTH, {0}, stepper_diag_hook},
        {"frame update: stepper call", site->frame_update + STEPPER_RECOVERY_HOOK, STEPPER_DIAG_HOOK_LENGTH, {0},
         stepper_recovery_hook},
    };
    const size_t count = g_recovery.enabled ? 2 : 1;
    for (size_t i = 0; i < count; ++i) memcpy(hooks[i].original, image + hooks[i].offset, hooks[i].length);
    size_t bad;
    const GuestHookStatus status = guest_hooks_install(image, size, 0, NULL, hooks, count, stubs, stubs_size, &bad);
    if (status != GUEST_HOOK_OK) {
        printf("Issue5Diag: stepper unavailable for %s: %s\n", name, guest_hook_status_text(status));
        return 0;
    }
    g_state = image + site->state;
    printf("Issue5Diag: stepper source %s\n", name);
    if (g_recovery.enabled)
        printf("Step recovery: on, the game's own stepper may run up to %d extra steps in a frame the computer drew late\n",
               STEP_RECOVERY_MOST_EXTRA);
    else
        printf("Step recovery: off, the original one step a frame\n");
    return 1;
}
