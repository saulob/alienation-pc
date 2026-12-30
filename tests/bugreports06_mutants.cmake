# Copies of the C sources of ALN-M6M8EG with every change behind a switch (switches.cmake), written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P bugreports06_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

function(write_c_copy output)
    set(text "int mutant_on(const char *id);\nint most_extra_steps(int in_the_source);\n${SWITCHED}")
    if(EXISTS "${output}")
        file(READ "${output}" before)
        if(before STREQUAL text)
            file(TOUCH "${output}")
            return()
        endif()
    endif()
    file(WRITE "${output}" "${text}")
endfunction()

switched_source(src/step_recovery.c)
switched(budget-ignored
    "(float)(extra + 1) * recovery->step_ms > kBudgetMs) --extra;\n    if ("
    "(float)(extra + 1) * recovery->step_ms > (mutant_on(\"budget-of-two-steps\") ? 2000.0f * step_seconds : kBudgetMs) && !mutant_on(\"budget-ignored\")) --extra;\n    if (")
switched(more-limits-than-the-table
    "&recovery->trial_after[last_extra - 1];"
    "&recovery->trial_after[(last_extra - 1) % STEP_RECOVERY_MOST_EXTRA];")
switched(trial-loses-its-step
    "        *clock += recovery->owed;\n        recovery->state"
    "        *clock += recovery->owed;\n        if (mutant_on(\"trial-loses-its-step\")) give_up_owed(recovery);\n        recovery->state")
switched(never-paid-back
    "    if (recovery->owed && due <= last_extra) {"
    "    if (recovery->owed && mutant_on(\"never-paid-back\")) give_up_owed(recovery);\n    if (recovery->owed && due <= last_extra) {")
switched(extra-steps-of-the-test
    "    int extra = STEP_RECOVERY_MOST_EXTRA;\n"
    "    int extra = most_extra_steps(STEP_RECOVERY_MOST_EXTRA);
    if (mutant_on(\"recovery-off\") || mutant_on(\"original-menus-stay-at-60\")) extra = 0;
    if (mutant_on(\"one-step-too-few\")) extra = 2;
    if (mutant_on(\"one-step-too-many\")) extra = 4;
    if (mutant_on(\"original-left-out\") && step_seconds > 0.03f) extra = 0;
    if (mutant_on(\"wrong-limit\") && step_seconds > 0.03f) extra = 1;
    if (mutant_on(\"no-limit\")) extra = 60;
    if (mutant_on(\"debt-paid-twice\")) *clock -= (uint64_t)((double)(now - last) / frame_seconds * step_seconds);
    if (mutant_on(\"debt-forgotten\")) *clock = now;
    if (mutant_on(\"fraction-lost\") && (int64_t)(now - *clock) > 0) *clock = now;
    if (mutant_on(\"clock-rounded\") && (int64_t)(now - *clock) > 0) {
        const uint64_t tick = (now - last) / 32 + 1;
        *clock = now - (now - *clock) / tick * tick;
    }
    if (mutant_on(\"runs-ahead\")) *clock -= (now - last) / 50;
    if (mutant_on(\"falls-behind\")) *clock += (now - last) / 50;\n")
switched(stall-recovered
    "!(frame_seconds <= kStallSteps * step_seconds)) {"
    "(!(frame_seconds <= kStallSteps * step_seconds) && !mutant_on(\"stall-recovered\"))) {")
switched(lead-kept
    "    if (lead <= 0) return;\n"
    "    if (lead <= 0 || mutant_on(\"lead-kept\")) return;\n")
switched(lead-dropped-at-once
    "    kept -= (double)elapsed * kLeadPaidBack;\n"
    "    kept -= mutant_on(\"lead-dropped-at-once\") ? kept : (double)elapsed * kLeadPaidBack;\n")
switched(no-trial
    "    if (due > last_extra && recovery->recovering >= *after && (!recovery->owed ||"
    "    if (due > last_extra && recovery->recovering >= *after && !mutant_on(\"no-trial\") && (!recovery->owed || mutant_on(\"trial-every-time\") ||")
switched(trial-every-time
    "        *after = *after * 2 < kLastTrial ? *after * 2 : kLastTrial;\n"
    "        *after = mutant_on(\"trial-every-time\") ? kFirstTrial : *after * 2 < kLastTrial ? *after * 2 : kLastTrial;\n")
switched(cost-never-measured
    "    recovery->step_ms += (cost_ms - recovery->step_ms) * kCostWeight;\n"
    "    if (!mutant_on(\"cost-never-measured\")) recovery->step_ms += (cost_ms - recovery->step_ms) * kCostWeight;\n")
switched(one-slow-step-stops-it
    "    const float cost_ms = fminf(update_ms / (float)steps, kMostCostSteps * step_seconds * 1000.0f);\n"
    "    const float cost_ms = mutant_on(\"one-slow-step-stops-it\") ? update_ms / (float)steps : fminf(update_ms / (float)steps, kMostCostSteps * step_seconds * 1000.0f);\n")
write_c_copy(${OUTPUT_DIR}/step_recovery.c)

switched_source(src/stepper_diag.c)
switched(step-length-changed
    "    memcpy(clock_at, &clock, sizeof(clock));\n}"
    "    memcpy(clock_at, &clock, sizeof(clock));
    if (mutant_on(\"step-length-changed\")) {
        const float longer = step_seconds * 1.5f;
        memcpy(regs->xmm[1], &longer, sizeof(longer));
    }
    if (mutant_on(\"original-at-60\") && step_seconds > 0.03f) {
        const float half = step_seconds * 0.5f;
        memcpy(regs->xmm[1], &half, sizeof(half));
    }
    if (mutant_on(\"delta-changed\")) {
        const float longer = frame_seconds * 1.5f;
        memcpy(regs->xmm[0], &longer, sizeof(longer));
    }
    if (mutant_on(\"register-changed\")) memset(regs->xmm[3], 0, 16);
    if (mutant_on(\"game-memory-written\")) ((uint8_t *)g_state)[-64] ^= 1;\n}")
switched(steps-not-passed-on
    "    regs->rsi = (uint64_t)step_recovery_begin("
    "    const uint64_t asked = regs->rsi;
    regs->rsi = (uint64_t)step_recovery_begin(")
switched(steps-not-passed-on-end
    "frame_seconds, step_seconds);\n    memcpy(clock_at"
    "frame_seconds, step_seconds);\n    if (mutant_on(\"steps-not-passed-on\")) regs->rsi = asked;\n    memcpy(clock_at")
switched(hook-beside-the-call
    "site->frame_update + STEPPER_RECOVERY_HOOK,"
    "site->frame_update + STEPPER_RECOVERY_HOOK - (mutant_on(\"hook-beside-the-call\") ? 5 : 0),")
switched(another-build-accepted
    "    if (!stepper_diag_verify(image, size, site, &why)) {\n        printf(\"Issue5Diag: stepper unavailable"
    "    if (!stepper_diag_verify(image, size, site, &why) && !(site && mutant_on(\"another-build-accepted\"))) {\n        printf(\"Issue5Diag: stepper unavailable")
switched(half-installed
    "    const GuestHookStatus status = guest_hooks_install(image, size, 0, NULL, hooks, count, stubs, stubs_size, &bad);\n"
    "    if (mutant_on(\"half-installed\") && guest_hooks_install(image, size, 0, NULL, hooks, 1, stubs, stubs_size, &bad) == GUEST_HOOK_OK)
        memcpy(hooks[0].original, image + hooks[0].offset, hooks[0].length);
    const GuestHookStatus status = guest_hooks_install(image, size, 0, NULL, hooks, count, stubs, stubs_size, &bad);\n")
switched(dropped-steps-hidden
    "    window->skipped += (uint64_t)skipped;\n"
    "    window->skipped += mutant_on(\"dropped-steps-hidden\") && steps > 1 ? 0 : (uint64_t)skipped;\n")
switched(recovered-steps-hidden
    "    window->recovered += (uint64_t)(steps - 1);\n"
    "    window->recovered += mutant_on(\"recovered-steps-hidden\") ? 0 : (uint64_t)(steps - 1);\n")
write_c_copy(${OUTPUT_DIR}/stepper_diag.c)

switched_source(launcher/frame_rate.c)
switched(original-menus-stay-at-60
    "    write_original_startup(image, patch->startup, binding_engine(image, patch));\n    write_original_entry(image + patch->offset);\n"
    "    if (!mutant_on(\"original-menus-stay-at-60\") && !mutant_on(\"startup-stays-at-60\"))
        write_original_startup(image, patch->startup, binding_engine(image, patch));
    if (!mutant_on(\"original-menus-stay-at-60\") && !mutant_on(\"loading-and-menus-ask-for-60\"))
        write_original_entry(image + patch->offset);\n")
switched(enhanced-runs-at-30
    "    if (gameplay_fps == ALN_GAMEPLAY_FPS_ENHANCED) return"
    "    if (gameplay_fps == ALN_GAMEPLAY_FPS_ENHANCED && !mutant_on(\"enhanced-runs-at-30\")) return")
switched(setting-ignored
    "    return value && !strcmp(value, \"60\") ? "
    "    return value && !strcmp(value, \"60\") && !mutant_on(\"setting-ignored\") ? ")
switched(wrong-rate
    "    memcpy(&bits, &kOriginalFps, sizeof(bits));\n"
    "    const float slower = 25.0f;\n    memcpy(&bits, mutant_on(\"wrong-rate\") ? &slower : &kOriginalFps, sizeof(bits));\n")
switched(startup-not-checked
    "        !startup_is_original(image, image_size, patch, error, error_size))\n"
    "        (!startup_is_original(image, image_size, patch, error, error_size) && !mutant_on(\"startup-not-checked\")))\n")
write_c_copy(${OUTPUT_DIR}/frame_rate.c)
