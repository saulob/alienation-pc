// The particle counts the game gets for its GPU effects (gpu/shim/aln_effect_counts.h) and the hooks on the game's code
// for them and for its buffers' memory (src/effect_counts.c).
// usage: aln-effect-counts-tests [IMAGE_DIR]   the folder holding <build>/boot.bin, build/image by default
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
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
    std::size_t behind = 0; // a copy recorded before the GPU got the last frames' work: it holds the count from before them
    std::vector<std::uint32_t> gpu_counts;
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
            mirror.Publish(pending.front().frame, pending.front().samples);
            pending.erase(pending.begin());
        }
        if (countdown > 0) {
            --countdown;
        }
        if (countdown > 0) {
            const Answer answer = mirror.Read(A, countdown, guest_value, frame);
            countdown = answer.count != 0 ? Refresh : answer.countdown != 0 ? answer.countdown : countdown;
        }
        if (emitted) {
            countdown = Refresh;
        }
        ++frame;
        gpu_counts.push_back(gpu);
        std::vector<Sample> samples;
        for (const auto address : mirror.Watched(frame)) {
            samples.push_back({address, gpu_counts.size() > behind ? gpu_counts[gpu_counts.size() - 1 - behind] : 0, true});
        }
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
        CHECK(totals.ended == 1 && totals.gave_up == 0 && totals.cut_short == 0);
        CHECK(game.mirror.Take().reads == 0); // each count is reported once
    }
}

// Particles added just before the end are not lost, whatever the frame and the lag, with copies up to two frames behind.
void TestAddedLate() {
    for (int lag = 0; lag < 9 * 3; ++lag) {
        for (int at = 1; at <= 40; ++at) {
            Game game;
            game.lag = lag % 9;
            game.behind = std::size_t(lag / 9);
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
    CHECK(mirror.Read(A, 3, 0, 100).count == 0);
    mirror.Publish(100, {{A, 6, true}});
    CHECK(mirror.Read(A, 2, 0, 101).count == 6);
    CHECK(mirror.Read(A, 3, 0, 101 + Forget + 1).count == 0); // a new effect: nothing known
    mirror.Publish(105, {{A, 6, true}}); // recorded for the old one
    CHECK(mirror.Read(A, 2, 0, 111).count == 0);
    mirror.Publish(111, {{A, 4, true}});
    mirror.Publish(110, {{A, 9, true}}); // overtaken
    CHECK(mirror.Read(A, 1, 0, 112).count == 4);
}

// No newer data on the GPU: guest memory is right. No copy at all: guest memory decides after a while.
void TestGuestValue() {
    Mirror mirror;
    mirror.Read(A, 3, 5, 100);
    mirror.Publish(100, {{A, 0, false}});
    CHECK(mirror.Read(A, 2, 5, 101).count == 5);
    CHECK(mirror.Read(A, 2, 0, 102).count == 0);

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
    CHECK(mirror.Watched(100).empty());
    mirror.Read(B, 3, 0, 100);
    mirror.Read(A, 3, 0, 101);
    CHECK((mirror.Watched(100) == std::vector<std::uint64_t>{A, B})); // the game thread can be ahead
    CHECK((mirror.Watched(100 + Forget) == std::vector<std::uint64_t>{A, B}));
    CHECK((mirror.Watched(101 + Forget) == std::vector<std::uint64_t>{A}));
    CHECK(mirror.Watched(102 + Forget).empty());
    CHECK(mirror.Take().cut_short == 0);

    mirror.Read(A, 3, 0, 200); // a level change: the effect goes with its particles
    mirror.Publish(200, {{A, 6, true}});
    CHECK(mirror.Watched(201 + Forget).empty() && mirror.Take().cut_short == 1);
}

void TestLine() {
    Mirror mirror;
    for (std::uint64_t frame = 100; frame < 110; ++frame) {
        mirror.Read(A, 3, 0, frame);
        mirror.Read(B, 3, 0, frame);
        mirror.Publish(frame, {{A, 0, true}, {B, 7, true}});
    }
    const Totals totals = mirror.Take();
    CHECK(totals.frames == 10 && totals.reads == 20 && totals.empty == 9);
    CHECK(Line(60.0, totals) == "Effects, last 60 s: 2.0 in use a frame, 0.9 of them without particles; 0 ended, 0 more "
                                "without a count from the GPU, 0 with particles left");
}

std::uint64_t g_address;
int g_countdown, g_new_countdown;
std::uint32_t g_guest_value, g_count;
std::uint32_t Source(std::uint64_t address, std::int32_t* countdown, std::uint32_t guest_value) {
    g_address = address, g_countdown = *countdown, g_guest_value = guest_value;
    *countdown = g_new_countdown;
    return g_count;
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
        void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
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

// What the game's code around the hooks calls: memcpy, and the methods of a readback buffer and of the buffer it copies.
int g_copies, g_maps;
GUEST_HOOK_ABI void* Copy(void* dst, const void* src, std::uint64_t size) {
    ++g_copies;
    return std::memcpy(dst, src, size);
}
struct Readback {
    const std::uintptr_t* methods;
    std::uint8_t unused[0x60];
    std::uint32_t* data; // 0x68
    std::uint32_t size;
};
static_assert(offsetof(Readback, data) == 0x68 && offsetof(Readback, size) == 0x70);
GUEST_HOOK_ABI std::uint32_t* Map(Readback* readback) {
    ++g_maps;
    return readback->data;
}
GUEST_HOOK_ABI void Unmap(Readback*) {}
struct Counter {
    const std::uintptr_t* methods;
    const std::uint32_t* description; // the address of the count in 44 bits
};
GUEST_HOOK_ABI const std::uint32_t** Description(Counter* counter) {
    return &counter->description;
}

struct Registers {
    std::uint64_t rdi, rsi, rdx, rax, rbp, rbx, r12, r14, r15, site, stack;
};

// Runs the game's code from `site` up to its return, or the one put after it; returns rax.
std::uint64_t Enter(Registers r) {
    std::uint64_t out;
    __asm__ volatile("lea -128(%%rsp), %%rsp\n\t"
                     "push %%rbp\n\t"
                     "mov %%rsp, %%r13\n\t"
                     "and $-16, %%rsp\n\t"
                     "mov %%rax, %%r11\n\t"
                     "sub 80(%%r11), %%rsp\n\t"
                     "mov 0(%%r11), %%rdi\n\t"
                     "mov 8(%%r11), %%rsi\n\t"
                     "mov 16(%%r11), %%rdx\n\t"
                     "mov 24(%%r11), %%rax\n\t"
                     "mov 32(%%r11), %%rbp\n\t"
                     "mov 40(%%r11), %%rbx\n\t"
                     "mov 48(%%r11), %%r12\n\t"
                     "mov 56(%%r11), %%r14\n\t"
                     "mov 64(%%r11), %%r15\n\t"
                     "call *72(%%r11)\n\t"
                     "mov %%r13, %%rsp\n\t"
                     "pop %%rbp\n\t"
                     "lea 128(%%rsp), %%rsp"
                     : "=a"(out)
                     : "a"(&r)
                     : "rbx", "rcx", "rdx", "rdi", "rsi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "memory", "cc",
                       "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12",
                       "xmm13", "xmm14", "xmm15");
    return out;
}

template <typename T>
std::uint64_t Address(T* at) {
    return reinterpret_cast<std::uintptr_t>(at);
}

// In the middle of a function, where the stack is aligned, and at the start of one, where its caller has pushed 8 bytes.
std::uint64_t Run(const std::uint8_t* site, Registers r) {
    r.site = Address(site), r.stack = 8;
    return Enter(r);
}
std::uint64_t Call(const std::uint8_t* function, Registers r) {
    r.site = Address(function), r.stack = 0;
    return Enter(r);
}

// A copy of the image with the hooks in place, where the code around them can run.
struct Installed {
    Executable memory;
    EffectCountSites sites;
    std::uint8_t* data; // a page of its own, for what the code needs near it

    Installed(const std::vector<std::uint8_t>& image, const EffectCountSites& at)
        : memory(image.size() + effect_counts_stub_bytes() + 4096), sites(at), data(memory.at + memory.size - 4096) {
        if (!memory.at) {
            return;
        }
        std::memcpy(memory.at, image.data(), image.size());
        const std::uint8_t jump[] = {0xff, 0x25, 0, 0, 0, 0}; // jmp [rip]: the address follows
        const auto to = &Copy;
        std::memcpy(data, jump, sizeof(jump));
        std::memcpy(data + sizeof(jump), &to, sizeof(to));
        for (const std::uint32_t call : {sites.copy, sites.fill}) {
            const auto distance = std::int32_t(data - (memory.at + call + 5));
            std::memcpy(memory.at + call + 1, &distance, sizeof(distance));
        }
        CHECK(effect_counts_install(memory.at, image.size(), memory.at + image.size(), effect_counts_stub_bytes(), Source, WriteNew));
    }
};

// The effects' countdown loop asks for a count: the copy it makes and the read of it.
void TestCounts(const std::vector<std::uint8_t>& image, const EffectCountSites& sites) {
    Installed game(image, sites);
    CHECK(game.memory.at != nullptr);
    if (!game.memory.at) {
        return;
    }
    const std::uint8_t *copy = game.memory.at + sites.copy - 0x33, *read = game.memory.at + sites.read;
    const std::uintptr_t readback_methods[9] = {0, 0, 0, Address(copy), 0, Address(read), 0, Address(&Unmap), Address(&Map)};
    const std::uintptr_t counter_methods[6] = {0, 0, 0, 0, 0, Address(&Description)};
    auto* const count = reinterpret_cast<std::uint32_t*>(game.data + 64);
    CHECK(Address(count) >> 44 == 0);
    const std::uint32_t description[2] = {std::uint32_t(Address(count)), std::uint32_t(Address(count) >> 32) | 0xabc000};
    std::uint32_t copied[3] = {1, 2, 3};
    Readback readback{readback_methods, {}, copied, sizeof(copied)};
    Counter counter{counter_methods, description};
    alignas(16) std::uint8_t effect[0x140] = {};
    const auto set = [&effect](std::size_t at, auto value) { std::memcpy(effect + at, &value, sizeof(value)); };
    const auto left = [&effect] {
        std::int32_t value;
        std::memcpy(&value, effect + 0x130, 4);
        return value;
    };
    set(0x0c, 3); // the loop multiplies the count with it
    set(0x50, &counter);
    set(0x60, &readback);

    std::uint8_t* const loop = game.memory.at + sites.copied - 0x26;
    loop[0x46] = 0xc3;
    alignas(16) std::uint64_t locals[160] = {}; // the loop keeps a local far below rbp
    Registers r{};
    r.rbp = Address(locals + 152);
    r.r14 = Address(effect);
    const auto ask = [&](int countdown) {
        set(0x130, countdown);
        g_copies = g_maps = 0, g_address = 0;
        return std::uint32_t(Run(loop, r));
    };
    count[0] = 77, count[1] = 78, count[2] = 79;
    g_count = 5, g_new_countdown = 3;
    CHECK(ask(2) == 15 && left() == 3);
    CHECK(g_address == Address(count) && g_countdown == 2 && g_guest_value == 77);
    CHECK(g_copies == 0 && g_maps == 0 && copied[0] == 1); // the game's own copy and read are not made
    g_count = 0, g_new_countdown = 1;
    CHECK(ask(1) == 0 && left() == 1 && g_countdown == 1);

    // Anything else the game copies and reads is its own, as is a later read of the effect's.
    Registers other{};
    other.rdi = Address(&readback);
    CHECK(std::uint32_t(Call(read, other)) == 1 && g_maps == 1);
    other.rsi = Address(&counter);
    g_address = 0;
    Call(copy, other);
    CHECK(g_copies == 1 && g_address == 0 && copied[0] == 77 && copied[2] == 79);
    for (std::uint32_t i = 0; i < 3; ++i) {
        other.rsi = i;
        CHECK(std::uint32_t(Call(read, other)) == 77 + i);
    }
    readback.size = 2; // too short for a count
    CHECK(ask(2) == 77 * 3 && left() == 2 && g_address == 0 && g_copies == 1 && g_maps == 1);
    readback.size = sizeof(copied);

    // After a copy that was answered: another buffer, another value.
    std::uint32_t second_copied[1] = {40};
    Readback second{readback_methods, {}, second_copied, sizeof(second_copied)};
    const auto answered = [&] {
        loop[0x26] = 0xc3; // back right after the copy
        ask(2);
        loop[0x26] = image[sites.copied];
    };
    g_count = 5;
    answered();
    other.rdi = Address(&second), other.rsi = 0;
    CHECK(std::uint32_t(Call(read, other)) == 40);
    other.rdi = Address(&readback), other.rsi = 1;
    CHECK(std::uint32_t(Call(read, other)) == 78);
    other.rsi = 0;
    CHECK(std::uint32_t(Call(read, other)) == 5);
    CHECK(std::uint32_t(Call(read, other)) == 77); // answered once
}

// A buffer's memory: its size and place, what the game fills it with and the zero of its counter.
void TestBufferMemory(const std::vector<std::uint8_t>& image, const EffectCountSites& sites) {
    Installed game(image, sites);
    CHECK(game.memory.at != nullptr);
    if (!game.memory.at) {
        return;
    }
    alignas(16) std::uint64_t locals[32] = {};
    std::uint8_t buffer[0xa8] = {};
    Registers r{};
    r.rbp = Address(locals + 24);
    r.rdi = Address(buffer);
    r.rsi = 0x5000;
    r.rax = Address(&Allocate);
    for (int i = 0; i < 2; ++i) {
        const std::uint32_t load = sites.allocate[i] - 12; // mov rdx, [rbp - 0x88]; mov ecx, alignment
        game.memory.at[sites.allocate[i] + 8] = 0xc3;
        r.r15 = i == 0 ? 0x1500 : 1, r.rbx = i == 0 ? 2 : 0x1600;
        const std::uint64_t result = i == 0 ? 0x1500 : 0x1600, alignment = i == 0 ? 8 : 16;
        const auto allocate = [&](std::uint64_t size, std::uint32_t flags) {
            locals[24 - 0x88 / 8] = size;
            std::memcpy(buffer + 0x9c, &flags, 4);
            g_allocation = {};
            Run(game.memory.at + load, r);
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

    game.memory.at[sites.fill + 5] = 0xc3;
    std::uint64_t contents = 5, target = 77;
    r.rdi = Address(&target), r.rsi = Address(&contents), r.rdx = 8;
    g_write = {}, g_write_answer = 1, g_copies = 0;
    CHECK(Run(game.memory.at + sites.fill, r) == r.rdi && target == 77 && g_copies == 0); // written by WriteNew alone
    CHECK(g_write.dst == &target && g_write.src == &contents && g_write.size == 8);
    g_write_answer = 0;
    CHECK(Run(game.memory.at + sites.fill, r) == r.rdi && target == 5 && g_copies == 1); // left to the game

    game.memory.at[sites.zero + 7] = 0xc3;
    target = 77;
    r.rax = Address(&target);
    g_write = {}, g_write_answer = 1;
    Run(game.memory.at + sites.zero, r);
    CHECK(target == 77 && g_write.dst == &target && g_write.src == nullptr && g_write.size == 8);
    g_write_answer = 0;
    Run(game.memory.at + sites.zero, r);
    CHECK(target == 0); // the game's own store
}

void TestImage(const std::vector<std::uint8_t>& image, const char* name) {
    EffectCountSites sites{};
    const char* why = "";
    CHECK(effect_counts_locate(image.data(), image.size(), &sites, &why));
    CHECK(image[sites.copy] == 0xe8 && image[sites.read] == 0x55 && image[sites.copied - 3] == 0xff && image[sites.fill] == 0xe8);
    const std::uint8_t counter[] = {0xba, 8, 0, 0, 0, 0xb9, 4, 0, 0, 0}, pages[] = {0xba, 0, 16, 0, 0, 0xb9, 0, 16, 0, 0};
    CHECK(std::memcmp(image.data() + sites.counter, counter, sizeof(counter)) == 0);
    const std::uint8_t zero[] = {0x48, 0xc7, 0, 0, 0, 0, 0}, allocate[][5] = {{0x4c, 0x89, 0xff, 0xff, 0xd0}, {0x48, 0x89, 0xdf, 0xff, 0xd0}};
    CHECK(std::memcmp(image.data() + sites.zero, zero, sizeof(zero)) == 0);
    for (int i = 0; i < 2; ++i) {
        CHECK(std::memcmp(image.data() + sites.allocate[i], allocate[i], sizeof(allocate[i])) == 0);
    }
    std::printf("%s: copy %#x, read %#x, use %#x, counter %#x, allocate %#x and %#x, fill %#x, zero %#x\n", name, sites.copy,
                sites.read, sites.copied, sites.counter, sites.allocate[0], sites.allocate[1], sites.fill, sites.zero);

    // Code that is not the known one, or there twice: nothing is written.
    std::vector<std::uint8_t> stubs(effect_counts_stub_bytes());
    const auto refused = [&](std::vector<std::uint8_t> other) {
        const auto before = other;
        CHECK(!effect_counts_install(other.data(), other.size(), stubs.data(), stubs.size(), Source, WriteNew));
        CHECK(other == before);
    };
    for (const std::uint32_t site : {sites.copy, sites.read, sites.copied - 1, sites.counter, sites.allocate[0], sites.allocate[1],
                                     sites.fill, sites.zero}) {
        auto other = image;
        other[site] ^= 1;
        refused(other);
    }
    auto twice = image;
    std::memcpy(twice.data() + 64, image.data() + sites.read, 0x2b);
    refused(twice);
    auto small = image;
    CHECK(!effect_counts_install(small.data(), small.size(), stubs.data(), stubs.size() - 1, Source, WriteNew) && small == image);

    auto installed = image;
    installed.resize(image.size() + effect_counts_stub_bytes());
    CHECK(effect_counts_install(installed.data(), image.size(), installed.data() + image.size(), effect_counts_stub_bytes(), Source, WriteNew));
    CHECK(std::memcmp(installed.data() + sites.counter, pages, sizeof(pages)) == 0);
    std::size_t changed = 0;
    const std::pair<std::uint32_t, std::uint32_t> written[] = {
        {sites.copy, 5}, {sites.read, 7}, {sites.counter, 10}, {sites.allocate[0], 8}, {sites.allocate[1], 8}, {sites.fill, 5}, {sites.zero, 7}};
    for (const auto& [at, length] : written) {
        CHECK(at == sites.counter || installed[at] == 0xe9);
        std::memcpy(installed.data() + at, image.data() + at, length);
    }
    for (std::size_t i = 0; i < image.size(); ++i) {
        changed += installed[i] != image[i];
    }
    CHECK(changed == 0); // nothing else

    TestCounts(image, sites);
    TestBufferMemory(image, sites);
}

// The pieces of the game's code the hooks look for, without any game file.
void TestSynthetic() {
    std::vector<std::uint8_t> image(0x10000, 0xcc);
    std::size_t at = 0x1000;
    for (const char* hex :
         {"554889e55350488b064889fb4889f7ff50288b53704885d2741e488b00488b7b688b308b40044825ff0f000048c1e0204809c6e8112233444883c4085b5dc3",
          "554889e54156534889fb4189f6488b03ff50404489f14889df448b3488488b03ff50384489f05b415e5dc3",
          "4183be300100000048898d18feffff0f8e9b000000498b7e60498b76504c89c3488b07ff5018498b7e604989d84885ff0f847a000000"
          "488b0731f64c89c3ff5028410faf460c4989d8eb18",
          "4989ff488b38488b07ff5020488b184c8d7588ba08000000b9040000004889c64c89f7ff5310",
          "488b41107563488b9578ffffffb9080000004c89ffffd04d39fc",
          "488b9578ffffffb9100000004889dfffd04939dc74",
          "488d04404989ff488b9578ffffff498b7cc510e811223344eb2490",
          "48894120498b8788000000488b402048c70000000000498b8788000000c6402801"}) {
        for (std::size_t i = 0; hex[2 * i]; ++i) {
            image[at + i] = std::uint8_t(std::stoi(std::string(hex + 2 * i, 2), nullptr, 16));
        }
        at += 0x1000;
    }
    TestImage(image, "code of the tests");
}

// boot.bin: a header, whose second word is the image's size, and the image at the end.
std::vector<std::uint8_t> ReadImage(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const std::streamoff total = file ? std::streamoff(file.tellg()) : 0;
    std::uint64_t size = 0;
    if (total < 16 || !file.seekg(8) || !file.read(reinterpret_cast<char*>(&size), sizeof(size)) || size > std::uint64_t(total)) {
        return {};
    }
    std::vector<std::uint8_t> image(size);
    file.seekg(total - std::streamoff(size));
    file.read(reinterpret_cast<char*>(image.data()), std::streamsize(size));
    return file ? image : std::vector<std::uint8_t>{};
}

void TestRealImages(const std::filesystem::path& folder) {
    for (const char* build : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
        const auto image = ReadImage(folder / build / "boot.bin");
        if (image.empty()) {
            std::printf("skipped %s: no boot image\n", build);
            continue;
        }
        TestImage(image, build);
    }
}

} // namespace

int main(int argc, char** argv) {
    TestEndsWhenEmpty();
    TestAddedLate();
    TestReusedMemory();
    TestGuestValue();
    TestWatched();
    TestLine();
    TestSynthetic();
    TestRealImages(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path(ALN_SOURCE_DIR) / "build" / "image");
    std::printf("effect count tests: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
