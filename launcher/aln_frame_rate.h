/* The game's own frame rate target. */
#ifndef ALN_FRAME_RATE_H
#define ALN_FRAME_RATE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The Lua binding of engine_set_fps, verified for one executable. The replacement returns at once, so the startup rate
 * stays. */
typedef struct {
    uint32_t offset; /* image offset of the binding's entry */
    uint8_t original[4];
    uint8_t replacement[4];
    uint32_t startup; /* image offset of the native startup SetFps(59.94) call, before any script runs */
} AlnFrameRatePatch;

/* Gameplay frame rate (gameplay_frame_rate). Original runs the engine at 29.97 everywhere, menus and loading included;
 * Enhanced keeps the startup 59.94 everywhere. */
enum { ALN_GAMEPLAY_FPS_ORIGINAL = 30, ALN_GAMEPLAY_FPS_ENHANCED = 60 };

/* engine_set_fps in every supported build, as hex with ?? for the engine global's displacement: it loads its number
 * argument into xmm0, then at ALN_SET_FPS_TAIL tail-calls the engine's SetFps. */
extern const char aln_engine_set_fps_shape[];
enum { ALN_SET_FPS_TAIL = 0x3c, ALN_SET_FPS_ORIGINAL_BYTES = 11 };

/* The startup call: lea rax, [engine]; vmovss xmm0, [59.94f]; mov rdi, [rax]; mov rax, [rdi]; call [rax + 0x18]. */
extern const char aln_startup_set_fps_shape[];
enum { ALN_STARTUP_SET_FPS_BYTES = 24 };

/* ALN_GAMEPLAY_FPS_ENHANCED for exactly "60", otherwise ALN_GAMEPLAY_FPS_ORIGINAL. */
int aln_parse_gameplay_frame_rate(const char *value);

/* The rate the engine steps at once the scripts have started, for every script rate: 29.97 or 59.94. */
float aln_engine_fps(int gameplay_fps);

/* Writes the replacement after checking the entry still holds the original code. Returns 0 and a message in `error`
 * when it does not; nothing is written then. */
int aln_apply_frame_rate(unsigned char *image, uint64_t image_size, const AlnFrameRatePatch *patch, char *error,
                         size_t error_size);

/* Checks the binding against aln_engine_set_fps_shape, then writes the Original entry (the argument replaced by 29.97)
 * and startup call (SetFps(29.97)), or the Enhanced no-op. Returns 0 and a message in `error` when the binding or the
 * startup call differs; nothing is written then. */
int aln_apply_gameplay_frame_rate(unsigned char *image, uint64_t image_size, const AlnFrameRatePatch *patch,
                                  int gameplay_fps, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
