#include "aln_frame_rate.h"

#include <stdio.h>
#include <string.h>

int aln_parse_gameplay_frame_rate(const char *value) {
    return value && !strcmp(value, "60") ? ALN_GAMEPLAY_FPS_ENHANCED : ALN_GAMEPLAY_FPS_ORIGINAL;
}

static int binding_is_original(const unsigned char *image, uint64_t image_size, const AlnFrameRatePatch *patch,
                               char *error, size_t error_size) {
    if ((uint64_t)patch->offset + sizeof(patch->original) > image_size ||
        memcmp(image + patch->offset, patch->original, sizeof(patch->original))) {
        snprintf(error, error_size, "frame rate patch: unexpected instruction at image offset 0x%x",
                 (unsigned)patch->offset);
        return 0;
    }
    return 1;
}

int aln_apply_frame_rate(unsigned char *image, uint64_t image_size, const AlnFrameRatePatch *patch, char *error,
                         size_t error_size) {
    if (!binding_is_original(image, image_size, patch, error, error_size)) return 0;
    memcpy(image + patch->offset, patch->replacement, sizeof(patch->replacement));
    return 1;
}

int aln_apply_gameplay_frame_rate(unsigned char *image, uint64_t image_size, const AlnFrameRatePatch *patch,
                                  int gameplay_fps, char *error, size_t error_size) {
    if (gameplay_fps == ALN_GAMEPLAY_FPS_ENHANCED) return aln_apply_frame_rate(image, image_size, patch, error, error_size);
    return binding_is_original(image, image_size, patch, error, error_size);
}
