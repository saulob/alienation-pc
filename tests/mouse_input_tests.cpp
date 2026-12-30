// The mouse, the keyboard and virtual controllers from SDL's events to what the game reads from its pads, through the real
// window, F1 menu and pad code (switched copies). SDL runs its dummy video driver: no window on screen, no real cursor and
// no device. The clock and the display are the test's.
#include "mutant_switch.h"

#define ALN_MOUSE_DESKTOP
#include "mouse_desktop.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <new>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "aln_accent.h"
#include "aln_overlay.h"
#include "aln_options_menu.h"
#include "aln_options_ui.h"
#include "aln_present.h"
#include "aln_settings.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_vulkan.h"
#ifdef _WIN32
#include "imgui_impl_gles3.h"
#include "video_core/renderer_opengl/gl_angle.h"
#endif
#include "sdl_window.h"
#include "common/assert.h"
#include "common/logging/log.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

#include "aln_aim_world.h"
#include "aln_cheats.h"
#include "aln_keys.h"
#include "drawn_text.h"
#include "game_buttons.h"
#include "aln_pad_axes.h"
#include "runtime_cheats.h"
#include "test_temp_dir.h"

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE
std::mutex Vulkan::Scheduler::submit_mutex;

#if defined(__x86_64__)
#define GUEST_ABI __attribute__((sysv_abi))
#endif

// ---- The test's desktop ----

namespace {
struct Desktop {
    Uint64 now = 100000;
    float density = 1.0f, scale = 1.0f;
    bool cursor_shown = true, crosshair = false;
    int crosshair_token = 0;
};
Desktop g_desk;

struct Game {
    bool playing = true;
    bool camera = false;
    AlnAimWorld world{};
    int ground_resets = 0;
};
Game g_game;
Frontend::WindowSDL* g_window = nullptr;
std::atomic<long> g_allocations{0};
} // namespace

void* operator new(std::size_t size) {
    ++g_allocations;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc{};
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

extern "C" {
Uint64 desk_ticks(void) { return g_desk.now; }
void desk_time(struct timespec* t) {
    t->tv_sec = static_cast<time_t>(g_desk.now / 1000);
    t->tv_nsec = static_cast<long>(g_desk.now % 1000) * 1000000L;
}
int mutant_on(const char* id) { return MutantOn(id) ? 1 : 0; }
SDL_Window* desk_create_window(SDL_PropertiesID props) {
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, false);
    return SDL_CreateWindowWithProperties(props);
}
const char* desk_video_driver(void) { return "x11"; }
float desk_pixel_density(SDL_Window*) { return g_desk.density; }
float desk_display_scale(SDL_Window*) { return g_desk.scale; }
bool desk_size_in_pixels(SDL_Window* window, int* w, int* h) {
    int width = 0, height = 0;
    const bool ok = SDL_GetWindowSize(window, &width, &height);
    *w = static_cast<int>(std::lround(width * g_desk.density));
    *h = static_cast<int>(std::lround(height * g_desk.density));
    return ok;
}
SDL_Cursor* desk_create_cursor(SDL_SystemCursor) { return reinterpret_cast<SDL_Cursor*>(&g_desk.crosshair_token); }
bool desk_set_cursor(SDL_Cursor* cursor) {
    g_desk.crosshair = cursor == reinterpret_cast<SDL_Cursor*>(&g_desk.crosshair_token);
    return true;
}
SDL_Cursor* desk_default_cursor(void) { return nullptr; }
void desk_destroy_cursor(SDL_Cursor*) {}
bool desk_show_cursor(void) { return g_desk.cursor_shown = true; }
bool desk_hide_cursor(void) {
    g_desk.cursor_shown = false;
    return true;
}

// What gpu/shim/alngpu.cpp exports to the pad code.
int alngpu_overlay_captures_input(void) { return AlnOverlay::CapturesInput() ? 1 : 0; }
int alngpu_window_unfocused(void) { return AlnOverlay::WindowUnfocused() ? 1 : 0; }
int alngpu_session_always_focused(void) { return AlnPresent::SessionAlwaysFocused() ? 1 : 0; }
uint32_t alngpu_options_shortcut_buttons(void) { return aln_options_shortcut(AlnSettings::Get().options_shortcut)->buttons; }
int alngpu_visual_diag_key(void) { return AlnSettings::Get().visual_diag_key; }
int alngpu_mouse_enabled(void) { return AlnSettings::Get().mouse_enabled ? 1 : 0; }
int alngpu_mouse_aim_stick(const AlnAimWorld* world, int in_play, int keys, uint8_t* x, uint8_t* y) {
    return g_window && g_window->MouseAimStick(world, in_play != 0, keys != 0, *x, *y) ? 1 : 0;
}
uint32_t alngpu_mouse_buttons(int in_play) { return g_window ? g_window->MouseButtons(in_play != 0) : 0; }
void alngpu_choice_set_input(uint32_t (*buttons)(void)) { AlnOverlay::SetChoiceInput(buttons); }
int alngpu_latency_trace_enabled(void) { return 0; }
uint64_t alngpu_latency_press_ns(void) { return 0; }

// The game's side of the pad code.
int aim_in_play(void) { return g_game.playing ? 1 : 0; }
int aim_world_read(AlnAimWorld* out) {
    if (!g_game.playing || !g_game.camera) return 0;
    *out = g_game.world;
    return 1;
}
int script_noclip_request_ground_reset(void) {
    ++g_game.ground_resets;
    return 0;
}
void runtime_log_flush(void) {}
const char* runtime_symbol(const char* nid) { return nid; }
struct RuntimeExportRow {
    const char* name;
    void* function;
};
uintptr_t runtime_lookup(const RuntimeExportRow* table, size_t count, const char* nid) {
    for (size_t i = 0; i < count; ++i)
        if (!std::strcmp(nid, table[i].name)) return reinterpret_cast<uintptr_t>(table[i].function);
    return 0;
}
uintptr_t runtime_pad_resolve(const char* name);
uintptr_t runtime_users_resolve(const char* name);
void runtime_pad_set_settings(const char* settings_file);
}

bool Common::Log::ShouldLog(spdlog::level) { return false; }
void Common::Log::Write(std::string_view, spdlog::level, const char*, int, const char*, std::string&&) {}
void unreachable_impl() { std::abort(); }
#ifdef _WIN32
void OpenGL::RequestAngleDirect3D11() {}
void OpenGL::ExitAngleUnavailable(const char*) { std::abort(); }
#endif

// ---- ImGui without a renderer ----

namespace {
void TakeTextures(ImDrawData* data) {
    if (!data->Textures) return;
    for (ImTextureData* texture : *data->Textures) {
        if (texture->Status == ImTextureStatus_WantCreate || texture->Status == ImTextureStatus_WantUpdates) {
            texture->SetTexID(ImTextureID(1));
            texture->SetStatus(ImTextureStatus_OK);
        } else if (texture->Status == ImTextureStatus_WantDestroy) {
            texture->SetTexID(ImTextureID_Invalid);
            texture->SetStatus(ImTextureStatus_Destroyed);
        }
    }
}

struct Item {
    ImGuiID id = 0;
    std::string label, window;
    ImRect box;
};
std::vector<Item> g_items;
std::vector<Item> g_items_drawn;
} // namespace

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* context, ImGuiID id, const ImRect& box, const ImGuiLastItemData*) {
    g_items.push_back({id, {}, context->CurrentWindow ? context->CurrentWindow->Name : "", box});
}
void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags) {
    for (auto item = g_items.rbegin(); item != g_items.rend(); ++item) {
        if (item->id == id) {
            item->label = label ? label : "";
            return;
        }
    }
}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return ""; }

bool ImGui_ImplOpenGL3_Init(const char*) {
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    GImGui->TestEngineHookItems = true;
    return true;
}
void ImGui_ImplOpenGL3_NewFrame() { g_items.clear(); }
void ImGui_ImplOpenGL3_RenderDrawData(ImDrawData* data) {
    TakeTextures(data);
    g_items_drawn = g_items;
}
#ifdef _WIN32
bool InitImGuiGles3() { return false; }
void ImGuiGles3NewFrame() {}
void ImGuiGles3RenderDrawData(ImDrawData*) {}
#endif
bool ImGui_ImplVulkan_Init(ImGui_ImplVulkan_InitInfo*) { return false; }
void ImGui_ImplVulkan_NewFrame() {}
void ImGui_ImplVulkan_RenderDrawData(ImDrawData*, VkCommandBuffer, VkPipeline) {}
bool ImGui_ImplVulkan_LoadFunctions(uint32_t, PFN_vkVoidFunction (*)(const char*, void*), void*) { return false; }

namespace {

// ---- What the game reads ----

constexpr uint32_t kL3 = 0x2, kR3 = 0x4, kOptions = 0x8, kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80, kL2 = 0x100,
                   kR2 = 0x200, kL1 = 0x400, kR1 = 0x800, kTriangle = 0x1000, kCircle = 0x2000, kCross = 0x4000,
                   kSquare = 0x8000, kTouchpad = 0x100000;
// The PS4 button of each action a mouse input can take, in the saved names' order.
constexpr struct {
    const char* name;
    uint32_t button;
} kActions[] = {{"none", 0},          {"cross", kCross},          {"circle", kCircle},           {"square", kSquare},
                {"triangle", kTriangle}, {"l1", kL1},             {"r1", kR1},                   {"l2", kL2},
                {"r2", kR2},          {"l3", kL3},                {"r3", kR3},                   {"options", kOptions},
                {"touchpad", kTouchpad}, {"touchpad_right", kTouchpad}, {"up", kUp},             {"down", kDown},
                {"left", kLeft},      {"right", kRight}};

struct Pad {
    uint32_t buttons = 0;
    uint8_t lx = 128, ly = 128, rx = 128, ry = 128, l2 = 0, r2 = 0;
    uint8_t touches = 0;
    uint16_t touch_x = 0;
    uint8_t connected = 0;
    bool operator==(const Pad&) const = default;
};

std::string Text(const Pad& pad) {
    char text[160];
    std::snprintf(text, sizeof(text), "buttons %x, sticks %d,%d %d,%d, triggers %d %d, touch %d at %d", pad.buttons, pad.lx,
                  pad.ly, pad.rx, pad.ry, pad.l2, pad.r2, pad.touches, pad.touch_x);
    return text;
}

bool ReadState(int handle, uint8_t (&state)[120]) {
    typedef int32_t(GUEST_ABI * Read)(int32_t, uint8_t*);
    static const auto read = reinterpret_cast<Read>(runtime_pad_resolve("scePadReadState"));
    return read(handle, state) == 0;
}

Pad ReadPad(int handle) {
    alignas(8) uint8_t state[120] = {};
    if (!ReadState(handle, state)) return {}; // that player has not joined
    Pad pad;
    std::memcpy(&pad.buttons, state, 4);
    pad.lx = state[4], pad.ly = state[5], pad.rx = state[6], pad.ry = state[7], pad.l2 = state[8], pad.r2 = state[9];
    pad.touches = state[0x34];
    std::memcpy(&pad.touch_x, state + 0x3c, 2);
    pad.connected = state[0x4c];
    return pad;
}

enum class Aim { Centre, Right, Left, Up, Down };
bool Aims(const Pad& pad, Aim aim) {
    const int x = pad.rx - 128, y = pad.ry - 128;
    switch (aim) {
    case Aim::Centre: return x == 0 && y == 0;
    case Aim::Right: return x > 100 && std::abs(y) < 30;
    case Aim::Left: return x < -100 && std::abs(y) < 30;
    case Aim::Up: return y < -100 && std::abs(x) < 30;
    case Aim::Down: return y > 100 && std::abs(x) < 30;
    }
    return false;
}

// ---- The player's side ----

constexpr int kPads = 4;

class Stage {
public:
    explicit Stage(const std::filesystem::path& settings_file) : settings_file_(settings_file) {}

    void Start() {
        std::ofstream(settings_file_, std::ios::binary) << "mouse_enabled = 1\n";
        AlnSettings::Load(settings_file_.string());
        runtime_pad_set_settings(settings_file_.string().c_str());
        window_ = std::make_unique<Frontend::WindowSDL>(1280, 720, "Mouse input tests", Frontend::GraphicsApi::Vulkan);
        g_window = window_.get();
        AlnOverlay::InitOpenGL();
        AlnOptionsUi::Reset();
        typedef int32_t(GUEST_ABI * Init)();
        reinterpret_cast<Init>(runtime_users_resolve("sceUserServiceInitialize"))();
        reinterpret_cast<Init>(runtime_pad_resolve("scePadInit"))();
        Open(1);
        Reset();
        if (!seen_[0].connected) throw std::runtime_error("Player 1's pad did not open");
    }

    void Stop() {
        g_window = nullptr;
        window_.reset();
        if (other_) SDL_DestroyWindow(other_);
    }

    void Reset() {
        for (Virtual& pad : pads_) Unplug(pad);
        if (AlnOverlay::CapturesInput()) CloseMenu();
        ShowGame();
        if (SDL_GetWindowFlags(Sdl()) & SDL_WINDOW_FULLSCREEN) Tap(SDL_SCANCODE_F11);
        auto& settings = AlnSettings::Get();
        settings.mouse_enabled = true;
        for (int i = 0; i < ALN_MOUSE_INPUTS; ++i) settings.mouse_bind[i] = aln_mouse_input_defaults[i];
        settings.presentation = 0;
        settings.image_width = 1920;
        settings.image_height = 1080;
        settings.display_mode = 0;
        g_desk.density = g_desk.scale = 1.0f;
        g_game = {};
        ReleaseKeys();
        for (const Uint8 button : {SDL_BUTTON_LEFT, SDL_BUTTON_RIGHT, SDL_BUTTON_MIDDLE, SDL_BUTTON_X1, SDL_BUTTON_X2})
            Button(button, false);
        Size(1280, 720);
        // Off and on again forgets every earlier press and who aimed last.
        settings.mouse_enabled = false;
        Frame();
        settings.mouse_enabled = true;
        Place(0.5f, 0.5f);
        Wait(700);
    }

    // One frame of the game: the window's events, the overlay, then the pads.
    const Pad& Frame(int ms = 16) {
        g_desk.now += static_cast<Uint64>(ms);
        if (!window_->PollEvents()) throw std::runtime_error("the window closed");
        int w = 0, h = 0;
        desk_size_in_pixels(Sdl(), &w, &h);
        AlnOverlay::RenderOpenGL(static_cast<u32>(w), static_cast<u32>(h));
        for (int n = 1; n <= kPads; ++n) seen_[static_cast<size_t>(n - 1)] = ReadPad(n);
        return seen_[0];
    }
    /// A frame with several steps of the game: the window and the overlay once, the pads in every step.
    std::vector<std::array<Pad, kPads>> Steps(int steps) {
        std::vector<std::array<Pad, kPads>> read;
        Frame(steps * 16);
        read.push_back(seen_);
        for (int step = 1; step < steps; ++step) {
            for (int n = 1; n <= kPads; ++n) seen_[static_cast<size_t>(n - 1)] = ReadPad(n);
            read.push_back(seen_);
        }
        return read;
    }
    const Pad& Wait(int ms) {
        for (int at = 0; at < ms; at += 16) Frame();
        return seen_[0];
    }
    const Pad& Player(int n) const { return seen_[static_cast<size_t>(n - 1)]; }
    SDL_Window* Sdl() const { return window_->GetSDLWindow(); }
    Frontend::WindowSDL& Window() { return *window_; }

    // The mouse, in shares of the window. A place of its own frame, like a hand's movement.
    void Place(float across, float down) {
        int w = 0, h = 0;
        SDL_GetWindowSize(Sdl(), &w, &h);
        SDL_WarpMouseInWindow(Sdl(), across * static_cast<float>(w), down * static_cast<float>(h));
        Frame();
    }
    void Move(float across, float down) {
        Place((across + 0.5f) / 2.0f, (down + 0.5f) / 2.0f);
        Place(across, down);
    }
    void Point(Aim aim) {
        switch (aim) {
        case Aim::Right: return Move(0.9f, 0.5f);
        case Aim::Left: return Move(0.1f, 0.5f);
        case Aim::Up: return Move(0.5f, 0.05f);
        case Aim::Down: return Move(0.5f, 0.95f);
        case Aim::Centre: return Move(0.5f, 0.5f);
        }
    }
    void Button(Uint8 button, bool down, SDL_MouseID which = 1) {
        SDL_Event event{};
        event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = SDL_GetWindowID(Sdl());
        event.button.which = which;
        event.button.button = button;
        event.button.down = down;
        event.button.clicks = 1;
        SDL_GetMouseState(&event.button.x, &event.button.y);
        SDL_PushEvent(&event);
    }
    void Wheel(float y, SDL_MouseWheelDirection direction = SDL_MOUSEWHEEL_NORMAL) {
        SDL_Event event{};
        event.type = SDL_EVENT_MOUSE_WHEEL;
        event.wheel.windowID = SDL_GetWindowID(Sdl());
        event.wheel.which = 1;
        event.wheel.y = y;
        event.wheel.direction = direction;
        SDL_PushEvent(&event);
    }

    void Key(SDL_Scancode code, bool down) {
        const_cast<bool*>(SDL_GetKeyboardState(nullptr))[code] = down;
        SDL_Event event{};
        event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        event.key.windowID = SDL_GetWindowID(Sdl());
        event.key.scancode = code;
        event.key.key = SDL_GetKeyFromScancode(code, SDL_KMOD_NONE, false);
        event.key.down = down;
        SDL_PushEvent(&event);
    }
    void Tap(SDL_Scancode code) {
        Key(code, true);
        Frame();
        Key(code, false);
        Frame();
    }
    void ReleaseKeys() {
        auto* keys = const_cast<bool*>(SDL_GetKeyboardState(nullptr));
        std::fill(keys, keys + SDL_SCANCODE_COUNT, false);
    }

    void Plug(int n) {
        Virtual& pad = pads_[static_cast<size_t>(n)];
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.vendor_id = 0x054c;
        desc.product_id = static_cast<Uint16>(0x0100 + ++plugged_);
        const std::string name = "Virtual pad " + std::to_string(n + 1);
        desc.name = name.c_str();
        pad.id = SDL_AttachVirtualJoystick(&desc);
        pad.joystick = pad.id ? SDL_OpenJoystick(pad.id) : nullptr;
        if (!pad.joystick) throw std::runtime_error(std::string("no virtual pad: ") + SDL_GetError());
        plugged_in_ = std::max(plugged_in_, n + 1);
        SDL_SetJoystickVirtualAxis(pad.joystick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_MIN_SINT16);
        SDL_SetJoystickVirtualAxis(pad.joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_MIN_SINT16);
        Wait(300);
        for (; opened_ < plugged_in_; ++opened_) Open(opened_ + 1);
        Frame();
    }
    void Unplug(int n) {
        Unplug(pads_[static_cast<size_t>(n)]);
        Wait(300);
    }
    void Press(int n, SDL_GamepadButton button, bool down) {
        SDL_SetJoystickVirtualButton(pads_[static_cast<size_t>(n)].joystick, button, down);
        SDL_UpdateJoysticks();
    }
    void Stick(int n, SDL_GamepadAxis x_axis, int x, int y) {
        SDL_Joystick* joystick = pads_[static_cast<size_t>(n)].joystick;
        SDL_SetJoystickVirtualAxis(joystick, x_axis, static_cast<Sint16>(x));
        SDL_SetJoystickVirtualAxis(joystick, x_axis + 1, static_cast<Sint16>(y));
        SDL_UpdateJoysticks();
    }
    void RightStick(int n, int x, int y) { Stick(n, SDL_GAMEPAD_AXIS_RIGHTX, x, y); }
    // `amount` from 0 to 1; a virtual trigger's axis starts at the lowest value.
    void Trigger(int n, bool right, double amount) {
        SDL_SetJoystickVirtualAxis(pads_[static_cast<size_t>(n)].joystick,
                                   right ? SDL_GAMEPAD_AXIS_RIGHT_TRIGGER : SDL_GAMEPAD_AXIS_LEFT_TRIGGER,
                                   static_cast<Sint16>(std::lround(amount * 65535.0) - 32768));
        SDL_UpdateJoysticks();
    }
    bool Plugged(int n) const { return pads_[static_cast<size_t>(n)].joystick != nullptr; }

    // Another program's window takes the keyboard, as Alt+Tab does; SDL drops the focus itself.
    void SwitchAway() {
        if (!other_) {
            other_ = SDL_CreateWindow("Another program", 320, 200, SDL_WINDOW_HIDDEN);
            if (!other_) throw std::runtime_error("no second window");
            // Another program's events are not the game's.
            SDL_SetEventFilter([](void* other, SDL_Event* event) {
                return SDL_GetWindowFromEvent(event) != static_cast<SDL_Window*>(other);
            }, other_);
        }
        SDL_ShowWindow(other_);
        Frame();
    }
    void ShowGame() {
        if (SDL_GetWindowFlags(Sdl()) & SDL_WINDOW_INPUT_FOCUS) return;
        if (other_) SDL_HideWindow(other_);
        SDL_HideWindow(Sdl());
        SDL_ShowWindow(Sdl());
        Frame();
    }
    void Minimise() {
        SDL_HideWindow(Sdl());
        PushWindow(SDL_EVENT_WINDOW_MINIMIZED);
        Frame();
    }
    void Restore() {
        PushWindow(SDL_EVENT_WINDOW_RESTORED);
        ShowGame();
        Frame();
    }
    void PushWindow(SDL_EventType type, int data1 = 0, int data2 = 0) {
        SDL_Event event{};
        event.type = type;
        event.window.windowID = SDL_GetWindowID(Sdl());
        event.window.data1 = data1;
        event.window.data2 = data2;
        SDL_PushEvent(&event);
    }
    void Size(int w, int h) {
        SDL_SetWindowSize(Sdl(), w, h);
        SDL_SyncWindow(Sdl());
        Frame();
    }

    void OpenMenu() { Tap(SDL_SCANCODE_F1); }
    void CloseMenu() {
        Key(SDL_SCANCODE_F1, true);
        Frame();
        Key(SDL_SCANCODE_F1, false);
        for (int i = 0; i < 2000 && AlnOverlay::CapturesInput(); ++i) Frame(i % 8 == 0);
        if (AlnOverlay::CapturesInput()) throw std::runtime_error("the F1 menu did not close");
    }

    std::string SettingsFile() const { return settings_file_.string(); }
    std::string Saved() const {
        std::ifstream file(settings_file_, std::ios::binary);
        std::ostringstream text;
        text << file.rdbuf();
        return text.str();
    }

    std::string Is(const char* when, uint32_t buttons, Aim aim) const {
        const Pad& pad = seen_[0];
        if (pad.buttons == buttons && Aims(pad, aim) && (pad.r2 != 0) == ((buttons & kR2) != 0) &&
            (pad.l2 != 0) == ((buttons & kL2) != 0))
            return {};
        return std::string(when) + ": " + Text(pad);
    }

private:
    struct Virtual {
        SDL_JoystickID id = 0;
        SDL_Joystick* joystick = nullptr;
    };
    static void Unplug(Virtual& pad) {
        if (!pad.joystick) return;
        SDL_DetachVirtualJoystick(pad.id);
        SDL_CloseJoystick(pad.joystick);
        SDL_UpdateJoysticks();
        pad = {};
    }
    static void Open(int user) {
        typedef int32_t(GUEST_ABI * OpenPad)(int32_t, int32_t, int32_t, const void*);
        if (reinterpret_cast<OpenPad>(runtime_pad_resolve("scePadOpen"))(user, 0, 0, nullptr) != user)
            throw std::runtime_error("the pad of player " + std::to_string(user) + " did not open");
    }

    std::filesystem::path settings_file_;
    std::unique_ptr<Frontend::WindowSDL> window_;
    SDL_Window* other_ = nullptr;
    std::array<Virtual, kPads> pads_{};
    std::array<Pad, kPads> seen_{};
    int plugged_ = 0, plugged_in_ = 1, opened_ = 1;
};

#define STEP(...)                                                     \
    do {                                                              \
        if (std::string wrong = (__VA_ARGS__); !wrong.empty()) return wrong; \
    } while (0)
#define NEED(condition, text)                       \
    do {                                            \
        if (!(condition)) return std::string(text); \
    } while (0)

// ---- Scenarios ----

std::string Buttons(Stage& s) {
    s.Point(Aim::Right);
    STEP(s.Is("aiming right", 0, Aim::Right));
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    STEP(s.Is("the left button", kR2, Aim::Right));
    NEED(s.Player(1).r2 == 255, "the left button is not a full trigger");
    s.Button(SDL_BUTTON_RIGHT, true);
    s.Frame();
    STEP(s.Is("both buttons", kR2 | kR1, Aim::Right));
    s.Button(SDL_BUTTON_LEFT, false);
    s.Wait(60);
    STEP(s.Is("the right button", kR1, Aim::Right));
    s.Button(SDL_BUTTON_RIGHT, false);
    s.Wait(60);
    STEP(s.Is("both let go", 0, Aim::Right));
    for (const Uint8 button : {SDL_BUTTON_MIDDLE, SDL_BUTTON_X1, SDL_BUTTON_X2}) {
        s.Button(button, true);
        s.Frame();
        STEP(s.Is("a button bound to nothing", 0, Aim::Right));
        s.Button(button, false);
        s.Wait(60);
    }
    // A click that comes and goes between two frames still reaches the game, once.
    s.Button(SDL_BUTTON_LEFT, true);
    s.Button(SDL_BUTTON_LEFT, false);
    s.Frame();
    STEP(s.Is("a short click", kR2, Aim::Right));
    s.Wait(60);
    STEP(s.Is("after a short click", 0, Aim::Right));
    return {};
}

std::string Remap(Stage& s) {
    constexpr Uint8 kButtons[] = {SDL_BUTTON_LEFT, SDL_BUTTON_RIGHT, SDL_BUTTON_MIDDLE, SDL_BUTTON_X1, SDL_BUTTON_X2};
    s.Point(Aim::Left);
    for (int input = 0; input < ALN_MOUSE_INPUTS; ++input) {
        for (int action = 0; action < ALN_MOUSE_ACTIONS; ++action) {
            auto& bind = AlnSettings::Get().mouse_bind[input];
            bind = action;
            const std::string what = std::string(aln_mouse_input_keys[input]) + " as " + kActions[action].name;
            NEED(!std::strcmp(kActions[action].name, aln_mouse_action_names[action]), "the action names changed order");
            if (input < ALN_MOUSE_WHEEL_UP) s.Button(kButtons[input], true);
            else s.Wheel(input == ALN_MOUSE_WHEEL_UP ? 1.0f : -1.0f);
            s.Frame();
            STEP(s.Is(what.c_str(), kActions[action].button, Aim::Left));
            if (action == ALN_MOUSE_TOUCHPAD || action == ALN_MOUSE_TOUCHPAD_RIGHT)
                NEED(s.Player(1).touches == 1 && (s.Player(1).touch_x > 960) == (action == ALN_MOUSE_TOUCHPAD_RIGHT), what);
            if (input < ALN_MOUSE_WHEEL_UP) s.Button(kButtons[input], false);
            s.Wait(100);
            STEP(s.Is((what + ", let go").c_str(), 0, Aim::Left));
            bind = aln_mouse_input_defaults[input];
        }
    }
    // Three notches are three presses, and a wheel reported upside down turns the same way.
    AlnSettings::Get().mouse_bind[ALN_MOUSE_WHEEL_UP] = ALN_MOUSE_TRIANGLE;
    int presses = 0;
    bool down = false;
    s.Wheel(-3.0f, SDL_MOUSEWHEEL_FLIPPED);
    for (int i = 0; i < 40; ++i) {
        const bool now = (s.Frame().buttons & kTriangle) != 0;
        presses += now && !down;
        down = now;
    }
    NEED(presses == 3 && !down, "three notches gave " + std::to_string(presses) + " presses");
    // A smooth wheel adds up to a notch.
    for (int i = 0; i < 3; ++i) {
        s.Wheel(0.25f);
        s.Frame();
        STEP(s.Is("part of a notch", 0, Aim::Left));
    }
    s.Wheel(0.25f);
    s.Frame();
    return s.Is("a whole notch", kTriangle, Aim::Left);
}

std::string Off(Stage& s) {
    s.Point(Aim::Right);
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    STEP(s.Is("on", kR2, Aim::Right));
    AlnSettings::Get().mouse_enabled = false;
    s.Frame();
    STEP(s.Is("turned off with the button down", 0, Aim::Centre));
    s.Point(Aim::Left);
    s.Button(SDL_BUTTON_RIGHT, true);
    s.Frame();
    STEP(s.Is("off", 0, Aim::Centre));
    AlnSettings::Get().mouse_enabled = true;
    s.Frame();
    STEP(s.Is("on again, the buttons from before", 0, Aim::Centre));
    s.Button(SDL_BUTTON_LEFT, false);
    s.Button(SDL_BUTTON_RIGHT, false);
    s.Point(Aim::Up);
    s.Button(SDL_BUTTON_RIGHT, true);
    s.Frame();
    return s.Is("on again", kR1, Aim::Up);
}

std::string Controller(Stage& s) {
    s.Plug(0);
    s.Frame();
    STEP(s.Is("a controller at rest", 0, Aim::Centre));
    s.RightStick(0, 32767, 0);
    s.Frame();
    STEP(s.Is("the right stick", 0, Aim::Right));
    s.Frame();
    NEED(!g_desk.crosshair, "a crosshair while the controller aims");
    s.Point(Aim::Left);
    STEP(s.Is("the mouse moves with the stick held", 0, Aim::Left));
    NEED(g_desk.crosshair && g_desk.cursor_shown, "no crosshair while the mouse aims");
    s.Wait(500);
    STEP(s.Is("the stick stays held", 0, Aim::Left));
    s.RightStick(0, 0, 0);
    s.Frame();
    STEP(s.Is("the stick let go", 0, Aim::Left));
    s.RightStick(0, 0, 32767);
    s.Frame();
    STEP(s.Is("the controller takes the aim", 0, Aim::Down));
    s.Frame();
    NEED(!g_desk.crosshair, "the crosshair stays when the controller aims");
    s.RightStick(0, 0, 0);
    s.Wait(500);
    STEP(s.Is("the mouse is still", 0, Aim::Centre));
    s.Point(Aim::Up);
    STEP(s.Is("the mouse takes the aim back", 0, Aim::Up));

    // Drift: past the dead zone, short of a player's push.
    int drift = 0;
    while (aln_stick_axis(static_cast<int16_t>(drift)) < 128 + 20) drift += 50;
    s.RightStick(0, drift, 0);
    s.Wait(300);
    STEP(s.Is("a stick that drifts", 0, Aim::Up));
    s.RightStick(0, -drift, drift);
    s.Wait(100);
    STEP(s.Is("a stick that drifts elsewhere", 0, Aim::Up));
    s.RightStick(0, 32767, 0);
    s.Frame();
    STEP(s.Is("a push past the drift", 0, Aim::Right));
    s.RightStick(0, 2000, 0);
    s.Frame();
    STEP(s.Is("inside the dead zone", 0, Aim::Centre));
    s.RightStick(0, 0, 0);
    s.Frame();

    // Analog triggers and buttons add to the mouse's.
    s.Point(Aim::Right);
    s.Trigger(0, true, 0.1);
    s.Frame();
    const int light = s.Player(1).r2;
    NEED(light > 15 && light <= 30 && s.Player(1).buttons == 0, "a light pull: " + Text(s.Player(1)));
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    STEP(s.Is("a light pull and the mouse", kR2, Aim::Right));
    NEED(s.Player(1).r2 == 255, "the mouse does not press the trigger fully");
    s.Button(SDL_BUTTON_LEFT, false);
    s.Wait(60);
    NEED(s.Player(1).r2 == light, "the trigger does not come back: " + Text(s.Player(1)));
    s.Trigger(0, true, 0.5);
    s.Frame();
    STEP(s.Is("half a pull is Player 1's R2", kR2, Aim::Right));
    s.Trigger(0, true, 0.0);
    s.Trigger(0, false, 1.0);
    s.Press(0, SDL_GAMEPAD_BUTTON_SOUTH, true);
    s.Button(SDL_BUTTON_RIGHT, true);
    s.Frame();
    STEP(s.Is("the controller's buttons with the mouse's", kL2 | kCross | kR1, Aim::Right));
    s.Trigger(0, false, 0.0);
    s.Press(0, SDL_GAMEPAD_BUTTON_SOUTH, false);
    s.Button(SDL_BUTTON_RIGHT, false);
    s.Wait(60);
    STEP(s.Is("everything let go", 0, Aim::Right));

    // Each digital button alone.
    constexpr struct {
        SDL_GamepadButton button;
        uint32_t bit;
    } kDigital[] = {{SDL_GAMEPAD_BUTTON_SOUTH, kCross},          {SDL_GAMEPAD_BUTTON_EAST, kCircle},
                    {SDL_GAMEPAD_BUTTON_WEST, kSquare},          {SDL_GAMEPAD_BUTTON_NORTH, kTriangle},
                    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kL1},     {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kR1},
                    {SDL_GAMEPAD_BUTTON_LEFT_STICK, kL3},        {SDL_GAMEPAD_BUTTON_RIGHT_STICK, kR3},
                    {SDL_GAMEPAD_BUTTON_START, kOptions},        {SDL_GAMEPAD_BUTTON_BACK, kTouchpad},
                    {SDL_GAMEPAD_BUTTON_DPAD_UP, kUp},           {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kDown},
                    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kLeft},       {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kRight}};
    for (const auto& digital : kDigital) {
        s.Press(0, digital.button, true);
        s.Frame();
        STEP(s.Is(SDL_GetGamepadStringForButton(digital.button), digital.bit, Aim::Right));
        s.Press(0, digital.button, false);
        s.Frame();
    }

    // Unplugged with the stick and a button held, then plugged in again.
    s.RightStick(0, -32768, 0);
    s.Press(0, SDL_GAMEPAD_BUTTON_SOUTH, true);
    s.Frame();
    STEP(s.Is("before it leaves", kCross, Aim::Left));
    s.Unplug(0);
    STEP(s.Is("the controller left", 0, Aim::Centre));
    s.Point(Aim::Right);
    STEP(s.Is("the mouse without a controller", 0, Aim::Right));
    s.Plug(0);
    STEP(s.Is("plugged in again", 0, Aim::Right));
    s.RightStick(0, 0, -32768);
    s.Press(0, SDL_GAMEPAD_BUTTON_EAST, true);
    s.Frame();
    return s.Is("the controller works again", kCircle, Aim::Up);
}

std::string Keyboard(Stage& s) {
    s.Point(Aim::Right);
    s.Key(SDL_SCANCODE_W, true);
    s.Key(SDL_SCANCODE_D, true);
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    STEP(s.Is("walking, aiming and shooting", kR2, Aim::Right));
    NEED(s.Player(1).lx == 255 && s.Player(1).ly == 0, "the movement keys: " + Text(s.Player(1)));
    s.Button(SDL_BUTTON_LEFT, false);
    s.Key(SDL_SCANCODE_SPACE, true);
    s.Wait(60);
    STEP(s.Is("a key with the mouse", kCross, Aim::Right));
    s.Key(SDL_SCANCODE_SPACE, false);
    s.Key(SDL_SCANCODE_LEFT, true);
    s.Frame();
    STEP(s.Is("a right stick key", 0, Aim::Left));
    s.Point(Aim::Down);
    STEP(s.Is("the mouse moves with that key held", 0, Aim::Left));
    s.Key(SDL_SCANCODE_LEFT, false);
    s.Frame();
    STEP(s.Is("the key let go", 0, Aim::Centre));
    s.Point(Aim::Down);
    return s.Is("the mouse moves again", 0, Aim::Down);
}

std::string FourPads(Stage& s) {
    for (int n = 0; n < kPads; ++n) s.Plug(n);
    s.Point(Aim::Right);
    s.Button(SDL_BUTTON_LEFT, true);
    s.RightStick(1, -32768, 0);
    s.RightStick(2, 0, -32768);
    s.RightStick(3, 0, 32767);
    s.Press(1, SDL_GAMEPAD_BUTTON_SOUTH, true);
    s.Press(2, SDL_GAMEPAD_BUTTON_EAST, true);
    s.Press(3, SDL_GAMEPAD_BUTTON_WEST, true);
    s.Frame();
    const auto others = [&](const char* when) -> std::string {
        for (int n = 2; n <= kPads; ++n) {
            const Pad& pad = s.Player(n);
            const uint32_t button = n == 2 ? kCross : n == 3 ? kCircle : kSquare;
            const Aim aim = n == 2 ? Aim::Left : n == 3 ? Aim::Up : Aim::Down;
            if (pad.buttons != button || !Aims(pad, aim) || !pad.connected)
                return std::string(when) + ", player " + std::to_string(n) + ": " + Text(pad);
        }
        return {};
    };
    STEP(s.Is("the mouse is Player 1's", kR2, Aim::Right));
    STEP(others("four controllers"));
    s.Trigger(1, true, 0.5);
    s.Frame();
    NEED(s.Player(2).r2 > 100 && s.Player(2).r2 < 155, "Player 2's half trigger: " + Text(s.Player(2)));
    s.Trigger(1, true, 0.0);
    s.RightStick(0, 0, 32767);
    s.Frame();
    STEP(s.Is("Player 1's stick", kR2, Aim::Down));
    STEP(others("Player 1's stick"));
    // Player 1's controller leaves: the others keep their seats, and the next one in is Player 1's.
    s.Unplug(0);
    s.Point(Aim::Left);
    STEP(s.Is("Player 1 without a controller", kR2, Aim::Left));
    STEP(others("Player 1's controller left"));
    s.Plug(0);
    s.Button(SDL_BUTTON_LEFT, false);
    s.Press(0, SDL_GAMEPAD_BUTTON_NORTH, true);
    s.Wait(60);
    STEP(s.Is("a new controller for Player 1", kTriangle, Aim::Left));
    STEP(others("a new controller for Player 1"));
    // Player 3's leaves and comes back.
    s.Unplug(2);
    NEED(!s.Player(3).connected && s.Player(3).buttons == 0, "Player 3 still there: " + Text(s.Player(3)));
    s.Plug(2);
    s.RightStick(2, 0, -32768);
    s.Press(2, SDL_GAMEPAD_BUTTON_EAST, true);
    s.Frame();
    return others("Player 3's controller came back");
}

std::string FocusLoss(Stage& s) {
    s.Plug(0);
    s.Point(Aim::Right);
    s.Button(SDL_BUTTON_LEFT, true);
    s.Press(0, SDL_GAMEPAD_BUTTON_SOUTH, true);
    s.Key(SDL_SCANCODE_W, true);
    s.Frame();
    STEP(s.Is("before Alt+Tab", kR2 | kCross, Aim::Right));
    for (const bool minimise : {false, true}) {
        const std::string how = minimise ? "minimised" : "another window";
        if (minimise) s.Minimise();
        else s.SwitchAway();
        NEED(!(SDL_GetWindowFlags(s.Sdl()) & SDL_WINDOW_INPUT_FOCUS), "SDL still gives the window the focus");
        STEP(s.Is(how.c_str(), 0, Aim::Centre));
        NEED(s.Player(1).ly == 128, how + ": the movement key is still held");
        // Clicks of the other program.
        s.Button(SDL_BUTTON_RIGHT, true);
        s.Wait(200);
        STEP(s.Is((how + ", a click there").c_str(), 0, Aim::Centre));
        if (minimise) s.Restore();
        else s.ShowGame();
        NEED(SDL_GetWindowFlags(s.Sdl()) & SDL_WINDOW_INPUT_FOCUS, "SDL did not give the focus back");
        s.Wait(100);
        NEED((s.Player(1).buttons & (kR1 | kR2)) == 0, how + ", back with the buttons down: " + Text(s.Player(1)));
        // The mouse was let go in the other program, so the game never hears of it: nothing may wait for that.
        s.Press(0, SDL_GAMEPAD_BUTTON_SOUTH, false);
        s.Frame();
        s.Press(0, SDL_GAMEPAD_BUTTON_NORTH, true);
        s.Wait(60);
        NEED(s.Player(1).buttons == kTriangle, how + ", a release never seen blocks the buttons: " + Text(s.Player(1)));
        s.Press(0, SDL_GAMEPAD_BUTTON_NORTH, false);
        s.Wait(60);
        s.Point(Aim::Left);
        STEP(s.Is((how + ", back").c_str(), 0, Aim::Left));
        s.Button(SDL_BUTTON_LEFT, true);
        s.Press(0, SDL_GAMEPAD_BUTTON_SOUTH, true);
        s.Frame();
        STEP(s.Is((how + ", pressed again").c_str(), kR2 | kCross, Aim::Left));
    }
    return {};
}

std::string OptionsMenu(Stage& s) {
    s.Plug(0);
    s.Point(Aim::Right);
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    STEP(s.Is("before F1", kR2, Aim::Right));
    s.OpenMenu();
    NEED(AlnOverlay::CapturesInput(), "F1 did not open the menu");
    STEP(s.Is("the button held as F1 opens", 0, Aim::Centre));
    NEED(!g_desk.crosshair && g_desk.cursor_shown, "the crosshair stays over the menu");
    s.Button(SDL_BUTTON_LEFT, false);
    // Pressed inside the menu right after it opened, still held as it closes.
    s.Button(SDL_BUTTON_LEFT, true);
    s.Button(SDL_BUTTON_RIGHT, true);
    s.Wheel(2.0f);
    s.Press(0, SDL_GAMEPAD_BUTTON_NORTH, true);
    s.Frame();
    STEP(s.Is("clicks in the menu", 0, Aim::Centre));
    s.Press(0, SDL_GAMEPAD_BUTTON_NORTH, false);
    s.Frame();
    s.CloseMenu();
    s.Frame();
    STEP(s.Is("closed with the click still down", 0, Aim::Right));
    s.Wait(200);
    NEED(s.Player(1).buttons == 0, "a click made in the menu shoots after it: " + Text(s.Player(1)));
    s.Button(SDL_BUTTON_LEFT, false);
    s.Button(SDL_BUTTON_RIGHT, false);
    s.Wait(60);
    s.Point(Aim::Up);
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    STEP(s.Is("playing again", kR2, Aim::Up));
    s.Button(SDL_BUTTON_LEFT, false);
    s.Wait(60);

    // The same after long in the menu, and with a click just as it closes.
    s.OpenMenu();
    s.Wait(800);
    s.Button(SDL_BUTTON_RIGHT, true);
    s.Frame();
    s.CloseMenu();
    s.Wait(100);
    NEED(s.Player(1).buttons == 0, "a click made in the menu hits after it: " + Text(s.Player(1)));
    s.Button(SDL_BUTTON_RIGHT, false);
    s.Wait(60);

    // Wheel notches turned in the menu are not turned in play.
    AlnSettings::Get().mouse_bind[ALN_MOUSE_WHEEL_UP] = ALN_MOUSE_R2;
    s.OpenMenu();
    s.Wheel(4.0f);
    s.CloseMenu();
    for (int i = 0; i < 40; ++i) {
        s.Frame();
        NEED(s.Player(1).buttons == 0, "a click made in the menu, the wheel's, shoots after it: " + Text(s.Player(1)));
    }

    // The controller under the menu: nothing reaches the game, held or moved.
    s.OpenMenu();
    s.RightStick(0, 32767, 0);
    s.Press(0, SDL_GAMEPAD_BUTTON_WEST, true);
    s.Frame();
    STEP(s.Is("a controller under the menu", 0, Aim::Centre));
    s.RightStick(0, 0, 0);
    s.Press(0, SDL_GAMEPAD_BUTTON_WEST, false);
    s.Frame();
    s.CloseMenu();
    return {};
}

const Item* FindRow(size_t index) {
    size_t row = 0;
    for (const Item& item : g_items_drawn)
        if (item.window == "##aln_options_menu" && item.label == "##row" && row++ == index) return &item;
    return nullptr;
}
int ShownRows() {
    int rows = 0;
    while (FindRow(static_cast<size_t>(rows))) ++rows;
    return rows;
}
void ToControls(Stage& s) {
    for (int i = 0; i < 8 && AlnOptionsUi::CurrentView().page != AlnOptions::Page::Controls; ++i) s.Tap(SDL_SCANCODE_E);
    if (AlnOptionsUi::CurrentView().page != AlnOptions::Page::Controls) throw std::runtime_error("no Controls page");
}
void ClickRow(Stage& s, size_t index, float across) {
    const Item* row = FindRow(index);
    if (!row) throw std::runtime_error("no such row");
    int w = 0, h = 0;
    desk_size_in_pixels(s.Sdl(), &w, &h);
    const float x = row->box.Min.x + (row->box.Max.x - row->box.Min.x) * across;
    const float y = (row->box.Min.y + row->box.Max.y) * 0.5f;
    s.Place(x / static_cast<float>(w), y / static_cast<float>(h));
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    s.Button(SDL_BUTTON_LEFT, false);
    s.Frame();
    s.Frame();
}

// The Mouse Aiming rows of F1 in a match: clicked, by keys and by the controller, saved and in effect at once.
std::string MenuRows(Stage& s) {
    auto& settings = AlnSettings::Get();
    s.Point(Aim::Right);
    // A click held as the menu closes and let go in play is not one the menu still waits for.
    s.OpenMenu();
    s.Button(SDL_BUTTON_RIGHT, true);
    s.Frame();
    s.CloseMenu();
    s.Button(SDL_BUTTON_RIGHT, false);
    s.Frame();
    s.OpenMenu();
    ToControls(s);
    NEED(ShownRows() >= 4, "no rows drawn");
    ClickRow(s, 0, 0.3f);
    NEED(!settings.mouse_enabled, "a click on Mouse Aiming does not turn it off");
    NEED(s.Saved().find("mouse_enabled = 0") != std::string::npos, "off is not saved");
    s.CloseMenu();
    s.Point(Aim::Left);
    s.Button(SDL_BUTTON_LEFT, true);
    s.Wait(60);
    STEP(s.Is("turned off in F1", 0, Aim::Centre));
    s.Button(SDL_BUTTON_LEFT, false);
    s.OpenMenu();
    ToControls(s);
    s.Tap(SDL_SCANCODE_RIGHT);
    NEED(settings.mouse_enabled && s.Saved().find("mouse_enabled = 1") != std::string::npos, "the keys do not turn it on");
    // The row below is the left button's: the controller changes it both ways.
    s.Plug(0);
    const auto pad = [&](SDL_GamepadButton button) {
        s.Press(0, button, true);
        s.Frame();
        s.Press(0, button, false);
        s.Frame();
        s.Frame();
    };
    pad(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    NEED(AlnOptionsUi::CurrentView().row == 1, "the controller does not move down");
    pad(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    NEED(settings.mouse_bind[0] == ALN_MOUSE_L2, "the controller does not change the left button");
    NEED(s.Saved().find("mouse_left = l2") != std::string::npos, "the left button is not saved");
    s.CloseMenu();
    s.Point(Aim::Down);
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    STEP(s.Is("remapped in F1", kL2, Aim::Down));
    s.Button(SDL_BUTTON_LEFT, false);
    s.OpenMenu();
    ToControls(s);
    s.Tap(SDL_SCANCODE_DOWN);
    s.Tap(SDL_SCANCODE_RIGHT);
    NEED(settings.mouse_bind[0] == ALN_MOUSE_R2, "the keys do not change it back");
    s.CloseMenu();
    // The file the launcher reads next holds what F1 left.
    AlnSettings::Values again;
    AlnSettings::Read(s.SettingsFile(), again);
    NEED(again.mouse_enabled && again.mouse_bind[0] == ALN_MOUSE_R2, "the saved file reads back differently");
    return {};
}

// Pause, inventory, equipment, map, shop, results, loading: the game takes no controls for the character.
std::string GameMenus(Stage& s) {
    s.Plug(0);
    s.Point(Aim::Right);
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    STEP(s.Is("in play", kR2, Aim::Right));
    g_game.playing = false;
    s.Frame();
    NEED(Aims(s.Player(1), Aim::Centre), "in a menu of the game: the mouse moves the stick, " + Text(s.Player(1)));
    s.Button(SDL_BUTTON_LEFT, false);
    s.Point(Aim::Left);
    s.Point(Aim::Up);
    NEED(Aims(s.Player(1), Aim::Centre), "in a menu of the game: the mouse turns the character, " + Text(s.Player(1)));
    s.Wait(300);
    NEED(!g_desk.crosshair, "in a menu of the game: a crosshair");
    s.Button(SDL_BUTTON_RIGHT, true);
    s.Frame();
    g_game.playing = true;
    s.Frame();
    NEED((s.Player(1).buttons & (kR1 | kR2)) == 0, "a click made in the menu goes on in play: " + Text(s.Player(1)));
    s.Wait(300);
    NEED((s.Player(1).buttons & (kR1 | kR2)) == 0, "a click made in the menu goes on in play: " + Text(s.Player(1)));
    s.Button(SDL_BUTTON_RIGHT, false);
    s.Wait(60);
    STEP(s.Is("back in play the mouse still aims", 0, Aim::Up));
    NEED(g_desk.crosshair, "back in play: no crosshair");
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    STEP(s.Is("a new click", kR2, Aim::Up));
    s.Button(SDL_BUTTON_LEFT, false);
    s.Wait(60);
    // The controller used in the menu keeps the aim afterwards.
    g_game.playing = false;
    s.RightStick(0, 32767, 0);
    s.Frame();
    NEED(Aims(s.Player(1), Aim::Right), "in a menu of the game: the stick does nothing");
    s.RightStick(0, 0, 0);
    s.Frame();
    g_game.playing = true;
    s.Wait(100);
    STEP(s.Is("the controller was used last", 0, Aim::Centre));
    s.Point(Aim::Down);
    return s.Is("the mouse again", 0, Aim::Down);
}

std::string TextDialog(Stage& s) {
    s.Point(Aim::Right);
    s.Window().BeginTextInput("", "Name");
    s.Frame();
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    STEP(s.Is("a click in the text dialog", 0, Aim::Centre));
    s.Tap(SDL_SCANCODE_ESCAPE);
    std::string text;
    NEED(s.Window().PollTextInput(text) == 2, "Escape does not cancel the dialog");
    s.Wait(100);
    NEED(s.Player(1).buttons == 0, "the dialog's click shoots: " + Text(s.Player(1)));
    return {};
}

std::string WindowChanges(Stage& s) {
    s.Plug(0);
    // The window moves under a still mouse while the controller aims: nothing of it is a movement.
    const auto still = [&](const char* when) -> std::string {
        s.RightStick(0, 32767, 0);
        s.Frame();
        STEP(s.Is(when, 0, Aim::Right));
        return {};
    };
    s.Point(Aim::Left);
    STEP(still("the controller aims"));
    s.PushWindow(SDL_EVENT_WINDOW_RESIZED, 1280, 720);
    s.Place(0.3f, 0.4f);
    s.Frame();
    STEP(s.Is("the cursor's place after a resize", 0, Aim::Right));
    s.PushWindow(SDL_EVENT_WINDOW_ENTER_FULLSCREEN);
    s.Place(0.6f, 0.2f);
    STEP(s.Is("the cursor's place after fullscreen", 0, Aim::Right));
    s.PushWindow(SDL_EVENT_WINDOW_LEAVE_FULLSCREEN);
    s.Place(0.2f, 0.2f);
    STEP(s.Is("the cursor's place after leaving fullscreen", 0, Aim::Right));
    s.PushWindow(SDL_EVENT_WINDOW_MOUSE_LEAVE);
    s.PushWindow(SDL_EVENT_WINDOW_MOUSE_ENTER);
    s.Place(0.8f, 0.8f);
    STEP(s.Is("the cursor came back into the window", 0, Aim::Right));
    s.RightStick(0, 0, 0);
    s.Point(Aim::Left);
    STEP(s.Is("a real movement", 0, Aim::Left));

    // Every size and shape: the cursor at a side of the image aims to that side, on the black bars too.
    constexpr int kSizes[][2] = {{1280, 720}, {1280, 800}, {1920, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160}, {1024, 768}, {640, 1000}};
    for (const auto& size : kSizes) {
        for (const float density : {1.0f, 1.5f, 2.25f}) {
            for (const int stretch : {0, 1}) {
                AlnSettings::Get().presentation = stretch;
                g_desk.density = density;
                g_desk.scale = density;
                s.Size(size[0], size[1]);
                s.PushWindow(SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED);
                s.PushWindow(SDL_EVENT_WINDOW_DISPLAY_CHANGED, 1);
                s.Frame();
                const std::string where = std::to_string(size[0]) + "x" + std::to_string(size[1]) + " at " +
                                          std::to_string(density) + (stretch ? " stretched" : "");
                for (const Aim aim : {Aim::Right, Aim::Left, Aim::Up, Aim::Down}) {
                    s.Point(aim);
                    STEP(s.Is(where.c_str(), 0, aim));
                }
                s.Move(0.999f, 0.5f);
                STEP(s.Is((where + ", the edge").c_str(), 0, Aim::Right));
                s.Move(0.5f, 0.001f);
                STEP(s.Is((where + ", the top edge").c_str(), 0, Aim::Up));
            }
        }
    }
    g_desk.density = g_desk.scale = 1.0f;
    AlnSettings::Get().presentation = 0;
    s.Size(1280, 720);

    // F11 with a button held: the switch neither drops it nor leaves it stuck.
    s.Point(Aim::Right);
    s.Button(SDL_BUTTON_LEFT, true);
    s.Frame();
    s.Tap(SDL_SCANCODE_F11);
    NEED(AlnSettings::Get().display_mode == 1, "F11 did not switch the display mode");
    s.Frame();
    NEED(s.Player(1).buttons == kR2, "F11 changed the held button: " + Text(s.Player(1)));
    s.Button(SDL_BUTTON_LEFT, false);
    s.Wait(60);
    NEED(s.Player(1).buttons == 0, "F11 left the button stuck: " + Text(s.Player(1)));
    s.Point(Aim::Up);
    STEP(s.Is("fullscreen", 0, Aim::Up));
    s.Tap(SDL_SCANCODE_F11);
    NEED(AlnSettings::Get().display_mode == 0, "F11 did not switch back");
    s.Point(Aim::Down);
    return s.Is("windowed again", 0, Aim::Down);
}

std::string SmallMoves(Stage& s) {
    s.Plug(0);
    s.Point(Aim::Left);
    s.RightStick(0, 0, -32768);
    s.Frame();
    STEP(s.Is("the controller aims", 0, Aim::Up));
    // Gamescope and Steam Input repeat the place, or shake it by a pixel.
    for (int i = 0; i < 120; ++i) {
        float x = 0, y = 0;
        SDL_GetMouseState(&x, &y);
        SDL_WarpMouseInWindow(s.Sdl(), 128.0f + static_cast<float>(i % 3), 360.0f + static_cast<float>(i % 2));
        s.Frame();
        STEP(s.Is("a repeated place", 0, Aim::Up));
    }
    // A finger on a trackpad moves a pixel at a time and does take the aim.
    int taken = 0;
    for (int i = 0; i < 30 && !taken; ++i) {
        SDL_WarpMouseInWindow(s.Sdl(), 130.0f + static_cast<float>(i), 360.0f);
        s.Frame();
        if (Aims(s.Player(1), Aim::Left)) taken = i + 1;
    }
    NEED(taken > 3 && taken < 12, "a slow trackpad took " + std::to_string(taken) + " steps");
    // Touches and pens are not the mouse.
    for (const SDL_MouseID which : {SDL_TOUCH_MOUSEID, SDL_PEN_MOUSEID}) {
        s.Button(SDL_BUTTON_LEFT, true, which);
        s.Frame();
        STEP(s.Is("a touch", 0, Aim::Left));
        s.Button(SDL_BUTTON_LEFT, false, which);
        s.Frame();
    }
    return {};
}

// Where the mission's camera is known the aim starts from the character's place in the image, not from its middle.
std::string FromTheCharacter(Stage& s) {
    // Ten metres up and ten behind, looking down at 45 degrees; the character is four metres to the right of the middle.
    constexpr float kTilt = 0.70710678f;
    const float eye[3] = {0.0f, 10.0f, -10.0f};
    const float across[3] = {1.0f, 0.0f, 0.0f}, up[3] = {0.0f, kTilt, kTilt}, ahead[3] = {0.0f, -kTilt, kTilt};
    const float* axes[4] = {across, up, ahead, ahead};
    g_game.camera = true;
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 3; ++row) g_game.world.clip[row * 4 + column] = axes[column][row];
        g_game.world.clip[12 + column] = -(axes[column][0] * eye[0] + axes[column][1] * eye[1] + axes[column][2] * eye[2]);
    }
    g_game.world.player[0] = 4.0f;
    s.Move(0.57f, 0.47f);
    NEED(Aims(s.Player(1), Aim::Left), "left of the character, right of the middle: " + Text(s.Player(1)));
    s.Move(0.72f, 0.47f);
    NEED(Aims(s.Player(1), Aim::Right), "right of the character: " + Text(s.Player(1)));
    g_game.camera = false;
    s.Move(0.57f, 0.5f);
    NEED(Aims(s.Player(1), Aim::Right), "without a camera, right of the middle: " + Text(s.Player(1)));
    return {};
}

// Everything at once, in an order nobody would play, against the few rules that always hold.
std::string Mixed(Stage& s) {
    std::mt19937 random(0xA7D3F8u);
    const auto roll = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    for (int n = 0; n < 2; ++n) s.Plug(n);
    const auto letGo = [&] {
        for (const SDL_Scancode key : {SDL_SCANCODE_W, SDL_SCANCODE_LEFT}) s.Key(key, false);
        for (int n = 0; n < 2; ++n)
            for (const SDL_GamepadButton button : {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_NORTH}) s.Press(n, button, false);
    };
    const auto Cheats = [] {
        std::array<int, aln::cheats::kCheatCount> values{};
        for (size_t i = 0; i < values.size(); ++i) values[i] = runtime_cheat_value(static_cast<int>(i));
        return values;
    };
    runtime_cheats_start(nullptr, 0, runtime_cheats_supported_for("CUSA00062-1.06"));
    auto cheats = Cheats();
    bool in_menu = false, away = false;
    int quiet = 0;
    for (int step = 0; step < 6000; ++step) {
        switch (roll(12)) {
        case 0: SDL_WarpMouseInWindow(s.Sdl(), static_cast<float>(roll(1280)), static_cast<float>(roll(720))); break;
        case 1: s.Button(SDL_BUTTON_LEFT, roll(2) != 0); break;
        case 2: s.Button(SDL_BUTTON_RIGHT, roll(2) != 0); break;
        case 3: s.RightStick(roll(2), roll(65536) - 32768, roll(65536) - 32768); break;
        case 4: s.Press(roll(2), roll(2) ? SDL_GAMEPAD_BUTTON_SOUTH : SDL_GAMEPAD_BUTTON_NORTH, roll(2) != 0); break;
        case 5: s.Key(roll(2) ? SDL_SCANCODE_W : SDL_SCANCODE_LEFT, roll(2) != 0); break;
        case 6: s.Trigger(roll(2), roll(2) != 0, roll(101) / 100.0); break;
        case 7: s.Wheel(roll(2) ? 1.0f : -1.0f); break;
        case 8: if (!roll(6)) g_game.playing = !g_game.playing; break;
        case 9:
            if (!roll(6) && !AlnOverlay::CapturesInput()) {
                if (away) s.ShowGame();
                else s.SwitchAway();
                away = !away;
            }
            break;
        case 10:
            if (roll(6) || away) break;
            if (AlnOverlay::CapturesInput()) {
                letGo(); // the menu waits for what it received to be let go
                s.CloseMenu();
            } else {
                s.OpenMenu();
            }
            break;
        case 11: if (!roll(20)) AlnSettings::Get().mouse_enabled = !AlnSettings::Get().mouse_enabled; break;
        }
        s.Frame(1 + roll(30));
        const std::string at = "step " + std::to_string(step) + ": ";
        // Only a menu's own rows turn a cheat on: nothing done in play does.
        NEED(AlnOverlay::CapturesInput() || in_menu || Cheats() == cheats, at + "a cheat changed in play");
        cheats = Cheats();
        in_menu = AlnOverlay::CapturesInput();
        const Pad& one = s.Player(1);
        const Pad& two = s.Player(2);
        if (away || AlnOverlay::CapturesInput()) {
            ++quiet;
            for (const Pad* pad : {&one, &two})
                NEED(pad->buttons == 0 && pad->l2 == 0 && pad->r2 == 0 && pad->rx == 128 && pad->ry == 128,
                     at + "input reaches the game while it is away, " + Text(*pad));
        }
        NEED((two.buttons & ~(kCross | kTriangle | kL2 | kR2)) == 0, at + "Player 2 has a button it does not press, " + Text(two));
        NEED((one.buttons & kL1) == 0, at + "L1, which nobody pressed, " + Text(one));
    }
    NEED(quiet > 100, "the mix never left the game");
    if (away) s.ShowGame();
    letGo();
    if (AlnOverlay::CapturesInput()) s.CloseMenu();
    // Whatever happened, nothing stays pressed.
    AlnSettings::Get().mouse_enabled = true;
    g_game.playing = true;
    s.ReleaseKeys();
    for (int n = 0; n < 2; ++n) {
        s.RightStick(n, 0, 0);
        s.Trigger(n, true, 0.0);
        s.Trigger(n, false, 0.0);
        s.Press(n, SDL_GAMEPAD_BUTTON_SOUTH, false);
        s.Press(n, SDL_GAMEPAD_BUTTON_NORTH, false);
    }
    s.Button(SDL_BUTTON_LEFT, false);
    s.Button(SDL_BUTTON_RIGHT, false);
    s.Wait(700);
    s.Point(Aim::Right);
    STEP(s.Is("after the mix", 0, Aim::Right));
    NEED(g_game.ground_resets == 0, "the mix asked for No Clip's ground reset");
    return {};
}

// ---- The F1 menu's layout ----

std::string MenuLayout(const std::string& where) {
    ImGuiWindow* window = ImGui::FindWindowByName("##aln_options_menu");
    NEED(window && window->Active, where + ": no menu");
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const ImRect frame = window->Rect();
    NEED(frame.Min.x >= 0.0f && frame.Min.y >= 0.0f && frame.Max.x <= screen.x && frame.Max.y <= screen.y,
         where + ": the menu is cut by the screen, " + std::to_string(int(frame.Max.y - frame.Min.y)) + " high");
    float bottom = 0.0f;
    int rows = 0;
    const std::vector<DrawnText> drawn = TextsOf(*window->DrawList);
    for (size_t i = 0; const Item* row = FindRow(i); ++i) {
        ++rows;
        const std::string name = where + ", row " + std::to_string(i);
        NEED(frame.Contains(row->box), name + ": outside the menu");
        NEED(row->box.Min.y >= bottom - 0.5f, name + ": over the row above");
        bottom = row->box.Max.y - ImGui::GetStyle().ItemSpacing.y;
        std::vector<DrawnText> texts;
        for (const DrawnText& text : drawn)
            if (row->box.Contains(ImVec2(row->box.GetCenter().x, text.box.GetCenter().y))) texts.push_back(text);
        NEED(texts.size() >= 2, name + ": its label and value overlap, or one is missing");
        for (size_t n = 0; n < texts.size(); ++n) {
            NEED(!texts[n].cut, name + ": its text is cut");
            NEED(texts[n].box.Min.x >= row->box.Min.x && texts[n].box.Max.x <= row->box.Max.x, name + ": its text leaves the row");
            for (size_t other = n + 1; other < texts.size(); ++other)
                NEED(texts[n].box.Max.x < texts[other].box.Min.x || texts[other].box.Max.x < texts[n].box.Min.x,
                     name + ": " + texts[n].text + " and " + texts[other].text + " overlap");
        }
    }
    NEED(rows >= 4, where + ": only " + std::to_string(rows) + " rows");
    // Every other text stays inside the menu, over none of the rows.
    for (const Item& item : g_items_drawn) {
        if (item.window != window->Name || item.label == "##row" || item.label == window->Name || item.box.GetHeight() <= 0.0f || item.box.GetWidth() <= 0.0f) continue;
        NEED(frame.Contains(item.box), where + ": a text leaves the menu");
        for (size_t i = 0; const Item* row = FindRow(i); ++i) {
            ImRect inner = row->box;
            inner.Expand(ImVec2(-2.0f, -ImGui::GetStyle().ItemSpacing.y));
            NEED(!inner.Overlaps(item.box), where + ": a text over row " + std::to_string(i));
        }
    }
    return {};
}

constexpr float kScales[] = {1.0f, 1.5f, 2.25f};
constexpr int kScreens[][2] = {{1280, 720}, {1280, 800}, {1920, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160},
                               {1024, 768}, {960, 540}, {854, 480}, {640, 360}};

// The Controls page at every size and scale: with the mouse on and off, every row reached by the keys, the controller and
// the mouse, all drawn whole.
std::string MenuLayouts(Stage& s) {
    auto& settings = AlnSettings::Get();
    s.Plug(0);
    int layouts = 0;
    for (const auto& screen : kScreens) {
        for (const float scale : kScales) {
            for (const bool logical : {false, true}) {
                if (logical && scale == 1.0f) continue;
                g_desk.scale = scale;
                g_desk.density = logical ? scale : 1.0f; // Wayland counts the window in scaled units, Windows in pixels
                s.Size(int(std::lround(screen[0] / g_desk.density)), int(std::lround(screen[1] / g_desk.density)));
                for (const bool mouse : {true, false}) {
                    settings.mouse_enabled = mouse;
                    s.OpenMenu();
                    ToControls(s);
                    s.Frame();
                    const std::string where = std::to_string(screen[0]) + "x" + std::to_string(screen[1]) + " at " +
                                              std::to_string(int(scale * 100)) + "%" + (logical ? " (logical)" : "") +
                                              (mouse ? ", mouse on" : ", mouse off");
                    const int count = 1 + (mouse ? ALN_MOUSE_INPUTS : 0) + 5;
                    for (int row = 0; row < count; ++row) {
                        NEED(AlnOptionsUi::CurrentView().row == row, where + ": the order of the rows is broken at " + std::to_string(row));
                        STEP(MenuLayout(where + ", on row " + std::to_string(row)));
                        ++layouts;
                        if (row % 2) {
                            s.Press(0, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true);
                            s.Frame();
                            s.Press(0, SDL_GAMEPAD_BUTTON_DPAD_DOWN, false);
                            s.Frame();
                        } else {
                            s.Tap(SDL_SCANCODE_DOWN);
                        }
                        // The highlighted row is one of those on screen: its colour fills it.
                        const int now = AlnOptionsUi::CurrentView().row;
                        bool lit = false;
                        const ImGuiWindow* window = ImGui::FindWindowByName("##aln_options_menu");
                        const ImVec4 accent(aln::kAccentRed / 255.0f, aln::kAccentGreen / 255.0f, aln::kAccentBlue / 255.0f, 0.38f);
                        for (const ImDrawVert& vertex : window->DrawList->VtxBuffer) lit = lit || vertex.col == ImGui::GetColorU32(accent);
                        NEED(lit, where + ": row " + std::to_string(now) + " is selected out of view");
                    }
                    NEED(AlnOptionsUi::CurrentView().row == 0, where + ": the rows do not wrap");
                    s.CloseMenu();
                }
            }
        }
    }
    settings.mouse_enabled = true;
    NEED(layouts > 500, "only " + std::to_string(layouts) + " layouts");
    return {};
}

// ---- What it costs ----

struct Cost {
    double ns = 0.0;
    long allocations = 0;
};
template <typename Work>
Cost Measure(int times, Work&& work) {
    work();
    const long before = g_allocations;
    const Uint64 start = SDL_GetPerformanceCounter();
    for (int i = 0; i < times; ++i) work();
    const Uint64 end = SDL_GetPerformanceCounter();
    return {double(end - start) * 1e9 / double(SDL_GetPerformanceFrequency()) / times, g_allocations - before};
}

// Times are printed, never judged. The window's own title may allocate each frame (libstdc++), the mouse adds nothing to it.
std::string Costs(Stage& s) {
    s.Plug(0);
    const auto line = [](const char* what, const Cost& off, const Cost& on) -> std::string {
        std::printf("cost: %s: mouse off %.0f ns, mouse on %.0f ns; allocations %ld and %ld\n", what, off.ns, on.ns, off.allocations,
                    on.allocations);
        NEED(on.allocations <= off.allocations, std::string(what) + ": the mouse allocates");
        return {};
    };
    auto& mouse = AlnSettings::Get().mouse_enabled;
    const auto both = [&](const char* what, int times, auto&& work, bool window_events = false) -> std::string {
        mouse = false;
        s.Frame();
        const Cost off = Measure(times, work);
        mouse = true;
        s.Frame();
        s.Point(Aim::Right);
        const Cost on = Measure(times, work);
        STEP(line(what, off, on));
        NEED(window_events || on.allocations == 0, std::string(what) + ": a frame allocates");
        return {};
    };
    STEP(both("the pad read by the game", 20000, [] { ReadPad(1); }));
    STEP(both("the mouse's buttons", 200000, [] { alngpu_mouse_buttons(1); }));
    STEP(both("the aim from the cursor", 200000, [] {
        uint8_t x = 128, y = 128;
        alngpu_mouse_aim_stick(nullptr, 1, 0, &x, &y);
    }));
    STEP(both("the window's events, none waiting", 20000, [&] { s.Window().PollEvents(); }, true));
    float at = 0.0f;
    STEP(both("the window's events, one mouse movement", 20000, [&] {
        at = at > 100.0f ? 0.0f : at + 1.0f;
        SDL_WarpMouseInWindow(s.Sdl(), 600.0f + at, 300.0f);
        s.Window().PollEvents();
    }, true));
    return {};
}

// What the game does with it, asked to the game's own tables and code.
std::string GameActions(Stage& s, const GameButtons& game) {
    const auto held = [&](const char* what, const char* expected) -> std::string {
        s.Frame();
        alignas(8) uint8_t state[120] = {};
        NEED(ReadState(1, state), "no pad");
        const std::string seen = game.Held(state);
        NEED(seen == expected, std::string(what) + " does \"" + seen + "\", not \"" + expected + "\"");
        return {};
    };
    NEED(game.Actions() >= 13, "the game's controls have only " + std::to_string(game.Actions()) + " actions");
    s.Point(Aim::Right);
    STEP(held("nothing", ""));
    s.Button(SDL_BUTTON_LEFT, true);
    STEP(held("the left button", "shoot"));
    s.Button(SDL_BUTTON_LEFT, false);
    s.Wait(60);
    s.Button(SDL_BUTTON_RIGHT, true);
    STEP(held("the right button", "melee"));
    s.Button(SDL_BUTTON_RIGHT, false);
    s.Wait(60);
    constexpr struct {
        AlnMouseActionId bound;
        SDL_Scancode key;
        SDL_GamepadButton pad;
        const char* action;
    } kButtons[] = {{ALN_MOUSE_R2, SDL_SCANCODE_F, SDL_GAMEPAD_BUTTON_INVALID, "shoot"},
                    {ALN_MOUSE_R1, SDL_SCANCODE_3, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, "melee"},
                    {ALN_MOUSE_L2, SDL_SCANCODE_R, SDL_GAMEPAD_BUTTON_INVALID, "item1"},
                    {ALN_MOUSE_L1, SDL_SCANCODE_1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, "rush"},
                    {ALN_MOUSE_CROSS, SDL_SCANCODE_SPACE, SDL_GAMEPAD_BUTTON_SOUTH, "action"},
                    {ALN_MOUSE_CIRCLE, SDL_SCANCODE_LSHIFT, SDL_GAMEPAD_BUTTON_EAST, "armor3"},
                    {ALN_MOUSE_SQUARE, SDL_SCANCODE_E, SDL_GAMEPAD_BUTTON_WEST, "armor1"},
                    {ALN_MOUSE_TRIANGLE, SDL_SCANCODE_Q, SDL_GAMEPAD_BUTTON_NORTH, "weapon_switch"},
                    {ALN_MOUSE_L3, SDL_SCANCODE_Z, SDL_GAMEPAD_BUTTON_LEFT_STICK, "alt_action"},
                    {ALN_MOUSE_R3, SDL_SCANCODE_C, SDL_GAMEPAD_BUTTON_RIGHT_STICK, "reload"},
                    {ALN_MOUSE_DOWN, SDL_SCANCODE_K, SDL_GAMEPAD_BUTTON_DPAD_DOWN, "minimap"}};
    s.Plug(0);
    for (const auto& button : kButtons) {
        AlnSettings::Get().mouse_bind[ALN_MOUSE_MIDDLE] = button.bound;
        s.Button(SDL_BUTTON_MIDDLE, true);
        STEP(held((std::string("the middle button as ") + aln_mouse_action_labels[button.bound]).c_str(), button.action));
        s.Button(SDL_BUTTON_MIDDLE, false);
        s.Wait(60);
        s.Key(button.key, true);
        STEP(held((std::string("the key ") + SDL_GetScancodeName(button.key)).c_str(), button.action));
        s.Key(button.key, false);
        s.Frame();
        const bool right = button.bound == ALN_MOUSE_R2;
        if (button.pad == SDL_GAMEPAD_BUTTON_INVALID) s.Trigger(0, right, 1.0);
        else s.Press(0, button.pad, true);
        STEP(held((std::string("the controller's ") + aln_mouse_action_labels[button.bound]).c_str(), button.action));
        if (button.pad == SDL_GAMEPAD_BUTTON_INVALID) s.Trigger(0, right, 0.0);
        else s.Press(0, button.pad, false);
        s.Frame();
    }
    return held("everything let go", "");
}

// The window's thread takes events while the game's reads the pad: each read is a whole one.
std::string TwoThreads(Stage& s) {
    s.Point(Aim::Right);
    std::atomic<bool> stop{false};
    std::atomic<int> torn{0}, reads{0}, shots{0};
    std::thread game([&] {
        while (!stop) {
            const Pad pad = ReadPad(1);
            const double reach = std::hypot(pad.rx - 128.0, pad.ry - 128.0);
            const bool centre = pad.rx == 128 && pad.ry == 128;
            if ((!centre && (reach < 120.0 || reach > 135.0)) || (pad.buttons & ~kR2) || ((pad.buttons & kR2) != 0) != (pad.r2 == 255)) ++torn;
            shots += (pad.buttons & kR2) != 0;
            ++reads;
        }
    });
    for (int i = 0; i < 6000 || (reads < 6000 && i < 200000); ++i) {
        SDL_WarpMouseInWindow(s.Sdl(), static_cast<float>(i * 37 % 1280), static_cast<float>(i * 53 % 720));
        if (i % 9 == 0) s.Button(SDL_BUTTON_LEFT, i % 2 == 0);
        s.Window().PollEvents();
    }
    stop = true;
    game.join();
    NEED(torn == 0, std::to_string(torn) + " of " + std::to_string(reads) + " reads mix two states");
    NEED(reads > 100 && shots > 0, "the two threads never met");
    return {};
}

/// ALN-M6M8EG: frames that recover one to three steps. The game reads its pads in each step and counts a press where the
/// step before had none.
std::string SeveralSteps(Stage& s) {
    s.Plug(0);
    s.Plug(1);
    for (int steps = 1; steps <= 4; ++steps) {
        const std::string when = " with " + std::to_string(steps) + " steps a frame";
        std::array<uint32_t, 2> before{};
        std::array<std::map<uint32_t, int>, 2> presses;
        bool nothing = true;
        const auto frame = [&] {
            const auto read = s.Steps(steps);
            nothing = true;
            for (size_t step = 0; step < read.size(); ++step) {
                for (size_t n = 0; n < before.size(); ++n) {
                    const uint32_t now = read[step][n].buttons;
                    if (step > 0 && MutantOn("press-again-in-an-extra-step")) before[n] = 0;
                    for (const uint32_t button : {kR2, kCross, kCircle, kTriangle}) presses[n][button] += (now & ~before[n] & button) != 0;
                    before[n] = now;
                    nothing = nothing && now == 0;
                }
            }
        };
        const auto key = [&](SDL_Scancode code, const char* twice) {
            for (int i = 0; i < (MutantOn(twice) ? 2 : 1); ++i) {
                s.Key(code, true);
                frame();
                s.Key(code, false);
                frame();
            }
        };
        s.Point(Aim::Right);
        frame();
        presses = {};
        for (int i = 0; i < 5; ++i) {
            s.Button(SDL_BUTTON_LEFT, true);
            s.Press(1, SDL_GAMEPAD_BUTTON_EAST, true);
            for (int held = 0; held < 3; ++held) frame();
            s.Button(SDL_BUTTON_LEFT, false);
            s.Press(1, SDL_GAMEPAD_BUTTON_EAST, false);
            for (int free = 0; free < 6; ++free) frame();
        }
        NEED(presses[0][kR2] == 5, std::to_string(presses[0][kR2]) + " of 5 clicks" + when);
        NEED(presses[1][kCircle] == 5, std::to_string(presses[1][kCircle]) + " of 5 presses of Player 2" + when);

        // The mouse and the controller take turns: each shows in the first step after it moves.
        for (int turn = 0; turn < 3; ++turn) {
            if (!MutantOn("device-switch-lost")) s.RightStick(0, 0, 32767);
            frame();
            NEED(Aims(s.Player(1), Aim::Down), "the controller does not take over" + when + ": " + Text(s.Player(1)));
            s.RightStick(0, 0, 0);
            s.Point(turn % 2 ? Aim::Right : Aim::Left);
            frame();
            NEED(Aims(s.Player(1), turn % 2 ? Aim::Right : Aim::Left), "the mouse does not take over" + when + ": " + Text(s.Player(1)));
        }

        // F1 opens on its press and closes on the next one; no step under it sees a button.
        presses = {};
        key(SDL_SCANCODE_F1, "f1-twice");
        NEED(AlnOverlay::CapturesInput(), "F1 did not open the menu once" + when);
        s.Press(0, SDL_GAMEPAD_BUTTON_NORTH, true);
        for (int i = 0; i < 4; ++i) {
            frame();
            NEED(nothing, "a button reaches the game under F1" + when);
        }
        s.Press(0, SDL_GAMEPAD_BUTTON_NORTH, false);
        frame();
        s.CloseMenu();
        frame();
        NEED(presses[0][kTriangle] == 0, "a button of the menu counts after it" + when);

        const bool full = (SDL_GetWindowFlags(s.Sdl()) & SDL_WINDOW_FULLSCREEN) != 0;
        key(SDL_SCANCODE_F11, "f11-twice");
        NEED(((SDL_GetWindowFlags(s.Sdl()) & SDL_WINDOW_FULLSCREEN) != 0) != full, "F11 did not change the window once" + when);
        key(SDL_SCANCODE_F11, "f11-twice");

        // Another size, another program and a controller that leaves, each between the steps of a slow stretch.
        s.Size(steps % 2 ? 1920 : 1280, steps % 2 ? 1080 : 720);
        s.Point(Aim::Up);
        frame();
        NEED(Aims(s.Player(1), Aim::Up), "the aim after another size" + when + ": " + Text(s.Player(1)));
        s.Button(SDL_BUTTON_LEFT, true);
        frame();
        s.SwitchAway();
        frame();
        NEED(nothing, "a button stays down in another program" + when);
        s.Button(SDL_BUTTON_LEFT, false);
        s.ShowGame();
        s.Press(1, SDL_GAMEPAD_BUTTON_EAST, true);
        frame();
        s.Unplug(1);
        frame();
        NEED(s.Player(2).buttons == 0, "a controller that left keeps its button" + when);
        s.Plug(1);
        frame();
        s.Wait(700);
    }
    return {};
}

struct Scenario {
    const char* name;
    std::string (*run)(Stage&);
};
constexpr Scenario kScenarios[] = {
    {"mouse buttons reach the game as bound", Buttons},
    {"every input can take every action", Remap},
    {"off means off, at once and until pressed again", Off},
    {"a controller and the mouse take turns", Controller},
    {"the keyboard and the mouse together", Keyboard},
    {"four controllers and the mouse", FourPads},
    {"a lost focus leaves nothing pressed", FocusLoss},
    {"F1 keeps its clicks", OptionsMenu},
    {"F1 changes the mouse in a match", MenuRows},
    {"the game's menus stop the aim", GameMenus},
    {"the text dialog keeps its clicks", TextDialog},
    {"window, display and scale changes", WindowChanges},
    {"repeated places, trackpads and touches", SmallMoves},
    {"the aim starts from the character", FromTheCharacter},
    {"everything at once", Mixed},
    {"the window's thread and the game's", TwoThreads},
    {"the F1 page fits every size", MenuLayouts},
};

std::string Clean(Stage& s, std::string (*run)(Stage&)) {
    s.Reset();
    return run(s);
}

// Under Gamescope the window may never be told it has the focus: the mouse plays on.
std::string GamescopeCursor(Stage& s) {
    s.Reset();
    s.Point(Aim::Right);
    s.SwitchAway();
    s.Point(Aim::Left);
    s.Frame();
    NEED(g_desk.crosshair && g_desk.cursor_shown, "unfocused under Gamescope: no crosshair while the mouse aims");
    return {};
}

int GamescopeChild(Stage& s) {
    constexpr const char* Cursor = "the crosshair under Gamescope without a focused window";
    const std::string cursor = CheckProperty(Cursor, [&] { return GamescopeCursor(s); });
    CheckMutant({"cursor-waits-for-the-focus", Cursor, "no crosshair while the mouse aims"}, cursor, [&] {
        ActiveMutant active("cursor-waits-for-the-focus");
        return GamescopeCursor(s);
    });
    CheckProperty("Gamescope without a focused window", [&]() -> std::string {
        s.Reset();
        s.Point(Aim::Right);
        s.SwitchAway();
        s.Point(Aim::Left);
        s.Button(SDL_BUTTON_LEFT, true);
        s.Frame();
        STEP(s.Is("unfocused under Gamescope", kR2, Aim::Left));
        s.Button(SDL_BUTTON_LEFT, false);
        s.Wait(60);
        return s.Is("let go under Gamescope", 0, Aim::Left);
    });
    std::printf("gamescope: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures;
}

void SetEnvironment(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool child = argc > 1 && !std::strcmp(argv[1], "--gamescope");
    for (const char* name : {"GAMESCOPE_WAYLAND_DISPLAY", "XDG_CURRENT_DESKTOP", "ALN_PAD_FILE", "ALN_PAD_RECORD", "ALN_PAD_REPLAY",
                             "ALN_PAD_MAP", "ALN_KEY_MAP", "SDL_GAMECONTROLLERCONFIG"})
        SetEnvironment(name, nullptr);
    if (child) SetEnvironment("GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0");
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    for (const char* backend : {"SDL_JOYSTICK_HIDAPI", "SDL_JOYSTICK_RAWINPUT", "SDL_JOYSTICK_DIRECTINPUT", "SDL_XINPUT_ENABLED",
                                "SDL_JOYSTICK_WGI", "SDL_JOYSTICK_GAMEINPUT", "SDL_JOYSTICK_MFI", "SDL_JOYSTICK_LINUX_CLASSIC"})
        SDL_SetHint(backend, "0");
    TestTempDir temp("aln-mouse-input");
    Stage stage(temp.path / "alienation.ini");
    stage.Start();
    if (std::strcmp(SDL_GetCurrentVideoDriver(), "dummy") != 0) {
        std::printf("FAIL: SDL runs the %s video driver\n", SDL_GetCurrentVideoDriver());
        return 1;
    }
    if (child) {
        const int failed = GamescopeChild(stage);
        stage.Stop();
        return failed ? 1 : 0;
    }
    std::map<std::string, std::string> baseline;
    const std::string only = argc > 1 ? argv[1] : "";
    if (only == "--bugreports06") {
        constexpr const char* Claim = "devices, F1, F11 and the window under one to four steps a frame";
        const std::string seen = CheckProperty(Claim, [&] { return Clean(stage, SeveralSteps); });
        for (const auto& [mutant, symptom] : {std::pair{"press-again-in-an-extra-step", "of 5 clicks"}, std::pair{"f1-twice", "F1 did not open the menu once"},
                                              std::pair{"f11-twice", "F11 did not change the window once"},
                                              std::pair{"device-switch-lost", "the controller does not take over"},
                                              std::pair{"button-stays-down", "clicks"}, std::pair{"game-reads-the-pad-under-f1", "a button reaches the game under F1"}}) {
            CheckMutant({mutant, Claim, symptom}, seen, [&] {
                stage.Reset();
                ActiveMutant active(mutant);
                return SeveralSteps(stage);
            });
        }
        stage.Stop();
        std::printf("mouse input: %d checks, %d failures\n", g_checks, g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    for (const Scenario& scenario : kScenarios) {
        if (!only.empty() && !std::strstr(scenario.name, only.c_str())) continue;
        baseline[scenario.name] = CheckProperty(scenario.name, [&] { return Clean(stage, scenario.run); });
    }
    const auto proof = [&](const char* mutant, std::string (*run)(Stage&), const char* symptom) {
        const Scenario& scenario = *std::find_if(std::begin(kScenarios), std::end(kScenarios), [&](const Scenario& s) { return s.run == run; });
        if (!baseline.contains(scenario.name)) return;
        CheckMutant({mutant, scenario.name, symptom}, baseline[scenario.name], [&] {
            stage.Reset();
            ActiveMutant active(mutant);
            return run(stage);
        });
    };
    proof("button-stays-down", Buttons, "the right button");
    proof("touch-counts-as-the-mouse", SmallMoves, "a touch");
    proof("mouse-works-while-off", Off, "turned off with the button down");
    proof("drift-takes-the-aim", Controller, "a stick that drifts");
    proof("controller-never-takes-the-aim", Controller, "the controller takes the aim");
    proof("virtual-controller-ignored", Controller, "the right stick");
    proof("virtual-controller-ignored", FourPads, "player 2");
    proof("focus-loss-keeps-the-button", FocusLoss, "a release never seen");
    proof("click-goes-through-f1", OptionsMenu, "a click made in the menu");
    proof("menu-keeps-a-lost-click", MenuRows, "a click on Mouse Aiming");
    proof("game-reads-the-pad-under-f1", OptionsMenu, "the button held as F1 opens");
    proof("aim-active-in-a-menu", GameMenus, "in a menu of the game: the mouse");
    proof("crosshair-kept-in-menus", GameMenus, "in a menu of the game: a crosshair");
    proof("resize-counts-as-a-move", WindowChanges, "the cursor's place after");
    proof("warp-counts-as-a-move", SmallMoves, "a repeated place");
    proof("menu-cut-by-the-screen", MenuLayouts, "the menu is cut by the screen");
    proof("menu-text-overlaps", MenuLayouts, "overlap");
    proof("row-out-of-view", MenuLayouts, "out of view");
    for (const char* build : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
        if (!only.empty() && only != "buttons") continue;
        const std::string claim = std::string("the left button shoots, the right one hits (") + build + ")";
        std::unique_ptr<GameButtons> game;
        const auto run = [&] {
            stage.Reset();
            if (!game) game = std::make_unique<GameButtons>(build);
            return GameActions(stage, *game);
        };
        const std::string seen = CheckProperty(claim.c_str(), run);
        constexpr const char* kProofs[][2] = {{"left-button-is-melee", "the left button does"},
                                              {"right-button-shoots", "the right button does"},
                                              {"r1-r2-inverted", "the left button does"},
                                              {"l1-l2-inverted", "the middle button as L2 does"}};
        for (const auto& [mutant, symptom] : kProofs) {
            CheckMutant({mutant, claim.c_str(), symptom}, seen, [&] {
                ActiveMutant active(mutant);
                return run();
            });
        }
    }
    if (only.empty() || !std::strcmp(only.c_str(), "cost")) CheckProperty("the mouse allocates nothing in a frame", [&] { return Clean(stage, Costs); });
    if (only.empty()) {
        const std::string command = "\"" + std::string(argv[0]) + "\" --gamescope";
#ifdef _WIN32
        CHECK(std::system(("\"" + command + "\"").c_str()) == 0);
#else
        CHECK(std::system(command.c_str()) == 0);
#endif
    }
    stage.Stop();
    std::printf("mouse input: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
