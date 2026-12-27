// The game window. It is created, and its events are pumped, on the window thread (alngpu.cpp).
#pragma once
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include "common/types.h"
#include "aln_cursor.h"
#include "aln_frame_report.h"
#include "aln_mouse_aim.h"
#include "aln_mouse_input.h"
#include "aln_renderer.h"

struct SDL_Window;
struct SDL_Cursor;
union SDL_Event;

namespace Frontend {

enum class WindowSystemType : u8 { Headless, Windows, X11, Wayland, Metal };

struct WindowSystemInfo {
    void* display_connection = nullptr;
    void* render_surface = nullptr;
    float render_surface_scale = 1.0f;
    WindowSystemType type = WindowSystemType::Headless;
};

enum class GraphicsApi : u8 { Vulkan, OpenGL, Angle };

inline GraphicsApi GraphicsApiFor(AlnRenderer::Backend backend) {
    switch (backend) {
    case AlnRenderer::Backend::OpenGL:
        return GraphicsApi::OpenGL;
    case AlnRenderer::Backend::Direct3D11:
        return GraphicsApi::Angle;
    default:
        return GraphicsApi::Vulkan;
    }
}

class WindowSDL {
public:
    /// The window is created for one renderer: each API needs a different SDL window.
    WindowSDL(s32 width, s32 height, const char* title, GraphicsApi api);
    ~WindowSDL();
    s32 GetWidth() const { return width.load(std::memory_order_relaxed); }
    s32 GetHeight() const { return height.load(std::memory_order_relaxed); }
    SDL_Window* GetSDLWindow() const { return window; }
    WindowSystemInfo GetWindowInfo() const { return window_info; }
    bool IsOpen() const { return is_open.load(std::memory_order_relaxed); }
    /// Processes pending window events. Returns false once the user closed the window.
    bool PollEvents();
    /// Asks for the same shutdown as closing the window. Callable from any thread; false when already requested.
    bool RequestClose() { return !close_requested.exchange(true); }
    /// Keyboard text entry for the system IME dialog; typed text shows in the title bar.
    void BeginTextInput(const std::string& initial, const std::string& prompt);
    /// 0 while typing, 1 confirmed (Enter), 2 cancelled (Escape); text is UTF-8.
    int PollTextInput(std::string& text);
    /// Player 1's right stick towards the cursor while the mouse aims and a character is in play, from the character's
    /// place in `world` or, without one, from the fixed origin; otherwise both bytes stay. `keys`: a right stick key is
    /// held. Callable from any thread.
    bool MouseAimStick(const AlnAimWorld* world, bool in_play, bool keys, u8& x, u8& y);
    /// The actions the mouse holds, one bit per AlnMouseActionId; none without mouse_enabled. Callable from any thread.
    u32 MouseButtons(bool in_play);

private:
    std::atomic<s32> width, height;
    std::atomic<bool> is_open{true};
    std::atomic<bool> close_requested{false};
    std::mutex text_mutex;
    bool text_requested{}, text_active{};
    int display_mode = -1; ///< applied AlnSettings display mode (window thread)
    struct PadActivity {
        AlnCursor::ControllerState state;
        AlnCursor::ControllerActivityFilter filter;
    };
    void ApplyDisplayMode(int mode);
    void ToggleBorderless();
    void UpdateFpsTitle();
    void UpdateDisplayRefresh();
    void UpdateCursor();
    void UpdateMouse();
    void FeedMouse(const SDL_Event& event);
    bool MouseBlocked() const;
    AlnMouseInput::State mouse_input;
    SDL_Cursor* crosshair{};                               ///< window thread, like the three below
    bool crosshair_shown{}, cursor_shown{true};
    float wheel_travel{};
    bool TrackControllerEvent(const SDL_Event& event);
    std::unordered_map<u32, PadActivity> pad_activity; ///< window thread
    AlnCursor::State cursor; ///< window thread
    void ReportMouseAim(const AlnAimWorld& world, const AlnMouseAim::Spot& origin);
    std::mutex mouse_mutex;                                ///< the two below
    std::optional<AlnMouseAim::Spot> mouse_spot;           ///< the cursor on the game's image
    std::optional<AlnMouseAim::Spot> mouse_origin_logged;  ///< the last place of the character in the log
    int mouse_origin_lines{};
    void RefreshTitle();
    std::chrono::steady_clock::time_point fps_started{};
    AlnFrameReport::Counters fps_counters{};
    double fps = -1.0;           ///< the game's frame rate shown in the title; negative: none
    double presented_fps = -1.0; ///< presents per second, repeats included; negative: none
    std::string title_shown;
    int text_state{};
    std::string text, text_prompt, base_title;
    void UpdateTextTitle();
    SDL_Window* window{};
    WindowSystemInfo window_info{};
};

} // namespace Frontend
