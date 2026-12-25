// SPDX-License-Identifier: GPL-2.0-or-later
// The video core's view of alienation.ini: read once at start, changed live by F11, the HUD keys and the Options menu.
// Readers load the atomics every frame.

#pragma once

#include <atomic>
#include <string>
#include <utility>
#include <vector>

#include <SDL3/SDL_scancode.h>

#include "aln_visual_diag_key.h"
#include "aln_options_shortcut.h"

namespace AlnSettings {

enum Feature : unsigned {
    RenderResolution = 1u << 0,
    AllFeatures = (1u << 1) - 1,
};

struct Values {
    // Frame counter overlay: font size in percent and corner (0 top left, 1 top right, 2 bottom left, 3 bottom right).
    std::atomic<bool> show_fps{false};
    std::atomic<int> overlay_scale{100}, overlay_corner{1};
    std::atomic<int> display_mode{0};
    std::atomic<bool> vsync{true};
    std::atomic<int> presentation{0}; ///< AlnGraphics::Presentation: letterbox or stretch
    std::atomic<bool> fsr1{false};
    std::atomic<bool> rcas{true};
    std::atomic<int> rcas_strength{75};
    std::atomic<bool> smaa{false};
    std::string graphics_card; ///< exact Vulkan device name; empty: the first usable device. Set by Load() only
    std::atomic<int> anisotropy{0}; ///< 0: the game's own; 2, 4, 8 or 16 times
    // Set by the presenter: sharpening ran on the last frame, the game's image and the window it is shown in.
    std::atomic<bool> rcas_applied{false};
    std::atomic<int> image_width{0}, image_height{0}, window_width{0}, window_height{0};
    // The game window: size in pixels (0: the loader's size), 1-based monitor (aln_displays.h), frame rate and render
    // resolution in the title.
    std::atomic<int> requested_width{0}, requested_height{0};
    std::atomic<int> monitor{1};
    std::atomic<bool> show_fps_title{false}, show_resolution_title{false};
    // Read once at start by the loader: skips the intro video.
    std::atomic<bool> skip_intro{false};
    // Read once at start: render_resolution and aspect_ratio as alienation.ini names them (Load() only).
    std::string render_resolution{"native"}, aspect_ratio{"16:9"};
    // What the running game build supports (Feature bits), set by the loader.
    std::atomic<unsigned> features{AllFeatures};
    // Frame rate (aln_frame_pacing.h; 0: Unlimited), the refresh of the window's display (0: unknown) and the repeat
    // cadence the present thread runs (0: none).
    std::atomic<int> frame_rate{60};
    std::atomic<double> display_refresh_hz{0.0};
    // Read once at start by the loader (launcher/aln_frame_rate.h): 30 original, 60 enhanced. Shown by the Options menu.
    std::atomic<int> gameplay_frame_rate{30};
    // The window mode switch and the Cheats menu as SDL scancodes (aln_keys.h).
    std::atomic<int> window_mode_key{SDL_SCANCODE_F11};
    std::atomic<int> cheat_menu_key{SDL_SCANCODE_F10};
    // Read once at start: the key that turns Visual Diagnostics On and Off (aln_visual_diag_key.h); 0 when Off.
    std::atomic<int> visual_diag_key{SDL_SCANCODE_F3};
    // Read once at start: the Options menu's controller shortcut (aln_options_shortcut.h).
    std::atomic<int> options_shortcut{ALN_OPTIONS_SHORTCUT_DEFAULT};
    // Read once at start: the mouse aims (aln_mouse_aim.h) and its buttons act, whatever else is in use; the aim's tuning
    // in percent.
    std::atomic<bool> mouse_enabled{false};
    std::atomic<int> mouse_aim_origin_x{50}, mouse_aim_origin_y{50}, mouse_aim_vertical_scale{100};
    // Read once at start: how far above the character's feet the weapon is, in centimetres, where the camera is known.
    std::atomic<int> mouse_aim_height{110};
    // Read once at start: the game gets the GPU's own particle counts (aln_effect_counts.h) and what the GPU writes lies
    // on pages of its own (src/effect_counts.h). Off leaves the game's code as it is.
    std::atomic<bool> effect_counts{true};
    // Read once at start: GPU Write-Through of every write (guest_write_through.h), only through the developer switch below.
    std::atomic<bool> gpu_write_through{false};
};

Values& Get();

/// Reads the file into `values`; a missing file, key or invalid value keeps what `values` holds. False when the
/// file cannot be read.
bool Read(const std::string& path, Values& values);
/// Read() into Get() and the file SaveDisplayMode() updates. Once, before the window and the renderer start.
void Load(const std::string& path);

/// The developer switch for GPU Write-Through: ALN_DEV_GPU_WRITE_THROUGH set to exactly 1. No setting file turns it on.
bool DevGpuWriteThrough();
/// Writes the display mode alone (F11); every other line of the file is kept.
bool SaveDisplayMode();

using Entries = std::vector<std::pair<std::string, std::string>>;
/// Writes the given keys as the Options menu changes them; every other line of the file is kept.
bool SaveEntries(const Entries& entries);

/// One "key = value" line as the launcher's settings file reads it; false for comments and other lines.
bool ParseLine(const std::string& line, std::string& key, std::string& value);
/// "1", "on", "yes" and "true" are true, "0", "off", "no" and "false" are false; anything else is `fallback`.
bool ParseBool(const std::string& value, bool fallback);

} // namespace AlnSettings
