#include "unx_assignments_script.h"

#include <string.h>

#define BYTECODE_MAGIC 0x214e0403u
#define CODE_BASE_WORD 5
#define CODE_SIZE_WORD 6
#define NAME_TABLE_WORD 8
#define NAME_COUNT_WORD 9
#define OP_INT8 0x06
#define OP_STRING 0x08
#define OP_JUMP 0x1b
#define OP_JUMP_IF_FALSE 0x1d
#define OP_GREATER 0x2f
#define OP_LESS 0x31
#define WINDOW_MAX 32
#define WINDOW_LEAD 10
#define MENU_REGION 160
#define NAME_BOUNTIES "Bounties"
#define NAME_GET_BOUNTIES "getBounties"
#define NAME_NEW_BOUNTIES "new_bounties"
#define PUSH_REGION 60
#define NAME_LEVEL_TOO_LOW "player world level too low to access bounties"

static const UnxAssignmentsBuild kBuilds[] = {
    {"CUSA00062-1.00", 0xf0602u, 0x72a324u, 4352, 172, 0, 243, 3,
     {
         {UNX_GATE_MENU, 0x252780u, "a876001b6425250000010601311d362725001b1c2725"},
         {UNX_GATE_NETWORK, 0x31d6u, "0c01031bf42d0000000106002f1dbb3100001bc43100"},
         {UNX_GATE_PUSH, 0x57d0u, "0c01041b392b0000000106002f1ddb5600001b935700"},
     }},
    {"CUSA00062-1.06", 0xf87c7u, 0x5ae0c6u, 4483, 268, 14176, 280, 4,
     {
         {UNX_GATE_MENU, 0x252bf9u, "a876001beb29250000010601311d972b25001b7d2b25"},
         {UNX_GATE_NETWORK, 0x64cau, "6400001b012e0000000106002f1db06400001bb86400"},
         {UNX_GATE_ENTRY, 0x370515u, "0d011f4900110f712f370601311d9c0437001b860437"},
         {UNX_GATE_PUSH, 0x693bu, "0c01041b812b0000000106002f1d826600001bed6800"},
     }},
    {"CUSA04430-1.00", 0xf1b48u, 0x73d7b3u, 4387, 174, 0, 245, 3,
     {
         {UNX_GATE_MENU, 0x259ab7u, "a876001b9b98250000010601311d6d9a25001b539a25"},
         {UNX_GATE_NETWORK, 0x31ddu, "0c01031bfb2d0000000106002f1dc23100001bcb3100"},
         {UNX_GATE_PUSH, 0x57d7u, "0c01041b402b0000000106002f1de25600001b9a5700"},
     }},
};

int unx_assignments_gate_original(UnxAssignmentsGateRole role) {
    return role == UNX_GATE_NETWORK || role == UNX_GATE_PUSH ? 0 : 1;
}

int unx_assignments_gate_patched(UnxAssignmentsGateRole role) {
    return role == UNX_GATE_NETWORK || role == UNX_GATE_PUSH ? -1 : 0;
}

static uint32_t read_u32(const uint8_t *at) {
    return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

static int hex_value(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static size_t unhex(const char *hex, uint8_t *out, size_t capacity) {
    size_t n = 0;
    for (; hex[0] && hex[1] && n < capacity; hex += 2) {
        const int hi = hex_value(hex[0]), lo = hex_value(hex[1]);
        if (hi < 0 || lo < 0) return 0;
        out[n++] = (uint8_t)(hi << 4 | lo);
    }
    return *hex ? 0 : n;
}

static size_t occurrences(const uint8_t *data, size_t size, const uint8_t *needle, size_t length) {
    size_t count = 0;
    for (size_t at = 0; length && at + length <= size; ++at)
        if (data[at] == needle[0] && !memcmp(data + at, needle, length)) ++count;
    return count;
}

static int name_at(const uint8_t *bytecode, size_t size, uint32_t index, const char *text) {
    const uint32_t count = read_u32(bytecode + NAME_COUNT_WORD * 4), table = read_u32(bytecode + NAME_TABLE_WORD * 4);
    if (index >= count || (uint64_t)table + 8u * index + 8u > size) return 0;
    const uint32_t at = read_u32(bytecode + table + 8u * index + 4u);
    const size_t length = strlen(text);
    return at < size && size - at > length && !memcmp(bytecode + at, text, length + 1);
}

const UnxAssignmentsBuild *unx_assignments_script_build(const char *build) {
    for (size_t i = 0; build && i < sizeof(kBuilds) / sizeof(*kBuilds); ++i)
        if (!strcmp(build, kBuilds[i].build)) return &kBuilds[i];
    return NULL;
}

/* True when the string constant `index` is pushed (`08 lo hi`) within `length` bytes of code offset `from`. */
static int pushes_string(const uint8_t *code, uint32_t code_size, uint32_t from, uint32_t length, uint16_t index) {
    for (uint32_t at = from; at + 3u <= code_size && at < from + length; ++at)
        if (code[at] == OP_STRING && code[at + 1] == (index & 0xff) && code[at + 2] == (index >> 8)) return 1;
    return 0;
}

static const char *verify_gate(const uint8_t *bytecode, size_t size, const UnxAssignmentsBuild *b, const UnxAssignmentsGate *gate) {
    const uint8_t *code = bytecode + b->code_base;
    uint8_t window[WINDOW_MAX];
    const size_t length = gate->window ? unhex(gate->window, window, sizeof(window)) : 0;
    const uint32_t at = gate->offset;
    if (!length || at < WINDOW_LEAD || (uint64_t)at - WINDOW_LEAD + length > b->code_size ||
        memcmp(code + at - WINDOW_LEAD, window, length) || occurrences(code, b->code_size, window, length) != 1)
        return "a world level check differs";
    const uint8_t compare = gate->role == UNX_GATE_NETWORK || gate->role == UNX_GATE_PUSH ? OP_GREATER : OP_LESS;
    if (code[at] != OP_INT8 || code[at + 1] != (uint8_t)unx_assignments_gate_original(gate->role) || code[at + 2] != compare ||
        code[at + 3] != OP_JUMP_IF_FALSE || code[at + 8] != OP_JUMP)
        return "a world level check is not the known comparison";
    const uint32_t on_false = read_u32(code + at + 4), on_true = read_u32(code + at + 9);
    if (on_false >= b->code_size || on_true >= b->code_size) return "a world level check jumps outside the code";
    switch (gate->role) {
    case UNX_GATE_MENU:
        if (!pushes_string(code, b->code_size, on_false, MENU_REGION, b->bounties)) return "the Assignments tab is not where the check leads";
        break;
    case UNX_GATE_NETWORK:
        if (on_true + 5u > b->code_size || code[on_true] != 0x00 || code[on_true + 2] != OP_STRING ||
            code[on_true + 3] != (b->get_bounties & 0xff) || code[on_true + 4] != (b->get_bounties >> 8))
            return "the getBounties request is not where the check leads";
        break;
    case UNX_GATE_ENTRY:
        if (on_true + 5u > b->code_size || code[on_true + 2] != OP_STRING || code[on_true + 3] != (b->level_too_low & 0xff) ||
            code[on_true + 4] != (b->level_too_low >> 8))
            return "the Assignments entry error is not where the check leads";
        break;
    case UNX_GATE_PUSH:
        if (!pushes_string(code, b->code_size, on_true, PUSH_REGION, b->new_bounties)) return "the new assignments message is not where the check leads";
        break;
    }
    (void)size;
    return NULL;
}

int unx_assignments_script_patch(uint8_t *bytecode, size_t size, const char *build, const char **why) {
    const UnxAssignmentsBuild *b = unx_assignments_script_build(build);
    if (!b) return *why = "not a supported build", 0;
    if (size < (NAME_COUNT_WORD + 1) * 4 || read_u32(bytecode) != BYTECODE_MAGIC ||
        read_u32(bytecode + CODE_BASE_WORD * 4) != b->code_base || read_u32(bytecode + CODE_SIZE_WORD * 4) != b->code_size ||
        (uint64_t)b->code_base + b->code_size > size)
        return *why = "not the build's bytecode", 0;
    if (!name_at(bytecode, size, b->bounties, NAME_BOUNTIES) || !name_at(bytecode, size, b->get_bounties, NAME_GET_BOUNTIES) ||
        !name_at(bytecode, size, b->new_bounties, NAME_NEW_BOUNTIES) ||
        (b->level_too_low && !name_at(bytecode, size, b->level_too_low, NAME_LEVEL_TOO_LOW)))
        return *why = "the Assignments names differ", 0;
    for (int i = 0; i < b->gate_count; ++i) {
        const char *mismatch = verify_gate(bytecode, size, b, &b->gates[i]);
        if (mismatch) return *why = mismatch, 0;
    }
    for (int i = 0; i < b->gate_count; ++i)
        bytecode[b->code_base + b->gates[i].offset + 1] = (uint8_t)unx_assignments_gate_patched(b->gates[i].role);
    return 1;
}

typedef struct {
    const char *build;
    uint32_t code_base, code_size;
    uint32_t user_read;      /* 1.06: `var .user; get .idx` before new_bounties; 0 when the event path has none */
    const char *user_window; /* hex, the 12 bytes before it and 14 from it, unique in the build's code */
} EventSite;

static const EventSite kEventSites[] = {
    {"CUSA00062-1.00", 0xf0602u, 0x72a324u, 0, NULL},
    {"CUSA00062-1.06", 0xf87c7u, 0x5ae0c6u, 0x691bu, "1801130b030b0114e44f9e34172e40ad8711d271b5bb0b0114f3"},
    {"CUSA04430-1.00", 0xf1b48u, 0x73d7b3u, 0, NULL},
};

#define USER_IDX_HASH 0x5b5eb3f3u
#define USER_READ_LENGTH 10
#define USER_WINDOW_LEAD 12
#define OP_VAR 0x17

static void put_op32(uint8_t *at, uint8_t op, uint32_t value) {
    at[0] = op;
    at[1] = (uint8_t)value;
    at[2] = (uint8_t)(value >> 8);
    at[3] = (uint8_t)(value >> 16);
    at[4] = (uint8_t)(value >> 24);
}

int unx_assignments_event_patch(uint8_t *bytecode, size_t size, const char *build, const char **why) {
    const EventSite *site = NULL;
    for (size_t i = 0; build && i < sizeof(kEventSites) / sizeof(*kEventSites); ++i)
        if (!strcmp(build, kEventSites[i].build)) site = &kEventSites[i];
    if (!site) return *why = "not a supported build", 0;
    if (size < (NAME_COUNT_WORD + 1) * 4 || read_u32(bytecode) != BYTECODE_MAGIC ||
        read_u32(bytecode + CODE_BASE_WORD * 4) != site->code_base || read_u32(bytecode + CODE_SIZE_WORD * 4) != site->code_size ||
        (uint64_t)site->code_base + site->code_size > size)
        return *why = "not the build's bytecode", 0;
    if (!site->user_read) return 1;
    uint8_t *code = bytecode + site->code_base;
    uint8_t window[WINDOW_MAX];
    const size_t length = unhex(site->user_window, window, sizeof(window));
    if (!length || site->user_read < USER_WINDOW_LEAD || (uint64_t)site->user_read - USER_WINDOW_LEAD + length > site->code_size ||
        memcmp(code + site->user_read - USER_WINDOW_LEAD, window, length) || occurrences(code, site->code_size, window, length) != 1)
        return *why = "the bountiesUpdated handler differs", 0;
    put_op32(code + site->user_read, OP_VAR, USER_IDX_HASH);
    put_op32(code + site->user_read + 5, OP_JUMP, site->user_read + USER_READ_LENGTH);
    return 1;
}
