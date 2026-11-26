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

bool PinRendererModules(std::string_view renderer, int& pinned) {
    for (const std::string_view module : RendererModulesToPin(renderer)) {
        if (!PinModule(module)) {
            std::printf("Launcher: cannot keep %.*s loaded, skipping the %.*s renderer\n", int(module.size()), module.data(),
                        int(renderer.size()), renderer.data());
            return false;
        }
        ++pinned;
    }
    return true;
}

#ifdef _WIN32
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

SDL_Renderer* CreateLauncherRenderer(SDL_Window* window, const RendererRequest& request, bool& fallback, int& pinned) {
    const auto pin = [&pinned](std::string_view name) { return PinRendererModules(name, pinned); };
    const auto create = [window](std::string_view name) -> SDL_Renderer* {
        const std::string driver(name);
        if (kWindows && name == kLauncherRendererSoftware) {
            // Keeps the window surface on GDI: an environment hint could otherwise put a Direct3D device behind it.
            SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0", SDL_HINT_OVERRIDE);
        }
        SDL_Renderer* renderer = SDL_CreateRenderer(window, driver.empty() ? nullptr : driver.c_str());
        if (!renderer) {
            std::printf("Launcher: no %s renderer (%s)\n", driver.empty() ? "accelerated" : driver.c_str(), SDL_GetError());
        }
        return renderer;
    };
    return CreateFirstRenderer<SDL_Renderer>(LauncherRendererOrder(kWindows, request.name), pin, create, fallback);
}

} // namespace

bool LauncherHost::Open(const HostOptions& options) {
    aln_startup_phase("launcher SDL video");
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        std::printf("Launcher: SDL video failed: %s\n", SDL_GetError());
        return false;
    }
    video_ = true;
    gamepad_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);

    aln_startup_phase("launcher listing displays");
    const std::vector<Display> displays = ListDisplays();
    if (displays.empty()) {
        std::printf("Launcher: no display found\n");
        Close();
        return false;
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
    int x = SDL_WINDOWPOS_CENTERED, y = SDL_WINDOWPOS_CENTERED;
    int width = 0, height = 0;
    if (restore) {
        const Rect& normal = restored_->normal;
        const SDL_Point center{(normal.left + normal.right) / 2, (normal.top + normal.bottom) / 2};
        const SDL_DisplayID id = SDL_GetDisplayForPoint(&center);
        for (const Display& display : displays) {
            if (display.id == id) {
                target = &display;
            }
        }
        x = normal.left;
        y = normal.top;
        width = normal.width();
        height = normal.height();
    } else {
        x = SDL_WINDOWPOS_CENTERED_DISPLAY(target->id);
        y = SDL_WINDOWPOS_CENTERED_DISPLAY(target->id);
        ScaledWindowSize(options.width, options.height, *target, width, height);
    }

    aln_startup_phase("launcher creating window");
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, options.title.c_str());
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, x);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, y);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
    window_ = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!window_) {
        std::printf("Launcher: cannot create the window: %s\n", SDL_GetError());
        Close();
        return false;
    }
    SDL_SetWindowMinimumSize(window_, ScaledMinimum(options.min_width, target->scale, width),
                             ScaledMinimum(options.min_height, target->scale, height));

    aln_startup_phase("launcher creating renderer");
    const RendererRequest request = ParseLauncherRendererRequest(std::getenv(kLauncherRendererVariable), kWindows);
    if (!request.valid) {
        std::printf("Launcher: %s has an unknown value, using the default renderer\n", kLauncherRendererVariable);
    } else if (request.experimental()) {
        std::printf("Launcher: experimental %s renderer requested by %s\n", std::string(request.name).c_str(),
                    kLauncherRendererVariable);
    }
    bool fallback = false;
    int pinned = 0;
    renderer_ = CreateLauncherRenderer(window_, request, fallback, pinned);
    if (!renderer_) {
        std::printf("Launcher: cannot create a renderer: %s\n", SDL_GetError());
        Close();
        return false;
    }
    renderer_name_ = SDL_GetRendererName(renderer_);
    std::printf("%s\n",
                RendererSelectedLine(renderer_name_, fallback, pinned, request.label(), request.experimental()).c_str());
    ConfigureVsync();

    aln_startup_phase("launcher starting ImGui");
    IMGUI_CHECKVERSION();
    imgui_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
    ImGui_ImplSDLRenderer3_Init(renderer_);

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
    std::printf("Launcher: window %dx%d at %.2fx display scale, %s renderer\n", width, height, target->scale,
                SDL_GetRendererName(renderer_));
    SDL_GetWindowPosition(window_, &x, &y);
    std::printf("%s\n", PlacementLine(OpenPlacementStage(placement.source), static_cast<int>(target - displays.data()) + 1,
                                      count, target->scale, {x, y, x + width, y + height}, maximized, fullscreen).c_str());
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

void LauncherHost::Close() {
    if (!video_) {
        return;
    }
    aln_startup_phase("launcher host closing");
    for (SDL_Texture* texture : textures_) {
        SDL_DestroyTexture(texture);
    }
    textures_.clear();
    if (imgui_) {
        ImGui_ImplSDLRenderer3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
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
    aln_startup_phase("launcher SDL shutdown");
    if (video_ || gamepad_) {
        // Nothing else uses SDL yet: the game window thread starts it again from scratch.
        SDL_Quit();
        video_ = gamepad_ = false;
    }
    aln_startup_phase("launcher host closed");
}

bool LauncherHost::PumpEvents() {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        ImGui_ImplSDL3_ProcessEvent(&event);
        switch (event.type) {
        case SDL_EVENT_QUIT:
            quit_ = true;
            break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (event.window.windowID == SDL_GetWindowID(window_)) {
                quit_ = true;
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

bool LauncherHost::Minimized() const {
    return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0;
}

bool LauncherHost::WaitForFrame() {
    for (;;) {
        if (!PumpEvents()) {
            return false;
        }
        const int64_t polled = NowNs();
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
