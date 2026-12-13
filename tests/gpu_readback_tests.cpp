// ALN-SRRNAQ: GPU buffer readbacks. One staging allocation and one GPU wait per readback across arenas, early
// submission while readbacks wait, and the readback log line. Byte models and production sources; no Vulkan device.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "aln_early_submit.h"
#include "aln_write_through_stats.h"
#include "video_core/buffer_cache/download_batch.h"

namespace {

namespace Batch = VideoCore::DownloadBatch;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                      \
        }                                                                                          \
    } while (0)

struct FakeArena {
    VAddr cpu_addr;
    std::vector<u8> bytes;
    VAddr CpuAddr() const {
        return cpu_addr;
    }
};

struct Staging {
    u64 id;
    u64 size;
};

// Guest memory, GPU-modified byte ranges and a queue the "GPU" runs only when waited on, so a write-back before the
// wait would read an empty staging allocation.
struct World {
    std::map<VAddr, u8> guest;
    std::vector<std::pair<VAddr, VAddr>> gpu_ranges;
    std::vector<std::pair<VAddr, VAddr>> unmarked;
    std::vector<std::vector<u8>> stagings;
    std::vector<std::function<void()>> queue;
    std::vector<std::string> events;
    std::function<void()> during_wait;
    u64 waits = 0;
    u64 requests = 0;

    void ForEachGpuRange(VAddr addr, u64 size, auto&& add) {
        std::vector<std::pair<VAddr, VAddr>> kept;
        for (const auto& [start, end] : gpu_ranges) {
            const VAddr s = std::max(start, addr);
            const VAddr e = std::min(end, addr + size);
            if (s < e) {
                add(s, e);
                if (start < s) {
                    kept.push_back({start, s});
                }
                if (e < end) {
                    kept.push_back({e, end});
                }
            } else {
                kept.push_back({start, end});
            }
        }
        gpu_ranges = kept;
    }
    Staging Request(u64 size) {
        ++requests;
        events.push_back("request");
        stagings.emplace_back(size, u8{0});
        return {stagings.size() - 1, size};
    }
    void Copy(const FakeArena& arena, const Staging& staging, std::span<const Batch::Copy> copies) {
        events.push_back("copy");
        for (const auto& copy : copies) {
            CHECK(copy.dst_offset % Batch::STAGING_ALIGNMENT == 0);
            CHECK(copy.dst_offset + copy.size <= staging.size);
            queue.push_back([this, &arena, staging, copy] {
                std::memcpy(stagings[staging.id].data() + copy.dst_offset, arena.bytes.data() + copy.src_offset,
                            copy.size);
            });
        }
    }
    void Wait(const Staging&) {
        ++waits;
        events.push_back("wait");
        for (auto& job : queue) {
            job();
        }
        queue.clear();
        if (during_wait) {
            during_wait();
        }
    }
    void WriteBack(VAddr addr, const Staging& staging, u64 offset, u64 size) {
        events.push_back("write");
        for (u64 i = 0; i < size; ++i) {
            guest[addr + i] = stagings[staging.id][offset + i];
        }
    }
    void Unmark(VAddr addr, u64 size) {
        events.push_back("unmark");
        unmarked.push_back({addr, addr + size});
    }
};

FakeArena MakeArena(VAddr base, u64 size, u8 seed) {
    FakeArena arena{base, std::vector<u8>(size)};
    for (u64 i = 0; i < size; ++i) {
        arena.bytes[i] = static_cast<u8>(seed + i * 13);
    }
    return arena;
}

bool GuestMatchesArena(const World& world, const FakeArena& arena, VAddr start, VAddr end) {
    for (VAddr a = start; a < end; ++a) {
        const auto it = world.guest.find(a);
        if (it == world.guest.end() || it->second != arena.bytes[a - arena.cpu_addr]) {
            return false;
        }
    }
    return true;
}

// GPU-written data read back; the copies of a run wait once and land at their guest addresses.
void TestOneRunOneWait() {
    World world;
    const auto arena = MakeArena(0x10'0000, 0x8'0000, 1);
    world.gpu_ranges = {{0x10'1000, 0x10'1003}, {0x10'2000, 0x10'2100}, {0x18'0000 - 8, 0x18'0000}};
    const Batch::Run<FakeArena> run{&arena, 0x10'0000, 0x8'0000};
    const auto result = Batch::Download<FakeArena>({&run, 1}, world);
    CHECK(result.runs == 1 && world.waits == 1 && world.requests == 1);
    CHECK(result.bytes == 64 + 0x100 + 64);
    CHECK(GuestMatchesArena(world, arena, 0x10'1000, 0x10'1003));
    CHECK(GuestMatchesArena(world, arena, 0x10'2000, 0x10'2100));
    CHECK(GuestMatchesArena(world, arena, 0x18'0000 - 8, 0x18'0000));
    CHECK(world.guest.size() == 3 + 0x100 + 8);
    CHECK(world.gpu_ranges.empty());
    CHECK(world.unmarked.size() == 1 && world.unmarked[0] == std::make_pair(VAddr{0x10'0000}, VAddr{0x18'0000}));
    // Transfer completion ordering: every copy before the wait, every write-back and unmark after it.
    const auto wait = std::find(world.events.begin(), world.events.end(), "wait");
    CHECK(wait != world.events.end());
    CHECK(std::count(world.events.begin(), wait, std::string("write")) == 0);
    CHECK(std::count(world.events.begin(), wait, std::string("unmark")) == 0);
    CHECK(std::count(wait, world.events.end(), std::string("copy")) == 0);
    CHECK(world.events.back() == "unmark");
}

// Consecutive GPU ranges are one copy and one staging slot, also across the padding of a copy
// whose size was not aligned.
void TestAdjacentGpuRangesShareOneCopy() {
    World world;
    const auto arena = MakeArena(0x18'0000, 0x2'0000, 8);
    world.gpu_ranges = {{0x18'1000, 0x18'1001}, {0x18'1001, 0x18'1004}, {0x18'1004, 0x18'1020}};
    const Batch::Run<FakeArena> run{&arena, 0x18'0000, 0x2'0000};
    const auto result = Batch::Download<FakeArena>({&run, 1}, world);
    CHECK(result.runs == 1 && world.waits == 1 && world.requests == 1);
    CHECK(result.bytes == Batch::STAGING_ALIGNMENT);
    CHECK(std::count(world.events.begin(), world.events.end(), std::string("copy")) == 1);
    CHECK(GuestMatchesArena(world, arena, 0x18'1000, 0x18'1020));

    World aligned;
    const auto other = MakeArena(0x19'0000, 0x2'0000, 9);
    aligned.gpu_ranges = {{0x19'0000, 0x19'0040}, {0x19'0040, 0x19'0080}, {0x19'0080, 0x19'00c0}};
    const Batch::Run<FakeArena> aligned_run{&other, 0x19'0000, 0x2'0000};
    const auto aligned_result = Batch::Download<FakeArena>({&aligned_run, 1}, aligned);
    CHECK(aligned_result.bytes == 3 * Batch::STAGING_ALIGNMENT);
    CHECK(std::count(aligned.events.begin(), aligned.events.end(), std::string("copy")) == 1);
    CHECK(GuestMatchesArena(aligned, other, 0x19'0000, 0x19'00c0));
}

// Runs read different arenas: the same in-arena offsets must never join one copy across a run.
void TestAdjacentRangesInDifferentRunsDoNotMerge() {
    World world;
    const auto a = MakeArena(0x40'0000, 0x1'0000, 10);
    const auto b = MakeArena(0x41'0000, 0x1'0000, 11);
    world.gpu_ranges = {{0x40'1000, 0x40'1010}, {0x41'1010, 0x41'1020}};
    const std::vector<Batch::Run<FakeArena>> runs = {
        {&a, 0x40'0000, 0x1'0000}, {&b, 0x41'0000, 0x1'0000}};
    const auto result = Batch::Download<FakeArena>(runs, world);
    CHECK(result.runs == 2);
    CHECK(std::count(world.events.begin(), world.events.end(), std::string("copy")) == 2);
    CHECK(GuestMatchesArena(world, a, 0x40'1000, 0x40'1010));
    CHECK(GuestMatchesArena(world, b, 0x41'1010, 0x41'1020));
}

// Repeated and overlapping requests: data already brought back is not downloaded again, no wait without GPU data,
// and only new GPU data in an overlapping window is copied.
void TestRepeatedAndOverlappingRequests() {
    World world;
    const auto arena = MakeArena(0x20'0000, 0x10'0000, 2);
    world.gpu_ranges = {{0x20'4000, 0x20'5000}};
    const Batch::Run<FakeArena> run{&arena, 0x20'0000, 0x8'0000};
    CHECK(Batch::Download<FakeArena>({&run, 1}, world).bytes == 0x1000);
    const auto again = Batch::Download<FakeArena>({&run, 1}, world);
    CHECK(again.bytes == 0 && again.runs == 0);
    CHECK(world.waits == 1 && world.requests == 1 && world.unmarked.size() == 1);
    world.gpu_ranges = {{0x20'7ff0, 0x20'8010}};
    const Batch::Run<FakeArena> overlapping{&arena, 0x20'4000, 0x8'0000};
    CHECK(Batch::Download<FakeArena>({&overlapping, 1}, world).bytes == 64);
    CHECK(world.waits == 2);
    CHECK(GuestMatchesArena(world, arena, 0x20'7ff0, 0x20'8010));
    CHECK(world.guest.size() == 0x1000 + 0x20);
}

// Several arenas (a window over fully resident arenas): one staging allocation, one wait; a run without GPU data is
// neither copied nor unmarked, as when each run waited alone.
void TestSeveralArenasOneWait() {
    World world;
    const auto a = MakeArena(0x100'0000, 0x4'0000, 3);
    const auto b = MakeArena(0x104'0000, 0x4'0000, 4);
    const auto c = MakeArena(0x108'0000, 0x4'0000, 5);
    world.gpu_ranges = {{0x103'fff0, 0x104'0010}, {0x108'1000, 0x108'1010}};
    const std::vector<Batch::Run<FakeArena>> runs = {
        {&a, 0x103'0000, 0x1'0000}, {&b, 0x104'0000, 0x1'0000}, {&c, 0x108'0000, 0x2'0000}};
    const auto result = Batch::Download<FakeArena>(runs, world);
    CHECK(result.runs == 3 && world.waits == 1 && world.requests == 1);
    CHECK(GuestMatchesArena(world, a, 0x103'fff0, 0x104'0000));
    CHECK(GuestMatchesArena(world, b, 0x104'0000, 0x104'0010));
    CHECK(GuestMatchesArena(world, c, 0x108'1000, 0x108'1010));
    CHECK(world.unmarked.size() == 3);

    World partial;
    partial.gpu_ranges = {{0x108'1000, 0x108'1010}};
    const auto only_c = Batch::Download<FakeArena>(runs, partial);
    CHECK(only_c.runs == 1 && partial.waits == 1);
    CHECK(partial.unmarked.size() == 1 && partial.unmarked[0].first == 0x108'0000);
    CHECK(std::count(partial.events.begin(), partial.events.end(), std::string("copy")) == 1);

    World empty;
    const auto none = Batch::Download<FakeArena>(runs, empty);
    CHECK(none.bytes == 0 && none.runs == 0);
    CHECK(empty.events.empty());
}

// A migration recorded during the wait (after the copies) copies the arena and then changes the old one; the staging
// already holds the data and the guest addresses do not depend on which arena holds them.
void TestMigrationDuringWait() {
    World world;
    auto old_arena = MakeArena(0x200'0000, 0x2'0000, 6);
    const auto expected = old_arena;
    FakeArena new_arena{0x1F0'0000, std::vector<u8>(0x20'0000)};
    world.gpu_ranges = {{0x200'1000, 0x200'1100}};
    world.during_wait = [&] {
        std::copy(old_arena.bytes.begin(), old_arena.bytes.end(),
                  new_arena.bytes.begin() + (old_arena.cpu_addr - new_arena.cpu_addr));
        std::fill(old_arena.bytes.begin(), old_arena.bytes.end(), u8{0xEE});
    };
    const Batch::Run<FakeArena> run{&old_arena, 0x200'0000, 0x2'0000};
    CHECK(Batch::Download<FakeArena>({&run, 1}, world).runs == 1);
    CHECK(GuestMatchesArena(world, expected, 0x200'1000, 0x200'1100));
}

// Staging lifetime: one allocation per readback, sized for every aligned copy, never shared between readbacks.
void TestStagingLayout() {
    World world;
    const auto arena = MakeArena(0x300'0000, 0x1'0000, 7);
    for (u64 i = 0; i < 20; ++i) {
        world.gpu_ranges.push_back({0x300'0000 + i * 0x100, 0x300'0000 + i * 0x100 + 1 + i});
    }
    const Batch::Run<FakeArena> run{&arena, 0x300'0000, 0x1'0000};
    const auto result = Batch::Download<FakeArena>({&run, 1}, world);
    CHECK(result.bytes == 20 * 64);
    CHECK(world.stagings.size() == 1 && world.stagings[0].size() == result.bytes);
    for (u64 i = 0; i < 20; ++i) {
        CHECK(GuestMatchesArena(world, arena, 0x300'0000 + i * 0x100, 0x300'0000 + i * 0x100 + 1 + i));
    }
    world.gpu_ranges = {{0x300'0000, 0x300'0040}};
    Batch::Download<FakeArena>({&run, 1}, world);
    CHECK(world.stagings.size() == 2 && world.stagings[1].size() == 64);
}

namespace Early = AlnEarlySubmit;

constexpr std::uint64_t Wait = Early::MinWaitNs;

struct FakeClock {
    Early::Clock::time_point now{};
    Early::Clock::time_point operator()() const {
        return now;
    }
};

// Not armed: never submits, however long and busy the recording.
void TestEarlySubmitNeedsReadbackWaits() {
    Early::Policy policy;
    FakeClock clock;
    for (int i = 0; i < 1000; ++i) {
        clock.now += std::chrono::milliseconds(1);
        CHECK(!policy.OnCommand(5, 0, clock));
    }
    policy.EndGuestSubmission(0);
    CHECK(!policy.Armed(0));
    CHECK(!policy.OnCommand(6, 0, clock));
    const auto stats = policy.GetStats();
    CHECK(stats.submissions == 1 && stats.waited == 0 && stats.below_threshold == 1 && stats.flushes == 0);
}

// A readback wait in this guest submission arms it; every flush needs MinCommands and
// MinRecording since the previous submission, and the same wait keeps it armed.
void TestEarlySubmitThresholds() {
    Early::Policy policy;
    FakeClock clock;
    u64 tick = 10;
    const u64 waits = Wait;
    u32 flushes = 0;
    for (u32 round = 0; round < 4; ++round) {
        ++tick;
        for (u32 i = 0; i < Early::MinCommands; ++i) {
            clock.now += std::chrono::milliseconds(1);
            flushes += policy.OnCommand(tick, waits, clock);
        }
    }
    policy.EndGuestSubmission(waits);
    const auto stats = policy.GetStats();
    CHECK(flushes == 4 && stats.flushes == 4 && stats.commands_at_flush == 4 * Early::MinCommands);
}

// A long frame with repeated readback waits keeps feeding the GPU, one flush per wait.
void TestEarlySubmitRepeatsWithinSubmission() {
    Early::Policy policy;
    FakeClock clock;
    u64 tick = 20;
    u64 waits = Wait;
    policy.EndGuestSubmission(waits);
    u32 flushes = 0;
    for (u32 round = 0; round < 6; ++round) {
        waits += Wait;
        ++tick;
        for (u32 i = 0; i < Early::MinCommands; ++i) {
            clock.now += std::chrono::milliseconds(1);
            flushes += policy.OnCommand(tick, waits, clock);
        }
    }
    CHECK(flushes == 6);
    policy.EndGuestSubmission(waits);
    const auto stats = policy.GetStats();
    CHECK(stats.submissions == 2 && stats.flushes == 6 && stats.commands_at_flush == 6 * Early::MinCommands);
}

// Without a readback wait nothing is submitted, even after a whole frame of commands.
void TestEarlySubmitNeverEmpty() {
    Early::Policy policy;
    FakeClock clock;
    u32 flushes = 0;
    for (u32 i = 0; i < 5000; ++i) {
        clock.now += std::chrono::milliseconds(1);
        flushes += policy.OnCommand(50 + i / 100, 0, clock);
    }
    policy.EndGuestSubmission(0);
    CHECK(flushes == 0 && policy.GetStats().flushes == 0);
}

// The per-guest-submission cap bounds a frame that keeps waiting; the next submission starts over.
void TestEarlySubmitLimit() {
    Early::Policy policy;
    FakeClock clock;
    u64 waits = Wait;
    policy.EndGuestSubmission(waits);
    u32 flushes = 0;
    for (u32 round = 0; round < Early::MaxFlushesPerSubmission + 8; ++round) {
        waits += Wait;
        for (u32 i = 0; i < Early::MinCommands; ++i) {
            clock.now += std::chrono::milliseconds(1);
            flushes += policy.OnCommand(70 + round, waits, clock);
        }
    }
    CHECK(flushes == Early::MaxFlushesPerSubmission);
    policy.EndGuestSubmission(waits);
    for (u32 i = 0; i < Early::MinCommands; ++i) {
        clock.now += std::chrono::milliseconds(1);
        flushes += policy.OnCommand(200, waits + Wait, clock);
    }
    CHECK(flushes == Early::MaxFlushesPerSubmission + 1);
}

// Armed for the guest submission after one that waited, disarmed after one that did not.
void TestEarlySubmitArmingAcrossSubmissions() {
    Early::Policy policy;
    policy.EndGuestSubmission(Wait);
    CHECK(policy.Armed(Wait));
    policy.EndGuestSubmission(Wait);
    CHECK(!policy.Armed(Wait));
    CHECK(policy.Armed(2 * Wait));
    policy.EndGuestSubmission(2 * Wait);
    CHECK(policy.Armed(2 * Wait));
    FakeClock clock;
    u64 tick = 90;
    auto run = [&](u64 waits) {
        u32 submits = 0;
        for (u32 i = 0; i < 64; ++i) {
            clock.now += std::chrono::milliseconds(1);
            if (policy.OnCommand(tick, waits, clock)) {
                ++submits;
                ++tick; // the scheduler's tick after a flush
            }
        }
        return submits;
    };
    CHECK(run(2 * Wait) == 8);
    // No new wait: the next guest submission is not armed.
    policy.EndGuestSubmission(2 * Wait);
    CHECK(!policy.Armed(2 * Wait) && run(2 * Wait) == 0);
    // Another wait arms it again.
    policy.EndGuestSubmission(3 * Wait);
    CHECK(run(3 * Wait) == 8);
}

// One wait per frame gives one flush per frame; the cap bounds a frame that keeps waiting.
void TestEarlySubmitRateIsBounded() {
    Early::Policy policy;
    FakeClock clock;
    u64 tick = 1;
    u32 submits = 0;
    for (u32 frame = 0; frame < 100; ++frame) {
        const u64 waits = (frame + 1) * Wait;
        policy.EndGuestSubmission(waits);
        for (int i = 0; i < 10; ++i) {
            clock.now += std::chrono::milliseconds(1);
            if (policy.OnCommand(tick, waits, clock)) {
                ++submits;
                ++tick;
            }
        }
        ++tick; // the guest submission's own final submission
    }
    CHECK(submits == 100);
}

// ALN-ZD2B4D: armed heavy frames (1500/2500/5000 draws) sample the clock at MinCommands cadence
// and stop calling it once MaxFlushesPerSubmission is reached.
void TestEarlySubmitClockOverheadInHeavyScenes() {
    for (const u32 draws : {1500u, 2500u, 5000u}) {
        Early::Policy policy;
        u64 waits = Wait;
        policy.EndGuestSubmission(waits);
        Early::Clock::time_point now{};
        u64 clock_calls = 0;
        const auto counting_clock = [&] {
            ++clock_calls;
            return now;
        };
        u64 tick = 100;
        u32 flushes = 0;
        for (u32 d = 0; d < draws; ++d) {
            now += std::chrono::microseconds(12); // ~42 draws per 500 us
            if (policy.OnCommand(tick, waits, counting_clock)) {
                ++flushes;
                ++tick;
            }
        }
        std::printf("  ALN-ZD2B4D early-submit %u draws: %u flushes, %llu clock calls\n", draws, flushes,
                    (unsigned long long)clock_calls);
        CHECK(flushes > 0 && flushes <= Early::MaxFlushesPerSubmission);
        CHECK(clock_calls < draws / 4);
    }
}

struct FrameModel {
    u32 draws;
    u64 draw_ns, wait_ns_per_frame, flush_ns;
    bool report_cost; // false: the policy never learns what a flush cost (no budget, as before ALN-XALW6H)
};

struct ModelResult {
    double flushes_per_frame = 0, flush_ms_per_frame = 0;
    u32 max_flushes = 0;
};

// Guest frames as the rasterizer drives the policy: a readback wait of the frame's size, one command after another,
// every flush costing flush_ns. The first 50 frames settle the estimate; the next 150 are measured.
ModelResult RunFrames(const FrameModel& model) {
    Early::Policy policy;
    FakeClock clock;
    u64 tick = 1, waits = 0, flushes = 0;
    ModelResult result;
    for (u32 frame = 0; frame < 200; ++frame) {
        waits += model.wait_ns_per_frame;
        u32 frame_flushes = 0;
        for (u32 d = 0; d < model.draws; ++d) {
            clock.now += std::chrono::nanoseconds(model.draw_ns);
            if (policy.OnCommand(tick, waits, clock)) {
                ++tick;
                ++frame_flushes;
                clock.now += std::chrono::nanoseconds(model.flush_ns);
                if (model.report_cost) {
                    policy.OnFlushed(model.flush_ns);
                }
            }
        }
        policy.EndGuestSubmission(waits);
        ++tick;
        if (frame >= 50) {
            flushes += frame_flushes;
            result.max_flushes = std::max(result.max_flushes, frame_flushes);
        }
    }
    result.flushes_per_frame = double(flushes) / 150.0;
    result.flush_ms_per_frame = result.flushes_per_frame * double(model.flush_ns) / 1e6;
    return result;
}

// ALN-XALW6H, modeled (no GPU, no game): the reported scene of ~4275 draws a frame at ~4 us each with about one
// 0.94 ms readback wait a frame and the 42 us a flush measured in a local session. Before the budget every frame hit the
// cap of 32 flushes; with it the flushes stay within a quarter of the wait they could shorten.
void TestEarlySubmitBudgetInCpuBoundScene() {
    const FrameModel legacy{4275, 4'000, 940'000, 42'000, false};
    const FrameModel budgeted{4275, 4'000, 940'000, 42'000, true};
    const ModelResult before = RunFrames(legacy);
    const ModelResult after = RunFrames(budgeted);
    std::printf("  ALN-XALW6H modeled 4275 draws, 0.94 ms waits: %.1f flushes (%.2f ms) a frame before, %.1f (%.2f ms) "
                "with the budget\n",
                before.flushes_per_frame, before.flush_ms_per_frame, after.flushes_per_frame, after.flush_ms_per_frame);
    CHECK(before.flushes_per_frame >= 28.0 && before.max_flushes == Early::MaxFlushesPerSubmission);
    CHECK(after.flushes_per_frame >= 1.0 && after.flushes_per_frame <= 6.5);
    CHECK(after.flush_ms_per_frame <= 0.94 / Early::BudgetDivisor + 0.042 + 1e-9);
    CHECK(after.flush_ms_per_frame < before.flush_ms_per_frame / 4.0);
}

// Waits the GPU makes long keep the flushing early submission was made for, up to the cap.
void TestEarlySubmitBudgetKeepsLongWaits() {
    const ModelResult deck = RunFrames({1500, 8'000, 8'000'000, 100'000, true});
    CHECK(deck.flushes_per_frame >= 15.0 && deck.max_flushes <= Early::MaxFlushesPerSubmission);
    const ModelResult long_wait = RunFrames({4275, 4'000, 60'000'000, 100'000, true});
    CHECK(long_wait.max_flushes == Early::MaxFlushesPerSubmission && long_wait.flushes_per_frame >= 30.0);
    std::printf("  ALN-XALW6H modeled Deck: %.1f flushes a frame at 8 ms waits, %.1f at 60 ms\n", deck.flushes_per_frame,
                long_wait.flushes_per_frame);
}

// The first flush of an armed guest submission is never refused, however expensive; the budget starts over with the
// next guest submission, and a submission held at the budget is counted once.
void TestEarlySubmitBudgetPerGuestSubmission() {
    Early::Policy policy;
    FakeClock clock;
    u64 tick = 1, waits = Wait;
    u32 flushes = 0;
    for (u32 submission = 0; submission < 3; ++submission) {
        flushes = 0;
        for (u32 i = 0; i < 400; ++i) {
            clock.now += std::chrono::milliseconds(1);
            if (policy.OnCommand(tick, waits, clock)) {
                ++tick;
                ++flushes;
                policy.OnFlushed(50'000'000);
            }
        }
        CHECK(flushes == 1);
        policy.EndGuestSubmission(waits);
        ++tick;
        waits += Wait;
    }
    const auto stats = policy.GetStats();
    CHECK(stats.flushes == 3 && stats.flush_ns == 150'000'000 && stats.budget_limited == 3);
}

void Add(std::atomic<u64>& counter, u64 value) {
    counter.fetch_add(value, std::memory_order_relaxed);
}

// The readback line with the report's worst minute (ALN-SRRNAQ: 33601 waits, 21.76 s), window and session maxima.
void TestReadbackLine() {
    namespace Stats = AlnWriteThroughStats;
    using Clock = Stats::Reporter::Clock;
    Stats::Counters counters;
    Stats::Reporter reporter;
    const Clock::time_point start{};
    CHECK(reporter.Poll(start, false, counters).empty());
    Add(counters.write_faults, 33650);
    Add(counters.downloads, 33650);
    Add(counters.write_fault_downloads, 33600);
    Add(counters.read_downloads, 30);
    Add(counters.invalidate_downloads, 20);
    Add(counters.download_waits, 33601);
    Add(counters.blocked_waits, 33500);
    Add(counters.download_bytes, 33601ull * 64 * 1024);
    Stats::AddWait(counters, 21'760'000'000ull - 12'500'000);
    Stats::AddWait(counters, 12'500'000);
    Add(counters.batched_waits, 3);
    Add(counters.full_overwrites, 2);
    Add(counters.full_overwrite_bytes, 8192);
    Add(counters.early_submits, 900);
    Add(counters.early_submit_ns, 37'800'000);
    Add(counters.early_submit_limited, 12);
    const auto lines = reporter.Poll(start + std::chrono::seconds(60), false, counters);
    CHECK(lines.size() == 2);
    if (lines.size() == 2) {
        CHECK(lines[0].rfind("GPU Write-Through OFF, last 60 s: 33650 write faults", 0) == 0);
        CHECK(lines[1] ==
              "GPU buffer readbacks, last 60 s: 33650 requests (33600 write faults, 30 reads, 20 invalidations), "
              "33601 GPU waits (33500 blocked, 21760.0 ms, max 21747.50 ms, avg 0.65 ms), 2150464.0 KiB, 49 without "
              "GPU data, 3 batched, 2 full overwrites (8.0 KiB), 900 early submissions (37.8 ms submitting, 12 guest "
              "submissions at the time budget); session: 33650 requests, 33601 GPU waits (21760.0 ms, max 21747.50 "
              "ms), 2 full overwrites, 900 early submissions (37.8 ms submitting)");
    }
    // The next window has its own maximum; the session keeps the largest.
    Add(counters.downloads, 1);
    Add(counters.write_fault_downloads, 1);
    Add(counters.download_waits, 1);
    Stats::AddWait(counters, 2'000'000);
    const auto next = reporter.Final(start + std::chrono::seconds(70), false, counters);
    CHECK(next.size() == 2);
    if (next.size() == 2) {
        CHECK(next[1].rfind("GPU buffer readbacks, window closed, last 10 s: 1 requests (1 write faults, 0 reads, 0 "
                            "invalidations), 1 GPU waits (0 blocked, 2.0 ms, max 2.00 ms, avg 2.00 ms)",
                            0) == 0);
        CHECK(next[1].find("session: 33651 requests, 33602 GPU waits (21762.0 ms, max 21747.50 ms)") !=
              std::string::npos);
    }
    CHECK(reporter.Final(start + std::chrono::seconds(71), false, counters).empty());
    // Early submissions alone still report the readback line, not the write-through line.
    Add(counters.early_submits, 5);
    const auto only = reporter.Final(start + std::chrono::seconds(80), true, counters);
    CHECK(only.size() == 1 && only[0].rfind("GPU buffer readbacks, window closed, last 9 s: 0 requests", 0) == 0);
}

// The maximum is exact under concurrent waits.
void TestWaitMaximumIsExact() {
    AlnWriteThroughStats::Counters counters;
    std::vector<std::thread> threads;
    for (u64 t = 0; t < 8; ++t) {
        threads.emplace_back([&counters, t] {
            for (u64 i = 0; i < 20000; ++i) {
                AlnWriteThroughStats::AddWait(counters, (i * 8 + t) % 100'003);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK(counters.wait_max_ns.load() == 100'002);
}

std::string ReadSource(const char* relative) {
    std::ifstream in(std::string(ALN_SOURCE_DIR) + "/" + relative, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string Function(const std::string& source, const std::string& signature) {
    const auto start = source.find(signature);
    if (start == std::string::npos) {
        return {};
    }
    const auto end = source.find("\n}\n", start);
    return source.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

bool Has(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

std::size_t Count(const std::string& text, const char* needle) {
    std::size_t n = 0;
    for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
        ++n;
    }
    return n;
}

void TestSources() {
    const std::string cache = ReadSource("gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp");
    const std::string raster = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp");
    const std::string toggles = ReadSource("gpu/shim/aln_toggles.h");
    const std::string cmake = ReadSource("gpu/CMakeLists.txt");
    CHECK(!cache.empty() && !raster.empty() && !toggles.empty() && !cmake.empty());

    // Readbacks: sparse windows and fully resident runs go through the batch; the runs are collected before it.
    const std::string read = Function(cache, "void BufferCache::ReadMemory(");
    CHECK(Has(read, "DownloadRuns({&run, 1});"));
    const std::string owned = Function(cache, "void BufferCache::DownloadOwnedRange(");
    CHECK(Has(owned, "runs.push_back({run.arena, run.start, run.end - run.start});"));
    CHECK(owned.find("break;") < owned.find("DownloadRuns(runs);"));
    CHECK(Count(owned, "DownloadRuns(") == 1);
    CHECK(Has(Function(cache, "void BufferCache::DownloadRuns("), "DownloadBatch::Download<Buffer>(runs, ops).runs > 1"));
    // The only other wait is the out-of-memory recovery (ALN-LFSFCL), outside every readback.
    CHECK(Count(cache, "scheduler.Finish();") == 2);
    CHECK(Count(Function(cache, "bool BufferCache::ReclaimForBacking("), "scheduler.Finish();") == 1);
    CHECK(!Has(cache, "void BufferCache::DownloadMemory("));
    // Small per-frame textures are snapshotted under the texture cache lock, not while the copy threads run.
    const std::string image = Function(cache, "std::pair<const Buffer*, u64> BufferCache::ObtainBufferForImage(");
    CHECK(Has(image, "size <= SMALL_IMAGE_SNAPSHOT && !AlnToggle::Disabled(AlnToggle::SmallImageSnapshot)"));
    CHECK(image.find("memory->CopySparseMemory(") < image.find("if (!AlnToggle::Disabled(AlnToggle::DeferredUploads))"));
    CHECK(Has(ReadSource("gpu/shadps4/video_core/buffer_cache/buffer_cache.h"), "SMALL_IMAGE_SNAPSHOT = 64_KB"));

    // Early submission at the end of every recorded draw and dispatch, after the hand-off to the recording thread.
    CHECK(Count(raster, "    EndRecordedCommand();\n}") == 4);
    CHECK(Count(raster, "scheduler.KickRecording();") == 1);
    for (const char* fn : {"void Rasterizer::DrawRecord(", "void Rasterizer::DrawIndirectRecord(",
                           "void Rasterizer::DispatchRecord(", "void Rasterizer::DispatchIndirectRecord("}) {
        CHECK(Has(Function(raster, fn), "EndRecordedCommand();"));
    }
    const std::string end = Function(raster, "void Rasterizer::EndRecordedCommand(");
    CHECK(end.find("scheduler.KickRecording();") < end.find("AlnToggle::Disabled(AlnToggle::EarlySubmit)"));
    CHECK(end.find("early_submit.OnCommand(scheduler.CurrentTick(), readback_wait_ns") < end.find("scheduler.Flush();"));
    CHECK(Has(end, "counters.early_submits.fetch_add(1"));
    CHECK(!Has(end, "Finish(") && !Has(end, "Wait("));
    // ALN-XALW6H: the flush is timed and its cost reaches the policy and the readbacks line.
    CHECK(end.find("scheduler.Flush();") < end.find("early_submit.OnFlushed(spent);") &&
          Has(end, "counters.early_submit_ns.fetch_add(spent"));
    CHECK(Has(Function(raster, "void Rasterizer::OnSubmit("),
              "counters.early_submit_limited.store(early_submit.GetStats().budget_limited"));
    const std::string submit = Function(raster, "void Rasterizer::OnSubmit(");
    CHECK(submit.find("DrainDrawPipe();") < submit.find("early_submit.EndGuestSubmission("));
    CHECK(Has(toggles, "EarlySubmit = 1ull << 53"));
    const std::string early = ReadSource("gpu/shim/aln_early_submit.h");
    CHECK(Has(early, "MaxFlushesPerSubmission") && Has(early, "flushes_this_submission_") &&
          Has(early, "flushed_since_end_") && Has(early, "BudgetDivisor"));

    // The CLANG64 include-order correction stays.
    CHECK(Has(cmake, "cmake_path(NORMAL_PATH dir OUTPUT_VARIABLE norm_dir)"));
    CHECK(Has(cmake, "if (NOT norm_dir IN_LIST CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES)"));
}

} // namespace

int main() {
    TestOneRunOneWait();
    TestAdjacentGpuRangesShareOneCopy();
    TestAdjacentRangesInDifferentRunsDoNotMerge();
    TestRepeatedAndOverlappingRequests();
    TestSeveralArenasOneWait();
    TestMigrationDuringWait();
    TestStagingLayout();
    TestEarlySubmitNeedsReadbackWaits();
    TestEarlySubmitThresholds();
    TestEarlySubmitArmingAcrossSubmissions();
    TestEarlySubmitRateIsBounded();
    TestEarlySubmitRepeatsWithinSubmission();
    TestEarlySubmitNeverEmpty();
    TestEarlySubmitLimit();
    TestEarlySubmitClockOverheadInHeavyScenes();
    TestEarlySubmitBudgetInCpuBoundScene();
    TestEarlySubmitBudgetKeepsLongWaits();
    TestEarlySubmitBudgetPerGuestSubmission();
    TestReadbackLine();
    TestWaitMaximumIsExact();
    TestSources();
    std::printf("gpu readback tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
