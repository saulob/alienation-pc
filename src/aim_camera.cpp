#include "aim_camera.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string_view>

#include "aim_camera_sites.h"
#include "aim_player.h"
#include "ultrawide_camera.h"

namespace {

constexpr std::string_view kGameCamera = "game_camera";
// A script string: its length and its characters.
constexpr size_t kNameLength = 0x10, kNameChars = 0x20, kNameMax = 64;
constexpr size_t kCameraClip = 0x1c0;
std::mutex g_mutex;
uintptr_t g_camera = 0;
bool g_moved = false;
std::chrono::steady_clock::time_point g_moved_at;
float g_clip[16];

} // namespace

extern "C" int aim_world_read(AlnAimWorld *out) {
    AlnAimWorld world;
    const auto now = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point appeared;
    if (!aln::aim::ReadPlayer(world.player, now, &appeared)) return 0;
    {
        // The camera moves every frame it follows a character; one that stopped is another mission's or another player's.
        std::scoped_lock lock{g_mutex};
        if (!g_moved || g_moved_at < appeared || now - g_moved_at > aln::aim::kPlayerFresh) return 0;
        std::memcpy(world.clip, g_clip, sizeof(world.clip));
    }
    *out = world;
    return 1;
}

extern "C" int aim_in_play(void) {
    {
        std::scoped_lock lock{aln::aim::g_player_spot.mutex};
        if (!aln::aim::g_player_spot.observed) return 1;
    }
    float at[3];
    return aln::aim::ReadPlayer(at);
}

extern "C" void aim_observer_set(int observed) {
    aln::aim::ForgetPlayers();
    aln::aim::SetObserved(observed != 0);
}

extern "C" int aim_camera_verify(const uint8_t *image, uint64_t size, const char *build, const char **why) {
    const UltrawideCameraSite *site = ultrawide_camera_site(build);
    if (!site) return *why = "not a supported build", 0;
    if (!AlnAimSites::Verified(image, size, site->camera_new))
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
    g_moved_at = std::chrono::steady_clock::now();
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
        {"camera_new: game_camera", AlnAimSites::NewSite(camera_new), AlnAimSites::kSiteLength, {}, aim_camera_new_hook},
        {"camera moved", AlnAimSites::MovedSite(camera_new), AlnAimSites::kSiteLength, {}, aim_camera_moved_hook},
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
