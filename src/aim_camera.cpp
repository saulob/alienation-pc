#include "aim_camera.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string_view>

#include "aim_player.h"
#include "ultrawide_camera.h"

namespace {

constexpr std::string_view kGameCamera = "game_camera";
// A script string: its length and its characters.
constexpr size_t kNameLength = 0x10, kNameChars = 0x20, kNameMax = 64;
constexpr size_t kCameraClip = 0x1c0;
// The player's script runs every frame; this long without it, the player is not in play.
constexpr std::chrono::milliseconds kPlayerFresh{250};

// Both sites lie at a fixed distance from the camera constructor call ultrawide_camera.c knows in each build.
constexpr uint32_t kNewSite = 0x15;    // after it: `mov rcx, [r14+0x30]; mov [rcx], rax`; rbx the name, r13 the camera
constexpr uint32_t kMovedSite = 0x439; // before it: `add rbx, 0x2d0`; rbx the camera
constexpr uint8_t kSiteLength = 7;

struct Pattern {
    int32_t offset; ///< from the camera constructor call
    const char *hex; ///< ?? is a relative operand that differs between builds
};
constexpr Pattern kPatterns[] = {
    {0x07, "e8????????488d7dc8e8????????498b4e30488901"},
    {-0x6f7, "554889e54157415641554154534881ec280200004c8b2d????????4889fb"},
    {-0x51f, "c5f82983c0010000c5f8298bd0010000c5f82993e0010000c5f8299bf0010000"},
    {-0x44b, "c5f82845c0c5f81183c0020000e8????????4881c3d00200004c89f64889dfe8"},
};

std::mutex g_mutex;
uintptr_t g_camera = 0;
bool g_moved = false;
float g_clip[16];

int HexDigit(char c) {
    return c <= '9' ? c - '0' : c - 'a' + 10;
}

bool Matches(const uint8_t *image, uint64_t size, int64_t start, const char *hex) {
    const size_t length = std::strlen(hex) / 2;
    if (start < 0 || uint64_t(start) + length > size) return false;
    for (size_t i = 0; i < length; ++i)
        if (hex[2 * i] != '?' && image[uint64_t(start) + i] != (HexDigit(hex[2 * i]) << 4 | HexDigit(hex[2 * i + 1]))) return false;
    return true;
}

} // namespace

extern "C" int aim_world_read(AlnAimWorld *out) {
    AlnAimWorld world;
    {
        std::scoped_lock lock{g_mutex};
        if (!g_moved) return 0;
        std::memcpy(world.clip, g_clip, sizeof(world.clip));
    }
    {
        auto &player = aln::aim::g_player_spot;
        std::scoped_lock lock{player.mutex};
        if (!player.known || std::chrono::steady_clock::now() - player.noted > kPlayerFresh) return 0;
        std::memcpy(world.player, player.at, sizeof(world.player));
    }
    *out = world;
    return 1;
}

extern "C" int aim_camera_verify(const uint8_t *image, uint64_t size, const char *build, const char **why) {
    const UltrawideCameraSite *site = ultrawide_camera_site(build);
    if (!site) return *why = "not a supported build", 0;
    for (const Pattern &pattern : kPatterns)
        if (!Matches(image, size, int64_t(site->camera_new) + pattern.offset, pattern.hex))
            return *why = "the game's camera code differs", 0;
    return 1;
}

extern "C" size_t aim_camera_stub_bytes(void) {
    return 2 * guest_hook_stub_size();
}

extern "C" void aim_camera_reset(void) {
    std::scoped_lock lock{g_mutex};
    g_camera = 0;
    g_moved = false;
}

// The game reuses freed memory: a camera created where the mission's camera was takes its place or ends it. Until the new
// one moves there is no matrix.
extern "C" void aim_camera_note(uintptr_t camera, const char *name, size_t length) {
    if (!camera) return;
    const bool game = std::string_view(name, length) == kGameCamera;
    std::scoped_lock lock{g_mutex};
    if (!game && camera != g_camera) return;
    g_camera = game ? camera : 0;
    g_moved = false;
}

extern "C" void aim_camera_moved(uintptr_t camera, const float *clip) {
    std::scoped_lock lock{g_mutex};
    if (!camera || camera != g_camera) return;
    g_moved = std::all_of(clip, clip + 16, [](float v) { return std::isfinite(v); });
    std::memcpy(g_clip, clip, sizeof(g_clip));
}

extern "C" void GUEST_HOOK_ABI aim_camera_new_hook(GuestRegs *regs) {
    const char *name = reinterpret_cast<const char *>(uintptr_t(regs->rbx));
    uint32_t length;
    std::memcpy(&length, name + kNameLength, sizeof(length));
    aim_camera_note(uintptr_t(regs->r13), name + kNameChars, std::min<size_t>(length, kNameMax));
}

extern "C" void GUEST_HOOK_ABI aim_camera_moved_hook(GuestRegs *regs) {
    float clip[16];
    std::memcpy(clip, reinterpret_cast<const void *>(uintptr_t(regs->rbx) + kCameraClip), sizeof(clip));
    aim_camera_moved(uintptr_t(regs->rbx), clip);
}

extern "C" int aim_camera_install(uint8_t *image, uint64_t size, const char *build, uint8_t *stubs, size_t stubs_size) {
    const char *why = "";
    if (!aim_camera_verify(image, size, build, &why)) {
        std::printf("Mouse: the character's place on screen is unavailable: %s; aiming from the fixed origin\n", why);
        return 0;
    }
    const uint32_t camera_new = ultrawide_camera_site(build)->camera_new;
    GuestHook hooks[2] = {
        {"camera_new: game_camera", camera_new + kNewSite, kSiteLength, {}, aim_camera_new_hook},
        {"camera moved", camera_new - kMovedSite, kSiteLength, {}, aim_camera_moved_hook},
    };
    for (GuestHook &hook : hooks) std::memcpy(hook.original, image + hook.offset, hook.length);
    aim_camera_reset();
    size_t bad;
    const GuestHookStatus status = guest_hooks_install(image, size, 0, nullptr, hooks, 2, stubs, stubs_size, &bad);
    if (status != GUEST_HOOK_OK) {
        std::printf("Mouse: the character's place on screen is unavailable: %s; aiming from the fixed origin\n",
                    guest_hook_status_text(status));
        return 0;
    }
    std::puts("Mouse: camera hooks installed, aiming from the character's place on screen in missions");
    return 1;
}
