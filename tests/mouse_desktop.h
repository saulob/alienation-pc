// What the window code asks SDL that a test must answer: its clock, its display and its cursor. Everything else is SDL's own
// on the dummy video driver, with no window on any screen and no device.
#pragma once

#include <SDL3/SDL.h>

#ifdef __cplusplus
extern "C" {
#endif
Uint64 desk_ticks(void);
int mutant_on(const char* id);
SDL_Window* desk_create_window(SDL_PropertiesID props);
const char* desk_video_driver(void);
float desk_pixel_density(SDL_Window* window);
float desk_display_scale(SDL_Window* window);
bool desk_size_in_pixels(SDL_Window* window, int* w, int* h);
SDL_Cursor* desk_create_cursor(SDL_SystemCursor id);
bool desk_set_cursor(SDL_Cursor* cursor);
SDL_Cursor* desk_default_cursor(void);
void desk_destroy_cursor(SDL_Cursor* cursor);
bool desk_show_cursor(void);
bool desk_hide_cursor(void);
#ifdef __cplusplus
}
#endif

#ifndef ALN_MOUSE_DESKTOP
#define SDL_GetTicks desk_ticks
#define SDL_CreateWindowWithProperties desk_create_window
#define SDL_GetCurrentVideoDriver desk_video_driver
#define SDL_GetWindowPixelDensity desk_pixel_density
#define SDL_GetWindowDisplayScale desk_display_scale
#define SDL_GetWindowSizeInPixels desk_size_in_pixels
#define SDL_CreateSystemCursor desk_create_cursor
#define SDL_SetCursor desk_set_cursor
#define SDL_GetDefaultCursor desk_default_cursor
#define SDL_DestroyCursor desk_destroy_cursor
#define SDL_ShowCursor desk_show_cursor
#define SDL_HideCursor desk_hide_cursor
#endif
