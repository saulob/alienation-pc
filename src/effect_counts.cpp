#include "effect_counts.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>

namespace {

// ?? is an operand that differs between builds. The function itself is the same in all of them.
constexpr char kCreate[] =
    "554889e54157415641554154534881ec88000000488b05????????488d0d????????4989fe488b00488945d04889b560ffffff8b9f94000000";
struct Piece {
    uint32_t offset;
    const char *hex;
};
constexpr Piece kPieces[] = {
    {0x210, "488b8d60ffffff488b314839710874204585e47441488d04404989ff488b9578ffffff498b7cc510e8????????eb24"},
    {0x240, "f6879c00000004741d488d04404989ff488b9578ffffff31f6498b7cc510e8????????4c89ff"},
    {0x299, "41833e040f85b0000000488d05????????4c8d67684989ff488b38488b07ff5020488b184c8d7588ba08000000b9040000004889c64c89f7"
            "ff53104d39f4742e"},
    {0x32b, "498b8f8800000048894120498b8788000000488b402048c70000000000498b8788000000c6402801"},
};

// heap->allocate up to where it looks for the first free block; it calls the second of the two helpers, lock.
constexpr char kHeapAllocate[] =
    "554889e54157415641554154534883ec484889f34989ff4189cc4989d6488d7b6048897dc8e8????????8b4b50488d43104589e1458d5424ff"
    "4989d8488945d0488b43104b8d143189ce660f1f44000089f34189f5488d3c5b48c1e7044c39743810";
constexpr char kUnlockAndLock[] = "488b3f488b07ff60100f1f8000000000488b3f488b07ff6018";
constexpr uint32_t kLockCall = 0x25, kUnlockBeforeLock = 0x10;

constexpr uint32_t kFill = 0x238, kClear = 0x25e, kCounter = 0x2cb, kZero = 0x341;
constexpr uint8_t kCallLength = 5, kCounterLength = 9, kZeroLength = 7;
constexpr size_t kHooks = 4;

constexpr uint64_t kPage = 4096; // what the GPU's writes are tracked by

using Allocate = void *(GUEST_HOOK_ABI *)(void *result, void *heap, uint64_t size, uint32_t alignment);
constexpr size_t kAllocateMethod = 2;
struct Allocated {
    uint64_t heap, block, address;
};

// The game's heap: a mutex, and a table of its blocks with the free ones in a ring.
constexpr size_t kHeapBlocks = 0x10, kHeapSize = 0x48, kHeapFirstFree = 0x50, kHeapMutex = 0x60;
constexpr size_t kBlockBytes = 0x30, kBlockSize = 0x10, kBlockNextFree = 0x28;
using MutexMethod = void (GUEST_HOOK_ABI *)(void *mutex);
constexpr size_t kUnlockMethod = 2, kLockMethod = 3;
// The game stops when a heap is full: whole pages are taken only while a twentieth is left in blocks of a useful size.
constexpr uint64_t kReservePart = 20, kUsefulBlock = 64ull << 10;
constexpr int kMostBlocks = 256;

NewBufferWrite new_buffer_write;
OwnPagesNote own_pages_note;
uint64_t heap_allocate;
uint64_t zero_sink;
const Allocate counter_methods[kAllocateMethod + 1] = {nullptr, nullptr, effect_counts_allocate};

int HexDigit(char c) {
    return c <= '9' ? c - '0' : c - 'a' + 10;
}

uint8_t HexByte(const char *hex) {
    return uint8_t(HexDigit(hex[0]) << 4 | HexDigit(hex[1]));
}

bool Matches(const uint8_t *image, uint64_t size, uint64_t start, const char *hex) {
    const size_t length = std::strlen(hex) / 2;
    if (start > size || length > size - start) return false;
    for (size_t i = 0; i < length; ++i)
        if (hex[2 * i] != '?' && image[start + i] != HexByte(hex + 2 * i)) return false;
    return true;
}

// The first match from `from` on, or `size`.
uint64_t Find(const uint8_t *image, uint64_t size, uint64_t from, const char *hex) {
    while (from < size) {
        const void *const at = std::memchr(image + from, HexByte(hex), size_t(size - from));
        if (!at) return size;
        from = uint64_t(static_cast<const uint8_t *>(at) - image);
        if (Matches(image, size, from, hex)) return from;
        ++from;
    }
    return size;
}

template <typename T>
T Load(uint64_t address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void *>(uintptr_t(address)), sizeof(value));
    return value;
}

void *Pointer(uint64_t address) {
    return reinterpret_cast<void *>(uintptr_t(address));
}

bool HasRoom(uint64_t heap) {
    void *const mutex = Pointer(Load<uint64_t>(heap + kHeapMutex));
    const MutexMethod *const methods = *static_cast<const MutexMethod *const *>(mutex);
    methods[kLockMethod](mutex);
    const auto blocks = Load<uint64_t>(heap + kHeapBlocks);
    const auto first = Load<uint32_t>(heap + kHeapFirstFree);
    const uint64_t reserve = Load<uint64_t>(heap + kHeapSize) / kReservePart;
    uint64_t left = 0;
    uint32_t block = first;
    for (int i = 0; i < kMostBlocks && left < reserve; ++i) {
        const auto size = Load<uint64_t>(blocks + block * kBlockBytes + kBlockSize);
        if (size >= kUsefulBlock) left += size;
        block = Load<uint32_t>(blocks + block * kBlockBytes + kBlockNextFree);
        if (block == first) break;
    }
    methods[kUnlockMethod](mutex);
    return left >= reserve;
}

// The only match of `hex`; `size` when there is none or another one.
uint64_t FindOnly(const uint8_t *image, uint64_t size, const char *hex) {
    const uint64_t at = Find(image, size, 0, hex);
    return at < size && Find(image, size, at + 1, hex) == size ? at : size;
}

} // namespace

extern "C" int effect_counts_locate(const uint8_t *image, uint64_t size, EffectCountSites *sites, const char **why) {
    size = std::min<uint64_t>(size, std::numeric_limits<uint32_t>::max());
    const uint64_t create = FindOnly(image, size, kCreate), heap = FindOnly(image, size, kHeapAllocate);
    if (create == size || heap == size) return *why = "the game's buffer or heap code is not there exactly once", 0;
    for (const Piece &piece : kPieces)
        if (!Matches(image, size, create + piece.offset, piece.hex)) return *why = "the game's buffer code differs", 0;
    const uint64_t lock = heap + kLockCall + 5 + uint64_t(int64_t(Load<int32_t>(uintptr_t(image) + heap + kLockCall + 1)));
    if (lock < kUnlockBeforeLock || !Matches(image, size, lock - kUnlockBeforeLock, kUnlockAndLock))
        return *why = "the game's heap code differs", 0;
    const uint32_t at = uint32_t(create);
    *sites = {uint32_t(heap), at, at + kFill, at + kClear, at + kCounter, at + kZero};
    return 1;
}

extern "C" size_t effect_counts_stub_bytes(void) {
    return kHooks * guest_hook_stub_size();
}

extern "C" void *GUEST_HOOK_ABI effect_counts_allocate(void *result, void *heap, uint64_t size, uint32_t alignment) {
    const Allocate allocate = (*static_cast<const Allocate *const *>(heap))[kAllocateMethod];
    if (!size || size > std::numeric_limits<uint64_t>::max() - (kPage - 1)) return allocate(result, heap, size, alignment);
    if (uint64_t(reinterpret_cast<uintptr_t>(allocate)) == heap_allocate && HasRoom(uintptr_t(heap))) {
        const uint64_t pages = (size + kPage - 1) & ~(kPage - 1);
        void *const returned = allocate(result, heap, pages, std::max(alignment, uint32_t(kPage)));
        if (static_cast<const Allocated *>(result)->address) return own_pages_note(pages - size, 1), returned;
    }
    own_pages_note(0, 0);
    return allocate(result, heap, size, alignment);
}

extern "C" void GUEST_HOOK_ABI effect_counts_fill_hook(GuestRegs *regs) {
    if (!new_buffer_write(Pointer(regs->rdi), Pointer(regs->rsi), regs->rdx)) return;
    regs->rax = regs->rdi;
    regs->skip = 1;
}

extern "C" void GUEST_HOOK_ABI effect_counts_clear_hook(GuestRegs *regs) {
    if (!new_buffer_write(Pointer(regs->rdi), nullptr, regs->rdx)) return;
    regs->rax = regs->rdi;
    regs->skip = 1;
}

// The game calls [rbx + 0x10] next, the heap's own method, and has no more use for rbx.
extern "C" void GUEST_HOOK_ABI effect_counts_counter_hook(GuestRegs *regs) {
    regs->rbx = uint64_t(reinterpret_cast<uintptr_t>(counter_methods));
}

// The game's own store follows and goes nowhere when the counter is written; it loads rax anew after it.
extern "C" void GUEST_HOOK_ABI effect_counts_zero_hook(GuestRegs *regs) {
    if (regs->rax && new_buffer_write(Pointer(regs->rax), nullptr, sizeof(uint64_t)))
        regs->rax = uint64_t(reinterpret_cast<uintptr_t>(&zero_sink));
}

extern "C" int effect_counts_install(uint8_t *image, uint64_t size, uint8_t *stubs, size_t stubs_size, NewBufferWrite write,
                                     OwnPagesNote note) {
    EffectCountSites sites;
    const char *why = "";
    if (!effect_counts_locate(image, size, &sites, &why)) {
        std::printf("Effects: counters stay where the game puts them: %s\n", why);
        return 0;
    }
    GuestHook hooks[kHooks] = {
        {"buffer: fill", sites.fill, kCallLength, {}, effect_counts_fill_hook},
        {"buffer: clear", sites.clear, kCallLength, {}, effect_counts_clear_hook},
        {"counter: allocate", sites.counter, kCounterLength, {}, effect_counts_counter_hook},
        {"counter: zero", sites.zero, kZeroLength, {}, effect_counts_zero_hook},
    };
    for (GuestHook &hook : hooks) std::memcpy(hook.original, image + hook.offset, hook.length);
    size_t bad;
    const GuestHookStatus status = guest_hooks_install(image, size, 0, nullptr, hooks, kHooks, stubs, stubs_size, &bad);
    if (status != GUEST_HOOK_OK) {
        std::printf("Effects: counters stay where the game puts them: %s\n", guest_hook_status_text(status));
        return 0;
    }
    new_buffer_write = write;
    own_pages_note = note;
    heap_allocate = uint64_t(reinterpret_cast<uintptr_t>(image + sites.heap_allocate));
    std::puts("Effects: counters are on pages of their own, new buffers are filled without a wait");
    return 1;
}
