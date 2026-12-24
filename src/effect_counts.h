/* The game's read of an effect's particle count (gpu/shim/aln_effect_counts.h). Each GPU effect in use has a count the GPU
 * writes; once a frame the game copies it into a buffer of its own, reads it back, and keeps the effect while it is not
 * zero. Hooks: the copy asks for the count and is skipped, the read that follows returns it. The buffer is not written:
 * it can share a page with data the GPU wrote, and then every write waits for the GPU.
 *
 * For the same reason the game's append buffers get their counters on pages of their own. A counter is 8 bytes the GPU
 * writes; the game takes it from the heap it writes constants and vertices to, so with many effects nearly every page it
 * writes to in a frame holds one, and each such write waited for the GPU to finish all it had been given. */
#ifndef ALN_EFFECT_COUNTS_H
#define ALN_EFFECT_COUNTS_H

#include <stddef.h>
#include <stdint.h>

#include "guest_hook.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t copy; /* `call memcpy` of the copy */
    uint32_t read; /* the read's first instruction */
    uint32_t copied; /* where the copy for the effects' countdown returns to */
    uint32_t counter; /* `mov edx, 8; mov ecx, 4`: size and alignment of an append buffer's counter */
} EffectCountSites;

/* 1 with *count set when the game should get it; 0 leaves the game's own copy and read alone. *countdown: the frames the
 * effect has left, which may be changed; `guest_value`: the count in guest memory. */
typedef int (*EffectCountSource)(uint64_t address, int32_t *countdown, uint32_t guest_value, uint32_t *count);

/* 0 with *why when the build's code is not the known one or not the only match. Reads only. */
int effect_counts_locate(const uint8_t *image, uint64_t size, EffectCountSites *sites, const char **why);

size_t effect_counts_stub_bytes(void);

/* Installs both hooks or none; with them and `counter_pages`, each counter takes a page. */
int effect_counts_install(uint8_t *image, uint64_t size, uint8_t *stubs, size_t stubs_size, EffectCountSource source,
                          int counter_pages);

void GUEST_HOOK_ABI effect_counts_copy_hook(GuestRegs *regs);
void GUEST_HOOK_ABI effect_counts_read_hook(GuestRegs *regs);

#ifdef __cplusplus
}
#endif

#endif
