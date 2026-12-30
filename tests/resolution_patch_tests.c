#include "aln_frame_rate.h"
#include "aln_resolution.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { printf("FAILED: %s (line %d)\n", #condition, __LINE__); ++failures; } } while (0)

static const AlnResolutionSite sites[] = {
    {16, 3, {0xc7, 0x47, 0x34}, 1080, 1, 0},
    {32, 3, {0xc7, 0x47, 0x30}, 1920, 0, 0},
};

static const AlnResolutionSite heap_sites[] = {
    {0, 4, {0x48, 0xc7, 0x45, 0x88}, 0x40000000, 0, 1},
    {8, 4, {0x48, 0xc7, 0x45, 0x88}, 0x40000000, 0, 1},
};

static void build_image(unsigned char *image) {
    memset(image, 0x90, 64);
    memcpy(image + 16, "\xc7\x47\x34\x38\x04\x00\x00", 7);
    memcpy(image + 32, "\xc7\x47\x30\x80\x07\x00\x00", 7);
}

static uint32_t immediate(const unsigned char *image, uint32_t offset) {
    uint32_t value;
    memcpy(&value, image + offset + 3, 4);
    return value;
}

static void render_target(void) {
    const AlnAspectRatio *wide = &aln_aspect_ratios[aln_aspect_index("21:9")];
    AlnResolution native = aln_render_target(&aln_resolutions[0], &aln_aspect_ratios[0]);
    CHECK(native.width == 1920 && native.height == 1080 && !native.pro_memory);
    AlnResolution ultrawide = aln_render_target(&aln_resolutions[aln_resolution_index("1440p")], wide);
    CHECK(ultrawide.width == 3360 && ultrawide.height == 1440 && ultrawide.pro_memory);
    AlnResolution quad = aln_render_target(&aln_resolutions[aln_resolution_index("1440p")], &aln_aspect_ratios[0]);
    CHECK(quad.width == 2560 && quad.height == 1440);
    const AlnAspectRatio *super = &aln_aspect_ratios[aln_aspect_index("32:9")];
    AlnResolution capped = aln_render_target(&aln_resolutions[aln_resolution_index("4K")], super);
    CHECK((long)capped.width * capped.height <= 3840L * 2160 && capped.width % 8 == 0);
}

static void resolution_patch(void) {
    unsigned char image[64];
    char error[160];
    AlnResolution target = {"x", "x", 3360, 1440, 1};
    build_image(image);
    CHECK(aln_apply_resolution(image, sizeof(image), sites, 2, &target, error, sizeof(error)));
    CHECK(immediate(image, 16) == 1440 && immediate(image, 32) == 3360);

    AlnResolution native = aln_resolutions[0];
    build_image(image);
    CHECK(aln_apply_resolution(image, sizeof(image), sites, 2, &native, error, sizeof(error)));
    CHECK(immediate(image, 16) == 1080 && immediate(image, 32) == 1920);

    build_image(image);
    image[33] = 0x46;
    CHECK(!aln_apply_resolution(image, sizeof(image), sites, 2, &target, error, sizeof(error)));
    CHECK(immediate(image, 16) == 1080 && strstr(error, "0x20"));

    build_image(image);
    CHECK(!aln_apply_resolution(image, 36, sites, 2, &target, error, sizeof(error)));
}

static void heap_budget(void) {
    const uint32_t retail = 0x40000000;
    const AlnResolution native = aln_resolutions[0];
    const AlnResolution wide = {"x", "x", 3360, 1440, 1};
    const AlnResolution low = aln_resolutions[aln_resolution_index("720p")];
    const AlnResolution quad = {"x", "x", 2560, 1440, 1};
    const AlnResolution four_k = aln_resolutions[aln_resolution_index("4K")];
    CHECK(aln_scaled_budget(retail, &native) == retail);
    CHECK(aln_scaled_budget(retail, &low) == retail);
    CHECK(aln_scaled_budget(retail, &wide) == 0x7fe00000u);
    CHECK(aln_scaled_budget(retail, &four_k) == 0x7fe00000u);
    const uint32_t quad_budget = aln_scaled_budget(retail, &quad);
    CHECK(quad_budget > retail && quad_budget < 0x7fe00000u && quad_budget % (2u << 20) == 0);
    CHECK(quad_budget >= (uint64_t)retail * 2560 * 1440 / (1920 * 1080));
    CHECK(aln_scaled_budget(0, &wide) == 0);

    CHECK(aln_budget_growth(heap_sites, 2, &native) == 0);
    CHECK(aln_budget_growth(heap_sites, 2, &wide) == 0x7fe00000u - retail);
    CHECK(aln_budget_growth(sites, 2, &wide) == 0);
    CHECK(aln_budget_growth(heap_sites, 0, &wide) == 0);

    unsigned char image[32];
    char error[160];
    memset(image, 0x90, sizeof(image));
    memcpy(image, "\x48\xc7\x45\x88\x00\x00\x00\x40", 8);
    memcpy(image + 8, "\x48\xc7\x45\x88\x00\x00\x00\x40", 8);
    CHECK(aln_apply_resolution(image, sizeof(image), heap_sites, 2, &wide, error, sizeof(error)));
    uint32_t first, second;
    memcpy(&first, image + 4, 4);
    memcpy(&second, image + 12, 4);
    CHECK(first == 0x7fe00000u && second == 0x7fe00000u);
    CHECK(image[0] == 0x48 && image[3] == 0x88);

    memcpy(image + 8, "\x48\xc7\x45\x90\x00\x00\x00\x40", 8);
    memcpy(image + 4, "\x00\x00\x00\x40", 4);
    CHECK(!aln_apply_resolution(image, sizeof(image), heap_sites, 2, &wide, error, sizeof(error)));
    memcpy(&first, image + 4, 4);
    CHECK(first == 0x40000000u);
}

enum {
    BINDING_AT = 8,
    STARTUP_AT = BINDING_AT + 0x4f + 8,
    CONSTANT_AT = STARTUP_AT + ALN_STARTUP_SET_FPS_BYTES + 4,
    IMAGE_BYTES = CONSTANT_AT + 4 + 4,
    ENGINE_AT = 0x1000,
};

static void fill_shape(unsigned char *at, const char *shape) {
    for (size_t i = 0; shape[2 * i]; ++i) {
        const char pair[3] = {shape[2 * i], shape[2 * i + 1], 0};
        at[i] = pair[0] == '?' ? 0x11 : (unsigned char)strtoul(pair, NULL, 16);
    }
}

static void put_rip(unsigned char *image, uint32_t disp_at, uint32_t next, uint32_t target) {
    const int32_t disp = (int32_t)target - (int32_t)next;
    memcpy(image + disp_at, &disp, sizeof(disp));
}

static int32_t rip_disp(const unsigned char *image, uint32_t disp_at) {
    int32_t disp;
    memcpy(&disp, image + disp_at, sizeof(disp));
    return disp;
}

/* The binding and the startup SetFps(59.94) call as every build has them, both on one engine, between 0xcc fill. */
static void build_binding_for(unsigned char *image, uint32_t binding_engine, uint32_t startup_engine) {
    const float startup_fps = 59.94f;
    memset(image, 0xcc, IMAGE_BYTES);
    fill_shape(image + BINDING_AT, aln_engine_set_fps_shape);
    put_rip(image, BINDING_AT + ALN_SET_FPS_TAIL + 3, BINDING_AT + ALN_SET_FPS_TAIL + 7, binding_engine);
    fill_shape(image + STARTUP_AT, aln_startup_set_fps_shape);
    put_rip(image, STARTUP_AT + 3, STARTUP_AT + 7, startup_engine);
    put_rip(image, STARTUP_AT + 11, STARTUP_AT + 15, CONSTANT_AT);
    memcpy(image + CONSTANT_AT, &startup_fps, sizeof(startup_fps));
}

static void build_binding(unsigned char *image) {
    build_binding_for(image, ENGINE_AT, ENGINE_AT);
}

static void frame_rate_patch(void) {
    static const AlnFrameRatePatch patch = {BINDING_AT, {0x48, 0x8b, 0x47, 0x28}, {0x31, 0xc0, 0xc3, 0x90}, STARTUP_AT};
    unsigned char image[IMAGE_BYTES];
    char error[160];
    CHECK(strlen(aln_engine_set_fps_shape) == 2 * 0x4f);
    build_binding(image);
    CHECK(aln_apply_frame_rate(image, sizeof(image), &patch, error, sizeof(error)));
    CHECK(!memcmp(image + BINDING_AT, patch.replacement, 4) && image[BINDING_AT - 1] == 0xcc && image[BINDING_AT + 4] == 0x48);
    CHECK(!aln_apply_frame_rate(image, sizeof(image), &patch, error, sizeof(error)));
    build_binding(image);
    CHECK(!aln_apply_frame_rate(image, BINDING_AT + 0x4e, &patch, error, sizeof(error)));
}

/* ALN-M6M8EG: 30 FPS sets 29.97 at startup and for every engine_set_fps call (menus, loading and gameplay), through the
 * game's own SetFps; 60 writes the no-op and keeps the startup 59.94. Both refuse a binding that is not the build's. */
static void gameplay_frame_rate(void) {
    static const AlnFrameRatePatch patch = {BINDING_AT, {0x48, 0x8b, 0x47, 0x28}, {0x31, 0xc0, 0xc3, 0x90}, STARTUP_AT};
    static const unsigned char original_entry[] = {0xb8, 0x8f, 0xc2, 0xef, 0x41, 0xc5, 0xf9, 0x6e, 0xc0, 0xeb, 0x31};
    unsigned char image[IMAGE_BYTES], before[IMAGE_BYTES];
    char error[160];
    build_binding(image);
    memcpy(before, image, sizeof(image));

    CHECK(aln_parse_gameplay_frame_rate("60") == ALN_GAMEPLAY_FPS_ENHANCED);
    CHECK(aln_parse_gameplay_frame_rate("30") == ALN_GAMEPLAY_FPS_ORIGINAL);
    const char *other[] = {NULL, "", "0", "59.94", "60 ", " 60", "120", "original"};
    for (size_t i = 0; i < sizeof(other) / sizeof(*other); ++i)
        CHECK(aln_parse_gameplay_frame_rate(other[i]) == ALN_GAMEPLAY_FPS_ORIGINAL);
    CHECK(aln_engine_fps(ALN_GAMEPLAY_FPS_ORIGINAL) == 29.97f && aln_engine_fps(ALN_GAMEPLAY_FPS_ENHANCED) == 59.94f);

    CHECK(sizeof(original_entry) == ALN_SET_FPS_ORIGINAL_BYTES);
    CHECK(aln_apply_gameplay_frame_rate(image, sizeof(image), &patch, ALN_GAMEPLAY_FPS_ORIGINAL, error, sizeof(error)));
    CHECK(!memcmp(image + BINDING_AT, original_entry, sizeof(original_entry)));
    float fps;
    memcpy(&fps, image + BINDING_AT + 1, sizeof(fps));
    CHECK(fps == 29.97f);
    /* jmp rel8 lands on the tail call: lea rax, [engine]; mov rdi, [rax]; mov rax, [rdi]; jmp [rax + 0x18] */
    CHECK(BINDING_AT + ALN_SET_FPS_ORIGINAL_BYTES + image[BINDING_AT + 10] == BINDING_AT + ALN_SET_FPS_TAIL);
    CHECK(!memcmp(image + BINDING_AT + ALN_SET_FPS_TAIL, "\x48\x8d\x05", 3));
    CHECK(!memcmp(image + BINDING_AT + ALN_SET_FPS_ORIGINAL_BYTES, before + BINDING_AT + ALN_SET_FPS_ORIGINAL_BYTES,
                  STARTUP_AT - BINDING_AT - ALN_SET_FPS_ORIGINAL_BYTES));
    CHECK(!memcmp(image, before, BINDING_AT));
    /* startup: mov eax, 29.97f; vmovd xmm0, eax; mov rdi, [engine]; mov rax, [rdi]; call [rax + 0x18]; nop */
    CHECK(!memcmp(image + STARTUP_AT, original_entry, 9));
    CHECK(!memcmp(image + STARTUP_AT + 9, "\x48\x8b\x3d", 3));
    CHECK(STARTUP_AT + 16 + rip_disp(image, STARTUP_AT + 12) == ENGINE_AT);
    CHECK(!memcmp(image + STARTUP_AT + 16, "\x48\x8b\x07\xff\x50\x18\x66\x90", 8));
    CHECK(!memcmp(image + STARTUP_AT + ALN_STARTUP_SET_FPS_BYTES, before + STARTUP_AT + ALN_STARTUP_SET_FPS_BYTES,
                  sizeof(image) - STARTUP_AT - ALN_STARTUP_SET_FPS_BYTES));

    memcpy(image, before, sizeof(image));
    CHECK(aln_apply_gameplay_frame_rate(image, sizeof(image), &patch, ALN_GAMEPLAY_FPS_ENHANCED, error, sizeof(error)));
    CHECK(!memcmp(image + BINDING_AT, patch.replacement, 4) && !memcmp(image + BINDING_AT + 4, before + BINDING_AT + 4, 0x4f - 4));
    CHECK(!memcmp(image + STARTUP_AT, before + STARTUP_AT, sizeof(image) - STARTUP_AT));

    const size_t changed_at[] = {1, 0x21, 0x3c, 0x49, 0x4e};
    for (size_t i = 0; i < sizeof(changed_at) / sizeof(*changed_at); ++i) {
        memcpy(image, before, sizeof(image));
        image[BINDING_AT + changed_at[i]] ^= 1;
        unsigned char changed[IMAGE_BYTES];
        memcpy(changed, image, sizeof(image));
        CHECK(!aln_apply_gameplay_frame_rate(image, sizeof(image), &patch, ALN_GAMEPLAY_FPS_ORIGINAL, error, sizeof(error)));
        CHECK(strstr(error, "0x8") != NULL);
        CHECK(!aln_apply_gameplay_frame_rate(image, sizeof(image), &patch, ALN_GAMEPLAY_FPS_ENHANCED, error, sizeof(error)));
        CHECK(!memcmp(image, changed, sizeof(image)));
    }
    const size_t startup_changed_at[] = {0, 7, 0x10, 0x15, 0x17};
    for (size_t i = 0; i < sizeof(startup_changed_at) / sizeof(*startup_changed_at); ++i) {
        memcpy(image, before, sizeof(image));
        image[STARTUP_AT + startup_changed_at[i]] ^= 1;
        unsigned char changed[IMAGE_BYTES];
        memcpy(changed, image, sizeof(image));
        CHECK(!aln_apply_gameplay_frame_rate(image, sizeof(image), &patch, ALN_GAMEPLAY_FPS_ORIGINAL, error, sizeof(error)));
        CHECK(strstr(error, "0x5f") != NULL);
        CHECK(!memcmp(image, changed, sizeof(image)));
    }
    const float other_rates[] = {29.97f, 60.0f, 0.0f};
    for (size_t i = 0; i < sizeof(other_rates) / sizeof(*other_rates); ++i) {
        memcpy(image, before, sizeof(image));
        memcpy(image + CONSTANT_AT, &other_rates[i], sizeof(float));
        CHECK(!aln_apply_gameplay_frame_rate(image, sizeof(image), &patch, ALN_GAMEPLAY_FPS_ORIGINAL, error, sizeof(error)));
        CHECK(!memcmp(image + BINDING_AT, before + BINDING_AT, 0x4f));
    }

    /* the engine global may move with the build, but the startup call must set the binding's engine */
    build_binding_for(image, ENGINE_AT + 0x40, ENGINE_AT + 0x40);
    CHECK(aln_apply_gameplay_frame_rate(image, sizeof(image), &patch, ALN_GAMEPLAY_FPS_ORIGINAL, error, sizeof(error)));
    CHECK(STARTUP_AT + 16 + rip_disp(image, STARTUP_AT + 12) == ENGINE_AT + 0x40);
    build_binding_for(image, ENGINE_AT, ENGINE_AT + 8);
    memcpy(before, image, sizeof(image));
    CHECK(!aln_apply_gameplay_frame_rate(image, sizeof(image), &patch, ALN_GAMEPLAY_FPS_ORIGINAL, error, sizeof(error)));
    CHECK(!memcmp(image, before, sizeof(image)));
    CHECK(aln_apply_gameplay_frame_rate(image, sizeof(image), &patch, ALN_GAMEPLAY_FPS_ENHANCED, error, sizeof(error)));

    build_binding(image);
    memcpy(before, image, sizeof(image));
    CHECK(!aln_apply_gameplay_frame_rate(image, 10, &patch, ALN_GAMEPLAY_FPS_ORIGINAL, error, sizeof(error)));
    CHECK(!aln_apply_gameplay_frame_rate(image, CONSTANT_AT + 2, &patch, ALN_GAMEPLAY_FPS_ORIGINAL, error, sizeof(error)));
    CHECK(!aln_apply_gameplay_frame_rate(image, STARTUP_AT + 20, &patch, ALN_GAMEPLAY_FPS_ORIGINAL, error, sizeof(error)));
    CHECK(!memcmp(image, before, sizeof(image)));
}

int main(void) {
    render_target();
    resolution_patch();
    heap_budget();
    frame_rate_patch();
    gameplay_frame_rate();
    if (!failures) printf("resolution and frame rate patch tests passed, %d checks\n", checks);
    return failures ? 1 : 0;
}
