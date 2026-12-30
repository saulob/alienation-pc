/* The Y PlayStation Store shortcut of UPGRADES / STATUS on each prepared build's real Stated bytecode
 * (game\prepared\<build>\stream.dat): the patch changes only the Triangle test and the hint's lookup, the Triangle path no
 * longer reaches the commerce dialog, the hint's text becomes nil, a changed byte refuses the patch, and the other patches
 * still verify on the result. A build that is not prepared is skipped. */
#include "store_shortcut_script.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "exit_game_script.h"
#include "online_status_script.h"
#include "ultrawide_script.h"

static int failures, checked;
static int checks;
#define CHECK(condition) do { ++checks; if (!(condition)) { printf("FAILED: %s (line %d)\n", #condition, __LINE__); ++failures; } } while (0)

enum { VAR_INPUT = 0x46c04ca8u, VAR_MACHINE_NAME = 0x4d8a5b4cu, FIELD_TRIANGLE = 0x0789cd9bu, MAX_DIFF = 64 };

typedef struct {
    uint8_t *data;
    size_t size;
    uint32_t base;
} Block;

static uint32_t get32(const uint8_t *at) {
    return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

static uint16_t get16(const uint8_t *at) {
    return (uint16_t)(at[0] | at[1] << 8);
}

static const char *string_of(const Block *b, uint32_t index) {
    const uint32_t table = get32(b->data + 0x20) + 4u, count = get32(b->data + 0x24);
    return index < count ? (const char *)b->data + get32(b->data + table + index * 8u) : "";
}

static int count_strings(const Block *b, const char *prefix) {
    int n = 0;
    for (uint32_t i = 0, count = get32(b->data + 0x24); i < count; ++i)
        n += !strncmp(string_of(b, i), prefix, strlen(prefix));
    return n;
}

static int load_block(const char *build, Block *b) {
    const ExitGameScriptSite *site = exit_game_script_site(build);
    char path[1024];
    snprintf(path, sizeof(path), "%s/game/prepared/%s/stream.dat", ALN_SOURCE_DIR, build);
    FILE *f = site ? fopen(path, "rb") : NULL;
    if (!f) return 0;
    uint8_t header[0x28];
    uint8_t *z = malloc(site->zsize);
    int ok = !fseek(f, (long)site->block, SEEK_SET) && fread(header, 1, sizeof(header), f) == sizeof(header) &&
             get32(header + 4) == site->zsize && fread(z, 1, site->zsize, f) == site->zsize;
    fclose(f);
    b->size = site->dsize;
    b->data = calloc(1, b->size);
    uLongf out = site->dsize;
    ok = ok && uncompress(b->data, &out, z, site->zsize) == Z_OK && out == site->dsize;
    free(z);
    b->base = get32(b->data + 0x14);
    return ok;
}

/* ---- the instructions these two paths use ---- */
enum { V_NIL, V_INT, V_STR, V_TABLE, V_RET };
typedef struct { int kind; uint32_t v; } Val;
typedef struct {
    const Block *b;
    Val stack[32];
    int depth;
    int triangle;
    Val machine_name;
    const char *error;
} Vm;

static void push(Vm *m, Val v) {
    if (m->depth < 32) m->stack[m->depth++] = v;
    else m->error = "stack overflow";
}

static Val pop(Vm *m) {
    if (m->depth > 0) return m->stack[--m->depth];
    m->error = "stack underflow";
    return (Val){V_NIL, 0};
}

static int truthy(Val v) {
    return v.kind != V_NIL && !(v.kind == V_INT && v.v == 0);
}

/* Runs from `pc` until a stop is reached; ~0u on an error or an instruction outside the model. */
static uint32_t run(Vm *m, uint32_t pc, const uint32_t *stops, size_t stop_count) {
    const uint8_t *d = m->b->data;
    for (int steps = 0; steps < 400 && !m->error; ++steps) {
        for (size_t i = 0; i < stop_count; ++i)
            if (pc == stops[i]) return pc;
        const uint8_t *op = d + pc;
        const uint32_t target = m->b->base + get32(op + 1);
        switch (*op) {
        case 0x00: pc += 2; break;
        case 0x01: push(m, (Val){V_NIL, 0}); pc += 1; break;
        case 0x08: push(m, (Val){V_STR, get16(op + 1)}); pc += 3; break;
        case 0x09: push(m, (Val){V_RET, target}); pc += 5; break;
        case 0x0a: for (int i = 0; i < op[1]; ++i) pop(m); push(m, (Val){V_STR, 0xffffu}); pc += 2; break;
        case 0x0b:
            if (op[1] >= m->depth) return m->error = "pick below the stack", ~0u;
            push(m, m->stack[m->depth - 1 - op[1]]);
            pc += 2;
            break;
        case 0x0d: {
            if (op[1] >= m->depth) return m->error = "swap below the stack", ~0u;
            const Val t = m->stack[m->depth - 1];
            m->stack[m->depth - 1] = m->stack[m->depth - 1 - op[1]];
            m->stack[m->depth - 1 - op[1]] = t;
            pc += 2;
            break;
        }
        case 0x0e: {
            if (op[1] >= m->depth) return m->error = "store below the stack", ~0u;
            const Val top = pop(m);
            m->stack[m->depth - op[1]] = top;
            pc += 2;
            break;
        }
        case 0x11:
            pop(m);
            push(m, (Val){V_INT, (uint32_t)m->triangle});
            pc += 5;
            break;
        case 0x16: push(m, (Val){V_INT, 0}); pc += 5; break;
        case 0x17: push(m, get32(op + 1) == VAR_INPUT ? (Val){V_TABLE, 0} : m->machine_name); pc += 5; break;
        case 0x1b: pc = target; break;
        case 0x1c: pc = truthy(pop(m)) ? target : pc + 5; break;
        case 0x1d: pc = truthy(pop(m)) ? pc + 5 : target; break;
        default: return m->error = "instruction outside the model", ~0u;
        }
    }
    return m->error = "no stop reached", ~0u;
}

static uint32_t run_triangle(const Block *b, const StoreShortcutBuild *s, int triangle, int *depth) {
    Vm m = {.b = b, .triangle = triangle};
    const uint32_t action = b->base + s->action.offset;
    const uint32_t stops[] = {b->base + s->dialog.offset, action + 5};
    const uint32_t reached = run(&m, action - 24, stops, 2);
    if (depth) *depth = m.depth;
    return m.error ? ~0u : reached;
}

static void test_triangle(const Block *original, const Block *patched, const StoreShortcutBuild *s) {
    const uint32_t dialog = original->base + s->dialog.offset, after = original->base + s->action.offset + 5;
    CHECK(original->data[after - 29] == 0x00 && original->data[after - 28] == 0x01);
    CHECK(run_triangle(original, s, 1, NULL) == dialog);
    CHECK(run_triangle(original, s, 0, NULL) == after);
    int depth = -1;
    CHECK(run_triangle(patched, s, 1, &depth) == after && depth == 0);
    CHECK(run_triangle(patched, s, 0, &depth) == after && depth == 0);
}

static void test_hint(const Block *original, const Block *patched, const StoreShortcutBuild *s) {
    const uint32_t start = original->base + s->hint.offset - 1, localize = original->base + get32(original->data + start + 26),
                   result = original->base + s->hint.offset + STORE_SHORTCUT_LOOKUP_LENGTH + 2;
    const uint32_t stops[] = {localize, result};
    Vm before = {.b = original, .machine_name = {V_STR, 7}};
    CHECK(run(&before, start, stops, 2) == localize && before.depth == 4 && before.stack[2].v == s->guide_store);
    Vm after = {.b = patched, .machine_name = {V_STR, 7}};
    CHECK(run(&after, start, stops, 2) == result && after.depth == 1 && after.stack[0].kind == V_NIL);
}

static size_t diff_positions(const uint8_t *a, const uint8_t *b, size_t size, size_t *at, size_t max) {
    size_t n = 0;
    for (size_t i = 0; i < size; ++i)
        if (a[i] != b[i]) {
            if (n < max) at[n] = i;
            ++n;
        }
    return n;
}

static int within(size_t at, uint32_t base, uint32_t offset, size_t length) {
    return at >= (size_t)base + offset && at < (size_t)base + offset + length;
}

static void test_removed(const Block *original, const StoreShortcutBuild *s) {
    Block patched = *original;
    patched.data = malloc(original->size);
    memcpy(patched.data, original->data, original->size);
    const char *why = "";
    CHECK(store_shortcut_script_patch(patched.data, patched.size, s->build, &why) == STORE_SHORTCUT_REMOVED);

    size_t at[MAX_DIFF], changed = diff_positions(original->data, patched.data, original->size, at, MAX_DIFF);
    CHECK(changed > 0 && changed <= 11);
    for (size_t i = 0; i < changed && i < MAX_DIFF; ++i)
        CHECK(within(at[i], original->base, s->action.offset, 5) ||
              within(at[i], original->base, s->hint.offset, 6));
    CHECK(patched.data[original->base + s->action.offset] == 0x1d && patched.data[original->base + s->hint.offset] == 0x01 &&
          patched.data[original->base + s->hint.offset + 1] == 0x1b);

    test_triangle(original, &patched, s);
    test_hint(original, &patched, s);

    /* Purchased Content: its text, the 15 icons and the code that builds the icon list are untouched. */
    CHECK(count_strings(&patched, "DLC_ICON") == 15 && count_strings(&patched, "menu__player__dlc_items") == 1);
    CHECK(count_strings(&patched, "<<CTRL_TRIANGLE>> Upgrade") == 1 && count_strings(&patched, "CTRL_CIRCLE") == 1);
    const uint32_t icons_begin = original->base + s->action.offset + 5, icons_end = original->base + s->dialog.offset;
    CHECK(!memcmp(original->data + icons_begin, patched.data + icons_begin, icons_end - icons_begin));

    /* The other patches still verify on the result, and none of them writes where this one does. */
    const ExitGameScriptSite *site = exit_game_script_site(s->build);
    const size_t capacity = original->size + exit_game_script_extra(site) + online_status_script_extra();
    Block chain = {calloc(1, capacity), original->size, original->base};
    memcpy(chain.data, patched.data, original->size);
    CHECK(ultrawide_script_patch(chain.data, original->size, s->build, &why) == 1);
    const size_t with_exit = exit_game_script_patch(chain.data, capacity, site, &why);
    CHECK(with_exit != 0);
    CHECK(online_status_script_patch(chain.data, with_exit, capacity, &why) != 0);
    Block lone = {malloc(original->size), original->size, original->base};
    memcpy(lone.data, original->data, original->size);
    CHECK(ultrawide_script_patch(lone.data, original->size, s->build, &why) == 1);
    size_t wide[MAX_DIFF], wide_changed = diff_positions(original->data, lone.data, original->size, wide, MAX_DIFF);
    for (size_t i = 0; i < wide_changed && i < MAX_DIFF; ++i)
        CHECK(!within(wide[i], original->base, s->action.offset, 5) && !within(wide[i], original->base, s->hint.offset, 6));
    free(chain.data);
    free(lone.data);

    /* Fail closed: one changed byte of any site, name or header word refuses the patch and writes nothing. */
    const StoreShortcutSite *sites[] = {&s->action, &s->hint, &s->dialog};
    for (size_t k = 0; k < 3; ++k) {
        const uint32_t first = original->base + sites[k]->offset - sites[k]->lead;
        const size_t length = strlen(sites[k]->window) / 2;
        for (size_t i = 0; i < length; ++i) {
            uint8_t *copy = malloc(original->size);
            memcpy(copy, original->data, original->size);
            copy[first + i] ^= 0x01;
            uint8_t *whole = malloc(original->size);
            memcpy(whole, copy, original->size);
            CHECK(store_shortcut_script_patch(copy, original->size, s->build, &why) == STORE_SHORTCUT_FAILED);
            CHECK(!memcmp(copy, whole, original->size));
            free(copy);
            free(whole);
        }
    }
    const uint32_t names[] = {get32(original->data + 0x20) + 4u + 8u * s->guide_store,
                              get32(original->data + 0x20) + 4u + 8u * s->commerce_category};
    for (size_t k = 0; k < 2; ++k) {
        uint8_t *copy = malloc(original->size);
        memcpy(copy, original->data, original->size);
        copy[get32(copy + names[k])] ^= 0x01;
        CHECK(store_shortcut_script_patch(copy, original->size, s->build, &why) == STORE_SHORTCUT_FAILED);
        free(copy);
    }
    for (int word = 0; word < 7; ++word) {
        if (word == 1 || word == 2 || word == 3 || word == 4) continue;
        uint8_t *copy = malloc(original->size);
        memcpy(copy, original->data, original->size);
        copy[word * 4] ^= 0x01;
        CHECK(store_shortcut_script_patch(copy, original->size, s->build, &why) == STORE_SHORTCUT_FAILED);
        free(copy);
    }
    CHECK(store_shortcut_script_patch(patched.data, patched.size, s->build, &why) == STORE_SHORTCUT_FAILED);
    free(patched.data);
}

static void test_absent(const Block *original, const StoreShortcutBuild *s) {
    const char *why = "";
    Block copy = *original;
    copy.data = malloc(original->size);
    memcpy(copy.data, original->data, original->size);
    CHECK(store_shortcut_script_patch(copy.data, copy.size, s->build, &why) == STORE_SHORTCUT_ABSENT);
    CHECK(!memcmp(copy.data, original->data, original->size));
    CHECK(count_strings(original, "GUIDE_STORE") == 0 && count_strings(original, "commerce_category") == 0 &&
          count_strings(original, "menu__player__store") == 0 && count_strings(original, "DLC_ICON") == 0);
    /* A build that is not meant to have the shortcut refuses when its strings say otherwise. */
    for (uint32_t i = 0, n = get32(copy.data + 0x24); i < n; ++i) {
        char *text = (char *)copy.data + get32(copy.data + get32(copy.data + 0x20) + 4u + i * 8u);
        if (strcmp(text, "menu__player__title")) continue;
        memcpy(text + 14, "store", 5);
        CHECK(store_shortcut_script_patch(copy.data, copy.size, s->build, &why) == STORE_SHORTCUT_FAILED);
        break;
    }
    free(copy.data);
}

static void test_build(const char *build) {
    const StoreShortcutBuild *s = store_shortcut_script_build(build);
    CHECK(s != NULL);
    Block original = {0};
    if (!s || !load_block(build, &original)) {
        printf("skipped %s: its prepared stream.dat is missing or not the build's\n", build);
        free(original.data);
        return;
    }
    printf("GAME BUILD %s read\n", build);
    if (s->guide_store) test_removed(&original, s);
    else test_absent(&original, s);
    ++checked;
    free(original.data);
}

static void test_table(void) {
    const char *why = "";
    uint8_t scrap[64] = {0};
    CHECK(store_shortcut_script_build("CUSA00062-1.00") && !store_shortcut_script_build("CUSA00062-1.00")->guide_store);
    CHECK(store_shortcut_script_build("CUSA04430-1.00") && !store_shortcut_script_build("CUSA04430-1.00")->guide_store);
    CHECK(store_shortcut_script_build("CUSA00062-1.06") && store_shortcut_script_build("CUSA00062-1.06")->guide_store);
    CHECK(!store_shortcut_script_build("CUSA00062-1.05") && !store_shortcut_script_build(NULL));
    CHECK(store_shortcut_script_patch(scrap, sizeof(scrap), "CUSA00062-1.05", &why) == STORE_SHORTCUT_FAILED);
    CHECK(store_shortcut_script_patch(scrap, sizeof(scrap), "CUSA00062-1.06", &why) == STORE_SHORTCUT_FAILED);
}

int main(void) {
    static const char *const builds[] = {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"};
    test_table();
    for (size_t i = 0; i < sizeof(builds) / sizeof(*builds); ++i) test_build(builds[i]);
    printf("store shortcut tests: %d builds run, %d checks, %d failures\n", checked, checks, failures);
    return failures ? 1 : 0;
}
