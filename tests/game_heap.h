// The heap the game takes its buffers from, in the memory layout of its own code: a table of blocks, the free ones in a
// ring that begins with the untouched rest of the heap. effect_counts_tests.cpp runs the game's code of every prepared
// build beside it and compares the tables.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "guest_hook.h"

struct GameHeapBlock {
    std::uint64_t start = 0, address = 0, size = 0;
    std::uint16_t used = 0, heap_id = 0;
    std::uint32_t before = 0, after = 0;          // by address
    std::uint32_t previous = 0, next = 0;         // free or used ones
    std::uint32_t unused = 0;
};
static_assert(sizeof(GameHeapBlock) == 0x30 && offsetof(GameHeapBlock, size) == 0x10 && offsetof(GameHeapBlock, next) == 0x28);

struct GameAllocation {
    struct GameHeap* heap = nullptr;
    std::uint64_t block = 0, address = 0;
};

struct GameMutex {
    const std::uintptr_t* methods;
    std::mutex mutex;
    std::atomic<std::thread::id> owner{};
    std::atomic<int> misused{0}; ///< locked twice by one thread, or unlocked by another

    static GUEST_HOOK_ABI void Lock(GameMutex* at) {
        if (at->owner == std::this_thread::get_id()) {
            ++at->misused;
            return;
        }
        at->mutex.lock();
        at->owner = std::this_thread::get_id();
    }
    static GUEST_HOOK_ABI void Unlock(GameMutex* at) {
        if (at->owner != std::this_thread::get_id()) {
            ++at->misused;
            return;
        }
        at->owner = std::thread::id{};
        at->mutex.unlock();
    }
    bool Held() const {
        return owner.load() != std::thread::id{};
    }
    static const std::uintptr_t* Methods() {
        static const std::uintptr_t methods[] = {0, 0, reinterpret_cast<std::uintptr_t>(&Unlock),
                                                 reinterpret_cast<std::uintptr_t>(&Lock)};
        return methods;
    }
};

struct GameHeap {
    static constexpr std::uint32_t MostBlocks = 1 << 16;
    using Allocator = void*(GUEST_HOOK_ABI*)(GameAllocation*, GameHeap*, std::uint64_t, std::uint32_t);
    using Freer = void(GUEST_HOOK_ABI*)(GameHeap*, const GameAllocation*);

    const std::uintptr_t* methods = table;
    std::uint64_t users = 1;
    GameHeapBlock *blocks, *blocks_end;
    std::uint32_t blocks_used = 2, unused0 = 0;
    std::uint32_t *spare, *spare_end;
    std::uint32_t spares = 0;
    std::uint16_t id = 7, unused1 = 0;
    std::uint64_t base, size;
    std::uint32_t first_free = 0, first_used = 1;
    const char* name = "test";
    GameMutex* mutex = &own_mutex;

    std::uintptr_t table[8];
    GameMutex own_mutex{GameMutex::Methods()};
    std::vector<GameHeapBlock> storage;
    std::vector<std::uint32_t> spare_storage;

    GameHeap(std::uint64_t base_, std::uint64_t size_, Allocator allocator = &Allocate)
        : base{base_}, size{size_}, storage(MostBlocks), spare_storage(MostBlocks) {
        blocks = storage.data(), blocks_end = blocks + storage.size();
        spare = spare_storage.data(), spare_end = spare + spare_storage.size();
        blocks[0].start = base, blocks[0].size = size;
        blocks[1].start = base, blocks[1].used = 1, blocks[1].previous = blocks[1].next = 1;
        const std::uintptr_t functions[8] = {0, reinterpret_cast<std::uintptr_t>(&Destroy),
                                             reinterpret_cast<std::uintptr_t>(allocator), 0,
                                             reinterpret_cast<std::uintptr_t>(&Free), 0, 0,
                                             reinterpret_cast<std::uintptr_t>(&AddressOf)};
        std::copy(functions, functions + 8, table);
    }
    GameHeap(const GameHeap&) = delete;
    GameHeap& operator=(const GameHeap&) = delete;

    /// As the game calls it, through the table.
    GameAllocation Take(std::uint64_t bytes, std::uint32_t alignment) {
        GameAllocation result;
        reinterpret_cast<Allocator>(table[2])(&result, this, bytes, alignment);
        return result;
    }
    void Give(const GameAllocation& allocation) {
        if (allocation.address) {
            reinterpret_cast<Freer>(table[4])(this, &allocation);
        }
    }

    struct Stats {
        std::uint64_t left = 0, largest = 0, free_blocks = 0;
        double Fragmentation() const {
            return left ? 1.0 - double(largest) / double(left) : 0.0;
        }
    };
    Stats Now() const {
        Stats stats;
        std::uint32_t at = first_free;
        do {
            stats.left += blocks[at].size;
            stats.largest = std::max(stats.largest, blocks[at].size);
            stats.free_blocks += blocks[at].size != 0;
            at = blocks[at].next;
        } while (at != first_free);
        return stats;
    }

    static GUEST_HOOK_ABI void Destroy(GameHeap*) {}
    static GUEST_HOOK_ABI std::uint64_t AddressOf(GameHeap* heap, std::uint32_t block) {
        return heap->blocks[block].address;
    }

    static GUEST_HOOK_ABI void* Allocate(GameAllocation* result, GameHeap* heap, std::uint64_t size, std::uint32_t alignment) {
        const Locked lock{heap->mutex};
        GameHeapBlock* const b = heap->blocks;
        std::uint32_t from = heap->first_free;
        while (b[from].size <= size + alignment || b[from].size < size) {
            from = b[from].next;
            if (from == heap->first_free) {
                *result = {};
                return result;
            }
        }
        const std::uint64_t mask = ~std::uint64_t(alignment - 1);
        const std::uint64_t address = (b[from].start + alignment - 1) & mask, need = address - b[from].start + size;
        std::uint32_t block = from;
        if (std::int64_t(b[from].size - need) <= 0x400 && from != heap->first_free) {
            heap->Unlink(block);
            heap->Link(block, heap->first_used);
            b[block].address = address;
        } else {
            block = heap->spares ? heap->spare[--heap->spares] : heap->blocks_used++;
            b[block].used = 1;
            if (need > 0x7fff) {
                const std::uint64_t end = b[from].start + b[from].size;
                b[block].start = b[block].address = (end - size) & mask;
                b[block].size = end - b[block].start;
                heap->Place(block, b[from].after);
                b[from].size -= b[block].size;
            } else {
                b[block].start = b[from].start, b[block].address = address, b[block].size = need;
                heap->Place(block, from);
                b[from].start += need, b[from].size -= need;
            }
            heap->Link(block, heap->first_used);
        }
        b[block].used = 1, b[block].heap_id = heap->id;
        ++heap->users;
        *result = {heap, block, b[block].address};
        return result;
    }

    static GUEST_HOOK_ABI void Free(GameHeap* heap, const GameAllocation* allocation) {
        const Locked lock{heap->mutex};
        GameHeapBlock* const b = heap->blocks;
        const auto block = std::uint32_t(allocation->block);
        heap->Unlink(block);
        heap->Link(block, heap->first_free);
        b[block].used = b[block].heap_id = 0;
        const std::uint32_t before = b[block].before, after = b[block].after;
        if (b[after].used == 0 && after != heap->first_free) {
            b[block].size += b[after].size;
            heap->Drop(after);
        }
        if (b[before].used == 0 && before != heap->first_free) {
            b[block].start -= b[before].size, b[block].size += b[before].size;
            heap->Drop(before);
        }
        if (after == heap->first_free) {
            b[after].start -= b[block].size, b[after].size += b[block].size;
            heap->Drop(block);
        }
    }

private:
    struct Locked {
        GameMutex* mutex;
        explicit Locked(GameMutex* at) : mutex{at} {
            GameMutex::Lock(mutex);
        }
        ~Locked() {
            GameMutex::Unlock(mutex);
        }
    };
    static constexpr std::uint16_t Gone = 0xbaad;

    void Link(std::uint32_t block, std::uint32_t at) {
        const std::uint32_t last = blocks[at].previous;
        blocks[block].previous = last, blocks[block].next = blocks[last].next;
        blocks[last].next = blocks[at].previous = block;
        blocks[block].used = blocks[last].used;
    }
    void Unlink(std::uint32_t block) {
        blocks[blocks[block].previous].next = blocks[block].next;
        blocks[blocks[block].next].previous = blocks[block].previous;
        blocks[block].used = Gone, blocks[block].previous = blocks[block].next = 0;
    }
    void Place(std::uint32_t block, std::uint32_t at) {
        const std::uint32_t before = blocks[at].before;
        blocks[block].before = before, blocks[block].after = at;
        blocks[before].after = blocks[at].before = block;
    }
    void Drop(std::uint32_t block) {
        Unlink(block);
        blocks[blocks[block].before].after = blocks[block].after;
        blocks[blocks[block].after].before = blocks[block].before;
        blocks[block].before = blocks[block].after = 0;
        spare[spares++] = block;
    }
};
static_assert(offsetof(GameHeap, blocks) == 0x10 && offsetof(GameHeap, blocks_used) == 0x20 && offsetof(GameHeap, spare) == 0x28 &&
              offsetof(GameHeap, spares) == 0x38 && offsetof(GameHeap, id) == 0x3c && offsetof(GameHeap, base) == 0x40 &&
              offsetof(GameHeap, first_free) == 0x50 && offsetof(GameHeap, name) == 0x58 && offsetof(GameHeap, mutex) == 0x60);
