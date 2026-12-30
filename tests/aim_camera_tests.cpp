// The camera hooks mouse aiming uses: which camera's matrix is taken, how long the player's place counts, the sites on a
// synthetic image and on the prepared builds, and both installed hooks run as the game would run them.
// usage: aln-aim-camera-tests [IMAGE_DIR]   the folder holding <build>/boot.bin, build/image by default
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "aim_camera.h"
#include "aim_player.h"
#include "effect_counts.h"
#include "game_build_run.h"
#include "ultrawide_camera.h"

namespace {

int g_checks = 0, g_failures = 0;
#define CHECK(condition)                                                                                                    \
    do {                                                                                                                    \
        ++g_checks;                                                                                                         \
        if (!(condition)) {                                                                                                 \
            ++g_failures;                                                                                                   \
            std::printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #condition);                                             \
        }                                                                                                                   \
    } while (0)

constexpr const char *kBuilds[] = {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"};
constexpr uint32_t kNewSite = 0x15, kMovedSite = 0x439;

struct Camera {
    alignas(16) unsigned char bytes[0x460] = {};
    explicit Camera(float first) {
        float clip[16];
        for (int i = 0; i < 16; ++i) clip[i] = first + static_cast<float>(i);
        std::memcpy(bytes + 0x1c0, clip, sizeof(clip));
    }
    uintptr_t at() const { return reinterpret_cast<uintptr_t>(bytes); }
    const float *clip() const { return reinterpret_cast<const float *>(bytes + 0x1c0); }
};

struct ScriptString {
    alignas(16) unsigned char bytes[0x80] = {};
    explicit ScriptString(const char *text) {
        const uint32_t length = static_cast<uint32_t>(std::strlen(text));
        std::memcpy(bytes + 0x10, &length, sizeof(length));
        std::memcpy(bytes + 0x20, text, length);
    }
    uintptr_t at() const { return reinterpret_cast<uintptr_t>(bytes); }
};

void Note(const Camera &camera, const char *name) {
    aim_camera_note(camera.at(), name, std::strlen(name));
}

bool Reads(float first) {
    AlnAimWorld world;
    return aim_world_read(&world) == 1 && world.clip[0] == first && world.clip[15] == first + 15.0f;
}

void TestWhichCamera() {
    aim_camera_reset();
    aln::aim::NotePlayer(true, 0, 0, 1.0f, 2.0f, 3.0f);
    const Camera game(100.0f), menu(200.0f), next(300.0f);
    AlnAimWorld world;
    std::memset(&world, 0x5a, sizeof(world));
    const AlnAimWorld untouched = world;
    aim_camera_moved(game.at(), game.clip());
    CHECK(aim_world_read(&world) == 0);
    Note(game, "game_camera");
    Note(menu, "menu_camera");
    CHECK(aim_world_read(&world) == 0 && !std::memcmp(&world, &untouched, sizeof(world)));
    aim_camera_moved(menu.at(), menu.clip());
    CHECK(aim_world_read(&world) == 0);
    aim_camera_moved(game.at(), game.clip());
    CHECK(aim_world_read(&world) == 1 && world.player[0] == 1.0f && world.player[1] == 2.0f && world.player[2] == 3.0f);
    CHECK(Reads(100.0f));
    aim_camera_moved(menu.at(), menu.clip());
    aim_camera_moved(0, menu.clip());
    CHECK(Reads(100.0f));
    // The next mission's camera: nothing from the last one until it moves.
    Note(next, "game_camera");
    CHECK(aim_world_read(&world) == 0);
    aim_camera_moved(game.at(), game.clip());
    CHECK(aim_world_read(&world) == 0);
    aim_camera_moved(next.at(), next.clip());
    CHECK(Reads(300.0f));
    // Another camera in the freed memory of the mission's.
    Note(next, "game_camera_2");
    aim_camera_moved(next.at(), next.clip());
    CHECK(aim_world_read(&world) == 0);

    Note(game, "game_camera");
    float broken[16] = {};
    broken[5] = std::numeric_limits<float>::quiet_NaN();
    aim_camera_moved(game.at(), broken);
    CHECK(aim_world_read(&world) == 0);
    aim_camera_moved(game.at(), game.clip());
    CHECK(Reads(100.0f));
}

// The player's script stops taking controls in menus and loading screens; the last place counts only for a moment, and with
// it only a camera that has moved since the character came into play.
void TestPlayerFreshness() {
    const Camera game(100.0f);
    Note(game, "game_camera");
    aim_camera_moved(game.at(), game.clip());
    AlnAimWorld world;
    aln::aim::NotePlayer(true, 0, 0, 4.0f, 5.0f, 6.0f);
    CHECK(aim_world_read(&world) == 1 && world.player[0] == 4.0f);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(aim_world_read(&world) == 0);
    aln::aim::NotePlayer(true, 0, 0, 7.0f, 8.0f, 9.0f);
    CHECK(aim_world_read(&world) == 0);
    aim_camera_moved(game.at(), game.clip());
    CHECK(aim_world_read(&world) == 1 && world.player[2] == 9.0f);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    aln::aim::NotePlayer(true, 0, 0, 7.0f, 8.0f, 9.0f);
    CHECK(aim_world_read(&world) == 0);
    aim_camera_moved(game.at(), game.clip());
    CHECK(aim_world_read(&world) == 1);
    aim_camera_reset();
    CHECK(aim_world_read(&world) == 0);
}

// The mouse aims for the player with this computer's first controller, in whichever seat.
void TestWhichPlayer() {
    using aln::aim::NotePlayer;
    using aln::aim::ReadPlayer;
    using namespace std::chrono_literals;
    const auto start = std::chrono::steady_clock::now();
    float at[3] = {};
    aln::aim::ForgetPlayers();
    CHECK(!ReadPlayer(at, start));
    for (int controller : {-1, 1, 2, 3}) NotePlayer(true, controller, 0, 1.0f, 0.0f, 0.0f, start);
    for (int seat = 0; seat < 4; ++seat) NotePlayer(false, 0, seat, 1.0f, 0.0f, 0.0f, start);
    CHECK(!ReadPlayer(at, start));
    for (int seat = 0; seat < 4; ++seat) {
        aln::aim::ForgetPlayers();
        std::chrono::steady_clock::time_point appeared;
        NotePlayer(true, 0, seat, float(seat), 5.0f, 6.0f, start);
        NotePlayer(true, 0, seat, float(seat) + 0.5f, 5.0f, 6.0f, start + 200ms);
        CHECK(ReadPlayer(at, start + 201ms, &appeared) && at[0] == float(seat) + 0.5f && at[2] == 6.0f && appeared == start);
        CHECK(ReadPlayer(at, start + 450ms) && !ReadPlayer(at, start + 451ms));
        NotePlayer(true, 0, seat, 9.0f, 5.0f, 6.0f, start + 600ms);
        CHECK(ReadPlayer(at, start + 600ms, &appeared) && at[0] == 9.0f && appeared == start + 600ms);
    }
    aln::aim::ForgetPlayers();
    NotePlayer(true, 0, 3, 30.0f, 0.0f, 0.0f, start);
    NotePlayer(true, 0, 1, 10.0f, 0.0f, 0.0f, start + 16ms); // a new session, in another seat
    NotePlayer(true, 0, 3, 31.0f, 0.0f, 0.0f, start + 17ms); // the old character's last frames
    CHECK(ReadPlayer(at, start + 17ms) && at[0] == 10.0f);
    NotePlayer(true, 0, 3, 32.0f, 0.0f, 0.0f, start + 600ms); // that seat again, later
    CHECK(ReadPlayer(at, start + 600ms) && at[0] == 32.0f);

    aim_observer_set(0);
    CHECK(aim_in_play() == 1); // a build whose script cannot tell
    aim_observer_set(1);
    CHECK(aim_in_play() == 0);
    NotePlayer(true, 0, 0, 1.0f, 2.0f, 3.0f);
    CHECK(aim_in_play() == 1);
    aim_observer_set(0);
    aln::aim::ForgetPlayers();
}

struct Executable {
    uint8_t *at = nullptr;
    size_t size;
    explicit Executable(size_t bytes) : size(bytes) {
#ifdef _WIN32
        at = static_cast<uint8_t *>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
#else
        void *p = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        at = p == MAP_FAILED ? nullptr : static_cast<uint8_t *>(p);
#endif
    }
    ~Executable() {
#ifdef _WIN32
        if (at) VirtualFree(at, 0, MEM_RELEASE);
#else
        if (at) munmap(at, size);
#endif
    }
    Executable(const Executable &) = delete;
    Executable &operator=(const Executable &) = delete;
};

// Runs the code at `site` as the game reaches it, on a 16-byte aligned stack; returns rbx afterwards.
uint64_t RunSite(const uint8_t *site, uint64_t rbx, uint64_t r13, uint64_t r14, uint64_t rax) {
    uint64_t out;
    __asm__ volatile("mov %%rsp, %%r15\n\t"
                     "and $-16, %%rsp\n\t"
                     "sub $136, %%rsp\n\t"
                     "mov %[b], %%rbx\n\t"
                     "mov %[c], %%r13\n\t"
                     "mov %[d], %%r14\n\t"
                     "mov %[a], %%rax\n\t"
                     "call *%[f]\n\t"
                     "mov %%r15, %%rsp\n\t"
                     "mov %%rbx, %[out]"
                     : [out] "=r"(out)
                     : [f] "r"(site), [b] "r"(rbx), [c] "r"(r13), [d] "r"(r14), [a] "r"(rax)
                     : "rax", "rbx", "rcx", "r13", "r14", "r15", "memory", "cc", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5",
                       "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
    return out;
}

// Installs on a copy of the image, then runs both sites: the replaced instructions still do their work and the camera's
// matrix arrives.
void TestInstalled(const std::vector<uint8_t> &image, const char *build) {
    const uint32_t camera_new = ultrawide_camera_site(build)->camera_new;
    const char *why = "";
    CHECK(aim_camera_verify(image.data(), image.size(), build, &why) == 1);
    // Opcodes and fixed operands; the operands of calls differ between builds and are not compared.
    for (const int32_t offset : {0x07, 0x0c, 0x10, 0x15, -0x6f7, -0x51f, -0x51f + 5, -0x439, -0x439 + 3}) {
        std::vector<uint8_t> broken = image;
        broken[camera_new + offset] ^= 0x40;
        const std::vector<uint8_t> before = broken;
        std::vector<uint8_t> stubs(aim_camera_stub_bytes());
        CHECK(aim_camera_verify(broken.data(), broken.size(), build, &why) == 0);
        CHECK(aim_camera_install(broken.data(), broken.size(), build, stubs.data(), stubs.size()) == 0 && broken == before);
    }
    CHECK(aim_camera_verify(image.data(), camera_new, build, &why) == 0);

    Executable memory(image.size() + aim_camera_stub_bytes() + ultrawide_camera_stub_bytes());
    CHECK(memory.at != nullptr);
    if (!memory.at) return;
    std::memcpy(memory.at, image.data(), image.size());
    uint8_t *stubs = memory.at + image.size();
    CHECK(aim_camera_install(memory.at, image.size(), build, stubs, aim_camera_stub_bytes()) == 1);
    size_t changed = 0;
    for (size_t i = 0; i < image.size(); ++i) {
        const bool site = (i >= camera_new + kNewSite && i < camera_new + kNewSite + 7) ||
                          (i >= camera_new - kMovedSite && i < camera_new - kMovedSite + 7);
        changed += !site && memory.at[i] != image[i];
    }
    CHECK(changed == 0 && memory.at[camera_new + kNewSite] == 0xe9 && memory.at[camera_new - kMovedSite] == 0xe9);

    uint8_t *created = memory.at + camera_new + kNewSite, *moved = memory.at + camera_new - kMovedSite;
    created[7] = 0xc3; // return where the game's code would go on
    moved[7] = 0xc3;
    aln::aim::NotePlayer(true, 0, 0, 1.0f, 2.0f, 3.0f);
    const Camera game(1000.0f), hud(2000.0f);
    const ScriptString game_name("game_camera"), hud_name("hud_camera");
    uint64_t result = 0, frame[7] = {};
    frame[6] = reinterpret_cast<uintptr_t>(&result); // [r14 + 0x30]: where camera_new puts its result
    AlnAimWorld world;
    CHECK(RunSite(created, hud_name.at(), hud.at(), reinterpret_cast<uintptr_t>(frame), 0x1111) == hud_name.at() && result == 0x1111);
    CHECK(RunSite(moved, hud.at(), 0, 0, 0) == hud.at() + 0x2d0 && aim_world_read(&world) == 0);
    CHECK(RunSite(created, game_name.at(), game.at(), reinterpret_cast<uintptr_t>(frame), 0x2222) == game_name.at() && result == 0x2222);
    CHECK(aim_world_read(&world) == 0);
    CHECK(RunSite(moved, game.at(), 0, 0, 0) == game.at() + 0x2d0 && Reads(1000.0f));
    CHECK(RunSite(moved, hud.at(), 0, 0, 0) == hud.at() + 0x2d0 && Reads(1000.0f));
    aim_camera_reset();
}

void Plant(std::vector<uint8_t> &image, uint32_t at, const char *hex) {
    for (size_t i = 0; hex[2 * i]; ++i) image[at + i] = static_cast<uint8_t>(std::stoi(std::string(hex + 2 * i, 2), nullptr, 16));
}

// The four pieces of the game's code the checks look at, without any game file.
void TestSynthetic() {
    const char *why = "";
    CHECK(aim_camera_verify(nullptr, 0, "CUSA99999-1.00", &why) == 0 && aim_camera_verify(nullptr, 0, nullptr, &why) == 0);
    for (const char *build : kBuilds) {
        const uint32_t camera_new = ultrawide_camera_site(build)->camera_new;
        std::vector<uint8_t> image(0x260000, 0xcc);
        Plant(image, camera_new + 0x07, "e811223344488d7dc8e811223344498b4e30488901");
        Plant(image, camera_new - 0x6f7, "554889e54157415641554154534881ec280200004c8b2d112233444889fb");
        Plant(image, camera_new - 0x51f, "c5f82983c0010000c5f8298bd0010000c5f82993e0010000c5f8299bf0010000");
        Plant(image, camera_new - 0x44b, "c5f82845c0c5f81183c0020000e8112233444881c3d00200004c89f64889dfe811223344");
        TestInstalled(image, build);
    }
}

std::vector<uint8_t> ReadImage(const std::filesystem::path &folder, const char *build) {
    std::ifstream file(folder / build / "boot.bin", std::ios::binary);
    char header[16] = {};
    if (!file.read(header, sizeof(header))) return {};
    uint64_t length = 0;
    std::memcpy(&length, header + 8, sizeof(length));
    file.seekg(0, std::ios::end);
    const std::streamoff total = file.tellg();
    if (!length || length > static_cast<uint64_t>(total)) return {};
    std::vector<uint8_t> image(length);
    file.seekg(total - static_cast<std::streamoff>(length));
    file.read(reinterpret_cast<char *>(image.data()), static_cast<std::streamsize>(length));
    return file ? image : std::vector<uint8_t>{};
}

int NewBuffer(void *, const void *, uint64_t) { return 0; }
void OwnPages(uint64_t, int) {}

void TestRealImages(const std::filesystem::path &folder) {
    for (const char *build : kBuilds) {
        const std::vector<uint8_t> image = ReadImage(folder, build);
        if (image.empty()) {
            std::printf("skipped %s: no boot image\n", build);
            continue;
        }
        GameBuildRead(build);
        TestInstalled(image, build);
        // True Ultrawide's hooks and these go into the same functions, side by side.
        std::vector<uint8_t> both = image;
        both.resize(image.size() + ultrawide_camera_stub_bytes() + aim_camera_stub_bytes());
        uint8_t *stubs = both.data() + image.size();
        CHECK(ultrawide_camera_install(both.data(), image.size(), build, 1.1, stubs, ultrawide_camera_stub_bytes()) == 1);
        CHECK(aim_camera_install(both.data(), image.size(), build, stubs + ultrawide_camera_stub_bytes(), aim_camera_stub_bytes()) == 1);
        // So do the particle memory hooks of PR #30, on other instructions.
        std::vector<uint8_t> particles = image;
        particles.resize(image.size() + effect_counts_stub_bytes() + aim_camera_stub_bytes());
        stubs = particles.data() + image.size();
        CHECK(effect_counts_install(particles.data(), image.size(), stubs, effect_counts_stub_bytes(), NewBuffer, OwnPages) == 1);
        CHECK(aim_camera_install(particles.data(), image.size(), build, stubs + effect_counts_stub_bytes(), aim_camera_stub_bytes()) == 1);
        // The places of another build are other code here, and nothing is written.
        for (const char *other : kBuilds) {
            if (other == build) continue;
            std::vector<uint8_t> untouched = image;
            untouched.resize(image.size() + ultrawide_camera_stub_bytes() + aim_camera_stub_bytes());
            const std::vector<uint8_t> before = untouched;
            stubs = untouched.data() + image.size();
            CHECK(ultrawide_camera_install(untouched.data(), image.size(), other, 1.1, stubs, ultrawide_camera_stub_bytes()) == 0);
            CHECK(aim_camera_install(untouched.data(), image.size(), other, stubs + ultrawide_camera_stub_bytes(), aim_camera_stub_bytes()) == 0);
            CHECK(untouched == before);
        }
        std::printf("%s: camera hooks verified, installed and run\n", build);
    }
}

} // namespace

int main(int argc, char **argv) {
    TestWhichCamera();
    TestPlayerFreshness();
    TestWhichPlayer();
    TestSynthetic();
    TestRealImages(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path(ALN_SOURCE_DIR) / "build" / "image");
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
