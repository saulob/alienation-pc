#include "room_leave_script.h"

#include <string.h>

enum {
    OP_RESERVE = 0x00, OP_STRING = 0x08, OP_PUSH_RETURN = 0x09, OP_PICK = 0x0b, OP_SWAP = 0x0d, OP_POP = 0x0f,
    OP_SET_FIELD = 0x14, OP_VAR_TEST = 0x16, OP_VAR = 0x17, OP_VAR_OR_NIL = 0x18, OP_SET_VAR = 0x19, OP_JUMP = 0x1b,
    OP_JUMP_IF_FALSE = 0x1d, OP_NATIVE = 0x1f, OP_RETURN = 0x1e, OP_NIL = 0x01, OP_FALSE = 0x03, OP_NEW_TABLE = 0x13, OP_SELF = 0x42
};

#define BYTECODE_MAGIC 0x214e0403u
#define IMPORT_TABLE 0x0cu
#define CODE_WORD 0x14u
#define CODE_SIZE_WORD 0x18u
#define STRING_TABLE 0x20u
#define VAR_MEMBER_INFO 0x8ed2f21au
#define VAR_HOST 0x111036b9u
#define FIELD_FROM 0xba6db29cu
#define FIELD_TO 0xb9174930u
#define FIELD_ID 0xecad18b7u
#define VAR_ONLINE 0xbfded186u
#define VAR_NETWORK_ERROR 0x2ba57b54u
#define VAR_GLOBAL_MISSION_IDS 0x0555bd16u
#define RESET_WINDOW 0x80u
#define WILD 0x100u
#define EXTRA 64

static uint32_t read_u32(const uint8_t *at) {
    return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

static uint16_t read_u16(const uint8_t *at) {
    return (uint16_t)(at[0] | at[1] << 8);
}

static const char *string_at(const uint8_t *sdat, size_t size, uint32_t index) {
    const uint32_t table = read_u32(sdat + STRING_TABLE) + 4u, count = read_u32(sdat + STRING_TABLE + 4);
    if (index >= count || (uint64_t)table + (uint64_t)count * 8u > size) return NULL;
    const uint32_t at = read_u32(sdat + table + index * 8u);
    if (at >= size || !memchr(sdat + at, 0, size - at)) return NULL;
    return (const char *)sdat + at;
}

static int string_index(const uint8_t *sdat, size_t size, const char *text, uint16_t *out) {
    const uint32_t count = read_u32(sdat + STRING_TABLE + 4);
    for (uint32_t i = 0; i < count && i <= 0xffffu; ++i) {
        const char *found = string_at(sdat, size, i);
        if (!found) return 0;
        if (!strcmp(found, text)) {
            *out = (uint16_t)i;
            return 1;
        }
    }
    return 0;
}

static int import_index(const uint8_t *sdat, size_t size, const char *name, uint16_t *out) {
    const uint32_t table = read_u32(sdat + IMPORT_TABLE), count = read_u32(sdat + IMPORT_TABLE + 4);
    if ((uint64_t)table + (uint64_t)count * 4u > size) return 0;
    for (uint32_t i = 0; i < count && i <= 0xffffu; ++i) {
        const char *found = string_at(sdat, size, read_u16(sdat + table + i * 4u));
        if (found && !strcmp(found, name)) {
            *out = (uint16_t)i;
            return 1;
        }
    }
    return 0;
}

typedef struct {
    uint16_t bytes[48];
    size_t count;
} Pattern;

static void add(Pattern *p, uint16_t value) {
    p->bytes[p->count++] = value;
}

static void add16(Pattern *p, uint8_t op, uint16_t value) {
    add(p, op);
    add(p, value & 0xff);
    add(p, value >> 8);
}

static void add32(Pattern *p, uint8_t op, uint32_t value) {
    add(p, op);
    for (int i = 0; i < 4; ++i) add(p, (value >> (8 * i)) & 0xff);
}

static void add_wild32(Pattern *p, uint8_t op) {
    add(p, op);
    for (int i = 0; i < 4; ++i) add(p, WILD);
}

static int matches(const uint8_t *at, const Pattern *p) {
    for (size_t i = 0; i < p->count; ++i)
        if (p->bytes[i] != WILD && at[i] != p->bytes[i]) return 0;
    return 1;
}

/* The only offset of the pattern in [from, to), or 0. */
static uint32_t unique(const uint8_t *sdat, uint32_t from, uint32_t to, const Pattern *p) {
    uint32_t found = 0;
    for (uint32_t at = from; at + p->count <= to; ++at) {
        if (!matches(sdat + at, p)) continue;
        if (found) return 0;
        found = at;
    }
    return found;
}

static uint32_t operand(const uint8_t *sdat, uint32_t at) {
    return read_u32(sdat + at + 1);
}

/* The send-message helper: copy(data), from = self, to, id, spawn('Msg', it), returns nil. */
static int is_send_helper(const uint8_t *sdat, uint32_t at, uint32_t end, uint16_t copy, uint16_t spawn, uint16_t msg) {
    Pattern p = {{0}, 0};
    add(&p, OP_RESERVE), add(&p, 2), add(&p, OP_SWAP), add(&p, 1), add16(&p, OP_NATIVE, copy), add(&p, OP_SELF);
    add(&p, OP_PICK), add(&p, 1), add32(&p, OP_SET_FIELD, FIELD_FROM), add(&p, OP_SWAP), add(&p, 3), add(&p, OP_PICK);
    add(&p, 3), add32(&p, OP_SET_FIELD, FIELD_TO), add(&p, OP_SWAP), add(&p, 1), add(&p, OP_PICK), add(&p, 2);
    add32(&p, OP_SET_FIELD, FIELD_ID), add16(&p, OP_STRING, msg), add(&p, OP_SWAP), add(&p, 1), add(&p, OP_SWAP);
    add(&p, 2), add16(&p, OP_NATIVE, spawn), add(&p, OP_NIL), add(&p, OP_SWAP), add(&p, 1), add(&p, OP_RETURN);
    return at + p.count <= end && matches(sdat + at, &p);
}

const char *room_leave_script_sites(const uint8_t *sdat, size_t size, RoomLeaveSites *out) {
    memset(out, 0, sizeof(*out));
    if (size < 0x40 || read_u32(sdat) != BYTECODE_MAGIC) return "not the game's bytecode";
    const uint32_t base = read_u32(sdat + CODE_WORD), length = read_u32(sdat + CODE_SIZE_WORD);
    if (base >= size || length > size - base) return "the code range is outside the block";
    const uint32_t end = base + length;
    uint16_t name, list_add, copy, spawn, msg;
    if (!string_index(sdat, size, "update_room_filters", &name) || !string_index(sdat, size, "Msg", &msg))
        return "the update_room_filters message name is missing";
    if (!import_index(sdat, size, "list_add", &list_add) || !import_index(sdat, size, "copy", &copy) ||
        !import_index(sdat, size, "spawn", &spawn))
        return "a native of the join path is missing";

    Pattern join = {{0}, 0};
    add32(&join, OP_VAR, VAR_MEMBER_INFO), add(&join, OP_PICK), add(&join, 1), add16(&join, OP_NATIVE, list_add);
    add(&join, OP_SELF), add16(&join, OP_STRING, name), add(&join, OP_NEW_TABLE), add_wild32(&join, OP_PUSH_RETURN);
    add_wild32(&join, OP_JUMP);
    const uint32_t join_at = unique(sdat, base, end, &join);
    if (!join_at) return "the join path's update_room_filters send is not unique";
    const uint32_t join_send = join_at + 10;
    const uint32_t helper = operand(sdat, join_send + 10);
    if (helper >= length || !is_send_helper(sdat, base + helper, end, copy, spawn, msg))
        return "the join path's message helper is not the send helper";

    Pattern leave = {{0}, 0};
    add(&leave, OP_RESERVE), add(&leave, 1), add(&leave, OP_PICK), add(&leave, 0), add32(&leave, OP_SET_VAR, VAR_MEMBER_INFO);
    add(&leave, OP_POP), add(&leave, 3), add_wild32(&leave, OP_JUMP);
    const uint32_t leave_at = unique(sdat, base, end, &leave);
    if (!leave_at) return "the Leave branch's member list store is not unique";
    const uint32_t leave_jump = leave_at + 11;
    const uint32_t loop = operand(sdat, leave_jump);
    static const uint8_t kLoopHead[] = {OP_RESERVE, 1, OP_PICK, 0, 0x35};
    if (loop >= length - sizeof(kLoopHead) || memcmp(sdat + base + loop, kLoopHead, sizeof(kLoopHead)))
        return "the Leave branch does not go back to the player-event loop";

    out->base = base;
    out->leave_jump = leave_jump - base;
    out->loop = loop;
    out->join_send = join_send - base;
    out->helper = helper;
    out->update_room_filters = name;
    return NULL;
}

size_t room_leave_script_extra(void) {
    return EXTRA;
}

static uint8_t *put8(uint8_t *at, uint8_t value) {
    *at = value;
    return at + 1;
}

static uint8_t *put16(uint8_t *at, uint8_t op, uint16_t value) {
    at[0] = op;
    at[1] = (uint8_t)value;
    at[2] = (uint8_t)(value >> 8);
    return at + 3;
}

static uint8_t *put32(uint8_t *at, uint8_t op, uint32_t value) {
    at[0] = op;
    for (int i = 0; i < 4; ++i) at[1 + i] = (uint8_t)(value >> (8 * i));
    return at + 5;
}

size_t room_leave_script_patch(uint8_t *sdat, size_t size, size_t capacity, const char **why) {
    RoomLeaveSites s;
    const char *problem = room_leave_script_sites(sdat, size, &s);
    if (!problem && (capacity < size || capacity - size < EXTRA)) problem = "no room for the patch";
    if (!problem && size - s.base > UINT32_MAX - EXTRA) problem = "the block is too large";
    if (problem) {
        *why = problem;
        return 0;
    }
    /* Host only: `if Host { send(self, "update_room_filters", {}) }`, then on to the loop as before. */
    const uint32_t start = (uint32_t)size - s.base;
    uint8_t *at = sdat + size;
    at = put8(put8(at, OP_RESERVE), 5);
    at = put32(at, OP_VAR_TEST, VAR_HOST);
    const uint32_t skip_at = (uint32_t)(at - sdat);
    at = put32(at, OP_JUMP_IF_FALSE, 0);
    at = put8(at, OP_SELF);
    at = put16(at, OP_STRING, s.update_room_filters);
    at = put8(at, OP_NEW_TABLE);
    const uint32_t back = start + (uint32_t)(at - (sdat + size)) + 10;
    at = put32(at, OP_PUSH_RETURN, back);
    at = put32(at, OP_JUMP, s.helper);
    at = put8(put8(at, OP_POP), 1);
    put32(sdat + skip_at, OP_JUMP_IF_FALSE, (uint32_t)(at - sdat) - s.base);
    at = put32(at, OP_JUMP, s.loop);
    put32(sdat + s.base + s.leave_jump, OP_JUMP, start);
    return size + (size_t)(at - (sdat + size));
}

const char *stale_missions_script_sites(const uint8_t *sdat, size_t size, StaleMissionsSites *out) {
    memset(out, 0, sizeof(*out));
    if (size < 0x40 || read_u32(sdat) != BYTECODE_MAGIC) return "not the game's bytecode";
    const uint32_t base = read_u32(sdat + CODE_WORD), length = read_u32(sdat + CODE_SIZE_WORD);
    if (base >= size || length > size - base) return "the code range is outside the block";
    const uint32_t end = base + length;
    uint16_t data, remove_all, print, accept_final;
    if (!string_index(sdat, size, "Data", &data) || !string_index(sdat, size, "remove_all_online_missions", &remove_all))
        return "the remove_all_online_missions message name is missing";
    if (!import_index(sdat, size, "print", &print) || !import_index(sdat, size, "accept_final", &accept_final))
        return "a native of the login path is missing";

    Pattern login = {{0}, 0};
    add16(&login, OP_NATIVE, print), add16(&login, OP_STRING, data), add16(&login, OP_STRING, remove_all);
    add(&login, OP_NEW_TABLE), add_wild32(&login, OP_PUSH_RETURN), add_wild32(&login, OP_JUMP), add(&login, OP_POP), add(&login, 1);
    add16(&login, OP_NATIVE, accept_final);
    const uint32_t login_at = unique(sdat, base, end, &login);
    if (!login_at) return "the login path's remove_all_online_missions send is not unique";
    const uint32_t login_send = login_at + 3;
    const uint32_t helper = operand(sdat, login_send + 12);
    if (helper >= length || sdat[base + helper] != OP_RESERVE) return "the login path's message helper is outside the code";

    Pattern reset = {{0}, 0};
    add(&reset, OP_NATIVE), add(&reset, WILD), add(&reset, WILD), add(&reset, OP_FALSE), add32(&reset, OP_SET_VAR, VAR_ONLINE);
    add(&reset, OP_FALSE), add32(&reset, OP_SET_VAR, VAR_NETWORK_ERROR);
    const uint32_t reset_at = unique(sdat, base, end, &reset);
    if (!reset_at) return "the connection reset's online store is not unique";
    Pattern ids = {{0}, 0};
    add32(&ids, OP_SET_VAR, VAR_GLOBAL_MISSION_IDS);
    if (reset_at - base < RESET_WINDOW || !unique(sdat, reset_at - RESET_WINDOW, reset_at, &ids))
        return "the online store is not in the connection reset";

    out->base = base;
    out->store = reset_at + 4 - base;
    out->login_send = login_send - base;
    out->helper = helper;
    out->data = data;
    out->remove_all = remove_all;
    return NULL;
}

size_t stale_missions_script_extra(void) {
    return EXTRA;
}

size_t stale_missions_script_patch(uint8_t *sdat, size_t size, size_t capacity, const char **why) {
    StaleMissionsSites s;
    const char *problem = stale_missions_script_sites(sdat, size, &s);
    if (!problem && (capacity < size || capacity - size < EXTRA)) problem = "no room for the patch";
    if (!problem && size - s.base > UINT32_MAX - EXTRA) problem = "the block is too large";
    if (problem) {
        *why = problem;
        return 0;
    }
    /* `if online { send("Data", "remove_all_online_missions", {}) }`, then the replaced `online = ...` store. The test
     * of `online` keeps the rooms listed by the fallback while a retry that never logged in resets again. */
    const uint32_t start = (uint32_t)size - s.base;
    uint8_t *at = sdat + size;
    at = put8(put8(at, OP_RESERVE), 5);
    at = put32(at, OP_VAR_OR_NIL, VAR_ONLINE);
    const uint32_t skip_at = (uint32_t)(at - sdat);
    at = put32(at, OP_JUMP_IF_FALSE, 0);
    at = put16(at, OP_STRING, s.data);
    at = put16(at, OP_STRING, s.remove_all);
    at = put8(at, OP_NEW_TABLE);
    const uint32_t back = start + (uint32_t)(at - (sdat + size)) + 10;
    at = put32(at, OP_PUSH_RETURN, back);
    at = put32(at, OP_JUMP, s.helper);
    at = put8(put8(at, OP_POP), 1);
    put32(sdat + skip_at, OP_JUMP_IF_FALSE, (uint32_t)(at - sdat) - s.base);
    at = put32(at, OP_SET_VAR, VAR_ONLINE);
    at = put32(at, OP_JUMP, s.store + 5);
    put32(sdat + s.base + s.store, OP_JUMP, start);
    return size + (size_t)(at - (sdat + size));
}
