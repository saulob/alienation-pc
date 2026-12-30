#include "script_copies.h"

#include <string.h>

#define BYTECODE_MAGIC 0x214e0403u
#define OP_JUMP 0x1b
#define JUMP_LENGTH 5u
#define COUNT(list) (sizeof(list) / sizeof(*(list)))

#include "script_copies.inc"

static const struct {
    const char *build;
    uint32_t code_base, code_size;
    const ScriptCopy *copies;
    size_t count;
} kBuilds[] = {
    {"CUSA00062-1.00", 0xf0602u, 0x72a324u, kCopies100, COUNT(kCopies100)},
    {"CUSA00062-1.06", 0xf87c7u, 0x5ae0c6u, kCopies106, COUNT(kCopies106)},
    {"CUSA04430-1.00", 0xf1b48u, 0x73d7b3u, kCopiesKr, COUNT(kCopiesKr)},
};

static uint32_t read_u32(const uint8_t *at) {
    return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

const ScriptCopy *script_copies(const char *build, size_t *count) {
    for (size_t i = 0; build && i < COUNT(kBuilds); ++i)
        if (!strcmp(build, kBuilds[i].build)) return *count = kBuilds[i].count, kBuilds[i].copies;
    *count = 0;
    return NULL;
}

size_t script_copies_share(uint8_t *sdat, size_t size, const char *build, const char **why) {
    size_t b = 0;
    while (b < COUNT(kBuilds) && (!build || strcmp(build, kBuilds[b].build))) ++b;
    if (b == COUNT(kBuilds)) return *why = "not a supported build", 0;
    const uint32_t base = kBuilds[b].code_base, code_size = kBuilds[b].code_size;
    if (size < 0x40 || read_u32(sdat) != BYTECODE_MAGIC || read_u32(sdat + 0x14) != base || read_u32(sdat + 0x18) != code_size ||
        (uint64_t)base + code_size > size)
        return *why = "not the build's bytecode", 0;
    uint8_t *code = sdat + base;
    size_t shared = 0;
    for (size_t i = 0; i < kBuilds[b].count; ++i) {
        const ScriptCopy copy = kBuilds[b].copies[i];
        if (copy.at > code_size - copy.length || copy.same > code_size - copy.length) continue;
        if (memcmp(code + copy.at, code + copy.same, copy.length)) continue;
        memset(code + copy.at, 0, copy.length);
        code[copy.at] = OP_JUMP;
        for (uint32_t k = 1; k < JUMP_LENGTH; ++k) code[copy.at + k] = (uint8_t)(copy.same >> (8 * (k - 1)));
        ++shared;
    }
    return shared;
}
