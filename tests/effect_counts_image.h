// The game's code around the hooks of src/effect_counts.cpp: read from a prepared build, or only the pieces the hooks look
// for, and a way to run it. The entry code and the way each site is run are from the tests of PR #30 by pekostu78.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "aln_renderer.h"
#include "effect_counts.h"
#include "game_build_run.h"
#include "game_heap.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#endif

/// The hooks as they are in the source, or a copy with one change (effect_counts_mutants.cmake).
struct EffectCountsModule {
    const char* id;
    decltype(&effect_counts_locate) locate;
    decltype(&effect_counts_install) install;
    decltype(&effect_counts_allocate) allocate;
    bool (*wanted)(bool setting, AlnRenderer::Backend backend);
};
extern const EffectCountsModule Hooks;
extern const EffectCountsModule HookMutants[];
extern const unsigned HookMutantCount;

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

template <typename T>
std::uint64_t Address(T* at) {
    return reinterpret_cast<std::uintptr_t>(at);
}

struct Registers {
    std::uint64_t rdi, rsi, rdx, rcx, rax, rbp, rbx, r12, r14, r15, site, flags;
};

/// Runs the game's code from `r.site` up to a return, on a stack as inside a function; the registers come back in `r`.
inline void Enter(Registers& r) {
    Registers* at = &r;
    __asm__ volatile("lea -128(%%rsp), %%rsp\n\t"
                     "push %%rbp\n\t"
                     "push %%rax\n\t"
                     "mov %%rsp, %%r13\n\t"
                     "and $-16, %%rsp\n\t"
                     "sub $8, %%rsp\n\t"
                     "mov %%rax, %%r11\n\t"
                     "mov 0(%%r11), %%rdi\n\t"
                     "mov 8(%%r11), %%rsi\n\t"
                     "mov 16(%%r11), %%rdx\n\t"
                     "mov 24(%%r11), %%rcx\n\t"
                     "mov 32(%%r11), %%rax\n\t"
                     "mov 40(%%r11), %%rbp\n\t"
                     "mov 48(%%r11), %%rbx\n\t"
                     "mov 56(%%r11), %%r12\n\t"
                     "mov 64(%%r11), %%r14\n\t"
                     "mov 72(%%r11), %%r15\n\t"
                     "call *80(%%r11)\n\t"
                     "mov %%r13, %%rsp\n\t"
                     "pop %%r11\n\t"
                     "mov %%rax, 32(%%r11)\n\t"
                     "pushfq\n\t"
                     "pop %%rax\n\t"
                     "mov %%rax, 88(%%r11)\n\t"
                     "mov %%rdi, 0(%%r11)\n\t"
                     "mov %%rbp, 40(%%r11)\n\t"
                     "mov %%rbx, 48(%%r11)\n\t"
                     "mov %%r12, 56(%%r11)\n\t"
                     "mov %%r14, 64(%%r11)\n\t"
                     "mov %%r15, 72(%%r11)\n\t"
                     "pop %%rbp\n\t"
                     "lea 128(%%rsp), %%rsp"
                     : "+a"(at)
                     :
                     : "rbx", "rcx", "rdx", "rdi", "rsi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "memory", "cc",
                       "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12",
                       "xmm13", "xmm14", "xmm15");
}

// ---- what the hooks report to

struct Written {
    std::uint64_t calls = 0, dst = 0, src = 0, size = 0;
};
inline Written g_written;
inline bool g_write_answer = true;
/// As the renderer does it: the bytes are in guest memory when the answer is 1.
inline int WriteNew(void* dst, const void* src, std::uint64_t size) {
    g_written = {g_written.calls + 1, Address(dst), Address(src), size};
    if (!g_write_answer) {
        return 0;
    }
    src ? std::memcpy(dst, src, size) : std::memset(dst, 0, size);
    return 1;
}

struct OwnPages {
    std::atomic<std::uint64_t> placed{0}, extra{0}, refused{0};
};
inline OwnPages g_own_pages;
inline void NoteOwn(std::uint64_t extra, int placed) {
    ++(placed ? g_own_pages.placed : g_own_pages.refused);
    g_own_pages.extra += extra;
}

inline std::uint64_t g_game_copies = 0, g_game_sets = 0;
inline GUEST_HOOK_ABI void* GameCopy(void* dst, const void* src, std::uint64_t size) {
    ++g_game_copies;
    return std::memcpy(dst, src, size);
}
inline GUEST_HOOK_ABI void* GameSet(void* dst, int value, std::uint64_t size) {
    ++g_game_sets;
    return std::memset(dst, value, size);
}

// ---- images

inline void Plant(std::uint8_t* image, std::size_t at, const char* hex) {
    for (std::size_t i = 0; hex[2 * i]; ++i) {
        image[at + i] = std::uint8_t(std::stoi(std::string(hex + 2 * i, 2), nullptr, 16));
    }
}

/// The pieces of the game's code the hooks look for, without any game file.
inline std::vector<std::uint8_t> SyntheticImage() {
    std::vector<std::uint8_t> image(0x10000, 0xcc);
    constexpr std::size_t Create = 0x2000, Heap = 0x4000, Unlock = 0x5000;
    constexpr std::pair<std::size_t, const char*> Pieces[] = {
        {0x000, "554889e54157415641554154534881ec88000000488b0511223344488d0d112233444989fe488b00488945d04889b560ffffff8b9f94000000"},
        {0x210, "488b8d60ffffff488b314839710874204585e47441488d04404989ff488b9578ffffff498b7cc510e811223344eb24"},
        {0x240, "f6879c00000004741d488d04404989ff488b9578ffffff31f6498b7cc510e8112233444c89ff"},
        {0x299, "41833e040f85b0000000488d05112233444c8d67684989ff488b38488b07ff5020488b184c8d7588ba08000000b9040000004889c64c89f7"
                "ff53104d39f4742e"},
        {0x32b, "498b8f8800000048894120498b8788000000488b402048c70000000000498b8788000000c6402801"},
    };
    for (const auto& [at, hex] : Pieces) {
        Plant(image.data(), Create + at, hex);
    }
    Plant(image.data(), Heap,
          "554889e54157415641554154534883ec484889f34989ff4189cc4989d6488d7b6048897dc8e8c60f00008b4b50488d43104589e1458d5424ff"
          "4989d8488945d0488b43104b8d143189ce660f1f44000089f34189f5488d3c5b48c1e7044c3974381073");
    const std::int32_t lock = std::int32_t(Unlock + 0x10 - (Heap + 0x25 + 5));
    std::memcpy(image.data() + Heap + 0x25 + 1, &lock, sizeof(lock));
    Plant(image.data(), Unlock, "488b3f488b07ff60100f1f8000000000488b3f488b07ff6018");
    return image;
}

/// boot.bin: a header, whose second word is the image's size, and the image at the end. Empty when it is not there.
inline std::vector<std::uint8_t> ReadImage(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const std::streamoff total = file ? std::streamoff(file.tellg()) : 0;
    std::uint64_t size = 0;
    if (total < 16 || !file.seekg(8) || !file.read(reinterpret_cast<char*>(&size), sizeof(size)) || size > std::uint64_t(total)) {
        return {};
    }
    std::vector<std::uint8_t> image(size);
    file.seekg(total - std::streamoff(size));
    if (!file.read(reinterpret_cast<char*>(image.data()), std::streamsize(size))) {
        return {};
    }
    GameBuildFileRead(path);
    return image;
}

/// The part of an image that holds code, where the loader looks for the sites.
inline std::uint64_t CodeBytes(const std::vector<std::uint8_t>& image) {
    return std::min<std::uint64_t>(image.size(), 0x1800000);
}

// ---- a copy of an image whose code runs

enum : std::uint32_t { BufferArguments = 3, BufferAppend = 4 };               // +0x98
enum : std::uint32_t { FlagCopies = 2, FlagZeros = 4, FlagCpuHeap = 8 }; // +0x9c

struct GameCode {
    static constexpr std::size_t Near = 4096;
    Executable memory;
    EffectCountSites sites{};
    std::uint8_t* near_code = nullptr;
    int installed = 0;

    /// Without `hooks` the game's code stays as it is. `own_heap`: the image has no allocator that runs.
    GameCode(const EffectCountsModule* hooks, const std::vector<std::uint8_t>& image, bool own_heap)
        : memory(image.size() + effect_counts_stub_bytes() + Near) {
        const char* why = "";
        if (!memory.at || !Hooks.locate(image.data(), CodeBytes(image), &sites, &why)) {
            return;
        }
        std::memcpy(memory.at, image.data(), image.size());
        near_code = memory.at + memory.size - Near;
        Jump(near_code, Address(&GameCopy));
        Jump(near_code + 16, Address(&GameSet));
        Redirect(sites.fill, near_code);
        Redirect(sites.clear, near_code + 16);
        installed = !hooks || hooks->install(memory.at, CodeBytes(image), memory.at + image.size(), effect_counts_stub_bytes(),
                                             WriteNew, NoteOwn);
        if (own_heap) {
            Jump(memory.at + sites.heap_allocate, Address(&GameHeap::Allocate));
        }
    }

    GameHeap::Allocator HeapAllocator() const {
        return reinterpret_cast<GameHeap::Allocator>(memory.at + sites.heap_allocate);
    }

    /// The game's request for the memory of a counter.
    GameAllocation Counter(GameHeap& heap, Registers* after = nullptr) {
        GameAllocation result;
        alignas(16) std::uint64_t frame[8] = {};
        memory.at[sites.counter + 9] = 0xc3;
        Registers r{.rdi = 1, .rax = Address(&heap), .rbp = Address(frame + 4), .rbx = Address(heap.table), .r12 = 0x12,
                    .r14 = Address(&result), .r15 = 0xf1, .site = Address(memory.at + sites.counter - 10)};
        Enter(r);
        if (after) {
            *after = r;
        }
        return result;
    }

    /// The memcpy, the memset and the store the game makes into a new buffer; rax afterwards.
    std::uint64_t Fill(std::uint64_t dst, const void* src, std::uint64_t size) {
        memory.at[sites.fill + 5] = 0xc3;
        return Write(sites.fill, {.rdi = dst, .rsi = Address(src), .rdx = size});
    }
    std::uint64_t Clear(std::uint64_t dst, std::uint64_t size) {
        memory.at[sites.clear + 5] = 0xc3;
        return Write(sites.clear, {.rdi = dst, .rdx = size});
    }
    void Zero(std::uint64_t counter) {
        memory.at[sites.zero + 7] = 0xc3;
        Write(sites.zero, {.rax = counter});
    }

    static void Jump(std::uint8_t* from, std::uint64_t to) {
        const std::uint8_t jump[] = {0xff, 0x25, 0, 0, 0, 0}; // jmp [rip]: the address follows
        std::memcpy(from, jump, sizeof(jump));
        std::memcpy(from + sizeof(jump), &to, sizeof(to));
    }

private:
    void Redirect(std::uint32_t call, const std::uint8_t* to) {
        const auto distance = std::int32_t(to - (memory.at + call + 5));
        std::memcpy(memory.at + call + 1, &distance, sizeof(distance));
    }
    std::uint64_t Write(std::uint32_t site, Registers r) {
        alignas(16) std::uint64_t frame[8] = {};
        r.rbp = Address(frame + 4);
        r.site = Address(memory.at + site);
        Enter(r);
        return r.rax;
    }
};
