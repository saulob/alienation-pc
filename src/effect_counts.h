/* The memory of the game's GPU buffers, after PR #30 by pekostu78. An append buffer's counter is 8 bytes the GPU writes. The
 * game takes it from the heap it writes constants and vertices to, so with many effects nearly every page it writes to in
 * a frame holds one, and each such write waited for the GPU. Hooks in the function that creates a buffer's memory give each
 * counter a page of its own; what the game first writes to a new buffer lands without fetching what the GPU left there. */
#ifndef ALN_EFFECT_COUNTS_H
#define ALN_EFFECT_COUNTS_H

#include <stddef.h>
#include <stdint.h>

#include "guest_hook.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t heap_allocate; /* the game's heap->allocate */
    uint32_t create;        /* the function all others lie in */
    uint32_t fill;          /* `call memcpy` of a new buffer's contents */
    uint32_t clear;         /* `call memset` of one that starts as zeros */
    uint32_t counter;       /* the allocation of an append buffer's counter */
    uint32_t zero;          /* `mov qword ptr [rax], 0` of that counter */
} EffectCountSites;

/* Writes `size` bytes (zeros without `src`) to a new buffer without waiting for the GPU; 0 leaves it to the game. */
typedef int (*NewBufferWrite)(void *dst, const void *src, uint64_t size);

/* Memory got whole pages, `extra` bytes more than asked for; placed 0: the heap has no
 * room for them and gave what the game asked. */
typedef void (*OwnPagesNote)(uint64_t extra, int placed);

/* 0 with *why when the build's code is not the known one, once each. Reads only. */
int effect_counts_locate(const uint8_t *image, uint64_t size, EffectCountSites *sites, const char **why);

size_t effect_counts_stub_bytes(void);

/* Installs all of it or nothing. `size`: the game's code at the start of the image, where the function is looked for. */
int effect_counts_install(uint8_t *image, uint64_t size, uint8_t *stubs, size_t stubs_size, NewBufferWrite write,
                          OwnPagesNote note);

/* The game's heap->allocate with whole pages, or the original request when little of the heap is left. */
void *GUEST_HOOK_ABI effect_counts_allocate(void *result, void *heap, uint64_t size, uint32_t alignment);

void GUEST_HOOK_ABI effect_counts_fill_hook(GuestRegs *regs);
void GUEST_HOOK_ABI effect_counts_clear_hook(GuestRegs *regs);
void GUEST_HOOK_ABI effect_counts_counter_hook(GuestRegs *regs);
void GUEST_HOOK_ABI effect_counts_zero_hook(GuestRegs *regs);

#ifdef __cplusplus
}
#endif

#endif
