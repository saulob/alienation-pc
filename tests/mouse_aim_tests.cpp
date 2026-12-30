// Mouse aiming (PR #29, issue #24): the aim against an independent camera over window shapes and display scales, which
// device aims, what the mouse holds, the F1 rows, the saved settings, the cost per sample, and counter-proofs.
// usage: aln-mouse-aim-tests [IMAGE_DIR]   the folder holding <build>/boot.bin, build/image by default
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "aim_camera_sites.h"
#include "aim_player.h"
#include "aln_mouse_aim.h"
#include "aln_mouse_input.h"
#include "aln_options_menu.h"
#include "aln_settings.h"
#include "effect_counts.h"
#include "issue26_check.h"
#include "settings.h"
#include "ultrawide_camera.h"

std::uint32_t g_particle_site = 0;

namespace {

namespace fs = std::filesystem;
constexpr float kPi = 3.14159265f;
constexpr float kWeapon = 1.1f;

fs::path Scratch() {
    static const fs::path folder = [] {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        fs::path made = fs::temp_directory_path() / ("aln-mouse-aim-" + std::to_string(stamp));
        fs::create_directories(made);
        return made;
    }();
    return folder;
}

std::string ReadText(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string WriteSettings(const std::string& name, const std::string& text) {
    const fs::path path = Scratch() / name;
    std::ofstream(path, std::ios::binary) << text;
    return path.string();
}

// ---- The reference camera: an eye, its three axes and a vertical field of view; nothing of the code under test. ----

struct Vector {
    float x, y, z;
};
Vector operator+(Vector a, Vector b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vector operator-(Vector a, Vector b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vector operator*(Vector a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Vector a, Vector b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

struct Camera {
    Vector eye, right, up, view, forward; // forward: the view flattened onto the ground
    float tangent, aspect;

    Camera(float pitch, float yaw, float fov, float distance, float image_aspect, Vector at) : aspect(image_aspect) {
        const float p = pitch * kPi / 180.0f, a = yaw * kPi / 180.0f;
        forward = {std::sin(a), 0.0f, std::cos(a)};
        right = {std::cos(a), 0.0f, -std::sin(a)};
        view = forward * std::cos(p) + Vector{0.0f, -std::sin(p), 0.0f};
        up = forward * std::sin(p) + Vector{0.0f, std::cos(p), 0.0f};
        eye = at - view * distance;
        tangent = std::tan(fov * kPi / 360.0f);
    }
    // 0..1 across and down the image.
    bool Project(Vector point, float& across, float& down) const {
        const Vector d = point - eye;
        const float depth = Dot(d, view);
        if (!(depth > 0.01f)) return false;
        across = 0.5f + 0.5f * Dot(d, right) / (depth * tangent * aspect);
        down = 0.5f - 0.5f * Dot(d, up) / (depth * tangent);
        return true;
    }
    // The same camera as the game keeps it: world to clip, row vectors.
    AlnAimWorld World(Vector player) const {
        AlnAimWorld world{};
        const Vector x = right * (1.0f / (tangent * aspect)), y = up * (1.0f / tangent);
        const Vector columns[4] = {x, y, view, view};
        for (int c = 0; c < 4; ++c) {
            world.clip[c] = columns[c].x, world.clip[4 + c] = columns[c].y, world.clip[8 + c] = columns[c].z;
            world.clip[12 + c] = -Dot(eye, columns[c]);
        }
        world.clip[14] -= 0.1f;
        world.player[0] = player.x, world.player[1] = player.y, world.player[2] = player.z;
        return world;
    }
};

struct Display {
    int window_width, window_height; // pixels
    float density;
    int image_width, image_height;
    bool stretch;
};

std::vector<Display> Displays() {
    constexpr std::pair<int, int> windows[] = {{1280, 720},  {1280, 800},  {1920, 1080}, {1920, 1200}, {2560, 1080},
                                               {2560, 1440}, {3440, 1440}, {3840, 2160}, {3840, 1600}, {5120, 1440},
                                               {1024, 768},  {1000, 1400}};
    // Render resolutions apart from the window: 16:9, 16:10, 4:3, 5:4, 21:9, 32:9.
    constexpr std::pair<int, int> images[] = {{1920, 1080}, {1152, 720},  {640, 480},
                                              {600, 480},   {3440, 1440}, {3840, 1080}};
    std::vector<Display> displays;
    for (const auto& [width, height] : windows)
        for (const auto& [image_width, image_height] : images)
            for (const float density : {1.0f, 1.5f, 2.25f})
                for (const bool stretch : {false, true})
                    displays.push_back({width, height, density, image_width, image_height, stretch});
    return displays;
}

// Where a point of the image is in the window's pixels, worked out here and not by AlnPresentBlit.
void ToWindow(const Display& d, float across, float down, float& x, float& y) {
    double width = d.window_width, height = d.window_height;
    if (!d.stretch) {
        const double scale = std::min(width / d.image_width, height / d.image_height);
        width = d.image_width * scale;
        height = d.image_height * scale;
    }
    x = static_cast<float>((d.window_width - width) / 2.0 + across * width);
    y = static_cast<float>((d.window_height - height) / 2.0 + down * height);
}

float Degrees(const AlnMouseAim::Stick& stick, float x, float y) {
    const float sx = static_cast<float>(stick.x) - 127.5f, sy = static_cast<float>(stick.y) - 127.5f;
    return std::fabs(std::atan2(sx * y - sy * x, sx * x + sy * y)) * 180.0f / kPi;
}

struct Errors {
    double sum = 0.0, worst = 0.0;
    std::size_t count = 0;
    void Add(double value) {
        sum += value;
        worst = std::max(worst, value);
        ++count;
    }
    double Mean() const { return count ? sum / static_cast<double>(count) : 0.0; }
};

struct Accuracy {
    Errors angle, near_angle, pixels, fixed;
    int missing = 0;
};

// ---- The properties, run on the code and on each changed copy of it. ----

template <class P>
Accuracy MeasureAim() {
    Accuracy result;
    int turn = 0;
    for (const Display& d : Displays()) {
        const float aspect = static_cast<float>(d.image_width) / static_cast<float>(d.image_height);
        const auto spot_of = [&](float across, float down) {
            typename P::View view{};
            float x, y;
            ToWindow(d, across, down, x, y);
            view.cursor_x = x / d.density, view.cursor_y = y / d.density;
            view.window_width = d.window_width, view.window_height = d.window_height;
            view.image_width = d.image_width, view.image_height = d.image_height;
            view.stretch = d.stretch;
            view.density = d.density;
            return P::OnImage(view);
        };
        ++turn;
        const float pitch = 35.0f + static_cast<float>(turn % 4) * 12.0f;
        const float yaw = static_cast<float>(turn % 8) * 45.0f - 100.0f;
        const float distance = turn % 3 ? 14.0f : 22.0f, fov = turn % 2 ? 47.0f : 60.0f;
        const Camera camera(pitch, yaw, fov, distance, aspect, {120.0f, 0.0f, -340.0f});
        // The camera stays behind: the character is up to a few metres off its centre, and above or below the ground there.
        const Vector player = Vector{120.0f, turn % 5 ? 0.0f : 1.5f, -340.0f} +
                              camera.right * (static_cast<float>(turn % 7) - 3.0f) +
                              camera.forward * (static_cast<float>(turn % 3) - 1.0f) * 2.0f;
        const Vector weapon = player + Vector{0.0f, kWeapon, 0.0f};
        const AlnAimWorld world = camera.World(player);
        for (const float reach : {0.9f, 3.5f}) {
            for (int degrees = 0; degrees < 360; degrees += 15) {
                const float sx = std::sin(static_cast<float>(degrees) * kPi / 180.0f);
                const float sy = -std::cos(static_cast<float>(degrees) * kPi / 180.0f);
                const Vector target = weapon + (camera.right * sx - camera.forward * sy) * reach;
                float across, down, from_across, from_down;
                if (!camera.Project(target, across, down) || !camera.Project(weapon, from_across, from_down)) continue;
                const auto spot = spot_of(across, down);
                if (!spot) {
                    ++result.missing;
                    continue;
                }
                const auto aim = P::StickInWorld(*spot, world, kWeapon);
                if (std::hypot((across - from_across) * aspect, down - from_down) <= AlnMouseAim::kDeadRadius * 1.5f) continue;
                if (!aim.usable || !aim.stick) {
                    ++result.missing;
                    continue;
                }
                const double off = Degrees({aim.stick->x, aim.stick->y}, sx, sy);
                (reach < 1.0f ? result.near_angle : result.angle).Add(off);
                const float ex = static_cast<float>(aim.stick->x) - 127.5f, ey = static_cast<float>(aim.stick->y) - 127.5f;
                const float length = std::hypot(ex, ey);
                float shot_across, shot_down, wx, wy, tx, ty;
                if (camera.Project(weapon + (camera.right * (ex / length) - camera.forward * (ey / length)) * reach,
                                   shot_across, shot_down)) {
                    ToWindow(d, shot_across, shot_down, wx, wy);
                    ToWindow(d, across, down, tx, ty);
                    result.pixels.Add(std::hypot(wx - tx, wy - ty));
                }
            }
        }
        // The fixed origin, in menus and without a camera: the direction on the image itself.
        for (int degrees = 0; degrees < 360; degrees += 30) {
            const float sx = std::sin(static_cast<float>(degrees) * kPi / 180.0f);
            const float sy = -std::cos(static_cast<float>(degrees) * kPi / 180.0f);
            const auto spot = spot_of(0.5f + 0.2f * sx / aspect, 0.5f + 0.2f * sy);
            if (!spot) continue;
            if (const auto stick = P::StickFrom(*spot)) result.fixed.Add(Degrees({stick->x, stick->y}, sx, sy));
        }
    }
    return result;
}

template <class P>
std::string AimFailures() {
    const Accuracy a = MeasureAim<P>();
    std::string seen;
    if (a.missing) seen += std::to_string(a.missing) + " cursors gave no aim; ";
    if (a.angle.worst > 1.5 || a.near_angle.worst > 4.0) {
        seen += "degrees off: at most " + std::to_string(a.angle.worst) + ", near " + std::to_string(a.near_angle.worst) + "; ";
    }
    if (a.fixed.worst > 1.0) seen += "degrees off from the fixed origin: " + std::to_string(a.fixed.worst) + "; ";
    return seen;
}

template <class P>
std::string InputFailures() {
    std::string seen;
    const auto want = [&](bool held, const char* what) {
        if (!held) seen += std::string(what) + "; ";
    };
    using Source = typename P::Source;
    const std::uint32_t left = 1u << ALN_MOUSE_LEFT;
    {
        typename P::State state;
        state.Motion(100.0f, 100.0f);
        state.Motion(103.0f, 102.0f);
        want(state.Current() == Source::None, "noise took the aim");
        want(!state.Aim(128, 128, false, true, 1), "a still mouse aims");
        state.Motion(110.0f, 100.0f);
        want(state.Current() == Source::Mouse && state.Aim(128, 128, false, true, 2), "movement did not aim");
        want(!state.Aim(128, 128, false, false, 3), "the mouse drives a menu");
        want(state.Aim(128 + 30, 128, false, true, 4), "drift took the aim");
        want(!state.Aim(255, 128, false, true, 5) && state.Current() == Source::Stick, "the stick did not take the aim");
        want(!state.Aim(128, 128, false, true, 6), "a released stick went back to the still mouse");
        want(!state.Aim(128, 128, false, true, 7), "a released stick went back to the still mouse");
        state.Motion(130.0f, 130.0f);
        want(state.Aim(128, 128, false, true, 8), "movement did not take the aim back");
    }
    {
        typename P::State state; // a stick resting far off centre
        state.Aim(255, 128, false, true, 1);
        state.Motion(0.0f, 0.0f);
        state.Motion(50.0f, 0.0f);
        want(state.Aim(255, 128, false, true, 2), "a held stick took the mouse's aim back");
        want(!state.Aim(128, 0, false, true, 3), "a turned stick did not take the aim");
    }
    {
        typename P::State state;
        state.Block(true);
        state.Button(ALN_MOUSE_LEFT, true, 1000);
        state.Wheel(true, 1, 1000);
        state.Block(false);
        want(state.Sample(false, 1001) == 0, "a click went through the menu");
        state.Button(ALN_MOUSE_LEFT, true, 2000);
        want(state.Sample(false, 2001) == left, "a press was lost");
        state.Block(true);
        state.Block(false);
        want(state.Sample(false, 3000) == 0, "a button stayed down after focus was lost");
    }
    {
        typename P::State state; // a click that closes a menu of the game, held while play goes on
        const std::uint32_t wheel = 1u << ALN_MOUSE_WHEEL_UP;
        state.Aim(128, 128, false, false, 1000);
        state.Button(ALN_MOUSE_LEFT, true, 1000);
        state.Wheel(true, 1, 1000);
        want(state.Sample(false, 1001) == (left | wheel), "a press in a menu was lost");
        state.Aim(128, 128, false, true, 1010);
        want(state.Sample(true, 1011) == 0, "a click in a menu shot after it closed");
        state.Button(ALN_MOUSE_LEFT, false, 1012);
        want(state.Sample(true, 1013) == 0, "a click in a menu shot after it closed");
        state.Button(ALN_MOUSE_LEFT, true, 1100);
        want(state.Sample(true, 1101) == left, "a press in play was lost");
        state.Aim(128, 128, false, false, 1200); // the game stalled for a moment
        want(state.Sample(false, 1201) == left && state.Sample(true, 1500) == left, "a held button was let go");
    }
    return seen;
}

template <class P>
std::string PlayerFailures() {
    using namespace std::chrono_literals;
    std::string seen;
    const auto want = [&](bool held, const char* what) {
        if (!held) seen += std::string(what) + "; ";
    };
    const auto start = std::chrono::steady_clock::now();
    float at[3] = {};
    P::Forget();
    P::Note(true, 0, 0, 1.0f, start);
    P::Note(false, 0, 0, 9.0f, start);
    P::Note(true, 1, 1, 8.0f, start);
    want(P::Read(at, start) && at[0] == 1.0f, "someone else is the origin");
    want(!P::Read(at, start + 1s), "an old position counts");
    P::Forget();
    P::Note(true, 0, 2, 3.0f, start);
    P::Note(false, 0, 0, 9.0f, start);
    want(P::Read(at, start) && at[0] == 3.0f, "the client online has no position");
    P::Forget();
    return seen;
}

template <class P>
std::string SitesFailures() {
    std::string seen;
    std::vector<std::uint8_t> image(0x10000, 0xcc);
    constexpr std::uint32_t camera_new = 0x8000;
    const auto plant = [&](std::int32_t offset, const char* hex) {
        for (std::size_t i = 0; hex[2 * i]; ++i) {
            const bool any = hex[2 * i] == '?';
            image[camera_new + offset + i] =
                static_cast<std::uint8_t>(any ? 0x11 : AlnAimSites::HexDigit(hex[2 * i]) << 4 | AlnAimSites::HexDigit(hex[2 * i + 1]));
        }
    };
    for (const auto& pattern : AlnAimSites::kPatterns) plant(pattern.offset, pattern.hex);
    if (!P::Verified(image.data(), image.size(), camera_new)) seen += "the known code is refused; ";
    for (const auto& pattern : AlnAimSites::kPatterns) {
        image[camera_new + pattern.offset] ^= 1;
        if (P::Verified(image.data(), image.size(), camera_new)) seen += "changed code accepted; ";
        image[camera_new + pattern.offset] ^= 1;
    }
    return seen;
}

// The two camera hooks against the four of PR #30 (effect_counts.h), on each prepared build's executable.
template <class P>
std::string OverlapFailures(const fs::path& images) {
    std::string seen;
    for (const char* build : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
        // boot.bin: a header with the image's length at byte 8, the image at the end.
        const std::string file = ReadText(images / build / "boot.bin");
        std::uint64_t length = 0;
        if (file.size() > 16) std::memcpy(&length, file.data() + 8, sizeof(length));
        EffectCountSites effects{};
        const char* why = "";
        if (!length || length > file.size() ||
            !effect_counts_locate(reinterpret_cast<const std::uint8_t*>(file.data()) + (file.size() - length), length,
                                  &effects, &why)) {
            return std::string("cannot read the particle memory sites of ") + build + " " + why;
        }
        g_particle_site = effects.fill;
        const std::uint32_t camera_new = ultrawide_camera_site(build)->camera_new;
        const std::pair<std::uint32_t, std::uint32_t> particle[] = {
            {effects.fill, 5}, {effects.clear, 5}, {effects.counter, 9}, {effects.zero, 7}};
        for (const std::uint32_t camera : {P::NewSite(camera_new), P::MovedSite(camera_new)}) {
            for (const auto& [at, length] : particle) {
                if (camera < at + length && at < camera + AlnAimSites::kSiteLength) seen += "hooks overlap; ";
            }
        }
    }
    return seen;
}

template <class P>
std::string MenuFailures() {
    std::string seen;
    const std::string path = WriteSettings("menu.ini", "mouse_aim_height=90\n");
    AlnSettings::Load(path);
    AlnSettings::Values session;
    typename P::Options options(session);
    options.Choose(P::Id::MouseAiming, "1");
    options.Choose(P::Id::MouseMiddle, "cross");
    AlnSettings::Values next;
    AlnSettings::Read(path, next);
    if (!session.mouse_enabled || session.mouse_bind[ALN_MOUSE_MIDDLE] != ALN_MOUSE_CROSS) seen += "not applied live; ";
    if (!next.mouse_enabled || next.mouse_bind[ALN_MOUSE_MIDDLE] != ALN_MOUSE_CROSS) seen += "not saved; ";
    if (next.mouse_aim_height != 90) seen += "an advanced setting was lost; ";
    return seen;
}

struct Mutant {
    const char* id;
    std::string (*run)();
};
template <class P>
std::string Holds() {
    return P::Run();
}

fs::path g_images;

#define DEFINE_AIM(name, ns)                                                                                         \
    struct name {                                                                                                    \
        using View = ns::View;                                                                                       \
        static auto OnImage(const View& v) { return ns::OnImage(v); }                                                \
        static auto StickInWorld(const ns::Spot& s, const AlnAimWorld& w, float h) { return ns::StickInWorld(s, w, h); } \
        static auto StickFrom(const ns::Spot& s) { return ns::StickFrom(s, ns::Tuning{}); }                          \
        static std::string Run() { return AimFailures<name>(); }                                                     \
    }
#define DEFINE_INPUT(name, ns)                                                                                       \
    struct name {                                                                                                    \
        using State = ns::State;                                                                                     \
        using Source = ns::Source;                                                                                   \
        static std::string Run() { return InputFailures<name>(); }                                                   \
    }
#define DEFINE_PLAYER(name, ns)                                                                                      \
    struct name {                                                                                                    \
        static void Forget() { ns::ForgetPlayers(); }                                                                \
        static void Note(bool local, int controller, int seat, float x, std::chrono::steady_clock::time_point now) { \
            ns::NotePlayer(local, controller, seat, x, 0.0f, 0.0f, now);                                             \
        }                                                                                                            \
        static bool Read(float* at, std::chrono::steady_clock::time_point now) { return ns::ReadPlayer(at, now); }   \
        static std::string Run() { return PlayerFailures<name>(); }                                                  \
    }
#define DEFINE_SITES(name, ns)                                                                                       \
    struct name {                                                                                                    \
        static bool Verified(const std::uint8_t* i, std::uint64_t n, std::uint32_t c) { return ns::Verified(i, n, c); } \
        static std::uint32_t NewSite(std::uint32_t c) { return ns::NewSite(c); }                                     \
        static std::uint32_t MovedSite(std::uint32_t c) { return ns::MovedSite(c); }                                 \
        static std::string Run() { return SitesFailures<name>() + OverlapFailures<name>(g_images); }                 \
    }
#define DEFINE_MENU(name, ns)                                                                                        \
    struct name {                                                                                                    \
        using Options = ns::Options;                                                                                 \
        using Id = ns::Id;                                                                                           \
        static std::string Run() { return MenuFailures<name>(); }                                                    \
    }
#define PR29_Aim(n) DEFINE_AIM(Aim_##n, AlnMouseAim_##n)
#define PR29_Input(n) DEFINE_INPUT(Input_##n, AlnMouseInput_##n)
#define PR29_Player(n) DEFINE_PLAYER(Player_##n, aln::aim_##n)
#define PR29_Sites(n) DEFINE_SITES(Sites_##n, AlnAimSites_##n)
#define PR29_Menu(n) DEFINE_MENU(Menu_##n, AlnOptions_##n)

DEFINE_AIM(RealAim, AlnMouseAim);
DEFINE_INPUT(RealInput, AlnMouseInput);
DEFINE_PLAYER(RealPlayer, aln::aim);
DEFINE_SITES(RealSites, AlnAimSites);
DEFINE_MENU(RealMenu, AlnOptions);

} // namespace

#include "mouse_aim_mutants.inc"

namespace {

void TestCounterProofs() {
    struct Proof {
        const char* mutant;
        const char* property;
        const char* symptom;
        std::string (*baseline)();
    };
    const Proof proofs[] = {
        {"aim-from-screen-centre", "aim", "degrees off", &Holds<RealAim>},
        {"horizontal-inverted", "aim", "degrees off", &Holds<RealAim>},
        {"vertical-inverted", "aim", "degrees off", &Holds<RealAim>},
        {"weapon-height-ignored", "aim", "degrees off", &Holds<RealAim>},
        {"aspect-ignored", "aim", "degrees off from the fixed origin", &Holds<RealAim>},
        {"dpi-ignored", "aim", "degrees off", &Holds<RealAim>},
        {"black-bars-ignored", "aim", "degrees off", &Holds<RealAim>},
        {"wrong-internal-scale", "aim", "degrees off", &Holds<RealAim>},
        {"click-through-menu", "input", "a click went through the menu", &Holds<RealInput>},
        {"button-stuck-after-focus-loss", "input", "a button stayed down", &Holds<RealInput>},
        {"released-stick-returns-to-still-mouse", "input", "went back to the still mouse", &Holds<RealInput>},
        {"drift-takes-control", "input", "drift took the aim", &Holds<RealInput>},
        {"menu-click-shoots-after-it-closed", "input", "a click in a menu shot after it closed", &Holds<RealInput>},
        {"mouse-drives-menus", "input", "the mouse drives a menu", &Holds<RealInput>},
        {"remote-player-as-origin", "position", "someone else is the origin", &Holds<RealPlayer>},
        {"expired-position-accepted", "position", "an old position counts", &Holds<RealPlayer>},
        {"mouse-follows-player-two", "position", "someone else is the origin", &Holds<RealPlayer>},
        {"client-has-no-position", "position", "the client online has no position", &Holds<RealPlayer>},
        {"hook-on-wrong-signature", "hooks", "changed code accepted", &Holds<RealSites>},
        {"hook-over-particle-memory", "hooks", "hooks overlap", &Holds<RealSites>},
        {"setting-not-saved", "menu", "not saved", &Holds<RealMenu>},
    };
    CHECK(std::size(proofs) == std::size(kMutants));
    for (const Proof& proof : proofs) {
        const auto mutant = std::find_if(std::begin(kMutants), std::end(kMutants),
                                         [&](const Mutant& m) { return std::string(m.id) == proof.mutant; });
        CHECK_SEEN(mutant != std::end(kMutants), proof.mutant);
        if (mutant == std::end(kMutants)) continue;
        CheckMutant({proof.mutant, proof.property, proof.symptom}, proof.baseline(), mutant->run);
    }
}

void TestAccuracy() {
    const Accuracy a = MeasureAim<RealAim>();
    std::printf("mouse aim accuracy over %zu window and scale cases, %zu aims: angle mean %.3f max %.3f degrees; near the "
                "character (0.9 m) mean %.3f max %.3f; on screen mean %.2f max %.2f pixels; fixed origin max %.3f degrees\n",
                Displays().size(), a.angle.count + a.near_angle.count, a.angle.Mean(), a.angle.worst, a.near_angle.Mean(),
                a.near_angle.worst, a.pixels.Mean(), a.pixels.worst, a.fixed.worst);
    CHECK(a.missing == 0 && a.angle.count > 10000);
    CHECK_SEEN(AimFailures<RealAim>().empty(), AimFailures<RealAim>());
    // What the stick's two bytes alone cost.
    Errors quantization;
    for (int tenth = 0; tenth < 3600; ++tenth) {
        const float x = std::sin(static_cast<float>(tenth) * kPi / 1800.0f);
        const float y = std::cos(static_cast<float>(tenth) * kPi / 1800.0f);
        quantization.Add(Degrees({aln_axis_byte(x), aln_axis_byte(y)}, x, y));
    }
    std::printf("stick quantization: mean %.3f max %.3f degrees\n", quantization.Mean(), quantization.worst);
    CHECK(quantization.worst < 0.35);
}

void TestInput() {
    CHECK_SEEN(InputFailures<RealInput>().empty(), InputFailures<RealInput>());
    using AlnMouseInput::CursorShape;
    using AlnMouseInput::Shape;
    using AlnMouseInput::Source;
    AlnMouseInput::State state;
    const std::uint32_t left = 1u << ALN_MOUSE_LEFT, right = 1u << ALN_MOUSE_RIGHT, up = 1u << ALN_MOUSE_WHEEL_UP,
                        down = 1u << ALN_MOUSE_WHEEL_DOWN;
    // A click shorter than a frame is seen once, for a moment.
    state.Button(ALN_MOUSE_LEFT, true, 1000);
    state.Button(ALN_MOUSE_LEFT, false, 1002);
    CHECK(state.Sample(false, 1016) == left && state.Sample(false, 1049) == left && state.Sample(false, 1060) == 0);
    CHECK(state.Current() == Source::Mouse);
    // Seen late, it is still seen; very late, dropped.
    state.Button(ALN_MOUSE_LEFT, true, 2000);
    state.Button(ALN_MOUSE_LEFT, false, 2001);
    CHECK(state.Sample(false, 2200) == left && state.Sample(false, 2201) == 0);
    state.Button(ALN_MOUSE_LEFT, true, 3000);
    state.Button(ALN_MOUSE_LEFT, false, 3001);
    CHECK(state.Sample(false, 3600) == 0);
    // Held for as long as it is held, together with another one.
    state.Button(ALN_MOUSE_LEFT, true, 4000);
    state.Button(ALN_MOUSE_RIGHT, true, 4000);
    CHECK(state.Sample(false, 9000) == (left | right));
    state.Button(ALN_MOUSE_LEFT, false, 9001);
    CHECK(state.Sample(false, 9100) == right);
    state.Button(ALN_MOUSE_RIGHT, false, 9101);
    CHECK(state.Sample(false, 9200) == 0);
    // Two notches are two presses.
    state.Wheel(true, 2, 10000);
    CHECK(state.Sample(false, 10000) == up && state.Sample(false, 10040) == up && state.Sample(false, 10060) == 0);
    CHECK(state.Sample(false, 10085) == up && state.Sample(false, 10140) == 0 && state.Sample(false, 10200) == 0);
    state.Wheel(false, 1000, 11000);
    int presses = 0;
    bool was = false;
    for (std::uint64_t now = 11000; now < 13000; now += 5) {
        const bool is = state.Sample(false, now) == down;
        presses += is && !was;
        was = is;
    }
    CHECK(presses == 4);
    state.Button(-1, true, 1);
    state.Button(ALN_MOUSE_WHEEL_UP, true, 1);
    state.Button(99, true, 1);
    CHECK(state.Sample(false, 14000) == 0);
    // A window that moved under the cursor is no movement.
    AlnMouseInput::State still;
    still.Motion(10.0f, 10.0f);
    still.Forget();
    still.Motion(900.0f, 600.0f);
    CHECK(still.Current() == Source::None);
    // Keys win while held and keep the aim afterwards.
    still.Motion(950.0f, 600.0f);
    CHECK(!still.Aim(128, 0, true, true, 1) && !still.Aim(128, 128, false, true, 2));
    CHECK(still.InPlay(100) && !still.InPlay(400));
    still.Aim(128, 128, false, false, 500);
    CHECK(!still.InPlay(501));
    still.Reset();
    CHECK(still.Current() == Source::None);

    CHECK(CursorShape(Source::Mouse, true, false, true) == Shape::Crosshair);
    CHECK(CursorShape(Source::Stick, true, false, true) == Shape::Hidden);
    CHECK(CursorShape(Source::None, true, false, true) == Shape::Policy);
    for (const Source source : {Source::None, Source::Mouse, Source::Stick}) {
        CHECK(CursorShape(source, false, false, true) == Shape::Policy);
        CHECK(CursorShape(source, true, true, true) == Shape::Policy);
        CHECK(CursorShape(source, true, false, false) == Shape::Policy);
    }
}

void TestMenu() {
    using namespace AlnOptions;
    CHECK_SEEN(MenuFailures<RealMenu>().empty(), MenuFailures<RealMenu>());
    AlnSettings::Values values;
    CHECK(!values.mouse_enabled && values.mouse_bind[ALN_MOUSE_LEFT] == ALN_MOUSE_R2 &&
          values.mouse_bind[ALN_MOUSE_RIGHT] == ALN_MOUSE_R1);
    const Setting& toggle = SettingOf(Id::MouseAiming);
    CHECK(toggle.page == Page::Controls && toggle.apply == Apply::Live && Available(toggle, values));
    for (int input = 0; input < ALN_MOUSE_INPUTS; ++input) {
        const Setting& row = SettingOf(Id(int(Id::MouseLeft) + input));
        CHECK(row.page == Page::Controls && std::string(row.key) == aln_mouse_input_keys[input]);
        CHECK(MouseInput(row.id) == input && row.choices.size() == ALN_MOUSE_ACTIONS && !Available(row, values));
        values.mouse_enabled = true;
        CHECK(Available(row, values));
        for (const Choice& choice : row.choices) {
            ApplyLive(values, row.id, choice.value);
            CHECK(Current(values, row.id) == choice.value);
        }
        ApplyLive(values, row.id, "bogus");
        CHECK(Current(values, row.id) == row.choices.back().value);
        values.mouse_enabled = false;
    }
    CHECK(MouseInput(Id::MouseAiming) < 0 && MouseInput(Id::SkipIntro) < 0);
}

void TestSettings() {
    // The settings file the first version of mouse aiming asked players to edit.
    const std::string old = WriteSettings("old.ini", "mouse_enabled=1\nmouse_aim_height=90\nmouse_aim_origin_y=41\n"
                                                     "mouse_left=bogus\nskip_intro=1\n");
    AlnSettings::Values values;
    AlnSettings::Read(old, values);
    CHECK(values.mouse_enabled && values.mouse_aim_height == 90 && values.mouse_aim_origin_y == 41);
    CHECK(values.mouse_bind[ALN_MOUSE_LEFT] == ALN_MOUSE_R2 && values.mouse_bind[ALN_MOUSE_RIGHT] == ALN_MOUSE_R1);

    const std::string path = WriteSettings("launcher.ini", "mouse_aim_height=75\n");
    aln::LauncherSettings launcher{fs::path(path)};
    CHECK(launcher.Get(aln::kMouseEnabledKey, "0") == "0" && launcher.Get("mouse_left", "r2") == "r2");
    launcher.Set(aln::kMouseEnabledKey, "1");
    launcher.Set("mouse_left", "square");
    launcher.Set("mouse_wheel_up", "bogus");
    CHECK(launcher.Get("mouse_wheel_up", "none") == "none");
    launcher.Set("mouse_wheel_up", "up");
    CHECK(launcher.Save());
    AlnSettings::Values game;
    AlnSettings::Read(path, game);
    CHECK(game.mouse_enabled && game.mouse_bind[ALN_MOUSE_LEFT] == ALN_MOUSE_SQUARE &&
          game.mouse_bind[ALN_MOUSE_WHEEL_UP] == ALN_MOUSE_UP && game.mouse_aim_height == 75);
    // A choice made in the game is what the launcher shows next.
    AlnSettings::Load(path);
    AlnOptions::Options menu(game);
    menu.Choose(AlnOptions::Id::MouseRight, "l1");
    aln::LauncherSettings again{fs::path(path)};
    CHECK(again.Get("mouse_right", "r1") == "l1" && again.Get("mouse_left", "r2") == "square");
    again.ResetToDefaults();
    CHECK(again.Save());
    AlnSettings::Values reset;
    AlnSettings::Read(path, reset);
    CHECK(!reset.mouse_enabled && reset.mouse_bind[ALN_MOUSE_LEFT] == ALN_MOUSE_R2 &&
          reset.mouse_bind[ALN_MOUSE_RIGHT] == ALN_MOUSE_R1 && reset.mouse_bind[ALN_MOUSE_WHEEL_UP] == ALN_MOUSE_NONE);
    CHECK(ReadText(path).find("mouse_aim_height=75") != std::string::npos);
}

// The suites of one record of a registry, as "target arguments" lines.
std::set<std::string> Registered(const std::string& registry, const std::string& record) {
    std::set<std::string> suites;
    const std::size_t from = registry.find(record);
    if (from == std::string::npos) return suites;
    int depth = 0;
    std::size_t at = registry.find("\"suites\"", from);
    at = registry.find('[', at);
    for (std::size_t i = at; i < registry.size(); ++i) {
        if (registry[i] == '[') ++depth;
        if (registry[i] == ']' && --depth == 0) break;
        if (registry.compare(i, 9, "\"target\":") != 0) continue;
        const std::size_t open = registry.find('"', i + 9), close = registry.find('"', open + 1);
        std::string suite = registry.substr(open + 1, close - open - 1);
        const std::size_t end = registry.find('}', close), arguments = registry.find("\"arguments\"", close);
        if (arguments < end) suite += " " + registry.substr(arguments, registry.find(']', arguments) - arguments);
        suites.insert(suite);
    }
    return suites;
}

// -Filter PR29MouseAiming and -Issue 24 run the same suites.
void TestSelectors() {
    const fs::path tools = fs::path(ALN_SOURCE_DIR) / "tools";
    const auto report = Registered(ReadText(tools / "bugreports.json"), "\"PR29MouseAiming\"");
    const auto issue = Registered(ReadText(tools / "issues.json"), "\"number\": 24,");
    CHECK(report.size() >= 5 && report == issue);
}

void TestCost() {
    const Camera camera(48.0f, 30.0f, 47.0f, 14.0f, 16.0f / 9.0f, {0.0f, 0.0f, 0.0f});
    const AlnAimWorld world = camera.World({1.0f, 0.0f, 2.0f});
    AlnMouseInput::State state;
    state.Button(ALN_MOUSE_LEFT, true, 1);
    constexpr int kRounds = 200000;
    unsigned kept = 0;
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < kRounds; ++i) {
        AlnMouseAim::View view;
        view.cursor_x = static_cast<float>(i % 1900), view.cursor_y = static_cast<float>(i % 1000);
        view.window_width = 1920, view.window_height = 1080, view.image_width = 1920, view.image_height = 1080;
        const auto spot = AlnMouseAim::OnImage(view);
        const auto aim = AlnMouseAim::StickInWorld(*spot, world, kWeapon);
        kept += aim.stick ? aim.stick->x : 0u;
        state.Motion(view.cursor_x, view.cursor_y);
        kept += state.Aim(128, 128, false, true, 100) + state.Sample(false, 100);
    }
    const double nanoseconds =
        std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - started).count() / kRounds;
    std::printf("mouse aim cost: %.0f ns for one cursor update, aim and pad sample (%u)\n", nanoseconds, kept);
    CHECK(nanoseconds < 20000.0);
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_images = argc > 1 ? fs::path(argv[1]) : fs::path(ALN_SOURCE_DIR) / "build" / "image";
    TestAccuracy();
    TestInput();
    TestMenu();
    TestSettings();
    TestSelectors();
    CHECK_SEEN(PlayerFailures<RealPlayer>().empty(), PlayerFailures<RealPlayer>());
    CHECK_SEEN(SitesFailures<RealSites>().empty(), SitesFailures<RealSites>());
    CHECK_SEEN(OverlapFailures<RealSites>(g_images).empty(), OverlapFailures<RealSites>(g_images));
    TestCost();
    TestCounterProofs();
    std::error_code ec;
    fs::remove_all(Scratch(), ec);
    std::printf("mouse aiming: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
