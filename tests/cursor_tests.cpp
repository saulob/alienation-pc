// Cursor visibility tests: the last-device state machine, the controller activity edges against the runtime's own
// stick and trigger thresholds, and how window.cpp drives them. Mouse aiming: the stick a cursor position gives. No
// window, no SDL.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "aln_cursor.h"
#include "aln_mouse_aim.h"
#include "aln_pad_axes.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ++g_failures;                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
        }                                                                                                      \
    } while (0)

using AlnCursor::ControllerState;

constexpr std::uint32_t Bit(int button) {
    return 1u << button;
}

constexpr std::uint32_t kCross = Bit(0);
constexpr std::uint32_t kCircle = Bit(1);
constexpr std::uint32_t kDpadUp = Bit(2);

int TriggerAt(int units) {
    return units * 128;
}

bool Apply(AlnCursor::State& state, bool gameplay = true, bool focused = true, bool overlay = false) {
    state.Update(gameplay, focused, overlay);
    return state.Visible();
}

std::string ReadSource(const char* path) {
    std::ifstream file(std::string(ALN_SOURCE_DIR) + "/" + path, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

int Count(const std::string& text, const std::string& needle) {
    int count = 0;
    for (std::size_t pos = 0; (pos = text.find(needle, pos)) != std::string::npos; pos += needle.size()) {
        ++count;
    }
    return count;
}

void TestInitialVisible() {
    AlnCursor::State state;
    CHECK(state.Visible());
    CHECK(state.LastDevice() == AlnCursor::Device::Mouse);
    CHECK(!state.Update(true, true, false).has_value());
    CHECK(state.Visible());
}

void TestMouseActivityShows() {
    AlnCursor::State state;
    state.KeyboardActivity();
    CHECK(!Apply(state));

    state.MouseMoved();
    CHECK(Apply(state));
    state.KeyboardActivity();
    CHECK(!Apply(state));

    state.MouseButtonPressed();
    CHECK(Apply(state));
    state.KeyboardActivity();
    CHECK(!Apply(state));

    state.MouseWheelMoved();
    CHECK(Apply(state));
}

void TestKeyboardActivityHides() {
    AlnCursor::State state;
    CHECK(Apply(state));
    state.KeyboardActivity();
    CHECK(!Apply(state));
}

void TestKeyRepeatAndHostShortcuts() {
    CHECK(AlnCursor::IsGameplayKey(false, false));
    CHECK(!AlnCursor::IsGameplayKey(true, false));
    CHECK(!AlnCursor::IsGameplayKey(false, true));
    CHECK(!AlnCursor::IsGameplayKey(true, true));

    AlnCursor::State state;
    state.KeyboardActivity();
    CHECK(!Apply(state));
    state.KeyboardActivity();
    CHECK(!Apply(state));
    state.MouseMoved();
    CHECK(Apply(state));
}

void TestControllerButtonHides() {
    AlnCursor::State state;
    AlnCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.buttons = kCross;
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));

    CHECK(!filter.Update(pad));
    state.MouseMoved();
    CHECK(Apply(state));
    CHECK(!filter.Update(pad));
    CHECK(Apply(state));

    pad.buttons |= kCircle;
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));

    pad.buttons = 0;
    CHECK(!filter.Update(pad));
    pad.buttons = kDpadUp;
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));
}

void TestStickCrossing() {
    AlnCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.left_x = AlnCursor::kStickDeadzone - 1;
    CHECK(!filter.Update(pad));
    pad.left_x = AlnCursor::kStickDeadzone;
    CHECK(filter.Update(pad));

    pad.left_x = 0;
    CHECK(!filter.Update(pad));
    pad.left_x = -AlnCursor::kStickDeadzone;
    CHECK(filter.Update(pad));

    pad.left_x = 0;
    CHECK(!filter.Update(pad));
    pad.right_y = AlnCursor::kStickDeadzone;
    CHECK(filter.Update(pad));
}

void TestHeldStickDoesNotOverrideMouse() {
    AlnCursor::State state;
    AlnCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.left_x = AlnCursor::kStickDeadzone;
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));

    state.MouseMoved();
    CHECK(Apply(state));
    CHECK(!filter.Update(pad));
    CHECK(Apply(state));

    pad.left_x = 0;
    CHECK(!filter.Update(pad));
    pad.left_x = AlnCursor::kStickDeadzone;
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));
}

void TestTriggerCrossing() {
    AlnCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.left_trigger = TriggerAt(AlnCursor::kTriggerThreshold) + 127;
    CHECK(!filter.Update(pad));
    pad.left_trigger = TriggerAt(AlnCursor::kTriggerThreshold + 1);
    CHECK(filter.Update(pad));

    pad.left_trigger = 0;
    CHECK(!filter.Update(pad));
    pad.right_trigger = TriggerAt(AlnCursor::kTriggerThreshold + 1);
    CHECK(filter.Update(pad));
}

void TestHeldTriggerDoesNotOverrideMouse() {
    AlnCursor::State state;
    AlnCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.left_trigger = TriggerAt(AlnCursor::kTriggerThreshold + 1);
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));

    state.MouseMoved();
    CHECK(Apply(state));
    CHECK(!filter.Update(pad));
    CHECK(Apply(state));

    pad.left_trigger = TriggerAt(AlnCursor::kTriggerThreshold);
    CHECK(!filter.Update(pad));
    pad.left_trigger = TriggerAt(AlnCursor::kTriggerThreshold + 1);
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));
}

// The runtime presses L2/R2 when (raw >> 7) > 30: the cursor reacts to exactly the trigger values the game takes as a press.
void TestTriggerMatchesGame() {
    int mismatches = 0;
    for (int raw = 0; raw <= 32767; ++raw) {
        AlnCursor::ControllerActivityFilter left, right;
        ControllerState pad;
        pad.left_trigger = raw;
        const bool game_pressed = (raw >> 7) > 30;
        mismatches += left.Update(pad) != game_pressed;
        pad.left_trigger = 0;
        pad.right_trigger = raw;
        mismatches += right.Update(pad) != game_pressed;
    }
    CHECK(mismatches == 0);

    const std::string pad = ReadSource("src/runtime_pad.c");
    CHECK(Contains(pad, "static uint8_t trigger(int16_t v) { int x=v>>7;"));
    CHECK(Contains(pad, "if (d->l2>30) d->buttons|=BTN_L2;") && Contains(pad, "if (d->r2>30) d->buttons|=BTN_R2;"));
}

// A stick the game reads as centred never hides the cursor, so drift the game ignores cannot either.
void TestStickDriftTheGameIgnores() {
    CHECK(AlnCursor::kStickDeadzone > static_cast<int>(ALN_STICK_DEADZONE * 32767.0f));
    int centred_but_active = 0;
    for (int raw = -32768; raw <= 32767; ++raw) {
        AlnCursor::ControllerActivityFilter filter;
        ControllerState pad;
        pad.left_x = raw;
        if (aln_stick_axis(static_cast<int16_t>(raw)) == 128 && filter.Update(pad)) ++centred_but_active;
    }
    CHECK(centred_but_active == 0);

    // Constant and jittering drift on every axis and trigger just inside the thresholds: never a start.
    AlnCursor::ControllerActivityFilter filter;
    ControllerState pad;
    std::uint32_t seed = 12345;
    int starts = 0;
    for (int i = 0; i < 10000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const int jitter = static_cast<int>(seed >> 24) % 64;
        pad.left_x = AlnCursor::kStickDeadzone - 1 - jitter;
        pad.left_y = -(AlnCursor::kStickDeadzone - 1) + jitter;
        pad.right_x = (i & 1) ? jitter : -jitter;
        pad.right_y = 1500;
        pad.left_trigger = TriggerAt(AlnCursor::kTriggerThreshold) + 127 - jitter;
        pad.right_trigger = jitter;
        starts += filter.Update(pad);
    }
    CHECK(starts == 0);
}

void TestDiagonalsAndDirectionChanges() {
    AlnCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.left_x = 6000;
    pad.left_y = -6000;
    CHECK(!filter.Update(pad));
    pad.left_x = AlnCursor::kStickDeadzone;
    CHECK(filter.Update(pad));

    // Straight from one side to the other within one event: still the same push, not a new one.
    pad.left_x = -AlnCursor::kStickDeadzone;
    CHECK(!filter.Update(pad));
    pad.left_x = 32767;
    CHECK(!filter.Update(pad));

    pad.left_x = 0;
    pad.left_y = 0;
    CHECK(!filter.Update(pad));
    pad.left_x = -20000;
    pad.left_y = 20000;
    CHECK(filter.Update(pad));
    pad.left_x = 20000;
    pad.left_y = -20000;
    CHECK(!filter.Update(pad));
}

void TestOverlayForcesVisible() {
    AlnCursor::State state;
    state.ControllerActivity();
    CHECK(!Apply(state));
    CHECK(Apply(state, true, true, true));
    CHECK(Apply(state, true, true, true));
    CHECK(!Apply(state, true, true, false));
    CHECK(state.LastDevice() == AlnCursor::Device::Controller);
}

void TestUiInputKeepsLastDevice() {
    AlnCursor::State state;
    state.ControllerActivity();
    CHECK(!Apply(state));
    CHECK(Apply(state, true, true, true));

    state.MouseMoved();
    state.MouseButtonPressed();
    state.KeyboardActivity();
    CHECK(Apply(state, true, true, true));
    CHECK(!Apply(state, true, true, false));
    CHECK(state.LastDevice() == AlnCursor::Device::Controller);

    AlnCursor::State keyboard;
    keyboard.KeyboardActivity();
    CHECK(!Apply(keyboard));
    CHECK(Apply(keyboard, true, true, true));
    keyboard.MouseMoved();
    CHECK(Apply(keyboard, true, true, true));
    CHECK(!Apply(keyboard, true, true, false));
    CHECK(keyboard.LastDevice() == AlnCursor::Device::Keyboard);
}

void TestFocus() {
    AlnCursor::State state;
    state.ControllerActivity();
    CHECK(!Apply(state));
    CHECK(Apply(state, true, false, false));
    CHECK(!Apply(state, true, true, false));

    CHECK(Apply(state, true, false, true));
    CHECK(Apply(state, true, true, true));
    CHECK(!Apply(state, true, true, false));
}

void TestWindowedAndBorderless() {
    // Both modes share the same path.
    AlnCursor::State windowed;
    windowed.ControllerActivity();
    CHECK(!Apply(windowed));
    windowed.MouseMoved();
    CHECK(Apply(windowed));

    AlnCursor::State borderless;
    borderless.ControllerActivity();
    CHECK(!Apply(borderless));
    borderless.MouseMoved();
    CHECK(Apply(borderless));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(!window.empty());
    CHECK(!Contains(window, "SDL_WINDOW_FULLSCREEN"));
}

void TestLauncherUnaffected() {
    AlnCursor::State state;
    state.KeyboardActivity();
    CHECK(Apply(state, false, true, false));
    state.ControllerActivity();
    CHECK(Apply(state, false, true, false));
    CHECK(state.LastDevice() == AlnCursor::Device::Mouse);

    const std::string launcher = ReadSource("launcher/host.cpp");
    CHECK(!launcher.empty());
    CHECK(!Contains(launcher, "AlnCursor"));
}

void TestControllersIndependent() {
    AlnCursor::ControllerActivityFilter first;
    AlnCursor::ControllerActivityFilter second;
    ControllerState a;
    ControllerState b;
    a.buttons = kCross;
    CHECK(first.Update(a));
    CHECK(!first.Update(a));

    b.buttons = kCircle;
    CHECK(second.Update(b));
    CHECK(!second.Update(b));

    a.buttons |= kCircle;
    CHECK(first.Update(a));
    CHECK(!second.Update(b));
}

void TestNoTimeout() {
    AlnCursor::State state;
    state.MouseMoved();
    for (int i = 0; i < 10000; ++i) {
        state.Update(true, true, false);
    }
    CHECK(state.Visible());

    state.KeyboardActivity();
    CHECK(!Apply(state));
    for (int i = 0; i < 10000; ++i) {
        state.Update(true, true, false);
    }
    CHECK(!state.Visible());

    const std::string header = ReadSource("gpu/shim/aln_cursor.h");
    CHECK(!header.empty());
    CHECK(!Contains(header, "chrono"));
    CHECK(!Contains(header, "kHideDelay"));
    CHECK(!Contains(header, "last_motion"));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(!window.empty());
    CHECK(!Contains(window, "kHideDelay"));
    CHECK(!Contains(window, "last_motion"));
}

// SDL_ShowCursor and SDL_HideCursor run only for a real change: Update reports each transition exactly once.
void TestNoRedundantVisibilityChanges() {
    AlnCursor::State state;
    bool shown = true;
    int changes = 0;
    const auto frame = [&](bool focused, bool overlay) {
        if (const auto visible = state.Update(true, focused, overlay)) {
            CHECK(*visible != shown);
            shown = *visible;
            ++changes;
        }
        CHECK(shown == state.Visible());
    };
    state.ControllerActivity();
    state.ControllerActivity();
    frame(true, false);
    for (int i = 0; i < 5; ++i) frame(true, false);
    state.KeyboardActivity();
    frame(true, false);
    state.MouseMoved();
    state.MouseMoved();
    frame(true, false);
    state.MouseWheelMoved();
    frame(true, false);
    frame(false, false);
    state.ControllerActivity();
    frame(false, false);
    frame(true, false);
    CHECK(changes == 3 && !shown);
}

// Opened and closed between two frames: the cursor never changes, and the last device is the one from before.
void TestOverlayBetweenFramesNoFlicker() {
    AlnCursor::State state;
    state.ControllerActivity();
    CHECK(!Apply(state));
    CHECK(!state.Update(true, true, false).has_value());
    CHECK(state.LastDevice() == AlnCursor::Device::Controller);

    AlnCursor::State mouse;
    mouse.MouseMoved();
    CHECK(!mouse.Update(true, true, true).has_value());
    CHECK(!mouse.Update(true, true, false).has_value());
    CHECK(mouse.Visible() && mouse.LastDevice() == AlnCursor::Device::Mouse);

    AlnCursor::State keyboard;
    keyboard.KeyboardActivity();
    CHECK(!Apply(keyboard));
    for (int i = 0; i < 20; ++i) {
        CHECK(Apply(keyboard, true, true, true));
        CHECK(!Apply(keyboard, true, true, false));
    }
    CHECK(keyboard.LastDevice() == AlnCursor::Device::Keyboard);
}

// Minimized or behind another window the cursor is the system's; restored, the last device decides again.
void TestMinimizeAndRestore() {
    AlnCursor::State state;
    state.KeyboardActivity();
    CHECK(!Apply(state));
    CHECK(Apply(state, true, false, false));
    CHECK(Apply(state, true, false, false));
    CHECK(!Apply(state, true, true, false));

    state.MouseMoved();
    CHECK(Apply(state, true, false, false));
    CHECK(Apply(state, true, true, false));
}

// A controller that disconnects and comes back starts with nothing held (window.cpp drops its state on removal).
void TestReconnectedControllerStartsFresh() {
    AlnCursor::State state;
    ControllerState pad;
    pad.buttons = kCross;
    {
        AlnCursor::ControllerActivityFilter before;
        CHECK(before.Update(pad));
        CHECK(!before.Update(pad));
    }
    state.MouseMoved();
    CHECK(Apply(state));
    AlnCursor::ControllerActivityFilter after;
    CHECK(after.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));
    CHECK(!after.Update(pad));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(Contains(window, "case SDL_EVENT_GAMEPAD_ADDED:\n    case SDL_EVENT_GAMEPAD_REMOVED:\n        pad_activity.erase(event.gdevice.which);"));
}

// Two controllers with input held and the mouse in use: only a new press on either one takes the cursor away.
void TestHeldControllersAndMouse() {
    AlnCursor::State state;
    AlnCursor::ControllerActivityFilter first, second;
    ControllerState a, b;
    a.buttons = kCross;
    b.right_trigger = TriggerAt(AlnCursor::kTriggerThreshold + 10);
    b.right_x = -AlnCursor::kStickDeadzone;
    CHECK(first.Update(a));
    CHECK(second.Update(b));
    state.ControllerActivity();
    CHECK(!Apply(state));

    state.MouseMoved();
    CHECK(Apply(state));
    for (int i = 0; i < 100; ++i) {
        CHECK(!first.Update(a));
        CHECK(!second.Update(b));
    }
    CHECK(Apply(state));
    b.buttons = kDpadUp;
    CHECK(second.Update(b));
    state.ControllerActivity();
    CHECK(!Apply(state));
}

// How window.cpp feeds the state machine: one Show/Hide pair, only on a change; the cursor shown again when the window
// goes; input the overlay takes, repeats and host shortcuts never change the last device.
void TestWindowIntegration() {
    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(!window.empty());
    CHECK(Count(window, "SDL_HideCursor()") == 1 && Count(window, "SDL_ShowCursor()") == 2);
    const std::size_t update = window.find("if (const auto visible = cursor.Update(true, focused, AlnOverlay::CapturesInput())) {");
    CHECK(update != std::string::npos && window.find("SDL_HideCursor()") > update && window.find("SDL_ShowCursor()", update) > update);
    CHECK(Contains(window, "WindowSDL::~WindowSDL() {\n    SDL_ShowCursor();"));
    CHECK(Contains(window, "(SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0"));

    const std::size_t overlay = window.find("if (AlnOverlay::HandleEvent(event)) {");
    CHECK(overlay != std::string::npos);
    for (const char* change : {"cursor.ControllerActivity()", "cursor.MouseMoved()", "cursor.MouseButtonPressed()",
                               "cursor.MouseWheelMoved()", "cursor.KeyboardActivity()"}) {
        CHECK(window.find(change) > overlay && Count(window, change) == 1);
    }
    CHECK(Contains(window, "if (controller_activity && !ui) {"));
    CHECK(Count(window, "            if (!ui) {\n                cursor.Mouse") == 3);
    CHECK(Contains(window, "const bool host_shortcut = window_shortcut || hud_key;"));
    CHECK(Contains(window, "AlnCursor::IsGameplayKey(event.key.repeat, host_shortcut) && !ui"));
    CHECK(Count(window, "UpdateCursor();") == 1);
}

bool Aims(const AlnMouseAim::View& view, int x, int y, const AlnMouseAim::Tuning& tuning = {}) {
    const auto stick = AlnMouseAim::StickTowards(view, tuning);
    return stick && stick->x == x && stick->y == y;
}

AlnMouseAim::View FullHd(float cursor_x, float cursor_y) {
    return {cursor_x, cursor_y, 1920, 1080, 1920, 1080, false};
}

// The cursor's direction from the centre of the image, always at full deflection.
void TestMouseAimDirection() {
    CHECK(Aims(FullHd(1920, 540), 255, 128) && Aims(FullHd(0, 540), 0, 128));
    CHECK(Aims(FullHd(960, 0), 128, 0) && Aims(FullHd(960, 1080), 128, 255));
    CHECK(Aims(FullHd(1260, 240), 218, 37) && Aims(FullHd(660, 840), 37, 218));

    int off = 0;
    for (int degrees = 0; degrees < 360; ++degrees) {
        const double angle = degrees * 3.14159265358979323846 / 180.0;
        const auto stick = AlnMouseAim::StickTowards(
            FullHd(static_cast<float>(960 + 400 * std::cos(angle)), static_cast<float>(540 + 400 * std::sin(angle))), {});
        if (!stick) {
            ++off;
            continue;
        }
        const double x = stick->x - 127.5, y = stick->y - 127.5;
        const double cross = x * std::sin(angle) - y * std::cos(angle), dot = x * std::cos(angle) + y * std::sin(angle);
        off += std::fabs(std::atan2(cross, dot)) > 0.01 || std::fabs(std::hypot(x, y) - 127.5) > 1.0;
    }
    CHECK(off == 0);
}

// On the character there is no direction; just outside the radius there is.
void TestMouseAimDeadRadius() {
    CHECK(!AlnMouseAim::StickTowards(FullHd(960, 540), {}));
    CHECK(!AlnMouseAim::StickTowards(FullHd(981, 540), {}) && Aims(FullHd(983, 540), 255, 128));
    CHECK(!AlnMouseAim::StickTowards({10.0f, 10.0f, 0, 0, 1920, 1080, false}, {}));
    CHECK(!AlnMouseAim::StickTowards(FullHd(std::nanf(""), 540), {}));
}

// The image, not the window, holds the character: bars around it move nothing, and a stretched image aims in its own shape.
void TestMouseAimFollowsTheImage() {
    CHECK(!AlnMouseAim::StickTowards({960, 600, 1920, 1200, 1920, 1080, false}, {}));
    CHECK(Aims({1260, 300, 1920, 1200, 1920, 1080, false}, 218, 37));
    CHECK(Aims({750, 250, 1000, 1000, 1920, 1080, false}, 218, 37));
    CHECK(Aims({750, 250, 1000, 1000, 1920, 1080, true}, 239, 65));
    CHECK(Aims({500, 200, 800, 600, 0, 0, false}, 218, 37));
}

void TestMouseAimTuning() {
    CHECK(!AlnMouseAim::StickTowards(FullHd(960, 648), {.origin_y = 60}));
    CHECK(Aims(FullHd(960, 540), 128, 0, {.origin_y = 60}) && Aims(FullHd(960, 540), 255, 128, {.origin_x = 40}));
    CHECK(Aims(FullHd(1260, 240), 185, 13, {.vertical_scale = 200}));
}

constexpr float kPi = 3.14159265f;
constexpr float kWeapon = 1.1f;

// A mission camera: looking down at `pitch`, turned by `yaw`, `distance` from the point it looks at. `mirrored` is the other
// handedness of the world.
struct TestCamera {
    float pitch = 48.0f, yaw = 0.0f, fov = 47.0f, distance = 14.0f, aspect = 16.0f / 9.0f;
    bool mirrored = false;
    float right[3], forward[2]; ///< on the ground
    AlnAimWorld world{};

    TestCamera& Look(float at_x, float at_z) {
        const float p = pitch * kPi / 180.0f, a = yaw * kPi / 180.0f, hand = mirrored ? -1.0f : 1.0f;
        const float view[3] = {std::sin(a) * std::cos(p), -std::sin(p), std::cos(a) * std::cos(p)};
        const float up[3] = {std::sin(a) * std::sin(p), std::cos(p), std::cos(a) * std::sin(p)};
        right[0] = std::cos(a) * hand, right[1] = 0.0f, right[2] = -std::sin(a) * hand;
        forward[0] = std::sin(a), forward[1] = std::cos(a);
        const float eye[3] = {at_x - view[0] * distance, -view[1] * distance, at_z - view[2] * distance};
        const float scale_y = 1.0f / std::tan(fov * kPi / 360.0f), scale_x = scale_y / aspect;
        float* m = world.clip;
        m[12] = m[13] = m[15] = 0.0f;
        for (int i = 0; i < 3; ++i) {
            m[4 * i] = right[i] * scale_x, m[4 * i + 1] = up[i] * scale_y, m[4 * i + 2] = view[i], m[4 * i + 3] = view[i];
            m[12] -= eye[i] * m[4 * i], m[13] -= eye[i] * m[4 * i + 1], m[15] -= eye[i] * m[4 * i + 3];
        }
        m[14] = m[15] - 0.1f;
        return *this;
    }
    TestCamera& Player(float x, float y, float z) {
        world.player[0] = x, world.player[1] = y, world.player[2] = z;
        return *this;
    }
};

float DegreesOff(const AlnMouseAim::Stick& stick, float x, float y) {
    const float sx = static_cast<float>(stick.x) - 127.5f, sy = static_cast<float>(stick.y) - 127.5f;
    return std::fabs(std::atan2(sx * y - sy * x, sx * x + sy * y)) * 180.0f / kPi;
}

// The cursor over the spot a weapon pointing in each direction hits: the stick is that direction, wherever the character
// stands on screen and whichever way the camera looks. From a fixed origin it is far off as soon as the camera stays behind.
void TestMouseAimInTheWorld() {
    float worst = 0.0f, worst_fixed = 0.0f;
    int missing = 0;
    for (const bool mirrored : {false, true}) {
        for (const float yaw : {0.0f, 45.0f, 135.0f, -100.0f}) {
            for (const float pitch : {35.0f, 48.0f, 70.0f}) {
                for (const auto& [side, ahead] : {std::pair{0.0f, 0.0f}, {8.0f, 0.0f}, {-9.0f, 3.0f}, {2.0f, -4.0f}, {5.0f, 5.0f}}) {
                    TestCamera camera{.pitch = pitch, .yaw = yaw, .mirrored = mirrored, .right = {}, .forward = {}};
                    camera.Look(120.0f, -340.0f);
                    camera.Player(120.0f + side * camera.right[0] + ahead * camera.forward[0], 0.0f,
                                  -340.0f + side * camera.right[2] + ahead * camera.forward[1]);
                    for (int degrees = 0; degrees < 360; degrees += 10) {
                        const float x = std::sin(static_cast<float>(degrees) * kPi / 180.0f);
                        const float y = -std::cos(static_cast<float>(degrees) * kPi / 180.0f);
                        AlnAimWorld target = camera.world;
                        target.player[0] += 3.5f * (x * camera.right[0] - y * camera.forward[0]);
                        target.player[2] += 3.5f * (x * camera.right[2] - y * camera.forward[1]);
                        auto cursor = AlnMouseAim::OnScreen(target, kWeapon);
                        if (!cursor) {
                            ++missing;
                            continue;
                        }
                        cursor->aspect = camera.aspect;
                        const auto aim = AlnMouseAim::StickInWorld(*cursor, camera.world, kWeapon);
                        if (!aim.usable || !aim.stick) {
                            ++missing;
                            continue;
                        }
                        worst = std::max(worst, DegreesOff(*aim.stick, x, y));
                        if (const auto fixed = AlnMouseAim::StickFrom(*cursor, {50, 41, 145}); fixed && side == 8.0f) {
                            worst_fixed = std::max(worst_fixed, DegreesOff(*fixed, x, y));
                        }
                    }
                }
            }
        }
    }
    std::printf("mouse aiming in the world: at most %.2f degrees off, from the fixed origin %.0f\n", worst, worst_fixed);
    CHECK(missing == 0);
    CHECK(worst < 0.6f && worst_fixed > 60.0f);
}

// Uneven ground, a weapon height that is off, the character under the cursor, and a cursor over no ground.
void TestMouseAimWorldLimits() {
    TestCamera camera{.right = {}, .forward = {}};
    camera.Look(0.0f, 0.0f).Player(0.0f, 0.0f, 0.0f);
    const auto origin = AlnMouseAim::OnScreen(camera.world, kWeapon);
    const auto feet = AlnMouseAim::OnScreen(camera.world, 0.0f);
    CHECK(origin && feet && std::fabs(feet->across - 0.5f) < 1e-4f && std::fabs(feet->down - 0.5f) < 1e-4f);
    CHECK(origin->down < feet->down && std::fabs(origin->across - 0.5f) < 1e-4f);
    AlnMouseAim::Spot cursor = *origin;
    cursor.aspect = camera.aspect;
    auto aim = AlnMouseAim::StickInWorld(cursor, camera.world, kWeapon);
    CHECK(aim.usable && !aim.stick && std::fabs(aim.origin.down - origin->down) < 1e-6f);
    cursor.across += 0.02f;
    aim = AlnMouseAim::StickInWorld(cursor, camera.world, kWeapon);
    CHECK(aim.usable && aim.stick && aim.stick->x == 255 && std::abs(aim.stick->y - 128) <= 1);

    // The camera follows a character on higher ground: the same picture, the same answer.
    TestCamera high = camera;
    high.world.clip[12] -= 20.0f * high.world.clip[4];
    high.world.clip[13] -= 20.0f * high.world.clip[5];
    high.world.clip[15] -= 20.0f * high.world.clip[7];
    high.Player(0.0f, 20.0f, 0.0f);
    const auto same = AlnMouseAim::StickInWorld({0.8f, 0.3f, camera.aspect}, high.world, kWeapon);
    const auto level = AlnMouseAim::StickInWorld({0.8f, 0.3f, camera.aspect}, camera.world, kWeapon);
    CHECK(same.usable && level.usable && same.stick && level.stick && same.stick->x == level.stick->x && same.stick->y == level.stick->y);

    // Off by 30 cm in the weapon's height costs little.
    float worst = 0.0f;
    for (int degrees = 0; degrees < 360; degrees += 5) {
        const float a = static_cast<float>(degrees) * kPi / 180.0f;
        const AlnMouseAim::Spot at{0.5f + 0.35f * std::cos(a) / camera.aspect, origin->down + 0.35f * std::sin(a), camera.aspect};
        const auto right_height = AlnMouseAim::StickInWorld(at, camera.world, kWeapon);
        const auto wrong_height = AlnMouseAim::StickInWorld(at, camera.world, kWeapon + 0.3f);
        CHECK(right_height.stick && wrong_height.stick);
        if (right_height.stick && wrong_height.stick) {
            worst = std::max(worst, DegreesOff(*wrong_height.stick, static_cast<float>(right_height.stick->x) - 127.5f,
                                               static_cast<float>(right_height.stick->y) - 127.5f));
        }
    }
    std::printf("weapon height off by 30 cm: at most %.1f degrees\n", worst);
    CHECK(worst < 6.0f);

    // A flat camera sees the horizon: above it, behind the camera and straight down there is no answer, never a wrong one.
    TestCamera flat{.pitch = 10.0f, .right = {}, .forward = {}};
    flat.Look(0.0f, 0.0f).Player(0.0f, 0.0f, 0.0f);
    CHECK(!AlnMouseAim::StickInWorld({0.5f, 0.05f, flat.aspect}, flat.world, kWeapon).usable);
    CHECK(AlnMouseAim::StickInWorld({0.5f, 0.9f, flat.aspect}, flat.world, 0.0f).usable);
    flat.Player(0.0f, 0.0f, -40.0f);
    CHECK(!AlnMouseAim::StickInWorld({0.5f, 0.9f, flat.aspect}, flat.world, kWeapon).usable);
    TestCamera down{.pitch = 90.0f, .right = {}, .forward = {}};
    down.Look(0.0f, 0.0f).Player(0.0f, 0.0f, 0.0f);
    down.world.clip[3] = down.world.clip[11] = 0.0f;
    CHECK(!AlnMouseAim::StickInWorld({0.7f, 0.7f, down.aspect}, down.world, kWeapon).usable);
    CHECK(!AlnMouseAim::StickInWorld({std::nanf(""), 0.5f, camera.aspect}, camera.world, kWeapon).stick);
    CHECK(!AlnMouseAim::StickInWorld({0.7f, 0.7f, camera.aspect}, AlnAimWorld{}, kWeapon).usable);
}

void TestMouseAimWiring() {
    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(Contains(window, "void WindowSDL::UpdateCursor() {\n    if (AlnSettings::Get().mouse_enabled) {\n        return;"));
    CHECK(Contains(window, "    if (!settings.mouse_enabled) {\n        return;"));
    CHECK(Contains(window, "    UpdateCursor();\n    UpdateMouse();\n    return is_open;"));
    // After the gamepad's right stick and the keys, and below the returns for a menu or an unfocused window.
    const std::string pad = ReadSource("src/runtime_pad.c");
    const std::size_t aim = pad.find("if (d->right_x==128 && d->right_y==128) {\n        AlnAimWorld world;\n"
                                     "        alngpu_mouse_aim_stick(aim_world_read(&world) ? &world : NULL,&d->right_x,&d->right_y);");
    CHECK(aim != std::string::npos && Count(pad, "alngpu_mouse_aim_stick") == 1);
    for (const char* earlier : {"if (alngpu_overlay_captures_input()) return; /* settings menu open", "    if (away) return;",
                                "SDL_GAMEPAD_AXIS_RIGHTY", "ALN_KEY_RIGHT_STICK_DOWN"}) {
        CHECK(pad.find(earlier) < aim);
    }
    // Without the setting the game's camera code stays as it is.
    CHECK(Contains(ReadSource("src/loader.c"), "if (aim_camera_bytes && alngpu_mouse_enabled())\n        aim_camera_install("));
    // The game shoots with R2 and hits with R1.
    CHECK(Contains(pad, "(held & SDL_BUTTON_LMASK ? BTN_R2 : 0u)|(held & SDL_BUTTON_RMASK ? BTN_R1 : 0u)"));
}

void TestNoSecondGamepadPath() {
    const std::string header = ReadSource("gpu/shim/aln_cursor.h");
    CHECK(!header.empty());
    CHECK(!Contains(header, "SDL_"));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(!window.empty());
    CHECK(!Contains(window, "SDL_GetGamepads"));
    CHECK(!Contains(window, "SDL_OpenGamepad"));
    CHECK(Count(window, "SDL_InitSubSystem") == 1);
    CHECK(Count(window, "SDL_INIT_GAMEPAD") == 1);
}

} // namespace

int main() {
    TestInitialVisible();
    TestMouseActivityShows();
    TestKeyboardActivityHides();
    TestKeyRepeatAndHostShortcuts();
    TestControllerButtonHides();
    TestStickCrossing();
    TestHeldStickDoesNotOverrideMouse();
    TestTriggerCrossing();
    TestHeldTriggerDoesNotOverrideMouse();
    TestTriggerMatchesGame();
    TestStickDriftTheGameIgnores();
    TestDiagonalsAndDirectionChanges();
    TestNoRedundantVisibilityChanges();
    TestOverlayBetweenFramesNoFlicker();
    TestMinimizeAndRestore();
    TestReconnectedControllerStartsFresh();
    TestHeldControllersAndMouse();
    TestWindowIntegration();
    TestOverlayForcesVisible();
    TestUiInputKeepsLastDevice();
    TestFocus();
    TestWindowedAndBorderless();
    TestLauncherUnaffected();
    TestControllersIndependent();
    TestNoTimeout();
    TestMouseAimDirection();
    TestMouseAimDeadRadius();
    TestMouseAimFollowsTheImage();
    TestMouseAimTuning();
    TestMouseAimInTheWorld();
    TestMouseAimWorldLimits();
    TestMouseAimWiring();
    TestNoSecondGamepadPath();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
