#include "ultrawide_script.h"

#include <string.h>

#include "aln_ultrawide.h"

#define BYTECODE_MAGIC 0x214e0403u
#define CODE_BASE_WORD 5
#define CODE_SIZE_WORD 6
#define NAME_COUNT_WORD 7
#define NAME_TABLE_WORD 8
#define OP_STRING 0x08
#define OP_PUSH_INT 0x06
#define WINDOW_MAX 96
#define OP_PUSH_FLOAT 0x05
#define COVER_LEFT_OLD 0xfeu
#define COVER_RIGHT_OLD 0x02u

static const UltrawideScriptBuild kBuilds[] = {
    {"CUSA00062-1.00", 0xf0602u, 0x72a324u, 155, 1908, 5329,
     {{0xf6740u, 4, "176f14db089b000807051f150117e60ae31f0b0111684d32"},
      {0x2b43beu, 16, "00380005087307131f3d0019e60ae31f089b000807051f150117e60ae31f0b0111684d32"},
      {0x550fd1u, 16, "ec46cfef087307131f3d0019e60ae31f089b000807051f150117e60ae31f0b0111684d32"},
      {0x551522u, 0, "089b000807051f150108b2361fee0017e60ae31f"},
      {0x20d4b5u, 3, "082415089b00080705130891080b0114ec46cfef050a"},
      {0x6dc43cu, 2, "0005089b00080705130891080b0114ec46cfef050ad70f410b011421c2e5950d040b0414b476e472082c0e0b04148b637d220d010d020d031fa50019212ce5af010d011e0004080100"}},
     {{0x160ddau, "77170ee4a77706fe06fe0566660e411f5000060206021fba00060006000600059a99593f1f28001f1d01380001"},
      {0x254da2u, "444d2500000a06fe06fe050ad763bf1f5000060206021fba001f5a0006031f38000b0225251f0e0017034febf7"},
      {0x255bc0u, "0017a03528be06fe06fe050ad763bf1f5000060206021fba000600060006000d061f0e000d020d030d010d020d"},
      {0x256947u, "0017034febf706fe06fe050ad763bf1f5000060206021fba0006000600060006010d010d072a1f0e000d020d03"},
      {0x25a049u, "1da02500000606fe06fe050ad763bf1f5000060206021fba001f5a0006061f38000b01290b022e1c86a0250000"},
      {0x25d62fu, "be17a03528be06fe06fe050ad763bf1f5000060206021fba0006000600060006011f28001f1d0138000417b864"},
      {0x25efb4u, "be17a03528be06fe06fe050ad763bf1f5000060206021fba0006000600060006001f28001f1d0117b8640f4f11"},
      {0x25eff0u, "f717034febf706fe06fe050ad763bf1f5000060206021fba0006000600060006011f28001f1d010826081fee00"},
      {0x25f252u, "ddf12500000606fe06fe050ad763bf1f5000060206021fba00060417c7081b5d0601220b000b022f1cbdf22500"},
      {0x25f771u, "f7250038000406fe06fe050ad763bf1f5000060206021fba001f5a0016547d63681ceef725000001060400071f"}}},
    {"CUSA00062-1.06", 0xf87c7u, 0x5ae0c6u, 158, 1964, 5484,
     {{0x1121cau, 4, "176f14db089e000864051f190117e60ae31f0b0111684d32"},
      {0x2c902cu, 16, "0038000508ab07131f3d0019e60ae31f089e000864051f190117e60ae31f0b0111684d32"},
      {0x3b9889u, 16, "ec46cfef08ab07131f3d0019e60ae31f089e000864051f190117e60ae31f0b0111684d32"},
      {0x3b9c32u, 0, "089e000864051f1901180e727c1d08c30d2c1c9d"},
      {0x208a35u, 3, "08c215089e000864051308eb080b0114ec46cfef0514"},
      {0x559fbdu, 2, "0005089e000864051308eb080b0114ec46cfef0514ae0f410b011421c2e5950d040b0414b476e472083f0d0b04148b637d220d010d020d031fa50019212ce5af010d011e0004080100"}},
     {{0x19e40du, "77170ee4a77706fe06fe0566660e411f5000060206021fbb00060006000600059a99593f1f28001f2201380001"},
      {0x25658au, "2c652500000a06fe06fe050ad763bf1f5000060206021fbb001f5a0006031f38000b0225251f0e0017034febf7"},
      {0x257512u, "0017a03528be06fe06fe050ad763bf1f5000060206021fbb000600060006000d061f0e000d020d030d010d020d"},
      {0x2587a9u, "0017034febf706fe06fe050ad763bf1f5000060206021fbb0006000600060006010d010d072a1f0e000d020d03"},
      {0x25c3eeu, "c2c32500000606fe06fe050ad763bf1f5000060206021fbb001f5a0006061f38000b01290b022e1c2bc4250000"},
      {0x264668u, "be17a03528be06fe06fe050ad763bf1f5000060206021fbb0006000600060006011f28001f220138000417b864"},
      {0x266599u, "be17a03528be06fe06fe050ad763bf1f5000060206021fbb0006000600060006001f28001f220117b8640f4f11"},
      {0x2665d5u, "f717034febf706fe06fe050ad763bf1f5000060206021fbb0006000600060006011f28001f2201086b081ff200"},
      {0x26683eu, "c9672600000606fe06fe050ad763bf1f5000060206021fbb00060417c7081b5d0601220b000b022f1ca9682600"},
      {0x266dacu, "6d260038000406fe06fe050ad763bf1f5000060206021fbb001f5a0016547d63681c296e26000001060400071f"}}},
    {"CUSA04430-1.00", 0xf1b48u, 0x73d7b3u, 157, 1921, 5388,
     {{0xfd2e8u, 4, "176f14db089d000806051f170117e60ae31f0b0111684d32"},
      {0x2bdfa9u, 16, "00380005088007131f3d0019e60ae31f089d000806051f170117e60ae31f0b0111684d32"},
      {0x55e3e0u, 16, "ec46cfef088007131f3d0019e60ae31f089d000806051f170117e60ae31f0b0111684d32"},
      {0x55e782u, 0, "089d000806051f1701180e727c1d08550d2c1ced"},
      {0x213b42u, 3, "085e15089d000806051308a7080b0114ec46cfef050a"},
      {0x6ee82fu, 2, "0005089d000806051308a7080b0114ec46cfef050ad70f410b011421c2e5950d040b0414b476e472084b0e0b04148b637d220d010d020d031fa50019212ce5af010d011e0004080100"}},
     {{0x16b0e5u, "77170ee4a77706fe06fe0566660e411f5000060206021fbb00060006000600059a99593f1f28001f1f01380001"},
      {0x25c2d7u, "79c22500000a06fe06fe050ad763bf1f5000060206021fbb001f5a0006031f38000b0225251f0e0017034febf7"},
      {0x25d0fcu, "0017a03528be06fe06fe050ad763bf1f5000060206021fbb000600060006000d061f0e000d020d030d010d020d"},
      {0x25dec6u, "0017034febf706fe06fe050ad763bf1f5000060206021fbb0006000600060006010d010d072a1f0e000d020d03"},
      {0x261614u, "e8152600000606fe06fe050ad763bf1f5000060206021fbb001f5a0006061f38000b01290b022e1c5116260000"},
      {0x264c03u, "be17a03528be06fe06fe050ad763bf1f5000060206021fbb0006000600060006011f28001f1f0138000417b864"},
      {0x26662eu, "be17a03528be06fe06fe050ad763bf1f5000060206021fbb0006000600060006001f28001f1f0117b8640f4f11"},
      {0x26666au, "f717034febf706fe06fe050ad763bf1f5000060206021fbb0006000600060006011f28001f1f010833081ff000"},
      {0x2668adu, "38682600000606fe06fe050ad763bf1f5000060206021fbb00060417c7081b5d0601220b000b022f1c18692600"},
      {0x266e04u, "6e260038000406fe06fe050ad763bf1f5000060206021fbb001f5a0016547d63681c816e26000001060400071f"}}},
};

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

static int constant_is(const uint8_t *bytecode, size_t size, uint16_t index, const char *text) {
    const uint32_t count = read_u32(bytecode + NAME_COUNT_WORD * 4), table = read_u32(bytecode + NAME_TABLE_WORD * 4);
    if (index >= count || (uint64_t)table + 8u * index + 8u > size) return 0;
    const uint32_t at = read_u32(bytecode + table + 8u * index + 4u);
    const size_t length = strlen(text);
    return at < size && size - at > length && !memcmp(bytecode + at, text, length + 1);
}

const UltrawideScriptBuild *ultrawide_script_build(const char *build) {
    for (size_t i = 0; build && i < sizeof(kBuilds) / sizeof(*kBuilds); ++i)
        if (!strcmp(build, kBuilds[i].build)) return &kBuilds[i];
    return NULL;
}

int ultrawide_script_patch(uint8_t *bytecode, size_t size, const char *build, const char **why) {
    const UltrawideScriptBuild *b = ultrawide_script_build(build);
    if (!b) return *why = "not a supported build", 0;
    if (size < (NAME_TABLE_WORD + 1) * 4 || read_u32(bytecode) != BYTECODE_MAGIC ||
        read_u32(bytecode + CODE_BASE_WORD * 4) != b->code_base || read_u32(bytecode + CODE_SIZE_WORD * 4) != b->code_size ||
        (uint64_t)b->code_base + b->code_size > size)
        return *why = "not the build's bytecode", 0;
    if (!constant_is(bytecode, size, b->menu_main, "Menu_Main") || !constant_is(bytecode, size, b->menu_title, "Menu_Title") ||
        !constant_is(bytecode, size, b->country_ranking, "Menu_Country_Ranking"))
        return *why = "the page names differ", 0;
    uint8_t *code = bytecode + b->code_base;
    for (size_t i = 0; i < ULTRAWIDE_PAGE_SITES; ++i) {
        const UltrawideVideoSite *site = &b->sites[i];
        uint8_t window[WINDOW_MAX];
        const size_t length = unhex(site->window, window, sizeof(window));
        const uint8_t push[3] = {OP_STRING, (uint8_t)b->menu_main, (uint8_t)(b->menu_main >> 8)};
        if (!length || site->before + 3u > length || site->offset < site->before ||
            (uint64_t)site->offset - site->before + length > b->code_size ||
            memcmp(window + site->before, push, sizeof(push)) ||
            memcmp(code + site->offset - site->before, window, length) ||
            occurrences(code, b->code_size, window, length) != 1)
            return *why = "a video placement differs", 0;
    }
    for (size_t i = 0; i < ULTRAWIDE_COVER_SITES; ++i) {
        const UltrawideCoverSite *cover = &b->covers[i];
        uint8_t window[WINDOW_MAX];
        const size_t length = unhex(cover->window, window, sizeof(window));
        if (length <= ULTRAWIDE_COVER_RIGHT || window[ULTRAWIDE_COVER_LEFT - 1] != OP_PUSH_INT ||
            window[ULTRAWIDE_COVER_LEFT] != COVER_LEFT_OLD || window[ULTRAWIDE_COVER_LEFT + 1] != OP_PUSH_INT ||
            window[ULTRAWIDE_COVER_LEFT + 2] != COVER_LEFT_OLD || window[ULTRAWIDE_COVER_LEFT + 3] != OP_PUSH_FLOAT ||
            window[ULTRAWIDE_COVER_RIGHT - 1] != OP_PUSH_INT || window[ULTRAWIDE_COVER_RIGHT] != COVER_RIGHT_OLD ||
            window[ULTRAWIDE_COVER_RIGHT + 1] != OP_PUSH_INT || window[ULTRAWIDE_COVER_RIGHT + 2] != COVER_RIGHT_OLD ||
            (uint64_t)cover->offset + length > b->code_size || memcmp(code + cover->offset, window, length) ||
            occurrences(code, b->code_size, window, length) != 1)
            return *why = "a pause cover differs", 0;
    }
    for (size_t i = 0; i < ULTRAWIDE_COVER_SITES; ++i) {
        uint8_t *at = code + b->covers[i].offset;
        at[ULTRAWIDE_COVER_LEFT] = (uint8_t)-ALN_ULTRAWIDE_COVER_HALF_WIDTH;
        at[ULTRAWIDE_COVER_RIGHT] = (uint8_t)ALN_ULTRAWIDE_COVER_HALF_WIDTH;
    }
    for (size_t i = 0; i < ULTRAWIDE_PAGE_SITES; ++i) {
        const uint16_t page = i < ULTRAWIDE_VIDEO_SITES ? b->menu_title : b->country_ranking;
        uint8_t *operand = code + b->sites[i].offset + 1;
        operand[0] = (uint8_t)page;
        operand[1] = (uint8_t)(page >> 8);
    }
    return 1;
}
