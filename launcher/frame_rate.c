#include "aln_frame_rate.h"

#include <stdio.h>
#include <string.h>

static const float kOriginalFps = 29.97f;
static const float kEnhancedFps = 59.94f;

const char aln_engine_set_fps_shape[] =
    "488b472848b900000000000000fe48ba0000000000000006488b004821c14839d1741548ba000000000000000a4839d1751d"
    "c5f96ec0eb04c5fa2ac0488d05????????488b38488b07488b4018ffe0";

const char aln_startup_set_fps_shape[] = "488d05????????c5fa1005????????488b38488b07ff5018";

int aln_parse_gameplay_frame_rate(const char *value) {
    return value && !strcmp(value, "60") ? ALN_GAMEPLAY_FPS_ENHANCED : ALN_GAMEPLAY_FPS_ORIGINAL;
}

float aln_engine_fps(int gameplay_fps) {
    return gameplay_fps == ALN_GAMEPLAY_FPS_ENHANCED ? kEnhancedFps : kOriginalFps;
}

static int hex_value(char c) {
    return c <= '9' ? c - '0' : c - 'a' + 10;
}

static int matches_shape(const unsigned char *image, uint64_t image_size, uint32_t offset, const char *shape) {
    const size_t shape_bytes = strlen(shape) / 2;
    int same = (uint64_t)offset + shape_bytes <= image_size;
    for (size_t i = 0; same && i < shape_bytes; ++i) {
        const char *pair = shape + 2 * i;
        same = pair[0] == '?' || image[offset + i] == (unsigned char)(hex_value(pair[0]) << 4 | hex_value(pair[1]));
    }
    return same;
}

static int32_t read_i32(const unsigned char *at) {
    int32_t value;
    memcpy(&value, at, sizeof(value));
    return value;
}

static int unexpected(uint32_t offset, char *error, size_t error_size) {
    snprintf(error, error_size, "frame rate patch: unexpected instruction at image offset 0x%x", (unsigned)offset);
    return 0;
}

static int binding_is_original(const unsigned char *image, uint64_t image_size, const AlnFrameRatePatch *patch,
                               char *error, size_t error_size) {
    if (!matches_shape(image, image_size, patch->offset, aln_engine_set_fps_shape) ||
        memcmp(image + patch->offset, patch->original, sizeof(patch->original)))
        return unexpected(patch->offset, error, error_size);
    return 1;
}

static uint64_t rip_target(uint32_t next, const unsigned char *disp) {
    return (uint64_t)((int64_t)next + read_i32(disp));
}

static uint64_t binding_engine(const unsigned char *image, const AlnFrameRatePatch *patch) {
    const uint32_t lea = patch->offset + ALN_SET_FPS_TAIL;
    return rip_target(lea + 7, image + lea + 3);
}

/* The startup call must load 59.94 into the same engine the binding sets, or the rewrite would change another object. */
static int startup_is_original(const unsigned char *image, uint64_t image_size, const AlnFrameRatePatch *patch,
                               char *error, size_t error_size) {
    const uint32_t at = patch->startup;
    if (!matches_shape(image, image_size, at, aln_startup_set_fps_shape) ||
        rip_target(at + 7, image + at + 3) != binding_engine(image, patch))
        return unexpected(at, error, error_size);
    const uint64_t constant = rip_target(at + 15, image + at + 11);
    float fps;
    if (constant + sizeof(fps) > image_size) return unexpected(at, error, error_size);
    memcpy(&fps, image + constant, sizeof(fps));
    if (fps != kEnhancedFps) return unexpected(at, error, error_size);
    return 1;
}

int aln_apply_frame_rate(unsigned char *image, uint64_t image_size, const AlnFrameRatePatch *patch, char *error,
                         size_t error_size) {
    if (!binding_is_original(image, image_size, patch, error, error_size)) return 0;
    memcpy(image + patch->offset, patch->replacement, sizeof(patch->replacement));
    return 1;
}

static void write_original_fps(unsigned char *at) {
    uint32_t bits;
    memcpy(&bits, &kOriginalFps, sizeof(bits));
    at[0] = 0xb8;
    memcpy(at + 1, &bits, sizeof(bits));
    memcpy(at + 5, "\xc5\xf9\x6e\xc0", 4);
}

/* mov eax, bits(29.97f); vmovd xmm0, eax; jmp to the SetFps tail call. The scripts only ask 29.97 or 59.94. */
static void write_original_entry(unsigned char *entry) {
    write_original_fps(entry);
    entry[9] = 0xeb;
    entry[10] = (unsigned char)(ALN_SET_FPS_TAIL - ALN_SET_FPS_ORIGINAL_BYTES);
}

/* mov eax, bits(29.97f); vmovd xmm0, eax; mov rdi, [engine]; mov rax, [rdi]; call [rax + 0x18]; nop. rax and rdi end
 * as the original sequence leaves them. */
static void write_original_startup(unsigned char *image, uint32_t at, uint64_t engine) {
    unsigned char *code = image + at;
    write_original_fps(code);
    const int32_t disp = (int32_t)((int64_t)engine - (int64_t)(at + 16));
    memcpy(code + 9, "\x48\x8b\x3d", 3);
    memcpy(code + 12, &disp, sizeof(disp));
    memcpy(code + 16, "\x48\x8b\x07\xff\x50\x18\x66\x90", 8);
}

int aln_apply_gameplay_frame_rate(unsigned char *image, uint64_t image_size, const AlnFrameRatePatch *patch,
                                  int gameplay_fps, char *error, size_t error_size) {
    if (gameplay_fps == ALN_GAMEPLAY_FPS_ENHANCED) return aln_apply_frame_rate(image, image_size, patch, error, error_size);
    if (!binding_is_original(image, image_size, patch, error, error_size) ||
        !startup_is_original(image, image_size, patch, error, error_size))
        return 0;
    write_original_startup(image, patch->startup, binding_engine(image, patch));
    write_original_entry(image + patch->offset);
    return 1;
}
