#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

#include "common/assert.h"
#include "common/div_ceil.h"
#include "issue13_machine.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

extern "C" {
std::uint64_t runtime_disabled_optimizations = 0;
}

void assert_fail_impl() {
    throw std::logic_error("an assertion of the renderer failed");
}
[[noreturn]] void unreachable_impl() {
    throw std::logic_error("the renderer reached unreachable code");
}

void Common::GpuTrace::Record(Event, u64, u64, u64, u64) noexcept {}

namespace Issue13 {
namespace {

World* world_alive = nullptr;

void Bump(u64& value, u64 by = 1) {
    __atomic_fetch_add(&value, by, __ATOMIC_RELAXED);
}

/// The middle of the reservation: a multiple of the largest arena page, below what the page tracking covers.
VAddr ReserveGuestMemory() {
    for (u64 middle = u64{1} << 36; middle < u64{1} << 40; middle += u64{1} << 36) {
        void* const wanted = reinterpret_cast<void*>(middle - World::MaxBytes / 2);
#ifdef _WIN32
        void* const memory = VirtualAlloc(wanted, World::MaxBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
        void* memory = mmap(wanted, World::MaxBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                            -1, 0);
        if (memory == MAP_FAILED) {
            memory = nullptr;
        }
#endif
        if (memory == wanted) {
            return middle;
        }
#ifndef _WIN32
        if (memory) {
            munmap(memory, World::MaxBytes);
        }
#endif
    }
    std::printf("FAIL no address range for guest memory below 1 TiB is free\n");
    std::exit(1);
}

std::string Hex(u64 value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

} // namespace

std::vector<u8> Pattern(u64 size, u32 seed) {
    std::vector<u8> bytes(size);
    for (u64 i = 0; i < size; ++i) {
        bytes[i] = u8((i * 7 + seed * 29 + (i >> 8) * 13) ^ (seed >> 3));
    }
    return bytes;
}

World::World(const Variant& variant, const Options& options_)
    : options{options_}, truth(options_.bytes), newest(options_.bytes, Newest::Guest),
      protection(options_.bytes / PageBytes) {
    static const VAddr middle = ReserveGuestMemory();
    if (world_alive) {
        throw std::logic_error("only one world at a time");
    }
    base = middle - options.bytes / 2;
    Random random{options.bytes};
    for (u8& byte : truth) {
        byte = u8(random.Next());
    }
    std::memcpy(Guest(0), truth.data(), truth.size());
    if (options.sparse) {
        sparse_memory.assign(options.bytes, 0xA5);
    }
    world_alive = this;
    runtime_disabled_optimizations = options.ahead ? 0 : AlnToggle::ReadbackAhead | AlnToggle::DeferredGuestWrites;
    renderer = variant.make(*this);
    renderer->Map(base, options.bytes);
}

World::~World() {
    renderer.reset();
    runtime_disabled_optimizations = 0;
    world_alive = nullptr;
}

// ---- the guest's CPU

void World::Expected(u64 at, std::span<const u8> bytes, Newest from) {
    std::copy(bytes.begin(), bytes.end(), truth.begin() + at);
    std::fill_n(newest.begin() + at, bytes.size(), from);
}

// A game never changes what recorded GPU work has yet to read; it waits for a fence, and those wait for the host copies.
void World::FenceReads(u64 at, u64 size) {
    if (options.threads) {
        return;
    }
    const bool read = std::ranges::any_of(unsubmitted_reads, [&](const Binding& binding) {
        return binding.at < at + size && at < binding.at + binding.size;
    });
    if (read) {
        scheduler.WaitHostCopies();
        unsubmitted_reads.clear();
    }
}

void World::MakeWritable(u64 at, u64 size) {
    for (u32 attempts = 0;; ++attempts) {
        u64 fault = at;
        while (fault < at + size && protection[fault / PageBytes].load(std::memory_order_acquire) == 0) {
            fault = (fault / PageBytes + 1) * PageBytes;
        }
        if (fault >= at + size) {
            return;
        }
        if (attempts == 64) {
            Fail("a guest write faults for ever at " + Hex(fault));
            return;
        }
        Bump(count.faults);
        AlnWriteThroughStats::counters.write_faults.fetch_add(1, std::memory_order_relaxed);
        if (!renderer->OnWriteFault(At(fault))) {
            Fail("a guest write fault at " + Hex(fault) + " was refused");
            return;
        }
    }
}

/// As the processor does it: no byte of the store lands while one of its pages is protected.
void World::StoreBytes(u64 at, const u8* bytes, u64 size) {
    for (;;) {
        MakeWritable(at, size);
        const std::scoped_lock lock{protection_mutex};
        bool writable = true;
        for (u64 page = at / PageBytes; page <= (at + size - 1) / PageBytes; ++page) {
            writable &= protection[page].load(std::memory_order_acquire) == 0;
        }
        if (writable || !Seen().empty()) {
            std::memcpy(Guest(at), bytes, size);
            return;
        }
    }
}

void World::Store(u64 at, std::span<const u8> bytes) {
    Bump(count.guest_writes);
    FenceReads(at, bytes.size());
    StoreBytes(at, bytes.data(), bytes.size());
    Expected(at, bytes, Newest::Guest);
}

void World::Bulk(u64 at, std::span<const u8> bytes) {
    Bump(count.guest_writes);
    FenceReads(at, bytes.size());
    if (!renderer->GuestBulkWrite(At(at), bytes.data(), 0, bytes.size())) {
        for (u64 done = 0; done < bytes.size();) {
            const u64 part = std::min(bytes.size() - done, PageBytes - (at + done) % PageBytes);
            StoreBytes(at + done, bytes.data() + done, part);
            done += part;
        }
    }
    Expected(at, bytes, Newest::Guest);
}

void World::BulkSet(u64 at, u8 value, u64 size) {
    Bump(count.guest_writes);
    FenceReads(at, size);
    const std::vector<u8> bytes(size, value);
    if (!renderer->GuestBulkWrite(At(at), nullptr, value, size)) {
        MakeWritable(at, size);
        StoreBytes(at, bytes.data(), size);
    }
    Expected(at, bytes, Newest::Guest);
}

void World::BulkMove(u64 to, u64 from, u64 size) {
    Bump(count.guest_writes);
    FenceReads(to, size);
    std::vector<u8> bytes(Guest(from), Guest(from) + size);
    if (!renderer->GuestBulkWrite(At(to), Guest(from), 0, size)) {
        MakeWritable(to, size);
        bytes.assign(Guest(from), Guest(from) + size);
        StoreBytes(to, bytes.data(), size);
    }
    Expected(to, bytes, Newest::Guest);
}

void World::Fill(u64 at, std::span<const u8> bytes) {
    FenceReads(at, bytes.size());
    if (!renderer->WriteNewBuffer(At(at), bytes.data(), bytes.size())) {
        Bulk(at, bytes);
        return;
    }
    Bump(count.guest_writes);
    Expected(at, bytes, Newest::Guest);
}

void World::Clear(u64 at, u64 size) {
    FenceReads(at, size);
    if (!renderer->WriteNewBuffer(At(at), nullptr, size)) {
        BulkSet(at, 0, size);
        return;
    }
    Bump(count.guest_writes);
    Expected(at, std::vector<u8>(size), Newest::Guest);
}

void World::ZeroCounter(u64 at) {
    const std::array<u8, 8> zeros{};
    FenceReads(at, zeros.size());
    if (!renderer->WriteNewBuffer(At(at), nullptr, zeros.size())) {
        Store(at, zeros);
        return;
    }
    Bump(count.guest_writes);
    Expected(at, zeros, Newest::Guest);
}

void World::SyncRead(u64 at, u64 size) {
    renderer->ReadMemory(At(at), size);
    Compare("the guest reads", at, Guest(at), truth.data() + at, size);
    std::fill_n(newest.begin() + at, size, Newest::Guest);
}

u32 World::Peek(u64 at) const {
    u32 value;
    std::memcpy(&value, Guest(at), sizeof(value));
    return value;
}

void World::Remap(u64 at, u64 size, u8 value) {
    FenceReads(at, size);
    OnGpuThread([&] { renderer->Unmap(At(at), size); });
    const std::vector<u8> bytes(size, value);
    for (u64 page = at / PageBytes; page < (at + size) / PageBytes; ++page) {
        Expect(protection[page].load() == 0, "unmapped memory stays protected at " + Hex(page * PageBytes));
    }
    std::memcpy(Guest(at), bytes.data(), size);
    Expected(at, bytes, Newest::Guest);
    renderer->Map(At(at), size);
}

// ---- the GPU command thread

void World::Command(u32 work, std::function<void()> run) {
    scheduler.current.push_back({std::move(run), work});
}

void World::GpuWrite(u64 at, std::span<const u8> bytes, Binding binding) {
    if (binding.size == 0) {
        binding = {at, bytes.size()};
    }
    OnGpuThread([&] {
        const VideoCore::Buffer* arena;
        u64 offset;
        std::tie(arena, offset) = renderer->Obtain(At(binding.at), u32(binding.size), true);
        offset += at - binding.at;
        Command(1, [arena, offset, data = std::vector<u8>(bytes.begin(), bytes.end())] {
            if (u8* const to = arena->Bytes(offset, data.size())) {
                std::memcpy(to, data.data(), data.size());
            }
        });
        Expected(at, bytes, Newest::Gpu);
        renderer->EndCommand(false);
    });
}

void World::GpuAdd(u64 at, u32 value, Binding binding) {
    if (binding.size == 0) {
        binding = {at, sizeof(value)};
    }
    OnGpuThread([&] {
        const VideoCore::Buffer* arena;
        u64 offset;
        std::tie(arena, offset) = renderer->Obtain(At(binding.at), u32(binding.size), true);
        offset += at - binding.at;
        Command(1, [arena, offset, value] {
            if (u8* const bytes = arena->Bytes(offset, sizeof(value))) {
                u32 sum;
                std::memcpy(&sum, bytes, sizeof(sum));
                sum += value;
                std::memcpy(bytes, &sum, sizeof(sum));
            }
        });
        u32 sum;
        std::memcpy(&sum, truth.data() + at, sizeof(sum));
        Expected(at, BytesOf(sum + value), Newest::Gpu);
        if (!options.threads) {
            unsubmitted_reads.push_back({at, sizeof(value)});
        }
        renderer->EndCommand(false);
    });
}

void World::GpuRead(u64 at, u64 size) {
    OnGpuThread([&] {
        const VideoCore::Buffer* arena;
        u64 offset;
        std::tie(arena, offset) = renderer->Obtain(At(at), u32(size), false);
        const auto first = truth.begin() + at;
        Command(1, [this, arena, offset, at, expected = std::vector<u8>(first, first + size)] {
            if (const u8* const bytes = arena->Bytes(offset, expected.size())) {
                Compare("the GPU reads", at, bytes, expected.data(), expected.size());
            }
        });
        if (!options.threads) {
            unsubmitted_reads.push_back({at, size});
        }
        renderer->EndCommand(false);
    });
}

void World::DmaFill(u64 at, u32 value, u64 size) {
    OnGpuThread([&] {
        // The host writes guest memory where the GPU has none of it, through the same page protection as the guest.
        const bool host = !renderer->IsGpuModified(At(at), size);
        if (host) {
            MakeWritable(at, size);
        }
        renderer->FillBuffer(At(at), u32(size), value);
        std::vector<u8> bytes(size);
        for (u64 i = 0; i < size; ++i) {
            bytes[i] = u8(value >> (i % 4 * 8));
        }
        Expected(at, bytes, host ? Newest::Guest : Newest::Gpu);
        renderer->EndCommand(false);
    });
}

void World::DmaCopy(u64 to, u64 from, u64 size) {
    OnGpuThread([&] {
        const bool host = !renderer->IsGpuModified(At(to), size) && !renderer->IsGpuModified(At(from), size);
        if (host) {
            MakeWritable(to, size);
        }
        renderer->CopyBuffer(At(to), At(from), u32(size));
        const std::vector<u8> bytes(truth.begin() + from, truth.begin() + from + size);
        Expected(to, bytes, host ? Newest::Guest : Newest::Gpu);
        renderer->EndCommand(false);
    });
}

void World::GpuWriteArgs(u64 at, const std::array<u32, 3>& args) {
    OnGpuThread([&] { renderer->NoteDispatchArgs(At(at)); });
    GpuWrite(at, BytesOf(args));
}

void World::SubmitEarly() {
    OnGpuThread([&] { renderer->EndCommand(true); });
}

void World::Submit() {
    OnGpuThread([&] {
        renderer->EndSubmission();
        scheduler.Flush();
        if (options.lag != Options::ManualGpu && scheduler.CurrentTick() > options.lag + 1) {
            Execute(scheduler.CurrentTick() - 1 - options.lag);
            RunPriorityOperations();
        }
    });
}

// ---- time

void World::Execute(u64 tick) {
    auto& queue = scheduler.submitted;
    while (!device_lost && !queue.empty() && queue.front().tick <= tick) {
        const auto submission = std::move(queue.front());
        queue.pop_front();
        for (const auto& command : submission.commands) {
            command.run();
        }
        scheduler.executed_tick = submission.tick;
    }
}

void World::RunGpu(u64 submissions) {
    OnGpuThread([&] {
        const u64 left = scheduler.CurrentTick() - 1 - scheduler.executed_tick;
        Execute(scheduler.executed_tick + std::min(submissions, left));
    });
}

void World::RunPriorityOperations() {
    OnGpuThread([&] {
        auto& queue = scheduler.priority_operations;
        while (!queue.empty() && queue.front().tick <= scheduler.executed_tick) {
            const auto operation = std::move(queue.front().run);
            queue.pop_front();
            operation();
        }
    });
}

void World::Poll() {
    OnGpuThread([&] {
        scheduler.IsFree(scheduler.executed_tick);
        renderer->EndCommand(false);
    });
}

// ---- what has to hold

void World::Fail(const std::string& text) {
    const std::scoped_lock lock{failure_mutex};
    if (failure.empty()) {
        failure = text;
    }
}

void World::Expect(bool holds, const std::string& otherwise) {
    if (!holds) {
        Fail(otherwise);
    }
}

void World::Compare(const char* who, u64 at, const u8* seen, const u8* expected, u64 size) {
    if (std::memcmp(seen, expected, size) == 0) {
        return;
    }
    u64 first = 0;
    while (seen[first] == expected[first]) {
        ++first;
    }
    u64 wrong = 0;
    for (u64 i = first; i < size; ++i) {
        wrong += seen[i] != expected[i];
    }
    Fail(std::string{who} + " " + Hex(seen[first]) + " instead of " + Hex(expected[first]) + " at " + Hex(at + first) +
         ", " + std::to_string(wrong) + " wrong bytes");
}

void World::CheckGuest() {
    for (u64 at = 0; at < options.bytes;) {
        if (newest[at] != Newest::Guest) {
            ++at;
            continue;
        }
        const u64 start = at;
        while (at < options.bytes && newest[at] == Newest::Guest) {
            ++at;
        }
        Compare("the guest has", start, Guest(start), truth.data() + start, at - start);
    }
}

void World::Settle() {
    CheckGuest();
    Submit();
    RunGpu();
    Poll();
    RunPriorityOperations();
    CheckGuest();
    // Above the size of a stream buffer copy, so the GPU's memory itself is read.
    constexpr u64 Part = 64_KB;
    for (const bool guest_first : {false, true}) {
        for (u64 at = 0; at < options.bytes; at += Part) {
            if (guest_first) {
                SyncRead(at, Part);
            } else {
                GpuRead(at, Part);
            }
        }
        Submit();
        RunGpu();
    }
    Poll();
    RunPriorityOperations();
    CheckGuest();
    const Renderer::Held held = renderer->Holding();
    Expect(held.gpu_ranges == 0, std::to_string(held.gpu_ranges) + " ranges stay the GPU's for ever");
    Expect(held.pieces == 0 && held.batches == 0, "copies stay under way for ever");
    Expect(staging_pool.Held() == 0, std::to_string(staging_pool.Held()) + " staging buffers are never given back");
}

void UseWindows(World& world) {
    for (u64 window = 0; window < world.options.bytes; window += World::WindowBytes) {
        const u64 page = window + World::WindowBytes - World::PageBytes;
        world.GpuWrite(page, Pattern(16, 90));
        world.Submit();
        world.Store(page + 64, Pattern(8, 91));
    }
}

std::string Play(const Variant& variant, const Scenario& scenario, const Options& options) {
    World world{variant, options};
    if (options.hot) {
        UseWindows(world);
    }
    scenario.play(world);
    if (world.device_lost || world.closing) {
        world.CheckGuest();
    } else {
        world.Settle();
    }
    return world.Seen();
}

void CheckMutants(std::span<const Scenario> scenarios, std::span<const CounterProof> proofs) {
    for (u32 i = 0; i < MutantCount; ++i) {
        const Variant& mutant = Mutants[i];
        const auto proof = std::ranges::find_if(
            proofs, [&](const CounterProof& entry) { return std::string_view{entry.mutant} == mutant.id; });
        if (proof == proofs.end()) {
            const CounterProof none{mutant.id, "no property names this mutant", "a counter-proof"};
            CheckMutant(none, "no counter-proof is written for it", [] { return std::string{}; });
            continue;
        }
        const auto scenario = std::ranges::find_if(
            scenarios, [&](const Scenario& entry) { return std::string_view{entry.text} == proof->property; });
        if (scenario == scenarios.end()) {
            CheckMutant(*proof, "no scenario has this text", [] { return std::string{}; });
            continue;
        }
        const auto play = [&](const Variant& variant) { return Play(variant, *scenario, scenario->options); };
        CheckMutant(*proof, play(Production), [&] { return play(mutant); });
    }
    CHECK_SEEN(proofs.size() == MutantCount,
               std::to_string(proofs.size()) + " counter-proofs for " + std::to_string(MutantCount) + " mutants");
}

} // namespace Issue13

// ---- guest memory and its protection

struct VideoCore::PageManager::Impl {};

VideoCore::PageManager::PageManager(Vulkan::Rasterizer*) {}
VideoCore::PageManager::~PageManager() = default;

template <bool track, bool is_read>
void VideoCore::PageManager::UpdatePageWatchersForRegion(VAddr base_addr, RegionBits& mask) const {
    Issue13::World& world = *Issue13::world_alive;
    const std::scoped_lock lock{world.protection_mutex};
    __atomic_fetch_add(&world.count.protections, u64{1}, __ATOMIC_RELAXED);
    for (const auto& [first, last] : mask) {
        for (size_t page = first; page < last; ++page) {
            const VAddr address = base_addr + page * PM_PAGE_SIZE;
            if (!world.Contains(address, PM_PAGE_SIZE)) {
                continue;
            }
            auto& watchers = world.protection[(address - world.base) / PM_PAGE_SIZE];
            const u8 before = track ? watchers.fetch_add(1) : watchers.fetch_sub(1);
            if (is_read || before != (track ? 0 : 1)) {
                world.Fail("a page's protection changes twice in the same direction");
            }
        }
    }
}
template void VideoCore::PageManager::UpdatePageWatchersForRegion<true, false>(VAddr, RegionBits&) const;
template void VideoCore::PageManager::UpdatePageWatchersForRegion<false, false>(VAddr, RegionBits&) const;
template void VideoCore::PageManager::UpdatePageWatchersForRegion<true, true>(VAddr, RegionBits&) const;
template void VideoCore::PageManager::UpdatePageWatchersForRegion<false, true>(VAddr, RegionBits&) const;

bool Core::MemoryManager::IsValidGpuMapping(VAddr address, u64 size) const {
    return world.Contains(address, size);
}

u64 Core::MemoryManager::ClampRangeSize(VAddr address, u64 size) const {
    return world.Contains(address, 0) ? std::min(size, world.base + world.options.bytes - address) : 0;
}

void Core::MemoryManager::CopySparseMemory(VAddr source, u8* destination, u64 size) {
    if (!world.Contains(source, size)) {
        world.Fail("a host copy reads outside guest memory");
        return;
    }
    std::memcpy(destination, reinterpret_cast<const void*>(source), size);
}

bool Core::MemoryManager::TryWriteBacking(void* address, const void* data, u64 size) {
    if (std::exchange(refuse_next, false) || !world.Contains(reinterpret_cast<VAddr>(address), size)) {
        return false;
    }
    if (before_write) {
        const auto hook = std::exchange(before_write, nullptr);
        hook();
    }
    std::memcpy(address, data, size);
    return true;
}

void AlnCopyPool::ParallelFor(std::size_t count, const std::function<void(std::size_t)>& task) {
    for (std::size_t i = 0; i < count; ++i) {
        task(i);
    }
}
void AlnCopyPool::Async(std::function<void()> task) {
    Issue13::world_alive->scheduler.RecordHostCopy(std::move(task));
}
void AlnCopyPool::QueueCopy(const Item& item) {
    Issue13::world_alive->scheduler.RecordHostCopy([item] { item.run(item); });
}

// ---- buffers

namespace VideoCore {

Buffer::Buffer(const Vulkan::Instance& instance, VAddr cpu_addr_, u64 size_bytes_, MemoryType type_)
    : cpu_addr{cpu_addr_}, size_bytes{size_bytes_}, type{type_}, world{instance.world} {
    if (type != MemoryType::Sparse) {
        device.assign(size_bytes, 0xCD);
    }
    if (type != MemoryType::Sparse && type != MemoryType::DeviceLocal) {
        host.assign(size_bytes, 0xCD);
        mapped_data = host;
    }
}

u8* Buffer::Bytes(u64 offset, u64 size) const {
    if (!buffer.alive) {
        world.Fail("the GPU uses a buffer that is gone");
        return nullptr;
    }
    if (type == MemoryType::Sparse) {
        // Every arena over an address shares its memory.
        const VAddr address = cpu_addr + offset;
        if (offset + size > size_bytes || !world.Contains(address, size)) {
            world.Fail("the GPU uses memory outside an arena");
            return nullptr;
        }
        return world.sparse_memory.data() + (address - world.base);
    }
    if (offset + size > size_bytes) {
        world.Fail("the GPU uses memory outside a buffer");
        return nullptr;
    }
    return device.data() + offset;
}

void Buffer::Flush(u64 offset, u64 size) {
    std::memcpy(device.data() + offset, host.data() + offset, size);
}

void Buffer::Invalidate(u64 offset, u64 size) {
    std::memcpy(host.data() + offset, device.data() + offset, size);
}

StreamBuffer::StreamBuffer(const Vulkan::Instance& instance, u64 size) : Buffer{instance, 0, size, MemoryType::Stream} {}

std::optional<u64> StreamBuffer::Reserve(u64 size, u64 alignment) {
    u64 offset = alignment ? Common::AlignUp(next, alignment) : next;
    if (offset + size > size_bytes) {
        offset = 0;
    }
    next = offset + size;
    return offset;
}

std::pair<u8*, u64> StreamBuffer::Map(u64 size, u64 alignment) {
    mapped_offset = *Reserve(size, alignment);
    mapped_size = size;
    return {mapped_data.data() + mapped_offset, mapped_offset};
}

void StreamBuffer::Commit() {
    Flush(mapped_offset, mapped_size);
}

} // namespace VideoCore

// ---- the driver

namespace Vulkan {

StagingBufferRef StagingBufferPool::Request(u64 size, VideoCore::MemoryType type, u64, bool deferred) {
    if (on_request) {
        const auto hook = std::exchange(on_request, nullptr);
        hook();
    }
    if (size == 0) {
        world.Fail("staging memory was requested for nothing");
        return {};
    }
    if (deferred && refuse_deferred) {
        return {};
    }
    const u64 rounded = Common::AlignUp(size, 4_KB);
    auto block = std::ranges::find_if(blocks, [&](const Block& entry) {
        return !entry.held && entry.buffer->type == type && entry.buffer->SizeBytes() >= size &&
               entry.buffer->SizeBytes() <= 4 * rounded && world.scheduler.IsFree(entry.tick);
    });
    if (block == blocks.end()) {
        blocks.push_back({std::make_unique<VideoCore::Buffer>(world.instance, 0, rounded, type)});
        block = std::prev(blocks.end());
    }
    block->tick = world.scheduler.CurrentTick();
    block->held = deferred;
    std::ranges::fill(block->buffer->mapped_data, u8{0xDD});
    return {block->buffer.get(), 0, size, block->buffer->mapped_data.data(), type};
}

void StagingBufferPool::FreeDeferred(const StagingBufferRef& ref) {
    const auto block = std::ranges::find_if(blocks, [&](const Block& entry) { return entry.buffer.get() == ref.buffer; });
    if (block == blocks.end() || !block->held) {
        world.Fail("staging memory is given back twice");
        return;
    }
    block->held = false;
    block->tick = world.scheduler.CurrentTick();
}

u64 StagingBufferPool::Bytes() const {
    u64 bytes = 0;
    for (const Block& block : blocks) {
        bytes += block.buffer->SizeBytes();
    }
    return bytes;
}

std::size_t StagingBufferPool::Held() const {
    return std::size_t(std::ranges::count_if(blocks, &Block::held));
}

bool Scheduler::IsFree(u64 tick) {
    if (!semaphore.IsFree(tick)) {
        semaphore.known = executed_tick;
    }
    return semaphore.IsFree(tick);
}

void Scheduler::RecordHostCopy(std::function<void()> copy) {
    host_copies.push_back(std::move(copy));
}

void Scheduler::WaitHostCopies() {
    const auto copies = std::exchange(host_copies, {});
    for (const auto& copy : copies) {
        copy();
    }
    ++epoch;
}

void Scheduler::Flush() {
    WaitHostCopies();
    world.unsubmitted_reads.clear();
    submitted.push_back({current_tick, std::exchange(current, {})});
    ++current_tick;
    ++world.count.submissions;
    while (!operations.empty() && operations.front().tick <= executed_tick) {
        const auto operation = std::move(operations.front().run);
        operations.pop_front();
        operation();
    }
}

void Scheduler::Finish() {
    const u64 tick = current_tick;
    Flush();
    Wait(tick);
}

void Scheduler::Wait(u64 tick) {
    if (tick >= current_tick) {
        Flush();
    }
    if (world.while_waiting) {
        const auto hook = std::exchange(world.while_waiting, nullptr);
        hook();
    }
    ++world.count.waits;
    if (tick > executed_tick) {
        ++world.count.blocked;
        for (const Submission& submission : submitted) {
            for (const Command& command : submission.commands) {
                world.count.waited_work += submission.tick <= tick ? command.work : 0;
            }
        }
        world.Execute(tick);
    }
    semaphore.known = executed_tick;
}

void Scheduler::DeferOperation(std::function<void()> operation) {
    operations.push_back({current_tick, std::move(operation)});
}

void Scheduler::DeferPriorityOperation(std::function<void()> operation) {
    priority_operations.push_back({current_tick, std::move(operation)});
}

void Runtime::CopyBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                         std::span<const vk::BufferCopy> copies) {
    if (dst->type == VideoCore::MemoryType::HostCached) {
        ++world.count.readbacks;
        world.count.readback_ranges += copies.size();
        for (const vk::BufferCopy& copy : copies) {
            world.count.readback_bytes += copy.size;
        }
    }
    ++world.count.copies;
    if (src->type != VideoCore::MemoryType::DeviceLocal && src->type != VideoCore::MemoryType::Sparse) {
        for (const vk::BufferCopy& copy : copies) {
            world.count.upload_bytes += copy.size;
        }
    }
    world.Command(0, [src, dst, regions = std::vector<vk::BufferCopy>(copies.begin(), copies.end())] {
        for (const vk::BufferCopy& region : regions) {
            const u8* const from = src->Bytes(region.srcOffset, region.size);
            u8* const to = dst->Bytes(region.dstOffset, region.size);
            if (from && to) {
                std::memmove(to, from, region.size);
            }
        }
    });
}

void Runtime::FillBuffer(const VideoCore::Buffer* buffer, u64 offset, u64 size, u32 value) {
    world.Command(1, [buffer, offset, size, value] {
        if (u8* const to = buffer->Bytes(offset, size)) {
            for (u64 i = 0; i + sizeof(value) <= size; i += sizeof(value)) {
                std::memcpy(to + i, &value, sizeof(value));
            }
        }
    });
}

} // namespace Vulkan
