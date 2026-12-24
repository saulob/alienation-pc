#include "effect_counts.h"

#include <stdio.h>
#include <string.h>

/* ?? is a relative operand that differs between builds. */
static const char kCopy[] = /* readback buffer, copy from: its address out of the source's descriptor, then memcpy */
    "554889e55350488b064889fb4889f7ff50288b53704885d2741e488b00488b7b688b308b40044825ff0f000048c1e0204809c6e8????????"
    "4883c4085b5dc3";
static const char kRead[] = /* readback buffer, read one value: map, load, unmap */
    "554889e54156534889fb4189f6488b03ff50404489f14889df448b3488488b03ff50384489f05b415e5dc3";
static const char kUse[] = /* the effect in r14: with a countdown left, copy and read its count */
    "4183be300100000048898d????????0f8e9b000000498b7e60498b76504c89c3488b07ff5018498b7e604989d84885ff0f847a000000"
    "488b0731f64c89c3ff5028410faf460c4989d8eb";
static const char kCounter[] = /* append buffer: the CPU heap's allocate(8, 4) for its counter */
    "4989ff488b38488b07ff5020488b184c8d7588ba08000000b9040000004889c64c89f7ff5310";

enum {
    COPY_CALL = 0x33,     /* kCopy: the call */
    COUNTER_SIZE = 0x13,  /* kCounter: mov edx, size; mov ecx, alignment */
    PAGE = 4096,          /* what the GPU's writes are tracked by */
    USE_COPIED = 0x26,    /* kUse: after the copy's call */
    EFFECT_COUNTDOWN = 0x130,
    CALL_LENGTH = 5,
    READ_LENGTH = 7,      /* push rbp; mov rbp, rsp; push r14; push rbx */
    HOOKS = 2,
};

static uintptr_t copied_return;
static EffectCountSource count_source;

/* The read follows its copy at once on the same thread. */
static __thread uint64_t read_buffer;
static __thread uint32_t read_count;

static int hex_digit(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

static int matches(const uint8_t *at, const char *hex) {
    for (; *hex; hex += 2, ++at)
        if (*hex != '?' && *at != (uint8_t)(hex_digit(hex[0]) << 4 | hex_digit(hex[1]))) return 0;
    return 1;
}

/* The offset of the only match, or 0. */
static uint32_t find_only(const uint8_t *image, uint64_t size, const char *hex) {
    const size_t length = strlen(hex) / 2;
    const uint8_t first = (uint8_t)(hex_digit(hex[0]) << 4 | hex_digit(hex[1]));
    uint32_t found = 0;
    if (size > UINT32_MAX || size < length) return 0;
    const uint8_t *at = image, *end = image + (size - length) + 1;
    while (at < end && (at = memchr(at, first, (size_t)(end - at)))) {
        if (matches(at, hex)) {
            if (found) return 0;
            found = (uint32_t)(at - image);
        }
        ++at;
    }
    return found;
}

int effect_counts_locate(const uint8_t *image, uint64_t size, EffectCountSites *sites, const char **why) {
    const uint32_t copy = find_only(image, size, kCopy), read = find_only(image, size, kRead),
                   use = find_only(image, size, kUse), counter = find_only(image, size, kCounter);
    if (!copy || !read || !use || !counter) return *why = "the game's effect code differs", 0;
    sites->copy = copy + COPY_CALL;
    sites->read = read;
    sites->copied = use + USE_COPIED;
    sites->counter = counter + COUNTER_SIZE;
    return 1;
}

size_t effect_counts_stub_bytes(void) { return HOOKS * guest_hook_stub_size(); }

/* At `call memcpy(rdi, rsi, rdx)`: rbx is the readback buffer, rbp the frame of the copy, r14 still its caller's. */
void GUEST_HOOK_ABI effect_counts_copy_hook(GuestRegs *regs) {
    uint64_t caller;
    int32_t countdown;
    uint32_t value;
    read_buffer = 0;
    memcpy(&caller, (const void *)(uintptr_t)(regs->rbp + 8), sizeof(caller));
    if (caller != copied_return || regs->rdx < sizeof(value) || !count_source) return;
    void *const effect_countdown = (void *)(uintptr_t)(regs->r14 + EFFECT_COUNTDOWN);
    memcpy(&countdown, effect_countdown, sizeof(countdown));
    memcpy(&value, (const void *)(uintptr_t)regs->rsi, sizeof(value));
    if (!count_source(regs->rsi, &countdown, value, &read_count)) return;
    memcpy(effect_countdown, &countdown, sizeof(countdown));
    read_buffer = regs->rbx;
    regs->skip = 1;
}

void GUEST_HOOK_ABI effect_counts_read_hook(GuestRegs *regs) {
    if (!read_buffer || regs->rdi != read_buffer || (uint32_t)regs->rsi != 0) return;
    read_buffer = 0;
    regs->rax = read_count;
    regs->skip = 1;
}

int effect_counts_install(uint8_t *image, uint64_t size, uint8_t *stubs, size_t stubs_size, EffectCountSource source,
                          int counter_pages) {
    EffectCountSites sites;
    const char *why = "";
    if (!effect_counts_locate(image, size, &sites, &why)) {
        printf("Effects: the particle counts stay as the game reads them: %s\n", why);
        return 0;
    }
    GuestHook hooks[HOOKS] = {
        {"effect count: copy", sites.copy, CALL_LENGTH, {0}, effect_counts_copy_hook},
        {"effect count: read", sites.read, READ_LENGTH, {0}, effect_counts_read_hook},
    };
    for (int i = 0; i < HOOKS; ++i) memcpy(hooks[i].original, image + hooks[i].offset, hooks[i].length);
    size_t bad;
    const GuestHookStatus status = guest_hooks_install(image, size, 0, NULL, hooks, HOOKS, stubs, stubs_size, &bad);
    if (status != GUEST_HOOK_OK) {
        printf("Effects: the particle counts stay as the game reads them: %s\n", guest_hook_status_text(status));
        return 0;
    }
    copied_return = (uintptr_t)(image + sites.copied);
    count_source = source;
    if (counter_pages) {
        const uint32_t page = PAGE;
        memcpy(image + sites.counter + 1, &page, sizeof(page));
        memcpy(image + sites.counter + 6, &page, sizeof(page));
    }
    printf("Effects: particle count hooks installed, counters %s\n", counter_pages ? "on pages of their own" : "as the game places them");
    return 1;
}
