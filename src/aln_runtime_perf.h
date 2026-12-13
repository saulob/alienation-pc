/* Runtime work the performance monitor (gpu/shim/aln_perf_monitor.h) reads once a guest frame: the game's file reads
 * and save data operations, which run on the game's own threads. */
#ifndef ALN_RUNTIME_PERF_H
#define ALN_RUNTIME_PERF_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

void runtime_file_perf(uint64_t *read_count, uint64_t *read_bytes, uint64_t *read_time_ns);
void runtime_savedata_perf(uint64_t *ops, uint64_t *ns);
/* The level the game announced for its current mission (online missions only): copies it into out, returns its length. */
size_t runtime_mission_name(char *out, size_t capacity);

static inline uint64_t aln_runtime_perf_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

#ifdef __cplusplus
}
#endif

#endif
