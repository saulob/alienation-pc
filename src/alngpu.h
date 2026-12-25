/* Interface between the loader/runtime and the video core (shadPS4-derived, gpu/shim/alngpu.cpp). */
#ifndef ALNGPU_H
#define ALNGPU_H
#include <stddef.h>
#include <stdint.h>
#include "aln_aim_world.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    const char *title;          /* window title */
    const char *serial;         /* CUSA id, names the pipeline cache */
    const char *user_dir;       /* user folder: the pipeline cache lives in its cache folder */
    const char *settings_file;  /* alienation.ini */
    uint32_t sdk_version;       /* from the eboot's procparam */
    uint32_t psf_attributes;    /* param.sfo ATTRIBUTE */
    int32_t width, height;      /* initial window size */
    uint32_t features;          /* ALN_GPU_FEATURE_*: what the game build supports (the Options menu shows only those) */
    int32_t render_width, render_height; /* the game's render size: the display sceVideoOutGetResolutionStatus reports */
    const char *build_version;  /* "1.06": which build of the title this is, so each keeps its own pipeline cache; "" if unknown */
} AlnGpuConfig;
#define ALN_GPU_FEATURE_RENDER_RESOLUTION (1u << 0)
/* 1 when a video core is linked in, 0 for the stub. */
int alngpu_available(void);
/* Registers kernel event queues (needed with or without graphics). */
void alngpu_register_kernel(void);
/* Creates window, renderer and GPU command processor; 0 on success. */
int alngpu_init(const AlnGpuConfig *config);
/* Function for an imported NID ("NID#lib"), or 0 when the video core does not provide it. */
uintptr_t alngpu_resolve(const char *scoped_nid);
/* Called first by the loader's fault handler: 1 when a GPU page-tracking fault was handled. */
int alngpu_handle_fault(void *context, void *address);
void alngpu_dump_guest_writes(void *context);
/* What a GPU assertion ends the process through, after its own report; it does not return. */
void alngpu_set_fatal_stop(void (*stop)(const char *what, int status));
/* Writes a VK_EXT_device_fault vendor binary beside the crash log; 1 when the file was written. */
void alngpu_set_vendor_fault_saver(int (*saver)(const void *data, size_t size, char *path, size_t path_size));
/* Number of symbols registered by the video core (diagnostics). */
unsigned alngpu_symbol_count(void);
/* Queues the shutdown a closed window performs (clean-exit mark, log finalize, process exit). Callable from any thread;
 * 1 for the first request, 0 with no window or once already requested. */
int alngpu_request_close(void);
/* Keyboard text entry and list selection drawn by the video core; begin returns 0 without a window.
 * text poll: 0 typing, 1 confirmed, 2 cancelled. choice poll: -1 open, -2 cancelled, else the index. */
int alngpu_text_input_begin(const char *initial_utf8, const char *prompt_utf8);
int alngpu_text_input_poll(char *out_utf8, uint64_t size);
int alngpu_choice_begin(const char *title, const char *const *items, const char *const *images, int count, int focus);
/* A short notice (message and OK) drawn small, polled with alngpu_choice_poll: -1 open, -2 dismissed, 0 confirmed; begin
 * returns 0 without a window. */
int alngpu_notice_begin(const char *message);
int alngpu_choice_poll(void);
/* The choice list reads PS4 pad button bits from this callback every frame while it is open. */
void alngpu_choice_set_input(uint32_t (*buttons)(void));
/* 1 while the settings menu is open: the game's pad input should be held neutral. */
int alngpu_overlay_captures_input(void);
/* 1 while the game window does not have the keyboard focus. */
int alngpu_window_unfocused(void);
/* 1 where the session shows only this game, whose input is then never held back for focus. */
int alngpu_session_always_focused(void);
/* The SDL gamepad buttons (bit N: button N) of the Options menu's controller shortcut; 0 when it is Off. */
uint32_t alngpu_options_shortcut_buttons(void);
/* The SDL scancode of the Visual Diagnostics shortcut; 0 when it is Off. */
int alngpu_visual_diag_key(void);
/* What src/effect_counts.c asks for an effect's particle count: 1 with *count and the effect's *countdown for the game,
 * 0 when it keeps its own (effect_counts off). */
int alngpu_effect_count(uint64_t address, int32_t *countdown, uint32_t guest_value, uint32_t *count);
/* What src/effect_counts.c fills the game's new buffers with; NULL when effect_counts is off or the renderer does not copy
 * the counts. Known once alngpu_init returned. */
typedef int (*AlngpuNewBufferWrite)(void *dst, const void *src, uint64_t size);
AlngpuNewBufferWrite alngpu_new_buffer_write(void);
/* The loaded game code, so the log can name what writes to pages the GPU wrote. */
void alngpu_set_guest_image(const void *image, uint64_t size);
/* The mouse_enabled setting; known once alngpu_init returned. */
int alngpu_mouse_enabled(void);
/* With mouse_enabled: 1, and player 1's right stick towards the cursor as PS4 stick bytes, aimed from the character's place
 * in `world`; NULL aims from the fixed origin. Without the setting, or with the cursor on the character: 0, x and y
 * unchanged. */
int alngpu_mouse_aim_stick(const AlnAimWorld *world, uint8_t *x, uint8_t *y);
/* The mouse buttons held, as SDL_BUTTON_*MASK bits; 0 without mouse_enabled. */
uint32_t alngpu_mouse_buttons(void);
/* ALN_INPUT_LATENCY_TRACE=1: 1 when set; the SDL_GetTicksNS time of the newest host button or key press. */
int alngpu_latency_trace_enabled(void);
uint64_t alngpu_latency_press_ns(void);
#ifdef __cplusplus
}
#endif
#endif
