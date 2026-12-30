// The hooks that give the effects' counters pages of their own and fill new buffers (src/effect_counts.cpp), on the game's
// own code of every prepared build and on the pieces of it alone: what they change and leave alone, the heap's limits, a
// refused install, their neighbours, the setting and the log. After the tests of PR #30 by pekostu78.
#include <chrono>
#include <functional>
#include <map>
#include <set>
#include <thread>

#include "aim_camera.h"
#include "aln_effect_counts.h"
#include "aln_settings.h"
#include "aln_write_through_stats.h"
#include "custom_value_guard.h"
#include "departed_player.h"
#include "effect_counts_image.h"
#include "exit_game.h"
#include "issue26_check.h"
#include "online_status.h"
#include "script_hook.h"
#include "skip_intro.h"
#include "stepper_diag.h"
#include "ultrawide_camera.h"

namespace {

constexpr std::uint64_t Page = 4096;
constexpr std::uint64_t HeapBase = 0x100000000, MiB = 1 << 20;
constexpr const char* Builds[] = {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"};

struct Image {
    std::string name;
    std::vector<std::uint8_t> bytes;
    bool own_heap;
};

std::string Hex(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

std::uint64_t PageOf(std::uint64_t address) {
    return address / Page;
}

std::uint64_t BlockSize(const GameHeap& heap, const GameAllocation& a) {
    return heap.blocks[std::uint32_t(a.block)].size; // the game leaves the upper half as it was
}

bool OwnPages(const GameAllocation& a) {
    return a.address && a.address % Page == 0;
}

// ---- what has to hold, on any image and for any copy of the hooks

using Property = std::string (*)(const EffectCountsModule& hooks, const Image& image);

std::string CounterAlone(const EffectCountsModule& hooks, const Image& image) {
    GameCode game{&hooks, image.bytes, image.own_heap};
    GameHeap heap{HeapBase, 64 * MiB, game.HeapAllocator()};
    std::vector<GameAllocation> counters, others{heap.Take(64, 16)};
    const std::uint64_t placed = g_own_pages.placed, extra = g_own_pages.extra;
    for (std::uint32_t i = 0; i < 200; ++i) {
        others.push_back(heap.Take(40 + i * 37 % 900, i % 2 ? 4 : 16));
        counters.push_back(game.Counter(heap));
        if (i % 3 == 0) {
            heap.Give(counters[counters.size() / 2]);
            counters.erase(counters.begin() + std::ptrdiff_t(counters.size() / 2));
        }
    }
    std::set<std::uint64_t> written;
    for (const GameAllocation& a : others) {
        const GameHeapBlock& block = heap.blocks[a.block];
        for (std::uint64_t page = PageOf(a.address); page <= PageOf(block.start + block.size - 1); ++page) {
            written.insert(page);
        }
    }
    for (const GameAllocation& a : counters) {
        if (!a.address) {
            return "a counter got no memory";
        }
        if (!written.insert(PageOf(a.address)).second) {
            return "the counter at " + Hex(a.address) + " shares its page";
        }
    }
    if (g_own_pages.placed - placed != 200 || g_own_pages.extra - extra != 200 * (Page - 8)) {
        return "the log counts " + std::to_string(g_own_pages.placed - placed) + " counters";
    }
    return {};
}

GUEST_HOOK_ABI void* OtherAllocate(GameAllocation* result, GameHeap* heap, std::uint64_t size, std::uint32_t alignment) {
    return GameHeap::Allocate(result, heap, size, alignment);
}

std::string OtherHeapsAsAsked(const EffectCountsModule& hooks, const Image& image) {
    GameCode game{&hooks, image.bytes, image.own_heap};
    GameHeap heap{HeapBase, 64 * MiB, &OtherAllocate};
    heap.Take(64, 16);
    const auto a = game.Counter(heap);
    return BlockSize(heap, a) > 8 + 4 ? "a counter in another kind of heap takes " + std::to_string(BlockSize(heap, a)) + " bytes" : std::string{};
}

std::string LargerAlignmentKept(const EffectCountsModule& hooks, const Image& image) {
    GameCode game{&hooks, image.bytes, image.own_heap};
    GameHeap heap{HeapBase + Page, 64 * MiB, game.HeapAllocator()};
    heap.Take(64, 16);
    for (std::uint32_t alignment = 4; alignment <= 0x100000; alignment *= 2) {
        GameAllocation a;
        if (hooks.allocate(&a, &heap, 100, alignment) != &a || a.address % std::max<std::uint64_t>(alignment, Page)) {
            return "aligned to " + Hex(alignment) + ", got " + Hex(a.address);
        }
    }
    return {};
}

std::string NoSizeRunsOver(const EffectCountsModule& hooks, const Image& image) {
    // The game's own allocator does not check these sizes.
    GameCode game{&hooks, image.bytes, true};
    GameHeap heap{HeapBase, 64 * MiB, game.HeapAllocator()};
    heap.Take(64, 16);
    for (const std::uint64_t short_of : {0, 10, 4094, 4095, 4096}) {
        GameAllocation a;
        hooks.allocate(&a, &heap, ~std::uint64_t{0} - short_of, 8);
        if (a.address) {
            return "memory for " + Hex(~std::uint64_t{0} - short_of) + " bytes";
        }
    }
    return {};
}

std::string FitsOnlyAsAsked(const EffectCountsModule& hooks, const Image& image) {
    GameCode game{&hooks, image.bytes, image.own_heap};
    GameHeap heap{HeapBase, MiB, game.HeapAllocator()};
    heap.Take(64, 16);
    const std::uint64_t refused = g_own_pages.refused;
    GameAllocation a;
    hooks.allocate(&a, &heap, heap.Now().left - 200, 16);
    if (!a.address) {
        return "a buffer that fits gets no memory";
    }
    return g_own_pages.refused == refused + 1 ? std::string{} : "the log does not say so";
}

std::string LastPartLeftAlone(const EffectCountsModule& hooks, const Image& image) {
    GameCode game{&hooks, image.bytes, image.own_heap}, original{nullptr, image.bytes, image.own_heap};
    GameHeap heap{HeapBase, 4 * MiB, game.HeapAllocator()}, untouched{HeapBase, 4 * MiB, original.HeapAllocator()};
    for (GameHeap* at : {&heap, &untouched}) {
        at->Take(64, 16);
        at->Take(4 * MiB - 150 * 1024, 16);
    }
    for (std::uint32_t i = 0; i < 40; ++i) {
        const auto a = game.Counter(heap), b = original.Counter(untouched);
        if (a.address != b.address || heap.Take(300, 16).address != untouched.Take(300, 16).address) {
            return "with little of the heap left, counter " + std::to_string(i) + " is somewhere else than in the game";
        }
    }
    return {};
}

std::string MutexGivenBack(const EffectCountsModule& hooks, const Image& image) {
    GameCode game{&hooks, image.bytes, image.own_heap};
    GameHeap heap{HeapBase, 64 * MiB, game.HeapAllocator()};
    heap.Take(64, 16);
    game.Counter(heap);
    return heap.own_mutex.Held() || heap.own_mutex.misused ? "the heap's mutex stays locked" : std::string{};
}

int Install(const EffectCountsModule& hooks, std::vector<std::uint8_t>& image, std::size_t stubs) {
    static std::vector<std::uint8_t> room;
    room.assign(effect_counts_stub_bytes(), 0);
    // The stubs lie behind the image in the game; here only whether anything is written counts.
    image.resize(image.size() + effect_counts_stub_bytes());
    const std::size_t size = image.size() - effect_counts_stub_bytes();
    const int installed = hooks.install(image.data(), std::min<std::uint64_t>(size, 0x1800000), image.data() + size, stubs, WriteNew, NoteOwn);
    image.resize(size);
    return installed;
}

std::string RefusedWithNothingWritten(const EffectCountsModule& hooks, std::vector<std::uint8_t>& other, std::size_t stubs,
                                      const std::string& what) {
    const auto before = other;
    if (Install(hooks, other, stubs)) {
        return what + ": installed";
    }
    return other == before ? std::string{} : what + ": refused, but the code is changed";
}

std::string OtherCodeRefused(const EffectCountsModule& hooks, const Image& image) {
    EffectCountSites s{};
    const char* why = "";
    if (!Hooks.locate(image.bytes.data(), CodeBytes(image.bytes), &s, &why)) {
        return std::string{"not found: "} + why;
    }
    auto other = image.bytes;
    // Each site, what leads to it, the fields the hooks read and the heap's code; not the operands that differ by build.
    for (const std::uint32_t at : {s.create, s.create + 0x33, s.fill - 0x25, s.fill, s.clear, s.clear - 5, s.counter - 9,
                                   s.counter, s.counter + 9, s.zero, s.zero + 7, s.heap_allocate + 0x2c}) {
        other[at] ^= 0x40;
        if (const auto seen = RefusedWithNothingWritten(hooks, other, effect_counts_stub_bytes(), "a byte at +" + Hex(at - s.create) + " changed");
            !seen.empty()) {
            return seen;
        }
        other[at] ^= 0x40;
    }
    return {};
}

std::string OtherMutexRefused(const EffectCountsModule& hooks, const Image& image) {
    EffectCountSites s{};
    const char* why = "";
    Hooks.locate(image.bytes.data(), CodeBytes(image.bytes), &s, &why);
    auto other = image.bytes;
    std::int32_t distance;
    std::memcpy(&distance, other.data() + s.heap_allocate + 0x26, sizeof(distance));
    other[s.heap_allocate + 0x2a + std::uint32_t(distance) + 8] ^= 1;
    return RefusedWithNothingWritten(hooks, other, effect_counts_stub_bytes(), "another lock function");
}

std::string SecondCopyRefused(const EffectCountsModule& hooks, const Image& image) {
    EffectCountSites s{};
    const char* why = "";
    Hooks.locate(image.bytes.data(), CodeBytes(image.bytes), &s, &why);
    for (const auto& [from, bytes] : {std::pair{s.create, 0x39u}, std::pair{s.heap_allocate, 0x6cu}}) {
        for (const std::uint64_t to : {std::uint64_t{0x40}, CodeBytes(image.bytes) - 0x80}) {
            auto other = image.bytes;
            std::memcpy(other.data() + to, image.bytes.data() + from, bytes);
            if (const auto seen = RefusedWithNothingWritten(hooks, other, effect_counts_stub_bytes(), "code that is there twice"); !seen.empty()) {
                return seen;
            }
        }
    }
    return {};
}

std::string AllOrNothing(const EffectCountsModule& hooks, const Image& image) {
    auto other = image.bytes;
    return RefusedWithNothingWritten(hooks, other, effect_counts_stub_bytes() - 1, "too little room for the last hook");
}

// Memory between two rows of marks.
struct Marked {
    static constexpr std::size_t Around = 64;
    std::vector<std::uint8_t> bytes;
    std::size_t size;
    explicit Marked(std::size_t n) : bytes(n + 2 * Around, 0xA5), size(n) {}
    std::uint64_t At() {
        return Address(bytes.data() + Around);
    }
    bool Holds(const std::vector<std::uint8_t>& expected) const {
        return std::equal(expected.begin(), expected.end(), bytes.begin() + Around);
    }
    bool Beside() const {
        const auto marked = [](std::uint8_t byte) { return byte == 0xA5; };
        return std::all_of(bytes.begin(), bytes.begin() + Around, marked) && std::all_of(bytes.end() - Around, bytes.end(), marked);
    }
};

std::vector<std::uint8_t> Contents(std::size_t size) {
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = std::uint8_t(i * 7 + 1);
    }
    return bytes;
}

std::string FirstWrites(const EffectCountsModule& hooks, const Image& image, bool answer) {
    GameCode game{&hooks, image.bytes, image.own_heap};
    g_write_answer = answer;
    std::string seen;
    for (const std::size_t size : {std::size_t{1}, std::size_t{8}, std::size_t{48}, std::size_t{5000}}) {
        const auto contents = Contents(size);
        Marked filled{size}, cleared{size}, counter{8};
        const std::uint64_t copies = g_game_copies, sets = g_game_sets, calls = g_written.calls;
        const std::uint64_t returned = game.Fill(filled.At(), contents.data(), size);
        const std::uint64_t returned_too = game.Clear(cleared.At(), size);
        game.Zero(counter.At());
        if (returned != filled.At() || returned_too != cleared.At()) {
            seen = "memcpy or memset returns something else";
        } else if (!filled.Holds(contents)) {
            seen = "a new buffer does not hold what the game put in it";
        } else if (!cleared.Holds(std::vector<std::uint8_t>(size))) {
            seen = "a buffer that starts as zeros does not";
        } else if (!counter.Holds(std::vector<std::uint8_t>(8))) {
            seen = "a new counter keeps the old count";
        } else if (!filled.Beside() || !cleared.Beside() || !counter.Beside()) {
            seen = "bytes beside a new buffer are written";
        } else if (g_written.calls - calls != 3 || g_game_copies - copies != !answer || g_game_sets - sets != !answer) {
            seen = "the bytes are written twice or not where they should";
        }
        if (!seen.empty()) {
            break;
        }
    }
    g_write_answer = true;
    return seen;
}
std::string WrittenByTheRenderer(const EffectCountsModule& hooks, const Image& image) {
    return FirstWrites(hooks, image, true);
}
std::string WrittenByTheGame(const EffectCountsModule& hooks, const Image& image) {
    return FirstWrites(hooks, image, false);
}

std::string SettingFollowed(const EffectCountsModule& hooks, const Image&) {
    using AlnRenderer::Backend;
    if (hooks.wanted(false, Backend::Vulkan) || hooks.wanted(false, Backend::OpenGL)) {
        return "on although the setting is off";
    }
    if (hooks.wanted(true, Backend::OpenGL) || hooks.wanted(true, Backend::Direct3D11)) {
        return "on with a renderer that has no use for it";
    }
    return hooks.wanted(true, Backend::Vulkan) ? std::string{} : "off with Vulkan";
}

struct Named {
    const char* text;
    Property check;
};
constexpr Named Properties[] = {
    {"a counter shares its page with nothing", CounterAlone},
    {"another kind of heap is asked for what the game wants", OtherHeapsAsAsked},
    {"a larger alignment is kept", LargerAlignmentKept},
    {"no size runs over", NoSizeRunsOver},
    {"a buffer that fits only as the game asked gets its memory", FitsOnlyAsAsked},
    {"the last part of a heap is given out as the game does it", LastPartLeftAlone},
    {"the heap's mutex is given back", MutexGivenBack},
    {"code that differs is refused with nothing written", OtherCodeRefused},
    {"a heap that locks another way is refused", OtherMutexRefused},
    {"code that is there twice is refused", SecondCopyRefused},
    {"all hooks or none", AllOrNothing},
    {"the renderer writes a new buffer, exactly its bytes", WrittenByTheRenderer},
    {"what the renderer refuses the game writes", WrittenByTheGame},
    {"the setting and the renderer decide", SettingFollowed},
};

constexpr CounterProof Proofs[] = {
    {"counter-stays-where-it-was", "a counter shares its page with nothing", "shares its page"},
    {"rounded-down", "a counter shares its page with nothing", "shares its page"},
    {"only-the-size-is-whole", "a counter shares its page with nothing", "shares its page"},
    {"larger-alignment-lost", "a larger alignment is kept", "aligned to 0x"},
    {"size-runs-over", "no size runs over", "memory for 0xffffffff"},
    {"the-other-heap", "another kind of heap is asked for what the game wants", "in another kind of heap takes"},
    {"heap-filled-up", "the last part of a heap is given out as the game does it", "somewhere else than in the game"},
    {"no-second-request", "a buffer that fits only as the game asked gets its memory", "gets no memory"},
    {"mutex-kept", "the heap's mutex is given back", "stays locked"},
    {"another-build-taken-for-this-one", "code that differs is refused with nothing written", "changed: installed"},
    {"code-there-twice", "code that is there twice is refused", "twice: installed"},
    {"another-heap-taken-for-this-one", "a heap that locks another way is refused", "lock function: installed"},
    {"half-installed", "all hooks or none", "last hook: installed"},
    {"contents-lost", "what the renderer refuses the game writes", "does not hold what the game put in it"},
    {"bytes-beside-the-buffer", "the renderer writes a new buffer, exactly its bytes", "bytes beside a new buffer"},
    {"old-count-kept", "what the renderer refuses the game writes", "keeps the old count"},
    {"setting-ignored", "the setting and the renderer decide", "although the setting is off"},
    {"every-renderer", "the setting and the renderer decide", "no use for it"},
};

void TestProperties(const Image& image) {
    const CheckedInput input{image.name};
    for (const Named& property : Properties) {
        CheckProperty(property.text, [&] { return property.check(Hooks, image); });
    }
}

void TestMutants(const Image& image) {
    CHECK_SEEN(HookMutantCount == std::size(Proofs), std::to_string(HookMutantCount));
    for (const CounterProof& proof : Proofs) {
        const auto property = std::find_if(std::begin(Properties), std::end(Properties),
                                           [&](const Named& entry) { return std::string{entry.text} == proof.property; });
        const auto mutant = std::find_if(HookMutants, HookMutants + HookMutantCount,
                                         [&](const EffectCountsModule& entry) { return std::string{entry.id} == proof.mutant; });
        if (property == std::end(Properties) || mutant == HookMutants + HookMutantCount) {
            CHECK_SEEN(false, std::string{proof.mutant} + " has no property or no copy");
            continue;
        }
        CheckMutant(proof, property->check(Hooks, image), [&] { return property->check(*mutant, image); });
    }
}

// ---- the registers the game's code goes on with

void TestRegisters(const Image& image) {
    const CheckedInput input{image.name + ", registers"};
    GameCode game{&Hooks, image.bytes, image.own_heap}, original{nullptr, image.bytes, image.own_heap};
    GameHeap heap{HeapBase, 64 * MiB, game.HeapAllocator()}, other{HeapBase, 64 * MiB, original.HeapAllocator()};
    Registers a, b;
    game.Counter(heap, &a);
    original.Counter(other, &b);
    CHECK(a.r12 == 0x12 && a.r15 == 0xf1 && a.rax == a.r14 && b.rax == b.r14 && b.rbx == Address(other.table));
}

// ---- the game's allocator beside the model the benchmark places its buffers with

void TestHeapModel(const Image& image) {
    const CheckedInput input{image.name + ", heap"};
    GameCode game{nullptr, image.bytes, false};
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    const auto random = [&state](std::uint32_t bound) {
        state ^= state << 13, state ^= state >> 7, state ^= state << 17;
        return std::uint32_t(state >> 32) % bound;
    };
    for (const std::uint64_t size : {MiB, 8 * MiB, 320 * MiB}) {
        GameHeap real{HeapBase, size, game.HeapAllocator()}, model{HeapBase, size};
        // The game's own free, at its distance from allocate.
        const std::uint32_t free = game.sites.heap_allocate + 0x890;
        CHECK(std::memcmp(image.bytes.data() + free, "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x54\x53\x49\x89\xff\x48\x89\xf3", 17) == 0);
        real.table[4] = Address(game.memory.at + free);
        std::vector<std::pair<GameAllocation, GameAllocation>> live;
        real.Take(64, 16), model.Take(64, 16);
        std::uint32_t different = 0, refused = 0;
        for (std::uint32_t i = 0; i < 40000; ++i) {
            if (live.empty() || random(100) < 52) {
                constexpr std::uint32_t Sizes[] = {8, 48, 300, 4096, 5000, 40000, 200000};
                const std::uint32_t bytes = Sizes[random(7)] + random(3) * 20, alignment = random(4) ? 4u << random(3) : 4096;
                const auto a = real.Take(bytes, alignment), b = model.Take(bytes, alignment);
                different += a.address != b.address || a.block != b.block;
                refused += a.address == 0;
                if (a.address && b.address) {
                    live.push_back({a, b});
                }
            } else {
                const std::size_t at = random(std::uint32_t(live.size()));
                real.Give(live[at].first), model.Give(live[at].second);
                live[at] = live.back();
                live.pop_back();
            }
        }
        CHECK_SEEN(different == 0, std::to_string(different));
        CHECK(real.blocks_used == model.blocks_used && real.spares == model.spares && real.users == model.users);
        CHECK(std::memcmp(real.blocks, model.blocks, real.blocks_used * sizeof(GameHeapBlock)) == 0);
        CHECK(size != MiB || refused > 100);
        CHECK(!real.own_mutex.Held() && !real.own_mutex.misused);
    }
}

// ---- the function that creates a buffer's memory, as a whole

struct Provider {
    const std::uintptr_t* methods;
    GameHeap *gpu, *cpu;
    static GUEST_HOOK_ABI GameHeap* Gpu(Provider* at) {
        return at->gpu;
    }
    static GUEST_HOOK_ABI GameHeap* Cpu(Provider* at) {
        return at->cpu;
    }
};

struct GameBuffer {
    std::array<std::uint8_t, 0x58> unused{};
    GameAllocation *copies, *copies_end, *copies_room = nullptr;                                    // 0x58
    std::array<std::uint8_t, 0x88 - 0x70> rest{};
    std::uint8_t* description;                                                                       // 0x88
    std::uint32_t stride, count, type, flags;                                                        // 0x90
    std::uint64_t padding = 0;
};
static_assert(offsetof(GameBuffer, copies) == 0x58 && offsetof(GameBuffer, description) == 0x88 && offsetof(GameBuffer, flags) == 0x9c);

struct Created {
    std::vector<GameAllocation> copies;
    GameAllocation counter;
    std::uint64_t description_counter = 0;
    std::uint8_t has_counter = 0;
};

/// The game's heaps in real memory full of marks, and its function that takes a buffer's memory from them.
struct GameBuffers {
    static constexpr std::uint64_t HeapBytes = 4 * MiB;
    GameCode code;
    Executable memory{2 * HeapBytes};
    GameHeap gpu, cpu;
    std::uintptr_t methods[5] = {0, 0, Address(&Provider::Gpu), 0, Address(&Provider::Cpu)};
    Provider provider{methods, &gpu, &cpu};
    std::uint64_t canary = 0x1234567890abcdef;

    GameBuffers(const EffectCountsModule* hooks, const Image& image)
        : code{hooks, image.bytes, false}, gpu{Address(memory.at), HeapBytes, code.HeapAllocator()},
          cpu{Address(memory.at) + HeapBytes, HeapBytes, code.HeapAllocator()} {
        std::memset(memory.at, 0xA5, memory.size);
        // mov rax, [rip + canary]; lea rcx, [rip + provider]
        const std::uint64_t from_canary = Address(&canary), from_provider = Address(&provider);
        std::memcpy(Operand(0x14), &from_canary, 8);
        std::memcpy(Operand(0x1b), &from_provider, 8);
        gpu.Take(64, 16), cpu.Take(64, 16);
    }

    std::uint8_t* Operand(std::uint32_t at) {
        std::uint8_t* const instruction = code.memory.at + code.sites.create + at;
        std::int32_t distance;
        std::memcpy(&distance, instruction + 3, sizeof(distance));
        return instruction + 7 + distance;
    }

    Created Create(std::uint32_t type, std::uint32_t flags, const std::vector<std::uint8_t>& contents, std::uint32_t stride,
                   std::uint32_t count) {
        Created made;
        made.copies.resize(flags & FlagCopies ? 3 : 1);
        std::array<std::uint8_t, 0x30> description{};
        GameBuffer buffer;
        std::memset(buffer.rest.data(), 0, buffer.rest.size());
        buffer.copies = made.copies.data(), buffer.copies_end = buffer.copies + made.copies.size();
        buffer.description = description.data();
        buffer.stride = stride, buffer.count = count, buffer.type = type, buffer.flags = flags;
        const std::uint8_t* const span[2] = {contents.data(), contents.data() + contents.size()};
        reinterpret_cast<void(GUEST_HOOK_ABI*)(GameBuffer*, const void*)>(code.memory.at + code.sites.create)(&buffer, span);
        std::memcpy(&made.counter, reinterpret_cast<const std::uint8_t*>(&buffer) + 0x68, sizeof(made.counter));
        std::memcpy(&made.description_counter, &description[0x20], 8);
        made.has_counter = description[0x28];
        return made;
    }
};

void TestWholeFunction(const Image& image) {
    std::uint32_t made = 0;
    for (const EffectCountsModule* hooks : {static_cast<const EffectCountsModule*>(nullptr), &Hooks}) {
        for (const bool answer : {true, false}) {
            const CheckedInput input{image.name + (hooks ? ", hooked" : ", as it is") + (answer ? "" : ", writes left to the game")};
            g_write_answer = answer;
            GameBuffers game{hooks, image};
            CHECK(game.code.installed);
            std::vector<std::uint8_t> expected(game.memory.at, game.memory.at + game.memory.size);
            const auto expect = [&](std::uint64_t address, const std::vector<std::uint8_t>& bytes) {
                std::copy(bytes.begin(), bytes.end(), expected.begin() + std::ptrdiff_t(address - Address(game.memory.at)));
            };
            std::set<std::uint64_t> counter_pages, other_pages;
            for (const std::uint32_t type : {0u, 1u, 2u, 3u, 4u}) {
                for (const std::uint32_t flags : {1u, 5u, 7u, 10u, 14u}) {
                    for (const bool with : {false, true}) {
                        if (type == BufferArguments && !with) {
                            continue; // the game always gives these their contents
                        }
                        for (const std::uint32_t count : {1u, 12u, 333u, 1024u, 5000u}) {
                            const std::uint32_t size = 4 * count;
                            const auto contents = with ? Contents(size) : std::vector<std::uint8_t>{};
                            const Created buffer = game.Create(type, flags, contents, 4, count);
                            ++made;
                            for (std::size_t i = 0; i < buffer.copies.size(); ++i) {
                                const std::uint64_t at = buffer.copies[i].address;
                                CHECK(at != 0 && buffer.copies[i].heap == (flags & FlagCpuHeap ? &game.cpu : &game.gpu));
                                if (i == 0 && with) {
                                    expect(at, contents);
                                } else if (flags & FlagZeros) {
                                    expect(at, std::vector<std::uint8_t>(size));
                                }
                                for (std::uint64_t page = PageOf(at); page <= PageOf(at + size - 1); ++page) {
                                    other_pages.insert(page);
                                }
                                CHECK(BlockSize(*buffer.copies[i].heap, buffer.copies[i]) < size + 16); // as the game asked
                            }
                            if (type == BufferAppend) {
                                CHECK(buffer.counter.heap == &game.cpu && buffer.counter.address == buffer.description_counter);
                                CHECK(buffer.has_counter == 1 && (!hooks || OwnPages(buffer.counter)));
                                expect(buffer.counter.address, std::vector<std::uint8_t>(8));
                                CHECK(counter_pages.insert(PageOf(buffer.counter.address)).second || !hooks);
                            } else {
                                CHECK(buffer.counter.address == 0 && buffer.has_counter == 0);
                            }
                        }
                    }
                }
            }
            CHECK(std::memcmp(game.memory.at, expected.data(), expected.size()) == 0);
            std::uint32_t shared = 0;
            for (const std::uint64_t page : counter_pages) {
                shared += other_pages.count(page);
            }
            CHECK_SEEN(hooks ? shared == 0 : shared > 5, std::to_string(shared));
            CHECK(!game.cpu.own_mutex.misused && !game.gpu.own_mutex.misused && game.canary == 0x1234567890abcdef);
        }
    }
    g_write_answer = true;
    CHECK_SEEN(made == 900, std::to_string(made));
}

/// Several of the game's threads create and drop buffers at once.
void TestThreads(const Image& image) {
    const CheckedInput input{image.name + ", threads"};
    GameCode game{&Hooks, image.bytes, image.own_heap};
    GameHeap heap{HeapBase, 64 * MiB, game.HeapAllocator()};
    heap.Take(64, 16);
    std::mutex mutex;
    std::map<std::uint64_t, std::uint64_t> taken;
    std::atomic<std::uint32_t> overlaps{0}, unaligned{0};
    const auto play = [&](std::uint32_t seed) {
        std::vector<std::pair<GameAllocation, std::uint64_t>> live;
        for (std::uint32_t i = 0; i < 4000; ++i) {
            if (i % 5 < 3) {
                const bool own = i % 5 != 0;
                const std::uint64_t size = own ? 8 : 60 + (i * seed) % 500;
                GameAllocation a;
                own ? effect_counts_allocate(&a, &heap, size, 4) : reinterpret_cast<GameHeap::Allocator>(heap.table[2])(&a, &heap, size, 4);
                const std::uint64_t held = own ? Page : size;
                unaligned += own && a.address % Page != 0;
                const std::scoped_lock lock{mutex};
                const auto next = taken.lower_bound(a.address);
                overlaps += next != taken.end() && next->first < a.address + held;
                overlaps += next != taken.begin() && std::prev(next)->second > a.address;
                taken[a.address] = a.address + held;
                live.push_back({a, held});
            } else {
                const auto [a, held] = live[(i * 7) % live.size()];
                std::erase_if(live, [&](const auto& entry) { return entry.first.address == a.address; });
                {
                    const std::scoped_lock lock{mutex};
                    taken.erase(a.address);
                }
                heap.Give(a);
            }
        }
    };
    std::vector<std::thread> threads;
    for (const std::uint32_t seed : {3u, 5u, 7u, 11u}) {
        threads.emplace_back(play, seed);
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK_SEEN(overlaps == 0, std::to_string(overlaps));
    CHECK_SEEN(unaligned == 0, std::to_string(unaligned));
    CHECK(!heap.own_mutex.Held() && !heap.own_mutex.misused);
}

// ---- the port's other hooks

/// Every module that writes into the game's code, before and after these hooks: each finds its original bytes.
void TestOtherHooks(const Image& image, const char* build, bool recovery) {
    stepper_recovery_enable(recovery); // ALN-M6M8EG: 60 FPS and above add a hook to the frame steps
    const CheckedInput input{image.name + ", with the port's other hooks"};
    struct Other {
        const char* name;
        std::size_t stubs;
        std::function<int(std::uint8_t*, std::uint64_t, std::uint8_t*, std::size_t)> install;
    };
    const Other others[] = {
        {"mouse aiming (PR #29)", aim_camera_stub_bytes(), [&](auto* at, auto size, auto* stubs, auto room) { return aim_camera_install(at, size, build, stubs, room); }},
        {"True Ultrawide", ultrawide_camera_stub_bytes(), [&](auto* at, auto size, auto* stubs, auto room) { return ultrawide_camera_install(at, size, build, 1.1, stubs, room); }},
        {"custom value guard", aln_custom_value_guard_stub_bytes(), [&](auto* at, auto size, auto* stubs, auto room) { return aln_custom_value_guard_install(at, size, build, stubs, room); }},
        {"players who leave", departed_player_stub_bytes(build), [&](auto* at, auto size, auto* stubs, auto room) { const char* why = ""; return departed_player_install(at, size, build, stubs, room, &why) == (room != 0) ? 1 : 0; }},
        {"skip intro", skip_intro_stub_bytes(), [&](auto* at, auto size, auto* stubs, auto room) { return skip_intro_install(at, size, build, stubs, room); }},
        {"exit game", exit_game_stub_bytes(), [&](auto* at, auto size, auto* stubs, auto room) { return exit_game_install(at, size, exit_game_site(build), stubs, room); }},
        {"online status", online_status_stub_bytes(), [&](auto* at, auto size, auto* stubs, auto room) { return online_status_install(at, size, build, [] { return 0; }, stubs, room); }},
        {"cheats and scripts", script_hook_stub_bytes(), [&](auto* at, auto size, auto* stubs, auto room) { return script_hook_install(at, size, build, stubs, room); }},
        {"frame steps", stepper_diag_stub_bytes(), [&](auto* at, auto size, auto* stubs, auto room) { return stepper_diag_install(at, size, build, build, stubs, room); }},
    };
    std::size_t room = effect_counts_stub_bytes();
    for (const Other& other : others) {
        room += other.stubs;
    }
    const std::uint64_t size = image.bytes.size();
    // The class table Skip Intro looks at holds addresses only after the loader has relocated the image.
    const auto relocate = [&](std::vector<std::uint8_t>& at) {
        const SkipIntroSite* const site = skip_intro_site(build);
        for (const auto& [slot, function] : {std::pair{site->is_down_slot, site->is_down}, std::pair{site->is_down_slot + 0x10, site->was_pressed}}) {
            const std::uint64_t address = Address(at.data()) + function;
            std::memcpy(at.data() + slot, &address, sizeof(address));
        }
    };
    std::vector<std::uint8_t> alone = image.bytes, first, last;
    alone.resize(size + room);
    CHECK(effect_counts_install(alone.data(), CodeBytes(image.bytes), alone.data() + size, effect_counts_stub_bytes(), WriteNew, NoteOwn));
    for (const bool before : {true, false}) {
        std::vector<std::uint8_t> both = image.bytes;
        both.resize(size + room);
        relocate(both);
        std::uint8_t* stubs = both.data() + size;
        const auto own = [&] {
            CHECK(effect_counts_install(both.data(), CodeBytes(image.bytes), stubs, effect_counts_stub_bytes(), WriteNew, NoteOwn));
            stubs += effect_counts_stub_bytes();
        };
        if (before) {
            own();
        }
        std::vector<std::uint8_t> code = both;
        std::size_t inside = 0;
        for (const Other& other : others) {
            CHECK_SEEN(other.install(both.data(), size, stubs, other.stubs) == 1, other.name);
            stubs += other.stubs;
        }
        EffectCountSites sites{};
        const char* why = "";
        CHECK(effect_counts_locate(image.bytes.data(), CodeBytes(image.bytes), &sites, &why));
        for (const auto& [from, bytes] : {std::pair{sites.create, 0x381u}, std::pair{sites.heap_allocate, 0xb50u}}) {
            for (std::uint32_t i = 0; i < bytes; ++i) {
                inside += both[from + i] != code[from + i];
            }
        }
        CHECK_SEEN(inside == 0, std::to_string(inside));
        if (!before) {
            own();
        }
    }
}

// ---- the images as they are installed

void TestInstall(const Image& image) {
    const CheckedInput input{image.name + ", install"};
    EffectCountSites s{};
    const char* why = "";
    CHECK_SEEN(effect_counts_locate(image.bytes.data(), CodeBytes(image.bytes), &s, &why), why);
    std::printf("%s: heap %#x, buffer code %#x, fill %#x, clear %#x, counter %#x, zero %#x\n", image.name.c_str(),
                s.heap_allocate, s.create, s.fill, s.clear, s.counter, s.zero);
    std::vector<std::uint8_t> installed = image.bytes;
    CHECK(Install(Hooks, installed, effect_counts_stub_bytes()) == 1);
    const std::pair<std::uint32_t, std::uint32_t> written[] = {{s.fill, 5}, {s.clear, 5}, {s.counter, 9}, {s.zero, 7}};
    for (const auto& [at, length] : written) {
        CHECK(installed[at] == 0xe9 && std::all_of(&installed[at + 5], &installed[at] + length, [](std::uint8_t b) { return b == 0x90; }));
        std::memcpy(installed.data() + at, image.bytes.data() + at, length);
    }
    CHECK(installed == image.bytes); // nothing else
    CHECK(!effect_counts_install(installed.data(), 0, nullptr, 0, WriteNew, NoteOwn));
    CHECK(!effect_counts_install(installed.data(), s.create + 0x100, installed.data(), effect_counts_stub_bytes(), WriteNew, NoteOwn));
    CHECK(installed == image.bytes);
}

/// The creation function is the same machine code in every build, apart from the operands the linker fills in.
void TestSameFunction(const std::vector<Image>& images) {
    std::vector<std::vector<std::uint8_t>> codes;
    for (const Image& image : images) {
        EffectCountSites s{};
        const char* why = "";
        if (!effect_counts_locate(image.bytes.data(), CodeBytes(image.bytes), &s, &why)) {
            continue;
        }
        std::vector<std::uint8_t> code(image.bytes.begin() + s.create, image.bytes.begin() + s.create + 0x37a);
        for (const std::uint32_t operand : {0x17u, 0x1eu, 0x239u, 0x25fu, 0x2a6u, 0x356u, 0x376u}) {
            std::fill_n(code.begin() + operand, 4, std::uint8_t{0});
        }
        codes.push_back(std::move(code));
    }
    CHECK_SEEN(codes.size() == images.size() && std::all_of(codes.begin(), codes.end(), [&](const auto& code) { return code == codes[0]; }),
               std::to_string(codes.size()));
}

// ---- the setting and the log

bool Setting(const char* text) {
    const auto path = std::filesystem::temp_directory_path() /
                      ("aln-effect-counts-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".ini");
    std::ofstream(path, std::ios::binary) << text;
    AlnSettings::Values values;
    AlnSettings::Read(path.string(), values);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return values.effect_counts;
}

void TestSetting() {
    AlnSettings::Values missing;
    CHECK(!AlnSettings::Read("no-such-folder/alienation.ini", missing) && missing.effect_counts);
    CHECK(Setting("") && Setting("vsync = 1\nsmaa = 1\nanisotropy = 8\nframe_rate = 60\n")); // a file of version 0.3.0
    CHECK(Setting("effect_counts = 1\n") && Setting("effect_counts = on\n"));
    CHECK(!Setting("effect_counts = 0\n") && !Setting("effect_counts = off\n") && !Setting("vsync = 1\neffect_counts=false\n"));
    CHECK(Setting("effect_counts = maybe\n") && Setting("effect_counts =\n") && !Setting("effect_counts = 0\neffect_counts = x\n"));

    std::ifstream file(std::filesystem::path(ALN_SOURCE_DIR) / "src" / "loader.c", std::ios::binary);
    std::string loader{std::istreambuf_iterator<char>(file), {}};
    std::erase(loader, '\r');
    CHECK(loader.find("if (effect_count_bytes && gpu_enabled && alngpu_effect_counts_enabled())\n        effect_counts_install(") != std::string::npos);
    CHECK(loader.find("effect_count_bytes = known_build ? effect_counts_stub_bytes() : 0;") != std::string::npos);
}

void TestLog() {
    using namespace std::chrono_literals;
    AlnWriteThroughStats::Counters counters;
    AlnWriteThroughStats::Reporter reporter;
    const auto start = AlnWriteThroughStats::Reporter::Clock::now();
    reporter.Poll(start, false, counters);
    counters.deferred_writes += 5;
    auto lines = reporter.Poll(start + 60s, false, counters);
    CHECK(lines.size() == 1 && lines[0].find("new buffers") == std::string::npos);
    for (int i = 0; i < 90; ++i) {
        AlnWriteThroughStats::NoteNewBuffer(counters, 512);
        AlnWriteThroughStats::NoteOwnPages(counters, 4088, i % 9 != 0);
    }
    lines = reporter.Poll(start + 120s, false, counters);
    CHECK(lines.size() == 1);
    if (lines.size() == 1) {
        CHECK_SEEN(lines[0].rfind("GPU readback-ahead, last 60 s: 0 write faults without a wait", 0) == 0, lines[0]);
        CHECK_SEEN(lines[0].find("; new buffers: 90 filled without a wait (45.0 KiB), 80 counters on own pages (+359.3 KiB), 10 refused") != std::string::npos,
                   lines[0]);
    }
    CHECK(reporter.Poll(start + 180s, false, counters).empty());
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::filesystem::path folder = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path(ALN_SOURCE_DIR) / "build" / "image";
    const Image synthetic{"code of the tests", SyntheticImage(), true};
    TestInstall(synthetic);
    TestProperties(synthetic);
    TestRegisters(synthetic);
    TestThreads(synthetic);
    std::vector<Image> images;
    for (const char* build : Builds) {
        Image image{build, ReadImage(folder / build / "boot.bin"), false};
        if (image.bytes.empty()) {
            std::printf("skipped %s: no boot image\n", build);
            continue;
        }
        TestInstall(image);
        TestProperties(image);
        TestRegisters(image);
        TestHeapModel(image);
        TestWholeFunction(image);
        TestThreads(image);
        for (const bool recovery : {false, true}) {
            TestOtherHooks(image, build, recovery);
        }
        images.push_back(std::move(image));
    }
    TestSameFunction(images);
    TestSetting();
    TestLog();
    TestMutants(synthetic);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
