// The particle counts the game gets for its GPU effects (gpu/shim/aln_effect_counts.h) and the hooks on the game's own
// read (src/effect_counts.c). Arguments: the game's image folder, to check the hooks' places in each installed version.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "aln_effect_counts.h"
#include "effect_counts.h"

using namespace AlnEffectCounts;

namespace {

int g_failures = 0, g_checks = 0;
#define CHECK(x) \
    do { \
        ++g_checks; \
        if (!(x)) { \
            ++g_failures; \
            std::printf("check failed: %s:%d: %s\n", __FILE__, __LINE__, #x); \
        } \
    } while (0)

constexpr std::uint64_t A = 0x10000, B = 0x20000;

// One effect as the game runs it: the countdown drops each frame and a count puts it back; the GPU's counts reach the
// mirror `lag` frames later.
struct Game {
    Mirror mirror;
    std::uint64_t frame = 100;
    int lag = 2;
    bool fix = true;
    bool copy_misses = false; // a copy recorded before the frame's last work: it holds the frame before
    std::uint32_t last_gpu = 0;
    std::uint32_t guest_value = 0; // what guest memory holds
    int countdown = 0;
    struct Pending {
        std::uint64_t frame;
        std::vector<Sample> samples;
    };
    std::vector<Pending> pending;

    // One frame; `emitted`: the game adds particles in it, `gpu`: the particles left on the GPU after it.
    bool Step(bool emitted, std::uint32_t gpu) {
        while (!pending.empty() && pending.front().frame + lag <= frame) {
            mirror.Publish(pending.front().frame, pending.front().samples, frame);
            pending.erase(pending.begin());
        }
        if (countdown > 0) {
            --countdown;
        }
        if (countdown > 0) {
            const Answer answer = mirror.Read(A, countdown, guest_value, frame, fix);
            countdown = answer.count != 0 ? Refresh : answer.countdown != 0 ? answer.countdown : countdown;
        }
        if (emitted) {
            countdown = Refresh;
        }
        ++frame;
        std::vector<Sample> samples;
        for (const auto address : mirror.Watched(frame)) {
            samples.push_back({address, copy_misses ? last_gpu : gpu, true});
        }
        last_gpu = gpu;
        pending.push_back({frame, samples});
        return countdown > 0;
    }

    int FramesUntilEnd(int limit) {
        for (int i = 0; i < limit; ++i) {
            if (!Step(false, 0)) {
                return i;
            }
        }
        return limit;
    }
};

void TestEndsWhenEmpty() {
    for (int lag = 0; lag <= 8; ++lag) {
        Game game;
        game.lag = lag;
        game.guest_value = 7; // what the last download left: the game alone would keep the effect for good
        CHECK(game.Step(true, 5));
        for (int i = 0; i < 200; ++i) {
            CHECK(game.Step(false, 5)); // particles on the GPU: never dropped, however late the copies are
        }
        const int frames = game.FramesUntilEnd(100);
        CHECK(frames >= Refresh - 1 && frames <= 12 + 2 * lag);
        const auto totals = game.mirror.Take();
        CHECK(totals.ended == 1 && totals.ended_stuck == 1 && totals.gave_up == 0);
    }
}

void TestOffLeavesTheGameAlone() {
    Game game;
    game.fix = false;
    game.guest_value = 7;
    game.Step(true, 5);
    for (int i = 0; i < 300; ++i) {
        CHECK(game.Step(false, 0)); // stuck, as in the game today
    }
    CHECK(game.mirror.Take().stuck > 200 && game.mirror.Take().ended == 0);
    game.fix = true; // F4 while it is stuck
    CHECK(game.FramesUntilEnd(100) <= 16);

    Game cut;
    cut.fix = false;
    cut.Step(true, 5);
    for (int i = 0; i < 20; ++i) {
        cut.Step(false, 5);
    }
    CHECK(cut.countdown == 0 && cut.mirror.Take().cut_short == 1); // guest memory never got the count
}

// Particles added just before the end are not lost, whatever the frame and the lag.
void TestAddedLate() {
    for (int lag = 0; lag <= 17; ++lag) {
        for (int at = 1; at <= 40; ++at) {
            Game game;
            game.lag = lag % 9;
            game.copy_misses = lag > 8;
            game.Step(true, 0);
            bool alive = true;
            for (int i = 1; i < at && alive; ++i) {
                alive = game.Step(false, 0);
            }
            if (!alive) {
                break;
            }
            CHECK(game.Step(true, 9));
            for (int i = 0; i < 60; ++i) {
                CHECK(game.Step(false, 9));
            }
        }
    }
}

// The count of an effect that is gone does not speak for the next one in the same memory.
void TestReusedMemory() {
    Mirror mirror;
    CHECK(mirror.Read(A, 3, 0, 100, true).count == 0);
    mirror.Publish(100, {{A, 6, true}}, 101);
    CHECK(mirror.Read(A, 2, 0, 101, true).count == 6);
    CHECK(mirror.Read(A, 3, 0, 101 + Forget + 1, true).count == 0); // a new effect: nothing known
    mirror.Publish(105, {{A, 6, true}}, 111);                 // recorded for the old one
    CHECK(mirror.Read(A, 2, 0, 111, true).count == 0);
    mirror.Publish(111, {{A, 4, true}}, 112);
    mirror.Publish(110, {{A, 9, true}}, 112); // overtaken
    CHECK(mirror.Read(A, 1, 0, 112, true).count == 4);
}

// No newer data on the GPU: guest memory is right. No copy at all: guest memory decides after a while.
void TestGuestValue() {
    Mirror mirror;
    mirror.Read(A, 3, 5, 100, true);
    mirror.Publish(100, {{A, 0, false}}, 101);
    CHECK(mirror.Read(A, 2, 5, 101, true).count == 5);
    CHECK(mirror.Read(A, 2, 0, 102, true).count == 0);

    Game lost;
    lost.lag = 100000;
    lost.Step(true, 5);
    int frames = 0;
    while (lost.Step(false, 5) && frames < 1000) {
        ++frames;
    }
    CHECK(frames >= int(Stale) && frames < int(Stale) + 20);
}

void TestWatched() {
    Mirror mirror;
    CHECK(!mirror.Copied()); // the OpenGL renderer never asks
    CHECK(mirror.Watched(100).empty() && mirror.Copied());
    mirror.Read(B, 3, 0, 100, true);
    mirror.Read(A, 3, 0, 101, true);
    CHECK((mirror.Watched(100) == std::vector<std::uint64_t>{A, B})); // the game thread can be ahead
    CHECK((mirror.Watched(100 + Forget) == std::vector<std::uint64_t>{A, B}));
    CHECK((mirror.Watched(101 + Forget) == std::vector<std::uint64_t>{A}));
    CHECK(mirror.Watched(102 + Forget).empty());
}

void TestLine() {
    Totals t;
    t.reads = 600 * 40;
    t.stuck = 600 * 31;
    const std::string line = Line(false, 10.0, t, {600, 60000, 30000, 24000, 6'000'000'000, 9'000'000'000});
    CHECK(line.find("fix OFF") != std::string::npos && line.find("60.0 FPS") != std::string::npos);
    CHECK(line.find("40.0 effects in use") != std::string::npos && line.find("31.0 stuck") != std::string::npos);
    CHECK(line.find("40.0 GPU waits a frame (10.00 ms), GPU busy 15.00 ms") != std::string::npos);
}

std::uint64_t g_address;
int g_countdown, g_answer, g_new_countdown;
std::uint32_t g_guest_value, g_count;
int Source(std::uint64_t address, std::int32_t* countdown, std::uint32_t guest_value, std::uint32_t* count) {
    g_address = address, g_countdown = *countdown, g_guest_value = guest_value;
    *countdown = g_new_countdown;
    *count = g_count;
    return g_answer;
}

struct Write {
    void* dst;
    const void* src;
    std::uint64_t size;
} g_write;
int g_write_answer;
int WriteNew(void* dst, const void* src, std::uint64_t size) {
    g_write = {dst, src, size};
    return g_write_answer;
}

struct Allocation {
    std::uint64_t result, heap, size, alignment;
} g_allocation;
GUEST_HOOK_ABI void Allocate(std::uint64_t result, std::uint64_t heap, std::uint64_t size, std::uint64_t alignment) {
    g_allocation = {result, heap, size, alignment};
}

struct Executable {
    std::uint8_t* at = nullptr;
    std::size_t size;
    explicit Executable(std::size_t bytes) : size(bytes) {
#ifdef _WIN32
        at = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
#else
        void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        at = p == MAP_FAILED ? nullptr : static_cast<std::uint8_t*>(p);
#endif
    }
    ~Executable() {
#ifdef _WIN32
        if (at) VirtualFree(at, 0, MEM_RELEASE);
#else
        if (at) munmap(at, size);
#endif
    }
    Executable(const Executable&) = delete;
    Executable& operator=(const Executable&) = delete;
};

struct Registers {
    std::uint64_t rdi, rsi, rdx, rax, rbp, rbx, r12, r15, site;
};

// Runs the game's code at `site` up to the return put after it, on a 16-byte aligned stack; returns rax.
std::uint64_t Run(const std::uint8_t* site, Registers r) {
    r.site = reinterpret_cast<std::uintptr_t>(site);
    std::uint64_t out;
    __asm__ volatile("lea -128(%%rsp), %%rsp\n\t"
                     "push %%rbp\n\t"
                     "mov %%rsp, %%r13\n\t"
                     "and $-16, %%rsp\n\t"
                     "mov %%rax, %%r14\n\t"
                     "mov 64(%%r14), %%r11\n\t"
                     "mov 0(%%r14), %%rdi\n\t"
                     "mov 8(%%r14), %%rsi\n\t"
                     "mov 16(%%r14), %%rdx\n\t"
                     "mov 24(%%r14), %%rax\n\t"
                     "mov 32(%%r14), %%rbp\n\t"
                     "mov 40(%%r14), %%rbx\n\t"
                     "mov 48(%%r14), %%r12\n\t"
                     "mov 56(%%r14), %%r15\n\t"
                     "call *%%r11\n\t"
                     "mov %%r13, %%rsp\n\t"
                     "pop %%rbp\n\t"
                     "lea 128(%%rsp), %%rsp"
                     : "=a"(out)
                     : "a"(&r)
                     : "rbx", "rcx", "rdx", "rdi", "rsi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "memory", "cc", "xmm0", "xmm1",
                       "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14",
                       "xmm15");
    return out;
}

// The game's own instructions around each hook for a buffer's memory, run with the hooks in place.
void TestBufferMemory(const std::vector<std::uint8_t>& image, const EffectCountSites& sites) {
    Executable memory(image.size() + effect_counts_stub_bytes());
    CHECK(memory.at != nullptr);
    if (!memory.at) {
        return;
    }
    std::memcpy(memory.at, image.data(), image.size());
    CHECK(effect_counts_install(memory.at, image.size(), memory.at + image.size(), effect_counts_stub_bytes(), Source, WriteNew));

    alignas(16) std::uint64_t locals[32] = {};
    std::uint8_t buffer[0xa8] = {};
    Registers r{};
    r.rbp = reinterpret_cast<std::uintptr_t>(locals + 24);
    r.rdi = reinterpret_cast<std::uintptr_t>(buffer);
    r.rsi = 0x5000;
    r.rax = reinterpret_cast<std::uintptr_t>(&Allocate);
    for (int i = 0; i < 2; ++i) {
        const std::uint32_t load = sites.allocate[i] - 12; // mov rdx, [rbp - 0x88]; mov ecx, alignment
        memory.at[sites.allocate[i] + 8] = 0xc3;
        r.r15 = i == 0 ? 0x1500 : 1, r.rbx = i == 0 ? 2 : 0x1600;
        const std::uint64_t result = i == 0 ? 0x1500 : 0x1600, alignment = i == 0 ? 8 : 16;
        const auto allocate = [&](std::uint64_t size, std::uint32_t flags) {
            locals[24 - 0x88 / 8] = size;
            std::memcpy(buffer + 0x9c, &flags, 4);
            g_allocation = {};
            Run(memory.at + load, r);
            return g_allocation;
        };
        const auto is = [&](const Allocation& a, std::uint64_t size, std::uint64_t align) {
            return a.result == result && a.heap == 0x5000 && a.size == size && a.alignment == align;
        };
        CHECK(is(allocate(12, 1), 4096, 4096)); // the GPU's heap: whole pages
        CHECK(is(allocate(4096, 1), 4096, 4096) && is(allocate(4097, 4), 8192, 4096));
        CHECK(is(allocate(0x12345678, 0), 0x12346000, 4096));
        CHECK(is(allocate(48, 0xa), 48, alignment)); // the heap the game writes to: as before
        CHECK(is(allocate(0, 1), 0, alignment));
    }

    memory.at[sites.fill + 5] = 0xc3;
    std::uint64_t contents = 5, target = 77;
    r.rdi = reinterpret_cast<std::uintptr_t>(&target), r.rsi = reinterpret_cast<std::uintptr_t>(&contents), r.rdx = 8;
    g_write = {}, g_write_answer = 1;
    CHECK(Run(memory.at + sites.fill, r) == r.rdi && target == 77); // written by WriteNew, so not by the game
    CHECK(g_write.dst == &target && g_write.src == &contents && g_write.size == 8);
    GuestRegs regs{};
    regs.rdi = r.rdi, regs.rsi = r.rsi, regs.rdx = 8, g_write_answer = 0;
    effect_counts_fill_hook(&regs);
    CHECK(regs.skip == 0); // left to the game's memcpy

    memory.at[sites.zero + 7] = 0xc3;
    r.rax = reinterpret_cast<std::uintptr_t>(&target);
    g_write = {}, g_write_answer = 1;
    Run(memory.at + sites.zero, r);
    CHECK(target == 77 && g_write.dst == &target && g_write.src == nullptr && g_write.size == 8);
    g_write_answer = 0;
    Run(memory.at + sites.zero, r);
    CHECK(target == 0); // the game's own store
}

std::vector<std::uint8_t> ReadFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

// The game's code around both hooks, run natively: the caller's countdown loop calls copy and read through a table.
void TestInstalledGames(const char* folder) {
    if (!folder) {
        std::puts("installed games: skipped, no folder given");
        return;
    }
    for (const char* build : {"CUSA00062-1.00", "CUSA00062-1.06"}) {
        const auto image = ReadFile(std::filesystem::path(folder) / build / "boot.bin");
        if (image.empty()) {
            std::printf("%s: skipped, not installed\n", build);
            continue;
        }
        EffectCountSites sites{};
        const char* why = "";
        CHECK(effect_counts_locate(image.data(), image.size(), &sites, &why));
        CHECK(image[sites.copy] == 0xe8 && image[sites.read] == 0x55 && image[sites.copied - 3] == 0xff);
        std::printf("%s: effect count hooks found (copy %#x, read %#x, use %#x)\n", build, sites.copy, sites.read, sites.copied);

        auto twice = image;
        std::memcpy(twice.data() + 64, image.data() + sites.read, 0x2b);
        CHECK(!effect_counts_locate(twice.data(), twice.size(), &sites, &why) && std::strlen(why) != 0);
        auto changed = image;
        changed[sites.read + 9] ^= 1;
        CHECK(!effect_counts_locate(changed.data(), changed.size(), &sites, &why));
        for (const std::uint32_t site : {sites.allocate[0], sites.allocate[1], sites.fill, sites.zero, sites.counter}) {
            auto other = image;
            other[site] ^= 1;
            EffectCountSites none{};
            CHECK(!effect_counts_locate(other.data(), other.size(), &none, &why));
        }
        std::vector<std::uint8_t> stubs(effect_counts_stub_bytes());
        CHECK(!effect_counts_install(changed.data(), changed.size(), stubs.data(), stubs.size(), Source, WriteNew));

        // The handlers, with an image installed: only the copy the countdown loop asked for is answered.
        const auto word = [](const std::vector<std::uint8_t>& code, std::size_t at) {
            std::uint32_t value;
            std::memcpy(&value, code.data() + at, 4);
            return value;
        };
        TestBufferMemory(image, sites);
        CHECK(image[sites.counter] == 0xba && image[sites.counter + 5] == 0xb9); // mov edx, 8; mov ecx, 4
        CHECK(word(image, sites.counter + 1) == 8 && word(image, sites.counter + 6) == 4);
        CHECK(word(changed, sites.counter + 1) == 8); // refused: the counters stay too
        for (const int pages : {0, 1}) {
            auto installed = image;
            installed.resize(image.size() + effect_counts_stub_bytes());
            CHECK(effect_counts_locate(image.data(), image.size(), &sites, &why));
            CHECK(effect_counts_install(installed.data(), image.size(), installed.data() + image.size(), effect_counts_stub_bytes(), Source, pages ? WriteNew : nullptr));
            CHECK(installed[sites.copy] == 0xe9 && installed[sites.read] == 0xe9);
            CHECK(word(installed, sites.counter + 1) == (pages ? 4096 : 8) && word(installed, sites.counter + 6) == (pages ? 4096 : 4));
            CHECK(installed[sites.counter] == 0xba && installed[sites.counter + 5] == 0xb9 && installed[sites.counter + 10] == 0x48);
            for (const std::uint32_t site : {sites.allocate[0], sites.allocate[1], sites.fill, sites.zero}) {
                CHECK(pages ? installed[site] == 0xe9 : installed[site] == image[site]);
            }

            std::uint8_t effect[0x138] = {};
            const int countdown = 2;
            std::memcpy(effect + 0x130, &countdown, 4);
            std::uint32_t source_value = 77;
            std::uint64_t frame[2] = {0, reinterpret_cast<std::uintptr_t>(installed.data() + sites.copied)};
            GuestRegs regs{};
            regs.rbp = reinterpret_cast<std::uintptr_t>(frame);
            regs.r14 = reinterpret_cast<std::uintptr_t>(effect);
            regs.rbx = 0x1234000;
            regs.rsi = reinterpret_cast<std::uintptr_t>(&source_value);
            regs.rdx = 12;
            GuestRegs read{};
            read.rdi = regs.rbx;

            const auto left = [&] {
                std::int32_t value;
                std::memcpy(&value, effect + 0x130, 4);
                return value;
            };
            g_answer = 1, g_count = 5, g_new_countdown = 3;
            effect_counts_copy_hook(&regs);
            CHECK(regs.skip == 1 && g_address == regs.rsi && g_countdown == 2 && g_guest_value == 77 && left() == 3);
            effect_counts_read_hook(&read);
            CHECK(read.skip == 1 && read.rax == 5);
            read.skip = 0;
            effect_counts_read_hook(&read); // answered once
            CHECK(read.skip == 0);

            g_answer = 0, regs.skip = 0, g_new_countdown = 1; // the fix is off: the game copies and reads
            effect_counts_copy_hook(&regs);
            effect_counts_read_hook(&read);
            CHECK(regs.skip == 0 && read.skip == 0 && left() == 3);

            g_answer = 1, frame[1] += 1, g_address = 0; // another caller
            effect_counts_copy_hook(&regs);
            effect_counts_read_hook(&read);
            CHECK(regs.skip == 0 && read.skip == 0 && g_address == 0);
            frame[1] -= 1;

            effect_counts_copy_hook(&regs); // another buffer or value than the one asked about
            read.rdi = 0x999000;
            effect_counts_read_hook(&read);
            CHECK(read.skip == 0);
            read.rdi = regs.rbx, read.rsi = 1;
            effect_counts_read_hook(&read);
            CHECK(read.skip == 0);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    TestEndsWhenEmpty();
    TestOffLeavesTheGameAlone();
    TestAddedLate();
    TestReusedMemory();
    TestGuestValue();
    TestWatched();
    TestLine();
    TestInstalledGames(argc > 1 ? argv[1] : nullptr);
    std::printf("effect count tests: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
