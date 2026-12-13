#include "custom_value_guard.h"

#include "guest_hook.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

/* The three supported builds share this function body; only the relative call displacements differ. */
typedef struct {
    const char *build;
    uint32_t function;
    uint32_t site;
} Site;

static const Site sites[] = {
    {"CUSA00062-1.00", 0x2aba30, 0x2abab4},
    {"CUSA00062-1.06", 0x2b0b10, 0x2b0b94},
    {"CUSA04430-1.00", 0x2ad030, 0x2ad0b4},
};

static const uint8_t function_manager[] = {0x48, 0x89, 0x95, 0x70, 0xfe, 0xff, 0xff};
static const uint8_t function_node[] = {0x48, 0x8b, 0x85, 0x10, 0xff, 0xff, 0xff};
static const uint8_t function_sentinel[] = {0x49, 0x3b, 0x87, 0xc0, 0x00, 0x00, 0x00};
static const uint8_t function_fault[] = {0x4c, 0x8b, 0x70, 0x20};
static const uint8_t event_state[] = {0x41, 0x8b, 0x04, 0x24, 0x83, 0xf8, 0x02};

static atomic_int reported;

/* The safe getter answers a lookup whose node is the map end sentinel with "no such key". Only a destroy needs that
 * check here; create and update keep the original dispatch, and a node that is not the sentinel is never second-guessed
 * by an address heuristic. */
AlnCustomValueEventAction aln_custom_value_event_action(uint32_t event, uint64_t node, uint64_t end) {
    if (event != 2) return ALN_CUSTOM_VALUE_EVENT_KEEP;
    return node == end ? ALN_CUSTOM_VALUE_EVENT_SKIP : ALN_CUSTOM_VALUE_EVENT_KEEP;
}

static int matches(const uint8_t *image, uint64_t size, uint64_t at, const uint8_t *bytes, size_t count) {
    return at <= size && count <= size - at && !memcmp(image + at, bytes, count);
}

static void GUEST_HOOK_ABI guard(GuestRegs *regs) {
    uint32_t event = 0;
    memcpy(&event, (const void *)(uintptr_t)regs->r12, sizeof(event));
    if (event != 2) return;
    const uintptr_t frame = (uintptr_t)regs->rbp;
    uint64_t manager = 0, node = 0, end = 0;
    memcpy(&manager, (const void *)(frame - 0x190), sizeof(manager));
    if (!manager) return;
    memcpy(&node, (const void *)(frame - 0xf0), sizeof(node));
    memcpy(&end, (const void *)(uintptr_t)(manager + 0xc0), sizeof(end));
    if (aln_custom_value_event_action(event, node, end) != ALN_CUSTOM_VALUE_EVENT_SKIP) return;
    /* Neither create nor update nor destroy: the switch ignores a command for a value that is already gone. The value
     * slot of the sentinel is never read: it is uninitialized map memory, not an object pointer. */
    event = 3;
    memcpy((void *)(uintptr_t)regs->r12, &event, sizeof(event));
    if (!atomic_exchange(&reported, 1)) {
        uint64_t key = 0;
        memcpy(&key, (const void *)(uintptr_t)(regs->r12 + 8), sizeof(key));
        printf("Custom values: a destroy for a value that was already gone was ignored (key 0x%llx, node 0x%llx, end 0x%llx)\n",
               (unsigned long long)key, (unsigned long long)node, (unsigned long long)end);
    }
}

size_t aln_custom_value_guard_stub_bytes(void) { return guest_hook_stub_size(); }

int aln_custom_value_guard_install(uint8_t *image, uint64_t size, const char *build, uint8_t *stubs, size_t stubs_size) {
    const Site *site = NULL;
    for (size_t i = 0; i < sizeof(sites) / sizeof(*sites); ++i)
        if (build && !strcmp(build, sites[i].build)) site = &sites[i];
    if (!site) {
        printf("Custom values: guard unavailable for %s: unknown build\n", build ? build : "an unknown build");
        return 0;
    }
    if (!matches(image, size, site->site, event_state, sizeof(event_state)) ||
        !matches(image, size, site->function + 0x1e, function_manager, sizeof(function_manager)) ||
        !matches(image, size, site->function + 0x200, function_node, sizeof(function_node)) ||
        !matches(image, size, site->function + 0x780 + 0x45, function_sentinel, sizeof(function_sentinel)) ||
        !matches(image, size, site->function + 0x220, function_fault, sizeof(function_fault))) {
        printf("Custom values: guard unavailable for %s: the instruction fingerprint differs\n", site->build);
        return 0;
    }
    GuestHook hook = {"custom value destroy", site->site, sizeof(event_state), {0}, guard};
    memcpy(hook.original, image + hook.offset, hook.length);
    size_t bad = 0;
    const GuestHookStatus status = guest_hooks_install(image, size, 0, NULL, &hook, 1, stubs, stubs_size, &bad);
    if (status != GUEST_HOOK_OK) {
        printf("Custom values: guard unavailable for %s: %s\n", site->build, guest_hook_status_text(status));
        return 0;
    }
    printf("Custom values: destroy guard installed for %s\n", site->build);
    return 1;
}
