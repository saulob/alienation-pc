#include "loot_rarity.h"

#include "guest_hook.h"

#include <string.h>

#define FIRST_ADDED 3
#define ADDED 3
static const float added_chances[2][2][ADDED][LOOT_RARITIES] = {
    {{{0.545f, 0.3f, 0.1144f, 0.0381f, 0, 0}, {0.495f, 0.3f, 0.15f, 0.05f, 0, 0}, {0.435f, 0.3f, 0.195f, 0.065f, 0, 0}},
     {{0.305f, 0.3f, 0.2745f, 0.0991f, 0.0229f, 0}, {0.22f, 0.26f, 0.36f, 0.13f, 0.03f, 0}, {0.105f, 0.22f, 0.468f, 0.169f, 0.039f, 0}}},
    {{{0.28f, 0.265f, 0.27f, 0.1487f, 0.0343f, 0}, {0.24f, 0.25f, 0.27f, 0.195f, 0.045f, 0}, {0.18f, 0.235f, 0.27f, 0.2535f, 0.0585f, 0}},
     {{0.28f, 0.17f, 0.31f, 0.1983f, 0.0458f, 0}, {0.22f, 0.15f, 0.31f, 0.26f, 0.06f, 0}, {0.14f, 0.13f, 0.31f, 0.338f, 0.078f, 0}}}};

/* extconfig_get_rarity_level, at the same place in both builds; the hook is where its copy of the chances is ready. */
#define FUNCTION 0x5ac80u
#define HOOK 0x2d5u
#define FRAME_GROUP 0x68u
#define FRAME_KIND 0x70u
#define FRAME_DIFFICULTY 0x78u

typedef struct {
    uint32_t at;
    uint8_t length, bytes[22];
} Piece;
static const Piece pieces[] = {
    {0x000, 17, {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x58}},
    {0x13c, 12, {0x4c, 0x89, 0x75, 0x88, 0x4c, 0x89, 0x5d, 0x90, 0x4c, 0x89, 0x55, 0x98}},
    {0x15a, 12, {0x4c, 0x89, 0x75, 0x88, 0x4c, 0x89, 0x5d, 0x90, 0x4c, 0x89, 0x55, 0x98}},
    {0x289, 22, {0x0f, 0x4f, 0xd0, 0x45, 0x31, 0xe4, 0x48, 0x63, 0xc2, 0x48, 0xc1, 0xe0, 0x05, 0x49, 0x8b, 0x7c, 0x06, 0x08, 0x49, 0x2b, 0x3c, 0x06}},
    {0x2ae, 9, {0x49, 0x89, 0xc7, 0x48, 0x8b, 0x0b, 0x49, 0x8b, 0x06}},
};
static const uint8_t replaced[7] = {0x4c, 0x29, 0xfb, 0x48, 0x8b, 0x45, 0xa0};

const float *loot_rarity_chances(int32_t group, int32_t kind, int32_t difficulty) {
    if (group < 0 || kind < 0 || difficulty < FIRST_ADDED) return NULL;
    const int32_t row = difficulty - FIRST_ADDED;
    return added_chances[group > 1 ? 1 : group][kind > 1 ? 1 : kind][row < ADDED ? row : ADDED - 1];
}

static int32_t frame_number(const GuestRegs *regs, uint32_t below) {
    int32_t value;
    memcpy(&value, (const void *)(uintptr_t)(regs->rbp - below), sizeof(value));
    return value;
}

static void GUEST_HOOK_ABI chances_copied(GuestRegs *regs) {
    const float *chances = loot_rarity_chances(frame_number(regs, FRAME_GROUP), frame_number(regs, FRAME_KIND), frame_number(regs, FRAME_DIFFICULTY));
    if (chances && regs->r15 && regs->rbx - regs->r15 == LOOT_RARITIES * sizeof(*chances))
        memcpy((void *)(uintptr_t)regs->r15, chances, LOOT_RARITIES * sizeof(*chances));
}

static int needs_hook(const char *build) { return build && (!strcmp(build, "CUSA00062-1.00") || !strcmp(build, "CUSA04430-1.00")); }

size_t loot_rarity_stub_bytes(const char *build) { return needs_hook(build) ? guest_hook_stub_size() : 0; }

int loot_rarity_install(uint8_t *image, uint64_t size, const char *build, uint8_t *stubs, size_t stubs_size, const char **why) {
    *why = "";
    if (!needs_hook(build)) return 0;
    for (size_t i = 0; i < sizeof(pieces) / sizeof(*pieces); ++i) {
        const uint64_t from = (uint64_t)FUNCTION + pieces[i].at;
        if (from + pieces[i].length <= size && !memcmp(image + from, pieces[i].bytes, pieces[i].length)) continue;
        *why = "the game's code differs";
        return 0;
    }
    GuestHook hook = {"rarity of gear", FUNCTION + HOOK, sizeof(replaced), {0}, chances_copied};
    memcpy(hook.original, replaced, sizeof(replaced));
    size_t bad = 0;
    const GuestHookStatus status = guest_hooks_install(image, size, 0, NULL, &hook, 1, stubs, stubs_size, &bad);
    if (status == GUEST_HOOK_OK) return 1;
    *why = guest_hook_status_text(status);
    return 0;
}
