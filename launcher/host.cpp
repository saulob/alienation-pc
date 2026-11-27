#include "host.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
#endif

#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "backends/imgui_impl_sdl3.h"
#include "backends/imgui_impl_sdlrenderer3.h"
#include "aln_displays.h"
#include "launcher_renderer.h"
#include "startup_phase.h"

namespace aln {
namespace {

Rect ToRect(const SDL_Rect& rect) {
    return {rect.x, rect.y, rect.x + rect.w, rect.y + rect.h};
}

#ifdef _WIN32
bool PinModule(std::string_view name) {
    const std::wstring wide(name.begin(), name.end());
    // The system copy, so a dxgi.dll or d3d11.dll beside the executable is never pinned; SDL's by-name load reuses it.
    if (!LoadLibraryExW(wide.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        return false;
    }
    HMODULE pinned = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, wide.c_str(), &pinned) != 0;
}

int64_t ThreadCpuNs() {
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) {
        return -1;
    }
    const auto ticks = [](const FILETIME& time) {
        return (static_cast<int64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    return (ticks(kernel) + ticks(user)) * 100;
}
#else
bool PinModule(std::string_view) {
    return false;
}

int64_t ThreadCpuNs() {
    timespec time{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) != 0) {
        return -1;
    }
    return static_cast<int64_t>(time.tv_sec) * kNsPerSecond + time.tv_nsec;
}
#endif

int64_t NowNs() {
    return static_cast<int64_t>(SDL_GetTicksNS());
}

// The first module that could not be kept loaded; empty when all were.
std::string PinRendererModules(std::string_view renderer, int& pinned) {
    for (const std::string_view module : RendererModulesToPin(renderer)) {
        if (!PinModule(module)) {
            return std::string(module);
        }
        ++pinned;
    }
    return {};
}

#ifdef _WIN32
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

std::string SdlError() {
    const char* error = SDL_GetError();
    return error && *error ? error : "unknown error";
}

// Flushed at once: the next step may be a driver call that ends the process.
void LogLine(const std::string& line) {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
}

} // namespace

#ifdef _WIN32
void ShowNativeError(const std::string& title, const std::string& text) {
    const auto wide = [](const std::string& utf8) {
        const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
        std::wstring result(static_cast<size_t>(length > 0 ? length : 1), L'\0');
        if (length > 0) {
            MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, result.data(), length);
        }
        return result;
    };
    MessageBoxW(nullptr, wide(text).c_str(), wide(title).c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
}
#else
void ShowNativeError(const std::string& title, const std::string& text) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), text.c_str(), nullptr);
}
#endif

struct LauncherHost::Geometry {
    float scale = 1.0f;
    int x = SDL_WINDOWPOS_CENTERED, y = SDL_WINDOWPOS_CENTERED;
    int width = 0, height = 0;
};

// One renderer attempt on SDL. Everything it creates is owned by the host, which releases it after a failure.
class LauncherHost::AttemptSteps final : public RendererSteps {
public:
    AttemptSteps(LauncherHost& host, const HostOptions& options, const Geometry& geometry)
        : host_(host), options_(options), geometry_(geometry) {}

    std::string PinModules(std::string_view renderer) override {
        return PinRendererModules(renderer, host_.pinned_modules_);
    }

    bool OpenWindow() override {
        aln_startup_phase("launcher creating window");
        SDL_ClearError();
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, options_.title.c_str());
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, geometry_.x);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, geometry_.y);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, geometry_.width);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, geometry_.height);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
        host_.window_ = SDL_CreateWindowWithProperties(props);
        SDL_DestroyProperties(props);
        if (!host_.window_) {
            return false;
        }
        SDL_SetWindowMinimumSize(host_.window_, ScaledMinimum(options_.min_width, geometry_.scale, geometry_.width),
                                 ScaledMinimum(options_.min_height, geometry_.scale, geometry_.height));
        return true;
    }

    bool OpenRenderer(std::string_view renderer) override {
        aln_startup_phase("launcher creating renderer");
        const std::string driver(renderer);
        if (kWindows && renderer == kLauncherRendererSoftware) {
            // Keeps the window surface on GDI: an environment hint could otherwise put a Direct3D device behind it.
            SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0", SDL_HINT_OVERRIDE);
        }
        host_.renderer_ = SDL_CreateRenderer(host_.window_, driver.empty() ? nullptr : driver.c_str());
        if (!host_.renderer_) {
            return false;
        }
        const char* name = SDL_GetRendererName(host_.renderer_);
        host_.renderer_name_ = name ? name : "";
        return true;
    }

    bool CreateProbeTexture() override {
        host_.probe_texture_ =
            SDL_CreateTexture(host_.renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, kProbeSize, kProbeSize);
        return host_.probe_texture_ != nullptr;
    }

    bool UploadProbeTexture() override {
        std::vector<uint8_t> pixels(static_cast<size_t>(kProbeSize) * kProbeSize * 4, 0);
        for (size_t i = 3; i < pixels.size(); i += 4) {
            pixels[i] = 255;
        }
        return SDL_UpdateTexture(host_.probe_texture_, nullptr, pixels.data(), kProbeSize * 4) &&
               SDL_SetTextureBlendMode(host_.probe_texture_, SDL_BLENDMODE_BLEND);
    }

    bool ClearProbe() override {
        return SDL_SetRenderDrawColor(host_.renderer_, 0, 0, 0, 255) && SDL_RenderClear(host_.renderer_);
    }

    bool DrawProbe() override { return SDL_RenderTexture(host_.renderer_, host_.probe_texture_, nullptr, nullptr); }

    // SDL batches draw commands: a texture the device cannot use fails here at the latest.
    bool PresentProbe() override { return SDL_RenderPresent(host_.renderer_); }

    void DestroyProbeTexture() override {
        if (host_.probe_texture_) {
            SDL_DestroyTexture(host_.probe_texture_);
            host_.probe_texture_ = nullptr;
        }
    }

    void ConfigureVsync() override { host_.ConfigureVsync(); }

    bool CreateImGui() override {
        aln_startup_phase("launcher starting ImGui");
        IMGUI_CHECKVERSION();
        host_.imgui_ = ImGui::CreateContext();
        if (!host_.imgui_) {
            return false;
        }
        ImGui::SetCurrentContext(host_.imgui_);
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        return true;
    }

    bool InitImGuiPlatform() override {
        host_.imgui_platform_ = ImGui_ImplSDL3_InitForSDLRenderer(host_.window_, host_.renderer_);
        return host_.imgui_platform_;
    }

    bool InitImGuiRenderer() override {
        host_.imgui_renderer_ = ImGui_ImplSDLRenderer3_Init(host_.renderer_);
        return host_.imgui_renderer_;
    }

    std::string LastError() override { return SdlError(); }

private:
    static constexpr int kProbeSize = 256;
    LauncherHost& host_;
    const HostOptions& options_;
    const Geometry& geometry_;
};

bool LauncherHost::Fail(StartupFailure failure, const std::string& detail) {
    if (failure_text_.empty()) {
        failure_text_ = detail;
    }
    LogLine(StartupFailureLine(failure, failure == StartupFailure::kRenderer ? "no renderer drew a first frame" : detail));
    Close();
    return false;
}

bool LauncherHost::Open(const HostOptions& options) {
    failure_text_.clear();
    pinned_modules_ = 0;
    logical_size_ = {options.width, options.height, options.min_width, options.min_height};
    aln_startup_phase("launcher SDL video");
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        return Fail(StartupFailure::kSdlVideo, "SDL video: " + SdlError());
    }
    video_ = true;
    gamepad_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);

    aln_startup_phase("launcher listing displays");
    const std::vector<Display> displays = ListDisplays();
    if (displays.empty()) {
        return Fail(StartupFailure::kNoDisplay, "no display found");
    }
    const int count = static_cast<int>(displays.size());
    std::vector<Rect> usable;
    for (int i = 0; i < count; ++i) {
        const Display& display = displays[i];
        usable.push_back(ToRect(display.usable));
        std::printf("%s\n", DisplayLine(i + 1, count, display.primary, ToRect(display.bounds), usable.back(), display.scale).c_str());
    }

    const OpenPlacement placement = ChooseOpenPlacement(options.restore, usable);
    restored_ = placement.restore;
    const bool restore = placement.source == PlacementSource::kSaved;
    if (placement.source == PlacementSource::kOffscreen) {
        std::printf("%s\n", PlacementLine("rejected", 0, count, 0.0, options.restore->normal, options.restore->maximized,
                                          options.restore->fullscreen).c_str());
    }
    const Display* target = &displays.front();
    Geometry geometry;
    if (restore) {
        const Rect& normal = restored_->normal;
        const SDL_Point center{(normal.left + normal.right) / 2, (normal.top + normal.bottom) / 2};
        const SDL_DisplayID id = SDL_GetDisplayForPoint(&center);
        for (const Display& display : displays) {
            if (display.id == id) {
                target = &display;
            }
        }
        geometry.x = normal.left;
        geometry.y = normal.top;
        geometry.width = normal.width();
        geometry.height = normal.height();
    } else {
        geometry.x = SDL_WINDOWPOS_CENTERED_DISPLAY(target->id);
        geometry.y = SDL_WINDOWPOS_CENTERED_DISPLAY(target->id);
        ScaledWindowSize(options.width, options.height, *target, geometry.width, geometry.height);
    }
    geometry.scale = target->scale;

    request_ = ChooseLauncherRendererRequest(options.renderer_option, std::getenv(kLauncherRendererVariable), kWindows);
    if (!request_.valid) {
        std::printf("Launcher: %s has an unknown value, using the default renderer\n",
                    request_.source == "option" ? kLauncherRendererOption : kLauncherRendererVariable);
    }
    const std::vector<std::string_view> order = LauncherRendererOrder(kWindows, request_.name);
    LogLine(RendererRequestLine(request_, order));
    AttemptSteps steps(*this, options, geometry);
    const RendererSelection selection = SelectLauncherRenderer(
        order,
        [&](std::string_view name) {
            LogLine("Launcher: startup: renderer trying=" + AttemptLabel(name));
            std::optional<RendererFailure> failure = RunRendererAttempt(steps, name);
            LogLine(RendererAttemptLine({std::string(name), failure}));
            return failure;
        },
        [this] { ReleaseWindow(); });
    LogLine(RendererResultLine(selection));
    if (!selection.opened) {
        failure_text_ = RendererFailureText(selection);
        return Fail(StartupFailure::kRenderer, failure_text_);
    }
    std::printf("%s\n", RendererSelectedLine(renderer_name_, selection.fallback, pinned_modules_, request_.label(),
                                             request_.source).c_str());

    hidden_ = options.hidden;
    pacer_ = FramePacer(hidden_ ? 0 : kLauncherFrameNs);
    const bool maximized = restored_ && restored_->maximized;
    const bool fullscreen = restored_ && restored_->fullscreen;
    if (maximized) {
        SDL_MaximizeWindow(window_);
    }
    if (fullscreen) {
        SDL_SetWindowFullscreen(window_, true);
    }
    std::printf("Launcher: window %dx%d at %.2fx display scale, %s renderer\n", geometry.width, geometry.height,
                target->scale, SDL_GetRendererName(renderer_));
    int x = 0, y = 0;
    SDL_GetWindowPosition(window_, &x, &y);
    std::printf("%s\n", PlacementLine(OpenPlacementStage(placement.source), static_cast<int>(target - displays.data()) + 1,
                                      count, target->scale, {x, y, x + geometry.width, y + geometry.height}, maximized,
                                      fullscreen).c_str());
    return true;
}

void LauncherHost::LogPlacement(std::string_view stage, const WindowPlacement& placement) const {
    if (!video_) {
        return;
    }
    const std::vector<Display> displays = ListDisplays();
    const Rect& normal = placement.normal;
    const SDL_Point center{(normal.left + normal.right) / 2, (normal.top + normal.bottom) / 2};
    const SDL_DisplayID id = SDL_GetDisplayForPoint(&center);
    int index = 0;
    float scale = 0.0f;
    for (size_t i = 0; i < displays.size(); ++i) {
        if (displays[i].id == id) {
            index = static_cast<int>(i) + 1;
            scale = displays[i].scale;
        }
    }
    std::printf("%s\n", PlacementLine(stage, index, static_cast<int>(displays.size()), scale, normal, placement.maximized,
                                      placement.fullscreen).c_str());
}

// On a Windows GDI window the software renderer's VSync is only simulated by SDL, so it is turned off there and the
// frame cap alone paces the loop.
void LauncherHost::ConfigureVsync() {
    VsyncState state;
    state.requested = true;
    const bool set = SDL_SetRenderVSync(renderer_, 1);
    int value = 0;
    SDL_GetRenderVSync(renderer_, &value);
    const bool software = renderer_name_ == SDL_SOFTWARE_RENDERER;
    int surface_value = 0;
    const bool real = !software || (SDL_GetWindowSurfaceVSync(window_, &surface_value) && surface_value != 0);
    state.effective = set && value == 1 && real;
    if (set && !state.effective) {
        SDL_SetRenderVSync(renderer_, 0);
    }
    std::printf("%s\n", PacingModeLine(renderer_name_, state).c_str());
}

void LauncherHost::Show() {
    if (!window_ || hidden_) {
        return;
    }
    SDL_ShowWindow(window_);
    SDL_RaiseWindow(window_);
}

ImTextureID LauncherHost::CreateTexture(const uint8_t* rgba, int width, int height) {
    if (!renderer_ || !rgba || width <= 0 || height <= 0) {
        return ImTextureID{};
    }
    SDL_Texture* texture = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, width, height);
    if (!texture) {
        return ImTextureID{};
    }
    if (!SDL_UpdateTexture(texture, nullptr, rgba, width * 4)) {
        SDL_DestroyTexture(texture);
        return ImTextureID{};
    }
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    textures_.push_back(texture);
    return static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(texture));
}

void LauncherHost::DestroyTexture(ImTextureID texture) {
    SDL_Texture* sdl_texture = reinterpret_cast<SDL_Texture*>(static_cast<uintptr_t>(texture));
    const auto found = std::find(textures_.begin(), textures_.end(), sdl_texture);
    if (found != textures_.end()) {
        SDL_DestroyTexture(sdl_texture);
        textures_.erase(found);
    }
}

// Whatever a renderer attempt opened, newest first. Safe after a partial attempt and after Close.
void LauncherHost::ReleaseWindow() {
    for (SDL_Texture* texture : textures_) {
        SDL_DestroyTexture(texture);
    }
    textures_.clear();
    if (probe_texture_) {
        SDL_DestroyTexture(probe_texture_);
        probe_texture_ = nullptr;
    }
    if (imgui_) {
        ImGui::SetCurrentContext(imgui_);
        if (imgui_renderer_) {
            ImGui_ImplSDLRenderer3_Shutdown();
            imgui_renderer_ = false;
        }
        if (imgui_platform_) {
            ImGui_ImplSDL3_Shutdown();
            imgui_platform_ = false;
        }
        ImGui::DestroyContext(imgui_);
        imgui_ = nullptr;
    }
    aln_startup_phase("launcher destroying renderer");
    if (renderer_) {
        SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
    }
    aln_startup_phase("launcher destroying window");
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    renderer_name_.clear();
}

void LauncherHost::Close() {
    if (!video_) {
        return;
    }
    aln_startup_phase("launcher host closing");
    ReleaseWindow();
    aln_startup_phase("launcher SDL shutdown");
    if (video_ || gamepad_) {
        // Nothing else uses SDL yet: the game window thread starts it again from scratch.
        SDL_Quit();
        video_ = gamepad_ = false;
    }
    aln_startup_phase("launcher host closed");
}

void LauncherHost::NoteInput(const SDL_Event& event, bool imgui) {
    launcher::InputEvent kind;
    switch (event.type) {
    case SDL_EVENT_WINDOW_FOCUS_GAINED: kind = launcher::InputEvent::kFocus; break;
    case SDL_EVENT_MOUSE_MOTION: kind = launcher::InputEvent::kMotion; break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: kind = launcher::InputEvent::kButtonDown; break;
    case SDL_EVENT_MOUSE_BUTTON_UP: kind = launcher::InputEvent::kButtonUp; break;
    case SDL_EVENT_KEY_DOWN: kind = launcher::InputEvent::kKey; break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: kind = launcher::InputEvent::kGamepad; break;
    default: return;
    }
    trace_->Event(kind, event.common.timestamp / kNsPerMs, SDL_GetTicks(), imgui);
}

bool LauncherHost::PumpEvents() {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        const bool imgui = ImGui_ImplSDL3_ProcessEvent(&event);
        if (trace_ && !trace_->Done()) {
            NoteInput(event, imgui);
        }
        switch (event.type) {
        case SDL_EVENT_QUIT:
            quit_ = true;
            break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (event.window.windowID == SDL_GetWindowID(window_)) {
                quit_ = true;
            }
            break;
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
            if (event.window.windowID == SDL_GetWindowID(window_)) {
                UpdateMinimumSize();
            }
            break;
        case SDL_EVENT_KEY_DOWN:
            if (event.key.key == SDLK_F11 && !event.key.repeat) {
                SetFullscreen(!Fullscreen());
            }
            break;
        default:
            break;
        }
    }
    return !quit_;
}

// A window moved to a display of another scale gets the minimum it would have been opened with there.
void LauncherHost::UpdateMinimumSize() {
    const SDL_DisplayID id = SDL_GetDisplayForWindow(window_);
    for (const Display& display : ListDisplays()) {
        if (display.id == id) {
            int width = 0, height = 0;
            ScaledWindowSize(logical_size_.width, logical_size_.height, display, width, height);
            SDL_SetWindowMinimumSize(window_, ScaledMinimum(logical_size_.min_width, display.scale, width),
                                     ScaledMinimum(logical_size_.min_height, display.scale, height));
        }
    }
}

bool LauncherHost::Minimized() const {
    return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0;
}

bool LauncherHost::Focused() const {
    return window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

bool LauncherHost::WaitForFrame() {
    events_ns_ = 0;
    for (;;) {
        const int64_t pumping = NowNs();
        if (!PumpEvents()) {
            return false;
        }
        const int64_t polled = NowNs();
        events_ns_ += polled - pumping;
        if (Minimized()) {
            pacer_.Reset();
            monitor_.Reset();
            SDL_Delay(kMinimizedSleepMs);
            continue;
        }
        const FrameWait next = pacer_.Next(polled);
        if (next.draw) {
            return true;
        }
        SDL_DelayNS(static_cast<Uint64>(next.wait_ns));
        const int64_t waited = NowNs() - polled;
        monitor_.Waited(waited);
    }
}

void LauncherHost::NoteFrameDrawn(int64_t now_ns, const FrameTimes& times) {
    if (pacer_.interval_ns() > 0) {
        if (const std::optional<LoopSample> sample = monitor_.FrameDrawn(now_ns, times, ThreadCpuNs())) {
            if (sample->first) {
                std::printf("%s\n", LoopSampleLine(renderer_name_, *sample).c_str());
            }
            if (sample->excessive_rate) {
                std::printf("%s\n", ExcessiveRateLine(renderer_name_, *sample).c_str());
            }
            if (sample->present_stall) {
                std::printf("%s\n", PresentStallLine(renderer_name_, *sample).c_str());
            }
        }
    }
}

void LauncherHost::BeginFrame() {
    frame_begin_ns_ = NowNs();
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    const float scale = SDL_GetWindowDisplayScale(window_);
    ImGui::GetStyle().FontScaleDpi = scale > 0.0f ? scale : 1.0f;
    ImGui::NewFrame();
}

void LauncherHost::EndFrame(const ImVec4& clear, const char* capture_path) {
    const int64_t submitting = NowNs();
    ImGui::Render();
    const ImGuiIO& io = ImGui::GetIO();
    SDL_SetRenderScale(renderer_, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
    SDL_SetRenderDrawColorFloat(renderer_, clear.x, clear.y, clear.z, 1.0f);
    SDL_RenderClear(renderer_);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
    if (capture_path) {
        if (SDL_Surface* frame = SDL_RenderReadPixels(renderer_, nullptr)) {
            SDL_SavePNG(frame, capture_path);
            SDL_DestroySurface(frame);
        }
    }
    const int64_t presenting = NowNs();
    SDL_RenderPresent(renderer_);
    const int64_t presented = NowNs();
    NoteFrameDrawn(presented, {submitting - frame_begin_ns_, presenting - submitting, presented - presenting});
}

bool LauncherHost::Fullscreen() const {
    return (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
}

void LauncherHost::SetFullscreen(bool fullscreen) {
    SDL_SetWindowFullscreen(window_, fullscreen);
    // X11 and Wayland apply it later; a frame in between could record the fullscreen size as the window's own.
    SDL_SyncWindow(window_);
}

std::optional<WindowState> LauncherHost::State() const {
    if (!window_) {
        return std::nullopt;
    }
    int x = 0, y = 0, width = 0, height = 0;
    SDL_GetWindowPosition(window_, &x, &y);
    SDL_GetWindowSize(window_, &width, &height);
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    return WindowState{{x, y, x + width, y + height}, (flags & SDL_WINDOW_MAXIMIZED) != 0,
                       (flags & SDL_WINDOW_MINIMIZED) != 0};
}

} // namespace aln
