// The game window (SDL3) the renderer presents to.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <SDL3/SDL.h>
#include "common/assert.h"
#include "aln_displays.h"
#include "aln_window_fit.h"
#include "common/logging/log.h"
#include "sdl_window.h"
#include "aln_sdl_compat.h"
#include "aln_overlay.h"
#include "aln_graphics.h"
#include "aln_latency_trace.h"
#include "aln_options_menu.h"
#include "aln_present.h"
#include "aln_settings.h"
#include "aln_title.h"
#ifdef _WIN32
#include "video_core/renderer_opengl/gl_angle.h"
#endif

extern "C" void runtime_log_flush(void);

namespace Frontend {
namespace {

// No window means no game: say why and exit with an error, not through UNREACHABLE (no crash, no abort).
[[noreturn]] void ExitNoWindow(const char* what, const char* sdl_error) {
    std::fprintf(stderr,
                 "Error: %s: %s\nNo display is available. Run from a graphical session "
                 "(DISPLAY for X11 or WAYLAND_DISPLAY for Wayland must be set).\n",
                 what, sdl_error && *sdl_error ? sdl_error : "unknown SDL error");
    std::fflush(stderr);
    runtime_log_flush();
    std::_Exit(1);
}

void TracePress(const SDL_Event& event) {
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) ||
        (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && AlnSettings::Get().mouse_enabled)) {
        AlnLatencyTrace::press_ns.store(event.common.timestamp, std::memory_order_relaxed);
    }
}

} // namespace

WindowSDL::WindowSDL(s32 width_, s32 height_, const char* title, GraphicsApi api)
    : width{width_}, height{height_} {
    // Gamepads are sampled by runtime_pad.c; their events are pumped here with the window's.
    aln_prepare_sdl_gamepad();
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        ExitNoWindow("Cannot initialize SDL video", SDL_GetError());
    }
    // The launcher's Window size and Monitor settings; the same display list as its Monitor row.
    const auto& settings = AlnSettings::Get();
    const std::vector<aln::Display> displays = aln::ListDisplays();
    const aln::Display* display = aln::DisplayForSetting(displays, settings.monitor);
    int window_width = settings.requested_width > 0 ? settings.requested_width.load() : width_;
    int window_height = settings.requested_height > 0 ? settings.requested_height.load() : height_;
    int window_x = SDL_WINDOWPOS_CENTERED, window_y = SDL_WINDOWPOS_CENTERED;
    if (display) {
        window_x = window_y = SDL_WINDOWPOS_CENTERED_DISPLAY(display->id);
    }
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, window_x);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, window_y);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, window_width);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, window_height);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
#ifdef _WIN32
    if (api == GraphicsApi::Angle) {
        OpenGL::RequestAngleDirect3D11();
    }
#endif
    if (api == GraphicsApi::OpenGL) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
        SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    }
    SDL_SetBooleanProperty(props, api == GraphicsApi::Vulkan ? SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN
                                                             : SDL_PROP_WINDOW_CREATE_OPENGL_BOOLEAN,
                           true);
    base_title = title;
    title_shown = title;
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!window) {
#ifdef _WIN32
        if (api == GraphicsApi::Angle) {
            OpenGL::ExitAngleUnavailable(SDL_GetError());
        }
#endif
        ExitNoWindow("Cannot create the game window", SDL_GetError());
    }

    const char* driver = SDL_GetCurrentVideoDriver();
    const SDL_PropertiesID wp = SDL_GetWindowProperties(window);
#ifdef _WIN32
    if (driver && !std::strcmp(driver, "windows")) {
        window_info.type = WindowSystemType::Windows;
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    } else
#endif
    if (driver && !std::strcmp(driver, "x11")) {
        window_info.type = WindowSystemType::X11;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
        window_info.render_surface = reinterpret_cast<void*>(SDL_GetNumberProperty(wp, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    } else if (driver && !std::strcmp(driver, "wayland")) {
        window_info.type = WindowSystemType::Wayland;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    } else {
        UNREACHABLE_MSG("Unsupported SDL video driver {}", driver ? driver : "(none)");
    }
    if (display) {
        // Hidden until the real title bar and frame are known, so the decorated window is fitted and centred once.
        aln::WindowBorders borders;
        if (!SDL_GetWindowBordersSize(window, &borders.top, &borders.left, &borders.bottom, &borders.right)) {
            borders = aln::EstimatedBorders(display->scale);
        }
        const int requested_width = window_width, requested_height = window_height;
        const aln::WindowFit fit = aln::FitWindowToArea(window_width, window_height, borders, display->usable.x,
                                                        display->usable.y, display->usable.w, display->usable.h);
        window_width = fit.width;
        window_height = fit.height;
        SDL_SetWindowSize(window, fit.width, fit.height);
        SDL_SetWindowPosition(window, fit.x, fit.y);
        std::printf("Window fit: bounds %dx%d, usable %dx%d, scale %.2f, borders %d+%d, requested %dx%d, fitted %dx%d\n",
                    display->bounds.w, display->bounds.h, display->usable.w, display->usable.h, display->scale,
                    borders.top, borders.bottom, requested_width, requested_height, fit.width, fit.height);
    }
    ApplyDisplayMode(AlnSettings::Get().display_mode);
    SDL_ShowWindow(window);
    UpdateDisplayRefresh();
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    width = w;
    height = h;
    LOG_INFO(Frontend, "Window {}x{} on {}", w, h, driver);
    const std::string display_name = display && !display->name.empty() ? " (" + display->name + ")" : "";
    std::printf("Window: display %d of %zu%s, requested %dx%d, VSync %s, frame rate in title %s, "
                "resolution in title %s\n",
                display ? int(display - displays.data()) + 1 : 0, displays.size(), display_name.c_str(),
                window_width, window_height, settings.vsync ? "on" : "off", settings.show_fps_title ? "on" : "off",
                settings.show_resolution_title ? "on" : "off");
    const SDL_DisplayMode* current = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
    std::printf("Display: refresh %.2f Hz\n", current ? current->refresh_rate : 0.0f);
    std::printf("Mouse: %s, aim origin %d%% x %d%% of the image, vertical scale %d%%\n",
                settings.mouse_enabled ? "on" : "off", settings.mouse_aim_origin_x.load(), settings.mouse_aim_origin_y.load(),
                settings.mouse_aim_vertical_scale.load());
#ifndef _WIN32
    std::printf("Session: %s\n", AlnPresent::DescribeSession(AlnPresent::GamescopeSession(), std::getenv).c_str());
#endif
}

// Borderless is a desktop-sized fullscreen window, without a display mode change. Window thread only (SDL); the
// swapchain follows the size events.
void WindowSDL::ApplyDisplayMode(int mode) {
    display_mode = mode;
    const bool borderless = mode == AlnGraphics::Borderless;
    if (borderless && !SDL_SetWindowFullscreenMode(window, nullptr)) {
        LOG_WARNING(Frontend, "Borderless fullscreen: {}", SDL_GetError());
    }
    SDL_SetWindowFullscreen(window, borderless);
    SDL_SyncWindow(window);
    std::printf("Window: %s\n", AlnGraphics::DisplayModeNames[borderless ? AlnGraphics::Borderless : AlnGraphics::Windowed]);
}

WindowSDL::~WindowSDL() {
    SDL_ShowCursor();
    SDL_DestroyCursor(crosshair);
    SDL_DestroyWindow(window);
}

void WindowSDL::BeginTextInput(const std::string& initial, const std::string& prompt) {
    std::scoped_lock lock{text_mutex};
    text = initial;
    text_prompt = prompt;
    text_state = 0;
    text_requested = true;
}

int WindowSDL::PollTextInput(std::string& out) {
    std::scoped_lock lock{text_mutex};
    out = text;
    return text_state;
}

void WindowSDL::UpdateTextTitle() {
    RefreshTitle();
    AlnOverlay::SetTextEntry(text_active, text_prompt, text);
}

// Window thread. The title is the game's, then the render resolution, then the text being typed or the frame rate.
void WindowSDL::RefreshTitle() {
    const auto& settings = AlnSettings::Get();
    std::string entry;
    if (text_active) {
        entry = " \u2014 " + text_prompt + ": " + text + "_  (Enter = OK, Esc = cancel)";
    }
    const std::string title = AlnTitle::Compose({
        .base = base_title,
        .show_resolution = settings.show_resolution_title,
        .width = settings.image_width,
        .height = settings.image_height,
        .show_fps = settings.show_fps_title,
        .fps = fps,
        .presented_fps = presented_fps,
        .entry = entry,
    });
    if (title != title_shown) {
        SDL_SetWindowTitle(window, title.c_str());
        title_shown = title;
    }
}

// The refresh of the display the window is on bounds the Frame rate's repeats (VSync on or off).
void WindowSDL::UpdateDisplayRefresh() {
    if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window))) {
        AlnSettings::Get().display_refresh_hz = mode->refresh_rate;
    }
}

// The game's frames and the presents per second, measured about once a second.
void WindowSDL::UpdateFpsTitle() {
    if (!AlnSettings::Get().show_fps_title) {
        fps = -1.0;
        presented_fps = -1.0;
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const AlnFrameReport::Counters counters = AlnOverlay::FrameCounters();
    if (fps_started == std::chrono::steady_clock::time_point{}) {
        fps_started = now;
        fps_counters = counters;
        return;
    }
    const double elapsed = std::chrono::duration<double>(now - fps_started).count();
    if (elapsed < 1.0) {
        return;
    }
    const AlnFrameReport::Rates rates = AlnFrameReport::RatesBetween(fps_counters, counters, elapsed);
    fps = rates.game_fps;
    presented_fps = rates.presented_fps;
    fps_started = now;
    fps_counters = counters;
}

// F11: Windowed and Borderless, saved as the Display mode like the launcher's row.
void WindowSDL::ToggleBorderless() {
    auto& mode = AlnSettings::Get().display_mode;
    mode = mode.load() == AlnGraphics::Windowed ? AlnGraphics::Borderless : AlnGraphics::Windowed;
    AlnSettings::SaveDisplayMode();
}

// Window thread. Visible while an overlay needs the mouse or focus is away; otherwise the last
// gameplay input device decides, in Windowed and Borderless alike. While the mouse aims in play it is a crosshair.
void WindowSDL::UpdateCursor() {
    const bool focused =
        (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0 || AlnPresent::SessionAlwaysFocused();
    const bool overlay = AlnOverlay::CapturesInput();
    cursor.Update(true, focused, overlay);
    auto shape = AlnMouseInput::Shape::Policy;
    if (AlnSettings::Get().mouse_enabled) {
        shape = AlnMouseInput::CursorShape(mouse_input.Current(), mouse_input.InPlay(SDL_GetTicks()), overlay, focused);
    }
    if (const bool aiming = shape == AlnMouseInput::Shape::Crosshair; aiming != crosshair_shown) {
        crosshair_shown = aiming;
        if (aiming && !crosshair) {
            crosshair = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_CROSSHAIR);
        }
        SDL_SetCursor(aiming && crosshair ? crosshair : SDL_GetDefaultCursor());
    }
    const bool visible = shape == AlnMouseInput::Shape::Crosshair ||
                         (shape == AlnMouseInput::Shape::Policy && cursor.Visible());
    if (visible != cursor_shown) {
        cursor_shown = visible;
        if (visible) {
            SDL_ShowCursor();
        } else {
            SDL_HideCursor();
        }
    }
}

// Window thread. Another window, the F1 menu or a dialog owns the mouse.
bool WindowSDL::MouseBlocked() const {
    return text_active || AlnOverlay::CapturesInput() ||
           ((SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) == 0 && !AlnPresent::SessionAlwaysFocused());
}

// Window thread. Sees every event before an overlay can consume it, so no release is lost.
void WindowSDL::FeedMouse(const SDL_Event& event) {
    const u64 now = SDL_GetTicks();
    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION:
        if (event.motion.which != SDL_TOUCH_MOUSEID && event.motion.which != SDL_PEN_MOUSEID) {
            mouse_input.Motion(event.motion.x, event.motion.y);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        if (event.button.which == SDL_TOUCH_MOUSEID || event.button.which == SDL_PEN_MOUSEID) {
            break;
        }
        int input = -1;
        switch (event.button.button) {
        case SDL_BUTTON_LEFT: input = ALN_MOUSE_LEFT; break;
        case SDL_BUTTON_RIGHT: input = ALN_MOUSE_RIGHT; break;
        case SDL_BUTTON_MIDDLE: input = ALN_MOUSE_MIDDLE; break;
        case SDL_BUTTON_X1: input = ALN_MOUSE_X1; break;
        case SDL_BUTTON_X2: input = ALN_MOUSE_X2; break;
        default: break;
        }
        mouse_input.Button(input, down, now);
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL: {
        wheel_travel += event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event.wheel.y : event.wheel.y;
        const int notches = static_cast<int>(wheel_travel);
        if (notches != 0) {
            wheel_travel -= static_cast<float>(notches);
            mouse_input.Wheel(notches > 0, std::abs(notches), now);
        }
        break;
    }
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
        mouse_input.Forget();
        break;
    default:
        break;
    }
}

// Window thread. The cursor's place is worked out on every pass, so a resize or a new image size needs no mouse event.
void WindowSDL::UpdateMouse() {
    const auto& settings = AlnSettings::Get();
    if (!settings.mouse_enabled) {
        mouse_input.Reset();
        std::scoped_lock lock{mouse_mutex};
        mouse_spot.reset();
        return;
    }
    mouse_input.Block(MouseBlocked());
    AlnMouseAim::View view{.image_width = settings.image_width,
                           .image_height = settings.image_height,
                           .stretch = settings.presentation == AlnGraphics::Stretch};
    SDL_GetMouseState(&view.cursor_x, &view.cursor_y);
    view.density = SDL_GetWindowPixelDensity(window);
    SDL_GetWindowSizeInPixels(window, &view.window_width, &view.window_height);
    const auto spot = AlnMouseAim::OnImage(view);
    std::scoped_lock lock{mouse_mutex};
    mouse_spot = spot;
}

u32 WindowSDL::MouseButtons(bool in_play) {
    const auto& settings = AlnSettings::Get();
    if (!settings.mouse_enabled) {
        return 0;
    }
    const u32 down = mouse_input.Sample(in_play, SDL_GetTicks());
    u32 actions = 0;
    for (int input = 0; input < ALN_MOUSE_INPUTS; ++input) {
        if (const int action = settings.mouse_bind[input]; (down & (1u << input)) && action != ALN_MOUSE_NONE) {
            actions |= 1u << action;
        }
    }
    return actions;
}

bool WindowSDL::MouseAimStick(const AlnAimWorld* world, bool in_play, bool keys, u8& x, u8& y) {
    const auto& settings = AlnSettings::Get();
    if (!settings.mouse_enabled || !mouse_input.Aim(x, y, keys, in_play, SDL_GetTicks())) {
        return false;
    }
    std::scoped_lock lock{mouse_mutex};
    if (!mouse_spot) {
        return false;
    }
    AlnMouseAim::WorldAim aim;
    if (world) {
        aim = AlnMouseAim::StickInWorld(*mouse_spot, *world, static_cast<float>(settings.mouse_aim_height) / 100.0f);
    }
    if (aim.usable) {
        ReportMouseAim(*world, aim.origin);
    } else {
        aim.stick = AlnMouseAim::StickFrom(*mouse_spot, {.origin_x = settings.mouse_aim_origin_x,
                                                         .origin_y = settings.mouse_aim_origin_y,
                                                         .vertical_scale = settings.mouse_aim_vertical_scale});
    }
    if (!aim.stick) {
        x = y = 128; // the cursor is on the character: the mouse still owns the stick
        return true;
    }
    x = aim.stick->x;
    y = aim.stick->y;
    return true;
}

// Under mouse_mutex. The first place of the character on the image, then each one a tenth of the image from the last.
void WindowSDL::ReportMouseAim(const AlnAimWorld& world, const AlnMouseAim::Spot& origin) {
    constexpr int kLines = 20;
    if (mouse_origin_lines >= kLines ||
        (mouse_origin_logged && std::fabs(origin.across - mouse_origin_logged->across) < 0.1f &&
         std::fabs(origin.down - mouse_origin_logged->down) < 0.1f)) {
        return;
    }
    mouse_origin_logged = origin;
    ++mouse_origin_lines;
    const auto feet = AlnMouseAim::OnScreen(world, 0.0f);
    const float* m = world.clip;
    const float pitch = std::atan2(-m[7], std::hypot(m[3], m[11])) * 180.0f / 3.14159265f;
    std::printf("Mouse: the character is at %.1f%% x %.1f%% of the image (feet %.1f%% x %.1f%%), camera %.1f away, looking "
                "down %.1f degrees\n",
                origin.across * 100.0f, origin.down * 100.0f, feet ? feet->across * 100.0f : -1.0f,
                feet ? feet->down * 100.0f : -1.0f,
                AlnMouseAim::ClipOf(world, 0.0f).w / std::hypot(m[3], m[7], m[11]), pitch);
}

// Window thread. Only the gamepads runtime_pad.c opened produce these events.
bool WindowSDL::TrackControllerEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_GAMEPAD_REMOVED:
        pad_activity.erase(event.gdevice.which);
        return false;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        PadActivity& pad = pad_activity[event.gbutton.which];
        const u32 bit = event.gbutton.button < 32 ? 1u << event.gbutton.button : 0u;
        if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            pad.state.buttons |= bit;
        } else {
            pad.state.buttons &= ~bit;
        }
        return pad.filter.Update(pad.state);
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        PadActivity& pad = pad_activity[event.gaxis.which];
        switch (event.gaxis.axis) {
        case SDL_GAMEPAD_AXIS_LEFTX: pad.state.left_x = event.gaxis.value; break;
        case SDL_GAMEPAD_AXIS_LEFTY: pad.state.left_y = event.gaxis.value; break;
        case SDL_GAMEPAD_AXIS_RIGHTX: pad.state.right_x = event.gaxis.value; break;
        case SDL_GAMEPAD_AXIS_RIGHTY: pad.state.right_y = event.gaxis.value; break;
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: pad.state.left_trigger = event.gaxis.value; break;
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: pad.state.right_trigger = event.gaxis.value; break;
        default: return false;
        }
        return pad.filter.Update(pad.state);
    }
    default:
        return false;
    }
}

bool WindowSDL::PollEvents() {
    if (close_requested.load(std::memory_order_relaxed)) {
        if (is_open.exchange(false)) std::printf("Exit Game: closing the window\n");
    }
    {
        std::scoped_lock lock{text_mutex};
        if (text_requested) { // SDL text input must be toggled from the window thread
            text_requested = false;
            text_active = true;
            SDL_StartTextInput(window);
            UpdateTextTitle();
        }
    }
    if (const int mode = AlnSettings::Get().display_mode; mode != display_mode) {
        ApplyDisplayMode(mode);
    }
    UpdateFpsTitle();
    RefreshTitle();
    AlnOverlay::SetDisplayScale(SDL_GetWindowDisplayScale(window));
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (AlnLatencyTrace::enabled) {
            TracePress(event);
        }
        const bool ui = AlnOverlay::CapturesInput();
        if (AlnSettings::Get().mouse_enabled) {
            mouse_input.Block(MouseBlocked());
            FeedMouse(event);
        }
        const bool controller_activity = TrackControllerEvent(event);
        if (text_active && (event.type == SDL_EVENT_TEXT_INPUT || event.type == SDL_EVENT_KEY_DOWN)) {
            std::scoped_lock lock{text_mutex};
            if (event.type == SDL_EVENT_TEXT_INPUT) {
                text += event.text.text;
            } else if (event.key.key == SDLK_BACKSPACE && !text.empty()) {
                size_t cut = text.size() - 1; // drop one UTF-8 code point
                while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
                text.erase(cut);
            } else if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER || event.key.key == SDLK_ESCAPE) {
                text_state = event.key.key == SDLK_ESCAPE ? 2 : 1;
                text_active = false;
                SDL_StopTextInput(window);
            }
            UpdateTextTitle();
            continue;
        }
        // The controller finishes the text dialog too: Cross (A) accepts, Circle (B) cancels.
        if (text_active && event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
            (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH ||
             event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST)) {
            std::scoped_lock lock{text_mutex};
            text_state = event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH ? 1 : 2;
            text_active = false;
            SDL_StopTextInput(window);
            UpdateTextTitle();
            continue;
        }
        if (AlnOverlay::HandleEvent(event)) {
            continue;
        }
        if (controller_activity && !ui) {
            cursor.ControllerActivity();
        }
        switch (event.type) {
        case SDL_EVENT_MOUSE_MOTION:
            if (!ui) {
                cursor.MouseMoved();
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (!ui) {
                cursor.MouseButtonPressed();
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (!ui) {
                cursor.MouseWheelMoved();
            }
            break;
        case SDL_EVENT_KEY_DOWN: {
            const bool window_shortcut = event.key.scancode == AlnSettings::Get().window_mode_key;
            const bool hud_key = event.key.scancode == AlnOptions::kFrameCounterKey;
            const bool host_shortcut = window_shortcut || hud_key;
            auto& settings = AlnSettings::Get();
            if (window_shortcut && !event.key.repeat) {
                ToggleBorderless();
            } else if (hud_key) {
                if (!event.key.repeat) {
                    settings.show_fps = !settings.show_fps;
                }
            } else if (AlnCursor::IsGameplayKey(event.key.repeat, host_shortcut) && !ui) {
                cursor.KeyboardActivity();
            }
            break;
        }
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED: {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            width = w;
            height = h;
            break;
        }
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
        case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
            UpdateDisplayRefresh();
            break;
        case SDL_EVENT_QUIT:
            std::printf("Window: SDL quit event (close request from the system, not the game)\n");
            is_open = false;
            break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            std::printf("Window: close requested on the window\n");
            is_open = false;
            break;
        default:
            break;
        }
    }
    UpdateMouse();
    UpdateCursor();
    return is_open;
}

} // namespace Frontend
