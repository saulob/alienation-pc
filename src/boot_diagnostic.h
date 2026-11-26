/* On unless ALN_BOOT_DIAGNOSTIC=0: bounded lifecycle events, and a snapshot of thread waits when guest flips stop. */
#ifndef ALN_BOOT_DIAGNOSTIC_H
#define ALN_BOOT_DIAGNOSTIC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    ALN_DIAG_FLIP,
    ALN_DIAG_PRESENT,
    ALN_DIAG_AVPLAYER_OPEN,
    ALN_DIAG_AVPLAYER_CLOSE_BEGIN,
    ALN_DIAG_AVPLAYER_CLOSE_END,
    ALN_DIAG_COUNTERS
};

/* Cumulative GPU-side progress; the snapshot prints what changed while no flip arrived. */
typedef struct {
    uint64_t flip_requests, draws, pipelines_built, tick_wait_ms;
    int64_t gpu_idle_ms;       /* -1 while the GPU command thread processes commands */
    int64_t pipeline_build_ms; /* -1 when no pipeline is being built */
} AlnDiagGpu;

int aln_boot_diag_enabled(void);
/* Starts the stall watchdog; does nothing unless enabled. */
void aln_boot_diag_start(void);
void aln_boot_diag_set_gpu_probe(void (*probe)(AlnDiagGpu *out));
/* ALN-8EWF87: VideoOut and presenter state in one line; nonzero when `queue` holds the guest's flip event. */
void aln_boot_diag_set_videoout_probe(int (*probe)(int64_t queue, char *line, size_t size));
uint64_t aln_boot_diag_flips(void);
/* A guest event queue wait timed out. On a flip queue with no guest flip since `flips_before` it reports at once,
 * before the game can stop on its own assertion; two reports at most. */
void aln_boot_diag_wait_timeout(uint64_t now, int64_t queue, uint32_t timeout_us, uint64_t flips_before);
/* One watchdog step at monotonic `now` (ms); 0 once it has nothing left to report. */
void aln_boot_diag_watch_reset(uint64_t now);
int aln_boot_diag_poll(uint64_t now);
void aln_boot_diag_count(int counter);
void aln_boot_diag_event(const char *format, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif

#endif
