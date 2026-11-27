// The launcher's window: SDL3, an SDL renderer and Dear ImGui. It exists only until Play or Quit, before the loader
// creates the game window and its Vulkan presenter, so only one SDL window and one ImGui context are alive at a time.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "frame_pacer.h"
#include "launcher_renderer.h"
#include "placement.h"
#include "startup_timing.h"

struct SDL_Renderer;
struct SDL_Texture;
struct SDL_Window;
union SDL_Event;

namespace aln {

struct HostOptions {
    std::string title;
    int width = 1280;  // logical, scaled by the display's content scale
    int height = 720;
    int min_width = 900;
    int min_height = 560;
    std::optional<WindowPlacement> restore;  // its rectangle is used when it lies on a display
    bool hidden = false;                     // page screenshots without showing the window
    const char* renderer_option = nullptr;   // --launcher-renderer; never saved
};

// A message box of the system itself, for when no launcher window can be drawn.
void ShowNativeError(const std::string& title, const std::string& text);

class LauncherHost {
public:
    LauncherHost() = default;
    ~LauncherHost() { Close(); }
    LauncherHost(const LauncherHost&) = delete;
    LauncherHost& operator=(const LauncherHost&) = delete;

    // False when no renderer could draw a first frame; nothing is left open then and FailureText says why.
    bool Open(const HostOptions& options);
    const std::string& FailureText() const { return failure_text_; }
    const RendererRequest& Request() const { return request_; }
    // Shows the window once its first frame has been drawn. Does nothing when it was opened hidden.
    void Show();
    void Close();

    // Handles the window's events (F11 switches the launcher's own fullscreen) and sleeps until the next frame is due, at
    // most 60 per second; a hidden window is not limited. False once the window was closed.
    bool WaitForFrame();
    // Of the last WaitForFrame, the time spent handling window events rather than waiting for the frame's turn.
    int64_t LastEventsNs() const { return events_ns_; }
    bool Focused() const;
    // Receives the first input events of each kind; nullptr stops it.
    void TraceInput(launcher::InteractionTrace* trace) { trace_ = trace; }

    // Between these two the caller draws the launcher with ImGui. A capture path saves the frame as a PNG.
    void BeginFrame();
    void EndFrame(const ImVec4& clear, const char* capture_path = nullptr);

    bool Fullscreen() const;
    void SetFullscreen(bool fullscreen);
    std::optional<WindowState> State() const;

    // A picture for ImGui to draw (RGBA8, width * height * 4 bytes). The host owns it until Close; 0 when it could not be made.
    ImTextureID CreateTexture(const uint8_t* rgba, int width, int height);
    void DestroyTexture(ImTextureID texture);

    // The saved placement the window was opened with; its rectangle is empty when it no longer lay on a display.
    const std::optional<WindowPlacement>& Restored() const { return restored_; }
    // One "Launcher placement:" line for the placement, with the display that holds its rectangle.
    void LogPlacement(std::string_view stage, const WindowPlacement& placement) const;

private:
    struct Geometry;
    class AttemptSteps;
    friend class AttemptSteps;

    bool Fail(StartupFailure failure, const std::string& detail);
    void ReleaseWindow();
    bool PumpEvents();
    void NoteInput(const SDL_Event& event, bool imgui);
    void UpdateMinimumSize();
    bool Minimized() const;
    void ConfigureVsync();
    void NoteFrameDrawn(int64_t now_ns, const FrameTimes& times);

    std::optional<WindowPlacement> restored_;
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* probe_texture_ = nullptr;
    ImGuiContext* imgui_ = nullptr;
    bool imgui_platform_ = false;
    bool imgui_renderer_ = false;
    std::vector<SDL_Texture*> textures_;
    RendererRequest request_;
    int pinned_modules_ = 0;
    std::string failure_text_;
    struct LogicalSize {
        int width = 0, height = 0, min_width = 0, min_height = 0;
    } logical_size_;
    bool video_ = false;
    bool gamepad_ = false;
    bool hidden_ = false;
    bool quit_ = false;
    FramePacer pacer_;
    LoopMonitor monitor_;
    std::string renderer_name_;
    int64_t frame_begin_ns_ = 0;
    int64_t events_ns_ = 0;
    launcher::InteractionTrace* trace_ = nullptr;
};

} // namespace aln
