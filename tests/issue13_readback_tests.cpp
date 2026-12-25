// Issue #13: the copies of GPU data made ahead of guest writes and the guest writes kept until the GPU's memory gets them.
// Order, limits, what two threads do at the worst moment, and the lines a player's log has about it.
#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <thread>

#include "issue13_machine.h"

using namespace Issue13;

namespace {

constexpr u64 Page = 0x1000;
constexpr u64 Border = 0x100000; // between two arenas and two tracked regions, in the middle of the world

const Scenario Scenarios[] = {
    {"two copies under way and only the first one done",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Submit();
         w.GpuWrite(0x4000, Pattern(64, 2));
         w.Submit();
         w.RunGpu(1);
         w.Poll();
         w.SyncRead(0x3000, 64);
         w.SyncRead(0x4000, 64);
     }},
    {"a copy that lands after the next one was made",
     [](World& w) {
         w.GpuRead(0x0, 0x10000);
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Submit();
         w.RunGpu();
         w.GpuWrite(0x4000, Pattern(64, 2));
         w.Submit();
         w.RunGpu();
         w.Poll();
         w.SyncRead(0x3000, 64);
         w.SyncRead(0x4000, 64);
     }},
    {"a guest read of the newer of two copies",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Submit();
         w.GpuWrite(0x4000, Pattern(64, 2));
         w.Submit();
         w.SyncRead(0x4000, 64);
     }},
    {"the GPU writes into the middle of bytes being copied",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(256, 1));
         w.Submit();
         w.GpuWrite(0x3040, Pattern(64, 2));
         w.Submit();
         w.RunGpu(1);
         w.Poll();
         w.SyncRead(0x3000, 256);
     }},
    {"the GPU writes over the ends of bytes being copied",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(256, 1));
         w.GpuWrite(0x3200, Pattern(256, 2));
         w.Submit();
         w.GpuWrite(0x30C0, Pattern(0x180, 3));
         w.Store(0x3080, Pattern(8, 4));
         w.GpuWrite(0x2FC0, Pattern(0x80, 5));
         w.Submit();
         w.RunGpu(1);
         w.Poll();
         w.GpuRead(0x3000, Page);
         w.SyncRead(0x2F00, 0x500);
     }},
    {"two guest memcpys over the same bytes",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(256, 1));
         w.Submit();
         w.Bulk(0x3020, Pattern(64, 2));
         w.Bulk(0x3020, Pattern(64, 3));
         w.GpuRead(0x3000, 256);
     }},
    {"a guest memcpy that ends in a page with GPU data",
     [](World& w) {
         w.GpuRead(0x0, 0x10000);
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         w.Bulk(0x3FE0, Pattern(64, 2));
         w.GpuRead(0x3F00, 0x200);
     }},
    {"the GPU takes over a page in the middle of a guest memcpy",
     [](World& w) {
         w.GpuRead(0x0, 0x10000);
         w.GpuWrite(0x3000, Pattern(64, 1));
         if (w.options.hot) { // elsewhere the GPU command thread itself writes for the guest
             w.memory.before_write = [&w] { w.GpuWrite(0x4100, Pattern(16, 2)); w.scheduler.WaitHostCopies(); };
         }
         w.Bulk(0x3FE0, Pattern(64, 3));
         w.GpuRead(0x3F00, 0x200);
     }},
    {"the arena is replaced while a kept guest memcpy goes to the GPU",
     [](World& w) {
         w.GpuWrite(Border - Page, Pattern(64, 1));
         w.Submit();
         w.Bulk(Border - Page + 0x100, Pattern(64, 2));
         w.staging_pool.on_request = [&w] { w.renderer->Obtain(w.At(Border - 0x4000), 0x8000, false); };
         w.GpuRead(Border - Page, 0x200);
     },
     {.sparse = false, .hot = true}},
    {"the arena is replaced while GPU data is copied",
     [](World& w) {
         w.GpuWrite(Border - Page, Pattern(64, 1));
         w.GpuWrite(Border, Pattern(64, 2));
         w.staging_pool.on_request = [&w] { w.renderer->Obtain(w.At(Border - 0x4000), 0x8000, false); };
         w.Submit();
         w.GpuWrite(Border + 0x20, Pattern(16, 3));
         w.Store(Border - Page + 0x10, Pattern(8, 4));
         w.SyncRead(Border, 64);
     }},
    {"a guest memcpy kept while its memory is unmapped",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         w.Bulk(0x4040, Pattern(64, 2));
         w.Remap(0x4000, Page, 3);
         w.GpuRead(0x4000, Page);
         w.GpuWrite(0x4000, Pattern(64, 4));
         w.Bulk(0x4040, Pattern(64, 5));
     }},
    {"a guest thread stores to a page of its own during a wait",
     [](World& w) {
         w.GpuRead(0x0, 0x10000);
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         w.while_waiting = [&w] { w.Store(0x6000, Pattern(64, 2)); };
         w.Store(0x4040, Pattern(8, 3));
         w.GpuRead(0x4000, 3 * Page);
         w.while_waiting = nullptr;
     }},
    {"early submissions inside a frame",
     [](World& w) {
         for (u32 i = 0; i < 20; ++i) {
             w.GpuWrite(0x4000 + 0x80 * i, Pattern(64, i));
             w.SubmitEarly();
             w.Bulk(0x4040 + 0x80 * i, Pattern(64, i + 30));
             w.RunGpu(i % 2);
             if (i % 5 == 4) {
                 w.Submit();
                 w.Store(0x4010 + 0x80 * i, Pattern(8, i + 60));
             }
         }
         w.GpuRead(0x4000, 2 * Page);
     }},
    {"a write fault on the GPU command thread",
     [](World& w) {
         w.GpuRead(0x0, 0x10000);
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.DmaFill(0x5000, 7, 256);
         w.DmaCopy(0x6000, 0x3000, 64);
         w.DmaFill(0x3020, 9, 64);
         w.GpuRead(0x3000, 4 * Page);
     }},
    {"more copies under way than are kept",
     [](World& w) {
         for (u32 i = 0; i < 80; ++i) {
             w.GpuWrite(0x4000 + 64 * i, Pattern(64, i));
             w.Submit();
         }
         w.Store(0x4010, Pattern(8, 90));
         w.Bulk(0x5010, Pattern(8, 91));
         w.SyncRead(0x4000, 2 * Page);
     }},
    {"more guest memcpys than are kept",
     [](World& w) {
         for (u32 i = 0; i < 17; ++i) {
             w.GpuWrite(0x2000 * i, Pattern(64, i));
         }
         w.Submit();
         for (u32 i = 0; i < 70; ++i) {
             w.Bulk(0x40, Pattern(0xFF00, i));
         }
         w.GpuRead(0x0, 0x22000);
     }},
    {"a guest memcpy too big to be kept",
     [](World& w) {
         for (u32 i = 0; i < 40; ++i) {
             w.GpuWrite(0x1000 * i, Pattern(64, i));
         }
         w.Submit();
         w.Bulk(0x40, Pattern(0x18000, 50));
         w.GpuRead(0x0, 0x28000);
     }},
    {"a buffer too big to be copied ahead",
     [](World& w) {
         for (u32 i = 0; i < 3; ++i) {
             w.GpuWrite(0x4000, Pattern(0x30000, i));
             w.Submit();
             w.Store(0x8000, Pattern(8, i + 10));
             w.Bulk(0x9000, Pattern(64, i + 20));
             w.GpuRead(0x4000, 0x30000);
         }
     }},
    {"copies stop when no guest write needs them and start again",
     [](World& w) {
         for (u32 i = 0; i < 260; ++i) {
             w.GpuWrite(0x4000, Pattern(64, i));
             w.Submit();
             w.RunGpu();
         }
         const Count before = w.count;
         for (u32 i = 0; i < 20; ++i) {
             w.GpuWrite(0x4000, Pattern(64, i));
             w.Submit();
             w.RunGpu();
         }
         w.Expect(w.count.readbacks == before.readbacks, "copies nobody needs are still made");
         w.Store(0x4040, Pattern(8, 1));
         w.GpuWrite(0x4000, Pattern(64, 2));
         w.Submit();
         w.Bulk(0x4048, Pattern(8, 3));
     }},
    {"the device is lost while a guest write waits",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         w.while_waiting = [&w] { w.device_lost = true; };
         w.Store(0x4040, Pattern(8, 2));
         w.Bulk(0x4080, Pattern(64, 3));
         w.GpuWrite(0x4000, Pattern(64, 4));
         w.Submit();
         w.Store(0x4048, Pattern(8, 5));
         w.device_lost = true;
     }},
};

const CounterProof Proofs[] = {
    {"upload-into-a-replaced-arena", "the arena is replaced while a kept guest memcpy goes to the GPU", "the GPU reads"},
    {"copy-lands-before-the-gpu-made-it", "two copies under way and only the first one done", "at 0x4000"},
    {"copy-read-without-invalidating", "two copies under way and only the first one done", "the guest reads 0xdd"},
    {"staging-given-back-too-early", "a copy that lands after the next one was made", "at 0x3000"},
    {"copies-of-two-submissions-mixed-up", "two copies under way and only the first one done", "at 0x4000"},
    {"wait-for-an-older-submission", "a guest read of the newer of two copies", "at 0x4000"},
    {"rest-of-a-cut-copy-takes-its-first-bytes", "the GPU writes into the middle of bytes being copied", "at 0x3080"},
    {"cut-copy-keeps-its-length", "the GPU writes into the middle of bytes being copied", "at 0x3040"},
    {"guest-writes-applied-in-reverse", "two guest memcpys over the same bytes", "at 0x3020"},
    {"crossing-write-takes-its-first-bytes", "a guest memcpy that ends in a page with GPU data", "at 0x4000"},
    {"pages-marked-before-the-bytes-are-there", "the GPU takes over a page in the middle of a guest memcpy", "at 0x4000"},
};

const Options Worlds[] = {
    {.sparse = true, .ahead = false},  {.sparse = true, .ahead = true},  {.sparse = true, .ahead = true, .hot = true},
    {.sparse = false, .ahead = false}, {.sparse = false, .ahead = true}, {.sparse = false, .ahead = true, .hot = true},
};

// GPU-modified ranges and what becomes of them, without memory behind them.
struct Ranges {
    std::map<VAddr, VAddr> gpu;
    u64 tick = 1;
    int staging = 0;
    int released = 0;
    u64 recorded = 0;
    std::vector<std::pair<VAddr, VAddr>> clean;

    void ForEachGpuRange(VAddr start, VAddr end, auto&& f) const {
        for (const auto& [from, to] : gpu) {
            if (from < end && to > start) {
                f(std::max(start, from), std::min(end, to));
            }
        }
    }
    bool HasGpuRange(VAddr at, u64 size) const {
        return std::ranges::any_of(gpu, [&](const auto& range) { return range.first < at + size && range.second > at; });
    }
    int Request(u64) {
        return ++staging;
    }
    bool Record(VAddr, int, auto copies) {
        recorded += copies.size();
        return true;
    }
    u64 Tick() const {
        return tick;
    }
    void Invalidate(int) {}
    void WriteBack(VAddr at, int, u64, u64) {
        gpu.erase(at);
    }
    void Clean(VAddr at, u64 size) {
        clean.push_back({at, at + size});
    }
    void Release(int) {
        ++released;
    }
};
using Ahead = VideoCore::ReadbackAhead<int>;

void TestLimits() {
    constexpr VAddr Base = u64{1} << 36;
    {
        // One range a submission, and the GPU never finishes one.
        auto ahead = std::make_unique<Ahead>();
        Ranges ranges;
        CHECK(ahead->MakeHot(Base));
        for (u32 i = 0; i < 100; ++i) {
            ranges.gpu[Base + 256 * i] = Base + 256 * i + 64;
            ahead->NoteGpuWrite(Base + 256 * i, 64);
            ahead->Capture(ranges);
            ++ranges.tick;
        }
        CHECK(ahead->BatchesInFlight() == Ahead::MaxInFlight && ranges.recorded == Ahead::MaxInFlight);
        CHECK(ahead->HasDirty());
        CHECK(!ahead->RequiredTick(Base, Base + Ahead::WindowBytes, ranges));
        ahead->Land(1, ranges);
        ahead->Capture(ranges);
        CHECK(ahead->BatchesInFlight() == Ahead::MaxInFlight && ahead->LivePieces() == 99);
        CHECK(ahead->RequiredTick(Base, Base + Ahead::WindowBytes, ranges) == ranges.tick);
        ahead->Land(ranges.tick, ranges);
        CHECK(!ahead->InFlight() && ahead->LivePieces() == 0 && ranges.gpu.empty());
        CHECK(ranges.released == ranges.staging);
    }
    {
        // Ten windows of 120 KiB: a capture takes up to 1 MiB, the rest follows with the next one.
        auto ahead = std::make_unique<Ahead>();
        Ranges ranges;
        for (u64 i = 0; i < 10; ++i) {
            const VAddr window = Base + i * Ahead::WindowBytes;
            CHECK(ahead->MakeHot(window));
            ranges.gpu[window] = window + 120_KB;
            ahead->NoteGpuWrite(window, 120_KB);
        }
        ahead->Capture(ranges, Base + 9 * Ahead::WindowBytes);
        CHECK(ranges.recorded == 8 && ahead->HasDirty());
        CHECK(ahead->RequiredTick(Base + 9 * Ahead::WindowBytes, Base + 10 * Ahead::WindowBytes, ranges) == 1);
        ahead->Capture(ranges);
        CHECK(ranges.recorded == 10 && !ahead->HasDirty());
        CHECK(ahead->GetStats().captured_bytes == 10 * 120_KB);
    }
    {
        // 18000 ranges of 16 bytes: the pieces held have a limit too.
        auto ahead = std::make_unique<Ahead>();
        Ranges ranges;
        for (u64 i = 0; i < 12; ++i) {
            const VAddr window = Base + i * Ahead::WindowBytes;
            CHECK(ahead->MakeHot(window));
            ahead->NoteGpuWrite(window, 100_KB);
            for (u64 range = 0; range < 1500; ++range) {
                ranges.gpu[window + 32 * range] = window + 32 * range + 16;
            }
        }
        for (u32 i = 0; i < 4; ++i) {
            ahead->Capture(ranges);
            CHECK(ahead->LivePieces() == 15000 && ahead->HasDirty());
        }
        ahead->Land(1, ranges);
        ahead->Capture(ranges);
        CHECK(ahead->LivePieces() == 3000 && !ahead->HasDirty());
        ahead->Land(1, ranges);
        CHECK(ahead->LivePieces() == 0 && ranges.gpu.empty());
    }
    {
        // Two windows with the same place in the table: the second one has to wait until the first is out of use.
        auto ahead = std::make_unique<Ahead>();
        Ranges ranges;
        const VAddr other = Base + Ahead::Slots * Ahead::WindowBytes;
        CHECK(ahead->MakeHot(Base) && !ahead->MakeHot(other));
        CHECK(ahead->IsHot(Base) && !ahead->IsHot(other));
        ranges.gpu[Base] = Base + 64;
        ahead->NoteGpuWrite(Base, 64);
        ahead->Capture(ranges);
        for (u64 i = 0; i < Ahead::IdleSubmissions; ++i) {
            ahead->EndSubmission();
        }
        CHECK(ahead->MakeHot(other) && !ahead->IsHot(Base));
        ahead->Land(1, ranges);
        CHECK(ranges.gpu.empty() && ranges.clean == (std::vector{std::pair{Base, VAddr(Base + Page)}}));
    }
    {
        auto ahead = std::make_unique<Ahead>();
        ahead->NoteGpuWrite(~u64{0} - 10, 100);
        ahead->Drop(~u64{0} - 10, 100);
        ahead->NoteGpuWrite(Base, 0);
        ahead->Drop(Base, 0);
        CHECK(!ahead->HasDirty() && ahead->LivePieces() == 0);
    }
    {
        VideoCore::DeferredGuestWrites writes;
        const std::vector<u8> big(VideoCore::DeferredGuestWrites::MaxBytes + 1);
        const auto refuse = [](VAddr, std::span<const u8>) { return true; };
        const auto gpu_pages = [](VAddr at, u64 size) {
            return std::vector{VideoCore::GuestWriteThrough::Run{at, size, true}};
        };
        CHECK(!writes.Write(Base, {}, refuse, gpu_pages));
        CHECK(!writes.Write(Base, big, refuse, gpu_pages));
        u32 kept = 0;
        while (kept < 5000 && writes.Write(Base + kept, std::span{big}.first(16), refuse, gpu_pages)) {
            ++kept;
        }
        CHECK(kept == VideoCore::DeferredGuestWrites::MaxPendingWrites && writes.Pending());
        VAddr next = Base;
        const auto held = writes.Hold();
        writes.Apply([&](VAddr at, std::span<const u8> bytes) { next += at == next && bytes.size() == 16; });
        CHECK(next == Base + kept && !writes.Pending());
    }
}

// The renderer's thread and two guest threads write their own bytes of the same pages, on both sides of an arena's end.
void TestThreads(bool sparse) {
    constexpr u32 Rounds = 3000;
    constexpr u32 Pages = 8;
    World world{Production, {.sparse = sparse, .threads = true, .lag = 1}};
    const auto page = [](u32 i) { return Border - Pages / 2 * Page + i * 5 % Pages * Page; };
    const auto guest = [&](u64 own, u32 seed) {
        for (u32 i = 0; i < Rounds && world.Seen().empty(); ++i) {
            const u64 at = page(i + seed) + own + i % 60 * 16;
            if (i % 4 == 0) {
                world.Store(at, Pattern(16, i + seed));
            } else {
                world.Bulk(at, Pattern(16 + i % 32, i + seed));
            }
        }
    };
    std::thread first{guest, 0x400, 1};
    std::thread second{guest, 0x800, 2};
    for (u32 i = 0; i < Rounds; ++i) {
        world.GpuWrite(page(i) + i % 60 * 16, Pattern(32, i));
        if (i % 16 == 15) {
            world.Submit();
        }
    }
    first.join();
    second.join();
    world.Settle();
    CHECK_SEEN(world.Seen().empty(), world.Seen());
    CHECK(world.count.guest_writes == 2 * Rounds);
}

void TestCounters() {
    auto& counters = AlnWriteThroughStats::counters;
    const auto before = AlnWriteThroughStats::Take(counters);
    World world{Production};
    world.GpuWrite(0x3000, Pattern(64, 1));
    world.Submit();
    world.Store(0x3800, Pattern(8, 2)); // the first one makes the window worth copying
    for (u32 i = 0; i < 10; ++i) {
        world.GpuWrite(0x3000, Pattern(64, i));
        world.Submit();
        world.Bulk(0x3840, Pattern(32, i));
        world.RunGpu();
        world.Poll();
        world.Store(0x3800, Pattern(8, i));
    }
    world.GpuWrite(0x3000, Pattern(64, 20));
    world.Submit();
    world.Store(0x3800, Pattern(8, 21));
    world.Settle();
    CHECK_SEEN(world.Seen().empty(), world.Seen());
    const auto seen = AlnWriteThroughStats::Since(AlnWriteThroughStats::Take(counters), before);
    CHECK_SEEN(seen.deferred_writes == 10 && seen.deferred_write_bytes == 320, std::to_string(seen.deferred_writes));
    CHECK_SEEN(seen.avoided_waits == 10, std::to_string(seen.avoided_waits));
    CHECK_SEEN(seen.shared_waits == 1, std::to_string(seen.shared_waits));
    CHECK_SEEN(seen.write_fault_downloads == 2 && seen.ahead_fallbacks == 0, std::to_string(seen.write_fault_downloads));
    CHECK_SEEN(seen.write_faults == world.count.faults, std::to_string(seen.write_faults));
    CHECK_SEEN(seen.captured_bytes == seen.landed_bytes + seen.superseded_bytes, std::to_string(seen.captured_bytes));
    CHECK(counters.live_ranges.load() == 0);
}

void TestLogLines() {
    using namespace std::chrono_literals;
    AlnWriteThroughStats::Counters counters;
    AlnWriteThroughStats::Reporter reporter;
    const AlnWriteThroughStats::Reporter::Clock::time_point start{};
    CHECK(reporter.Poll(start, false, counters).empty());
    std::vector<std::string> lines;
    for (u32 period = 1; period <= 6; ++period) {
        const bool slow = period == 3;
        counters.write_faults += 500;
        counters.avoided_waits += 450;
        counters.downloads += 50;
        counters.write_fault_downloads += 50;
        counters.download_waits += slow ? 40 : 2;
        counters.download_ns += 1'500'000;
        AlnWriteThroughStats::AddWait(counters, slow ? 9'000'000 : 100'000);
        counters.deferred_writes += 3000;
        counters.live_ranges = 7;
        lines = reporter.Poll(start + period * 10s, false, counters);
        CHECK(lines.empty() == (period < 6));
    }
    CHECK_SEEN(lines.size() == 3, std::to_string(lines.size()));
    if (lines.size() == 3) {
        const std::string& line = lines[2];
        for (const char* part :
             {"GPU readback-ahead, last 60 s: 2700 write faults without a wait", "18000 guest writes not waiting",
              "7 ranges held", "worst 10 s: 40 waits, 9.0 ms, 500 write faults",
              "3.0 us per write fault (first minute 3.0 us)"}) {
            CHECK_SEEN(line.find(part) != std::string::npos, line);
        }
        CHECK(line.size() < 700);
    }
    CHECK(reporter.Poll(start + 120s, false, counters).empty());
}

std::string ReadSource(const char* path) {
    std::ifstream file{std::string{ALN_SOURCE_DIR "/"} + path, std::ios::binary};
    std::string text{std::istreambuf_iterator<char>{file}, {}};
    std::erase(text, '\r');
    return text;
}

// The calls the machine makes in its own words (issue13_buffer_cache.inc), where the renderer makes them.
void TestCallOrder() {
    const std::string source = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp");
    const auto in_order = [&](const char* function, std::initializer_list<const char*> calls) {
        const auto begin = source.find(std::string{"\n"} + function);
        const auto end = source.find("\n}\n", begin);
        if (begin == std::string::npos || end == std::string::npos) {
            return false;
        }
        auto at = begin;
        for (const char* call : calls) {
            at = source.find(call, at + 1);
            if (at >= end) {
                return false;
            }
        }
        return true;
    };
    CHECK(in_order("void Rasterizer::OnSubmit() {",
                   {"buffer_cache.MirrorDispatchArgs();", "buffer_cache.EndReadbackSubmission();", "runtime.TickFrame();",
                    "buffer_cache.RetireMigratedArenas();"}));
    CHECK(in_order("void Rasterizer::EndRecordedCommand() {",
                   {"scheduler.KickRecording();", "buffer_cache.PollReadbacks();", "early_submit.OnCommand(",
                    "buffer_cache.CaptureReadbacks();", "scheduler.Flush();"}));
    CHECK(ReadSource("gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp").find("waitIdle") == std::string::npos);
    // Its interval sets lose ranges with libc++ 22 (range_set.h).
    for (const char* path : {"buffer_cache/range_set.h", "buffer_cache/buffer_cache.h", "buffer_cache/fault_manager.h",
                             "renderer_vulkan/vk_rasterizer.h", "renderer_vulkan/vk_rasterizer.cpp"}) {
        const std::string text = ReadSource((std::string{"gpu/shadps4/video_core/"} + path).c_str());
        CHECK_SEEN(!text.empty() && text.find("boost::icl") == std::string::npos, path);
    }
}

std::string Describe(const Options& options) {
    return std::string{options.sparse ? "sparse" : "fully resident"} + " arenas, " +
           (options.ahead ? "copies made ahead" : "the way before issue #13") +
           (options.hot ? " in windows guest writes used before" : "");
}

} // namespace

int main() {
    for (const Options& options : Worlds) {
        for (const Scenario& scenario : Scenarios) {
            const CheckedInput input{std::string{scenario.text} + ", " + Describe(options)};
            const std::string wrong = Play(Production, scenario, options);
            CHECK_SEEN(wrong.empty(), wrong);
        }
    }
    TestLimits();
    TestThreads(true);
    TestThreads(false);
    TestCounters();
    TestLogLines();
    TestCallOrder();
    CheckMutants(Scenarios, Proofs);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
