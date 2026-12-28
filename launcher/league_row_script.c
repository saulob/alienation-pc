#include "league_row_script.h"

#include <string.h>

enum { OP_RESERVE = 0x00, OP_FLOAT = 0x05, OP_PUSH_RETURN = 0x09, OP_PICK = 0x0b, OP_SWAP = 0x0d, OP_POP = 0x0f, OP_JUMP = 0x1b };

#define BYTECODE_MAGIC 0x214e0403u
#define CODE_WORD 0x14u
#define CODE_SIZE_WORD 0x18u
#define EXTRA 128
#define COUNT_LEAD 13u  /* the box and the text before the set_text */
#define COUNT_LENGTH 8u /* set_text and the constant after it */
#define NEW_LEAD 7u     /* the text goes into the new box's fields */
#define NEW_LENGTH 6u   /* layout_box_new and the string after it */
#define FIT_MEASURE 22u /* in the fitting routine: the box's width is known and on the stack */

static const LeagueRowBuild kBuilds[] = {
    {"CUSA00062-1.00", 0xf0602u, 0x72a324u, 0x6a46f3u, 0x5e9ea0u, 0x6a4ad5u, 0x6a4b4bu,
     "11c951270e0d011f71001f22011f760005cdcccc3d",
     "00040b011fc1010b001121507b400d0111684d325a2a050000803f0b030d011ff0010b021fef011f44000b000b022f1cdd9e5e0000020"
     "10b030c04021e00020b010b01240b040d011ff001010b030c04021e",
     "0b011461a96ffc1fa50008503f", "0b011461a96ffc1fa50008ba01"},
    {"CUSA00062-1.06", 0xf87c7u, 0x5ae0c6u, 0x51e8fdu, 0x51e4c7u, 0, 0,
     "11c951270e0d011f71001f27011f760005cdcccc3d",
     "00040b011fd1010b001121507b400d0111684d325a2a050000803f0b030d011fce010b021fc7011f44000b000b022f1c04e5510000020"
     "10b030c04021e00020b010b01240b040d011fce01010b030c04021e",
     NULL, NULL},
    {"CUSA04430-1.00", 0xf1b48u, 0x73d7b3u, 0x6b5362u, 0x6b511fu, 0, 0,
     "11c951270e0d011f71001f24011f760005cdcccc3d",
     "00040b011fca010b001121507b400d0111684d325a2a050000803f0b030d011fc7010b021fc3011f44000b000b022f1c5c516b0000020"
     "10b030c04021e00020b010b01240b040d011fc701010b030c04021e",
     NULL, NULL},
};

static uint32_t read_u32(const uint8_t *at) {
    return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

static int hex_value(char c) {
    return c <= '9' ? c - '0' : c - 'a' + 10;
}

static int code_is(const uint8_t *code, uint32_t code_size, uint32_t at, const char *hex) {
    for (; *hex; hex += 2, ++at)
        if (at >= code_size || code[at] != (hex_value(hex[0]) << 4 | hex_value(hex[1]))) return 0;
    return 1;
}

const LeagueRowBuild *league_row_script_build(const char *build) {
    for (size_t i = 0; build && i < sizeof(kBuilds) / sizeof(*kBuilds); ++i)
        if (!strcmp(build, kBuilds[i].build)) return &kBuilds[i];
    return NULL;
}

size_t league_row_script_extra(void) {
    return EXTRA;
}

typedef struct {
    uint8_t *sdat;
    uint32_t base;
    size_t size;
    uint32_t fit;
} Writer;

static uint32_t here(const Writer *w) {
    return (uint32_t)w->size - w->base;
}

static void put(Writer *w, const uint8_t *bytes, size_t count) {
    memcpy(w->sdat + w->size, bytes, count);
    w->size += count;
}

static void put8(Writer *w, uint8_t op, uint8_t value) {
    w->sdat[w->size++] = op;
    w->sdat[w->size++] = value;
}

static void write32(uint8_t *at, uint8_t op, uint32_t value) {
    at[0] = op;
    for (int i = 0; i < 4; ++i) at[1 + i] = (uint8_t)(value >> (8 * i));
}

static void put32(Writer *w, uint8_t op, uint32_t value) {
    write32(w->sdat + w->size, op, value);
    w->size += 5;
}

/* Fits the box on top of the stack to its own width or to that of an XP. The routine leaves a nil, which goes with the
 * `pop` values. */
static void put_fit(Writer *w, int xp, uint8_t pop) {
    const uint32_t width_at = 4, jump = 5;
    put32(w, OP_PUSH_RETURN, here(w) + 5 + width_at + (xp ? 5 : 0) + jump);
    put8(w, OP_PICK, 1);
    put8(w, OP_SWAP, 1);
    if (xp) {
        const float width = LEAGUE_ROW_XP_WIDTH;
        uint32_t bits;
        memcpy(&bits, &width, sizeof(bits));
        put32(w, OP_FLOAT, bits);
    }
    put32(w, OP_JUMP, w->fit + (xp ? FIT_MEASURE : 0));
    put8(w, OP_POP, pop);
}

/* `box = layout_box_new(...)`, the fit, and the string the row goes on with. */
static void fit_new_box(Writer *w, uint32_t site, int xp) {
    uint8_t *code = w->sdat + w->base + site;
    const uint32_t start = here(w);
    put8(w, OP_RESERVE, 8);
    put(w, code, 3);
    put_fit(w, xp, 1);
    put(w, code + 3, 3);
    put32(w, OP_JUMP, site + NEW_LENGTH);
    write32(code, OP_JUMP, start);
}

static void fit_counting_text(Writer *w, uint32_t site) {
    uint8_t *code = w->sdat + w->base + site;
    const uint32_t start = here(w);
    put8(w, OP_RESERVE, 8);
    put8(w, OP_PICK, 1);
    put8(w, OP_SWAP, 1);
    put(w, code, 3);
    put_fit(w, 1, 2);
    put(w, code + 3, 5);
    put32(w, OP_JUMP, site + COUNT_LENGTH);
    write32(code, OP_JUMP, start);
}

size_t league_row_script_patch(uint8_t *sdat, size_t size, size_t capacity, const char *build, const char **why) {
    const LeagueRowBuild *b = league_row_script_build(build);
    if (!b) return *why = "not a supported build", 0;
    if (size < 0x40 || read_u32(sdat) != BYTECODE_MAGIC || read_u32(sdat + CODE_WORD) != b->code_base ||
        read_u32(sdat + CODE_SIZE_WORD) != b->code_size || (uint64_t)b->code_base + b->code_size > size)
        return *why = "not the build's bytecode", 0;
    const uint8_t *code = sdat + b->code_base;
    if (!code_is(code, b->code_size, b->fit, b->fit_code)) return *why = "the routine that fits a text differs", 0;
    if (!code_is(code, b->code_size, b->count - COUNT_LEAD, b->count_code)) return *why = "the counting XP differs", 0;
    if (b->new_name && (!code_is(code, b->code_size, b->new_name - NEW_LEAD, b->name_code) ||
                        !code_is(code, b->code_size, b->new_score - NEW_LEAD, b->score_code)))
        return *why = "the row's boxes differ", 0;
    if (capacity < size || capacity - size < EXTRA) return *why = "no room for the patch", 0;
    if (size - b->code_base > UINT32_MAX - EXTRA) return *why = "the block is too large", 0;
    Writer w = {sdat, b->code_base, size, b->fit};
    fit_counting_text(&w, b->count);
    if (b->new_name) {
        fit_new_box(&w, b->new_name, 0);
        fit_new_box(&w, b->new_score, 1);
    }
    return w.size;
}
