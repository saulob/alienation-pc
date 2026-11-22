#include "store_shortcut_script.h"

#include <string.h>

#define BYTECODE_MAGIC 0x214e0403u
#define IMPORT_TABLE_WORD 3
#define IMPORT_COUNT_WORD 4
#define CODE_BASE_WORD 5
#define CODE_SIZE_WORD 6
#define NAME_COUNT_WORD 9
#define NAME_TABLE_WORD 8
#define OP_NIL 0x01
#define OP_STRING 0x08
#define OP_JUMP 0x1b
#define OP_JUMP_IF_TRUE 0x1c
#define OP_JUMP_IF_FALSE 0x1d
#define OP_NATIVE 0x1f
#define WINDOW_MAX 96
#define ACTION_JUMP_LEAD 10
#define NAME_GUIDE_STORE "GUIDE_STORE"
#define NAME_COMMERCE_CATEGORY "commerce_category"
#define NAME_PLAYER_STORE "menu__player__store"
#define NAME_DIALOG_NEW "system_dialog_new"

static const StoreShortcutBuild kBuilds[] = {
    {"CUSA00062-1.00", 0xf0602u, 0x72a324u, 0, 0, 0, {0, 0, NULL}, {0, 0, NULL}, {0, 0, NULL}},
    {"CUSA00062-1.06", 0xf87c7u, 0x5ae0c6u, 2416, 2305, 459,
     {0x98177u, ACTION_JUMP_LEAD, "17a84cc046119bcd89071c4783090000011677336011"},
     {0xa553au, 1, "01087009089600174c5b8a4d0a020957550a000d010d020d011b8d6009000e0109e65a0a001b6b8009000003"},
     {0x98347u, 0, "000408010913086f010b0114d3b266491fcb01193cfba54f38"}},
    {"CUSA04430-1.00", 0xf1b48u, 0x73d7b3u, 0, 0, 0, {0, 0, NULL}, {0, 0, NULL}, {0, 0, NULL}},
};

static uint32_t read_u32(const uint8_t *at) {
    return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

static void write_u32(uint8_t *at, uint32_t value) {
    for (int i = 0; i < 4; ++i) at[i] = (uint8_t)(value >> (8 * i));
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

static int has_name(const uint8_t *bytecode, size_t size, const char *text) {
    const uint32_t count = read_u32(bytecode + NAME_COUNT_WORD * 4);
    for (uint32_t i = 0; i < count && i < 0x10000u; ++i)
        if (name_at(bytecode, size, i, text)) return 1;
    return 0;
}

static int import_is(const uint8_t *bytecode, size_t size, uint32_t index, const char *name) {
    const uint32_t table = read_u32(bytecode + IMPORT_TABLE_WORD * 4), count = read_u32(bytecode + IMPORT_COUNT_WORD * 4);
    if (index >= count || (uint64_t)table + 4u * index + 4u > size) return 0;
    const uint8_t *entry = bytecode + table + 4u * index;
    return name_at(bytecode, size, (uint32_t)entry[0] | (uint32_t)entry[1] << 8, name);
}

static int site_matches(const uint8_t *code, uint32_t code_size, const StoreShortcutSite *site, uint8_t *window,
                        size_t *length) {
    *length = site->window ? unhex(site->window, window, WINDOW_MAX) : 0;
    return *length && site->lead < *length && site->offset >= site->lead &&
           (uint64_t)site->offset - site->lead + *length <= code_size &&
           !memcmp(code + site->offset - site->lead, window, *length) && occurrences(code, code_size, window, *length) == 1;
}

const StoreShortcutBuild *store_shortcut_script_build(const char *build) {
    for (size_t i = 0; build && i < sizeof(kBuilds) / sizeof(*kBuilds); ++i)
        if (!strcmp(build, kBuilds[i].build)) return &kBuilds[i];
    return NULL;
}

/* The sites' own bytes: the action's jump to the dialog, the hint's constants and call, the dialog's constants and native. */
static const char *verify_sites(const uint8_t *bytecode, const StoreShortcutBuild *b) {
    const uint8_t *code = bytecode + b->code_base;
    uint8_t action[WINDOW_MAX], hint[WINDOW_MAX], dialog[WINDOW_MAX];
    size_t action_length, hint_length, dialog_length;
    if (!site_matches(code, b->code_size, &b->action, action, &action_length)) return "the Triangle test differs";
    if (!site_matches(code, b->code_size, &b->hint, hint, &hint_length)) return "the hint lookup differs";
    if (!site_matches(code, b->code_size, &b->dialog, dialog, &dialog_length)) return "the store dialog differs";
    const uint8_t *jump = code + b->action.offset;
    if (jump[0] != OP_JUMP_IF_TRUE || read_u32(jump + 1) != b->dialog.offset) return "the Triangle test does not open the store dialog";
    const uint8_t string[3] = {OP_STRING, (uint8_t)b->guide_store, (uint8_t)(b->guide_store >> 8)};
    if (hint[b->hint.lead - 1u] != OP_NIL || memcmp(hint + b->hint.lead, string, sizeof(string)) ||
        hint_length < b->hint.lead + STORE_SHORTCUT_LOOKUP_LENGTH + 2u ||
        hint[b->hint.lead + STORE_SHORTCUT_LOOKUP_LENGTH] != 0x0e || hint[b->hint.lead + STORE_SHORTCUT_LOOKUP_LENGTH + 1u] != 1)
        return "the hint is not the store text";
    const uint8_t category[3] = {OP_STRING, (uint8_t)b->commerce_category, (uint8_t)(b->commerce_category >> 8)};
    const uint8_t native[3] = {OP_NATIVE, (uint8_t)b->system_dialog_new, (uint8_t)(b->system_dialog_new >> 8)};
    if (memcmp(dialog + 2, category, sizeof(category)) || memcmp(dialog + 16, native, sizeof(native)))
        return "the store dialog is not the commerce category";
    return NULL;
}

int store_shortcut_script_patch(uint8_t *bytecode, size_t size, const char *build, const char **why) {
    const StoreShortcutBuild *b = store_shortcut_script_build(build);
    if (!b) return *why = "not a supported build", STORE_SHORTCUT_FAILED;
    if (size < (NAME_COUNT_WORD + 1) * 4 || read_u32(bytecode) != BYTECODE_MAGIC ||
        read_u32(bytecode + CODE_BASE_WORD * 4) != b->code_base || read_u32(bytecode + CODE_SIZE_WORD * 4) != b->code_size ||
        (uint64_t)b->code_base + b->code_size > size)
        return *why = "not the build's bytecode", STORE_SHORTCUT_FAILED;
    const int named = has_name(bytecode, size, NAME_GUIDE_STORE) + has_name(bytecode, size, NAME_COMMERCE_CATEGORY) +
                      has_name(bytecode, size, NAME_PLAYER_STORE);
    if (!b->guide_store) {
        if (named) return *why = "a store shortcut exists in a build without one", STORE_SHORTCUT_FAILED;
        return STORE_SHORTCUT_ABSENT;
    }
    if (named != 3 || !name_at(bytecode, size, b->guide_store, NAME_GUIDE_STORE) ||
        !name_at(bytecode, size, b->commerce_category, NAME_COMMERCE_CATEGORY) ||
        !import_is(bytecode, size, b->system_dialog_new, NAME_DIALOG_NEW))
        return *why = "the store names differ", STORE_SHORTCUT_FAILED;
    const char *mismatch = verify_sites(bytecode, b);
    if (mismatch) return *why = mismatch, STORE_SHORTCUT_FAILED;
    uint8_t *code = bytecode + b->code_base;
    uint8_t *action = code + b->action.offset, *hint = code + b->hint.offset;
    action[0] = OP_JUMP_IF_FALSE;
    write_u32(action + 1, b->action.offset + 5u);
    hint[0] = OP_NIL;
    hint[1] = OP_JUMP;
    write_u32(hint + 2, b->hint.offset + STORE_SHORTCUT_LOOKUP_LENGTH);
    return STORE_SHORTCUT_REMOVED;
}
