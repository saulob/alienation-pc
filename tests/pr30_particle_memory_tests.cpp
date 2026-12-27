// Effects whose counters have pages of their own and whose new buffers do not wait, through the renderer's own buffer cache
// (issue13_machine.h) and the game's allocation code (effect_counts_image.h): what new buffers may never lose, and what it
// costs beside the versions before. Everything is counted without a GPU; the lines that begin with REPORT are the tables of
// the report.
#include <algorithm>
#include <chrono>
#include <deque>
#include <string>
#include <thread>

#include "aln_effect_counts.h"
#include "effect_counts_image.h"
#include "issue13_machine.h"

using namespace Issue13;

const EffectCountsModule Hooks{"production", &effect_counts_locate, &effect_counts_install, &effect_counts_allocate,
                               &AlnEffectCounts::Wanted};

namespace {

constexpr u64 Page = 0x1000;
constexpr u64 Window = 0x80000;

// ---- what may never be lost

bool Holds(const World& w, u64 at, u8 value, u64 size) {
    const u8* const bytes = reinterpret_cast<const u8*>(w.At(at));
    return std::all_of(bytes, bytes + size, [&](u8 byte) { return byte == value; });
}

const Scenario Scenarios[] = {
    {"a new buffer beside GPU data waits for nothing",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         const Count before = w.count;
         w.Fill(0x4100, Pattern(0x300, 2));
         w.Fill(0x4800, Pattern(0x12000, 3));
         w.Clear(0x20800, 0x900);
         w.ZeroCounter(0x4040);
         w.Expect(w.count.blocked == before.blocked, "a new buffer waits for the GPU");
         w.Expect(w.count.faults == before.faults, "a new buffer faults");
     }},
    {"the GPU finds what the game put in a new buffer",
     [](World& w) {
         for (const u64 size : {u64{8}, u64{48}, u64{0x1800}, u64{0x12000}, u64{0x28000}}) {
             w.GpuWrite(0x4000, Pattern(0x2000, 1));
             w.Submit();
             w.Fill(0x4010, Pattern(size, u32(size)));
             w.GpuRead(0x4000, Page);
             w.GpuRead(0x4000, size + 0x40);
             w.Submit();
         }
     }},
    {"a copy under way does not land on a new buffer",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.GpuWrite(0x8000, Pattern(64, 2));
         w.Submit();
         w.Fill(0x4010, Pattern(0x12000, 3));
         w.RunGpu();
         w.Poll();
         w.CheckGuest();
     }},
    {"arguments under way do not land on a new buffer",
     [](World& w) {
         w.GpuWriteArgs(0x4000, {7, 1, 1});
         w.Submit();
         w.Fill(0x4000, Pattern(48, 3));
         w.RunGpu();
         w.RunPriorityOperations();
         w.CheckGuest();
     },
     {.hot = false}},
    {"GPU data beside a new buffer stays",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.GpuWrite(0x5800, Pattern(64, 2));
         w.Fill(0x4040, Pattern(0x17c0, 3));
         w.GpuRead(0x4000, 0x2000);
         w.SyncRead(0x4000, 0x2000);
     },
     {.hot = false}},
    {"a new buffer is newer than the guest writes before it",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         w.Bulk(0x4a00, Pattern(48, 2));
         w.Fill(0x4900, Pattern(0x12000, 3));
         w.GpuRead(0x4000, 0x13000);
         w.Submit();
         w.Bulk(0x4a00, Pattern(48, 4));
     }},
    {"arguments come back once",
     [](World& w) {
         w.GpuWriteArgs(0x4000, {3, 1, 1});
         const Count before = w.count;
         w.Submit();
         w.RunGpu();
         w.RunPriorityOperations();
         w.Expect(w.count.readbacks == before.readbacks + 1, "arguments are copied back twice");
         w.Expect(w.Peek(0x4000) == 3, "the game does not see the arguments");
     },
     {.hot = false}},
    {"arguments of one frame are not those of the next",
     [](World& w) {
         w.GpuWriteArgs(0x4000, {11, 1, 1});
         w.Submit();
         w.RunGpu();
         w.GpuWriteArgs(0x8000, {22, 1, 1});
         w.Submit();
         w.RunGpu();
         w.RunPriorityOperations();
         w.Expect(w.Peek(0x4000) == 11 && w.Peek(0x8000) == 22,
                  "the game sees " + std::to_string(w.Peek(0x4000)) + " and " + std::to_string(w.Peek(0x8000)) + " particles");
     },
     {.hot = false}},
    {"what the renderer refuses the game writes itself",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         w.memory.refuse_next = true;
         w.Fill(0x4000, Pattern(0x12000, 2));
         w.memory.refuse_next = true;
         w.Clear(0x30000, 0x3000);
         w.ZeroCounter(0x4200);
     }},
    {"new buffers before and after GPU copies",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(0x100, 1));
         w.DmaCopy(0x6000, 0x4000, 0x100);
         w.Fill(0x4000, Pattern(0x100, 2));
         w.DmaFill(0x6080, 0x55, 0x80);
         w.Clear(0x6000, 0x80);
         w.DmaCopy(0x9000, 0x6000, 0x100);
         w.Submit();
         w.Fill(0x9000, Pattern(0x40, 3));
         w.ZeroCounter(0x9080);
         w.GpuRead(0x4000, 0x6000);
     }},
    {"an address used again holds only the new buffer",
     [](World& w) {
         for (u32 i = 0; i < 40; ++i) {
             w.ZeroCounter(0x4000);
             w.GpuAdd(0x4000, i + 1);
             w.GpuWriteArgs(0x5000 + i % 2 * 48, {i, 1, 1});
             w.Submit();
             if (i % 3 == 0) {
                 w.RunGpu(1);
             }
             w.Fill(0x5000 + i % 2 * 48, Pattern(48, i));
             w.Clear(0x6000, 0x1000 + i * 64);
             if (i % 7 == 0) {
                 w.Poll();
                 w.RunPriorityOperations();
             }
         }
         w.Expect(Holds(w, 0x6000, 0, 0x1000), "a cleared buffer holds old bytes");
     }},
    {"new buffers across a window border",
     [](World& w) {
         w.GpuWrite(Window - 64, Pattern(128, 1));
         w.Submit();
         w.Fill(Window - 0x20, Pattern(0x40, 2));
         w.Fill(2 * Window - 0x4000, Pattern(0x8000, 3));
         w.GpuRead(Window - Page, 2 * Page);
     }},
};

const CounterProof Proofs[] = {
    {"new-buffer-waits-again", "a new buffer beside GPU data waits for nothing", "a new buffer waits for the GPU"},
    {"new-buffer-never-uploaded", "the GPU finds what the game put in a new buffer", "the GPU reads"},
    {"late-copy-over-a-new-buffer", "a copy under way does not land on a new buffer", "the guest has"},
    {"old-arguments-over-a-new-buffer", "arguments under way do not land on a new buffer", "the guest has"},
    {"new-buffer-takes-its-neighbours-data", "GPU data beside a new buffer stays", "wrong bytes"},
    {"guest-writes-forgotten-by-a-new-buffer", "a new buffer is newer than the guest writes before it", "wrong bytes"},
    {"arguments-copied-twice", "arguments come back once", "arguments are copied back twice"},
    {"arguments-staging-reused-too-early", "arguments of one frame are not those of the next", "the game sees"},
};

void TestScenarios() {
    for (const Scenario& scenario : Scenarios) {
        for (const bool sparse : {true, false}) {
            for (const bool hot : {true, false}) {
                Options options = scenario.options;
                options.sparse = sparse;
                options.hot = hot && scenario.options.hot;
                const CheckedInput input{std::string{sparse ? "sparse" : "resident"} + (options.hot ? ", used windows" : "")};
                CheckProperty(scenario.text, [&] { return Play(Production, scenario, options); });
            }
        }
    }
}

/// Guest threads fill new buffers beside each other's while the GPU goes on.
void TestThreads() {
    for (u32 round = 0; round < 4; ++round) {
        World w{Production, {.hot = false, .threads = true, .bytes = 4_MB, .lag = 1}};
        std::atomic<bool> stop{false};
        const auto fill = [&](u32 thread) {
            for (u32 i = 0; i < 400; ++i) {
                const u64 slot = (i * 13 + round) % 64;
                const u64 at = slot * 0x4000 + thread * 0x1000 - thread * 0x40;
                w.Fill(at, Pattern(0x400 + thread * 0x100, i));
                w.Clear(at + 0x800, 0x100);
                w.ZeroCounter(at + 0x900);
            }
        };
        std::thread gpu{[&] {
            for (u32 i = 0; !stop; ++i) {
                w.GpuWrite(2_MB + i % 64 * 0x1000, Pattern(64, i));
                w.GpuAdd(3_MB + i % 32 * 0x1000, 1);
                w.Submit();
            }
        }};
        std::vector<std::thread> guests;
        for (const u32 thread : {1u, 2u, 3u}) {
            guests.emplace_back(fill, thread);
        }
        for (std::thread& guest : guests) {
            guest.join();
        }
        stop = true;
        gpu.join();
        w.Settle();
        CHECK_SEEN(w.Seen().empty(), w.Seen());
    }
}

// ---- the versions compared

struct Version {
    const char* name;
    const char* text;
    bool ahead;        ///< readback-ahead and deferred guest writes
    bool mirror;       ///< the arguments of indirect dispatches come back
    bool fill;         ///< new buffers are written through the renderer
    bool clear;        ///< and cleared ones
    bool counters;     ///< a page for each counter
    enum { AsAsked, GpuFilled, WholeHeap } buffers;
    bool own_limits;   ///< through src/effect_counts.cpp; otherwise rounded up without a limit
    bool counts_again; ///< the counters are copied back once more
};
constexpr Version Versions[] = {
    {"A", "version 0.3.0", false, false, false, false, false, Version::AsAsked, false, false},
    {"B", "before PR #30", true, true, false, false, false, Version::AsAsked, false, false},
    {"C", "PR #30 as proposed", true, true, true, false, true, Version::WholeHeap, false, true},
    {"D", "integrated", true, true, true, true, true, Version::AsAsked, true, false},
    {"D+", "D with pages for the buffers the GPU fills", true, true, true, true, true, Version::GpuFilled, true, false},
};
constexpr std::size_t VersionCount = std::size(Versions), Integrated = 3;

struct Load {
    const char* name;
    u32 live;               ///< effects there before the first frame
    u32 spawn_every;        ///< frames between new effects; 0 for none
    u32 spawn;              ///< new effects then
    u32 life;               ///< frames; 0 for ever
    u32 particles;          ///< bytes the GPU keeps for each effect
    u32 constants;          ///< bytes the game writes for each effect and frame
    u32 vertices = 0;       ///< bytes of a buffer the game fills anew each frame
    u32 lag = 1;            ///< submissions the GPU is behind; 9 for a changing number
    u32 free_after = 2;     ///< frames until the memory of an ended effect is given back
    bool random = false;    ///< other sizes each time
    u32 stores = 4;         ///< one constant update in so many is a plain store
    u32 frames = 180;
};
constexpr Load Loads[] = {
    {"few effects", 6, 30, 1, 90, 0x1000, 96},
    {"many effects", 80, 1, 1, 80, 0x1000, 96},
    {"intense combat", 40, 1, 3, 14, 0x1800, 160},
    {"pickups one after the other", 12, 2, 1, 40, 0x800, 64},
    {"explosions", 8, 30, 12, 25, 0x6000, 192},
    {"smoke", 24, 10, 1, 240, 0xC000, 128},
    {"trails and beams", 20, 2, 1, 24, 0x800, 96, 0x600},
    {"counters only", 48, 0, 0, 0, 64, 16},
    {"small buffers", 40, 1, 1, 40, 128, 32},
    {"large buffers", 10, 6, 1, 60, 0x20000, 256},
    {"random sizes", 30, 1, 1, 30, 0x1000, 96, 0, 1, 2, true},
    {"addresses used again at once", 20, 1, 4, 5, 0x800, 64, 0, 1, 0},
    {"GPU sometimes late", 40, 1, 1, 40, 0x1000, 96, 0, 9},
};

struct Effect {
    GameAllocation counter, args, particles, constants[3], vertices[3];
    u32 count = 0, seed = 0, born = 0, dies = 0, particle_bytes = 0;
    std::array<u32, 3> seen_args{};
    std::vector<u8> last_particles;
    std::vector<u8> last_constants[3];
};

struct Result {
    Count count;
    u64 frames = 0, spawned = 0, downloads = 0, staging = 0, heap_used = 0, heap_peak = 0, failed = 0, late_counts = 0;
    double fragmentation = 0, milliseconds = 0;
    u64 held = 0;
    std::string wrong;
};

GameCode& Code() {
    static GameCode code{&Hooks, SyntheticImage(), true};
    return code;
}

/// The effects of a scene: the game's CPU and GPU sides, memory from the game's two heaps inside the world.
class Scene {
public:
    static constexpr u64 WorldBytes = 24_MB, CpuBytes = 8_MB;

    Scene(const Version& version, const Load& load)
        : version{version}, load{load}, world{Production, {.ahead = version.ahead, .bytes = WorldBytes, .lag = load.lag == 9 ? 1 : load.lag}},
          cpu{world.At(0), CpuBytes}, gpu{world.At(CpuBytes), WorldBytes - CpuBytes} {
        // The hooks take the heap of the image they are installed in for the game's.
        cpu.table[2] = gpu.table[2] = Address(code.HeapAllocator());
        cpu.Take(64, 16), gpu.Take(64, 16);
        // Other data of the game's, with holes in it.
        std::vector<GameAllocation> holes;
        for (u32 i = 0; i < 400; ++i) {
            const auto other = cpu.Take(200 + random.Below(1800), 16), buffer = gpu.Take(300 + random.Below(3000), 16);
            if (i % 3 == 0) {
                holes.push_back(other), holes.push_back(buffer);
            }
        }
        for (const GameAllocation& hole : holes) {
            hole.heap->Give(hole);
        }
        for (u32 i = 0; i < load.live; ++i) {
            Spawn(load.life ? 1 + i * load.life / load.live : 0);
        }
        world.Submit();
        start = world.count;
        started = std::chrono::steady_clock::now();
        downloads = AlnWriteThroughStats::Take(AlnWriteThroughStats::counters).downloads;
    }

    void Frame() {
        for (std::size_t i = 0; i < effects.size();) {
            if (effects[i].dies == frame && effects[i].dies) {
                ended.push_back({frame + load.free_after, std::move(effects[i])});
                effects[i] = std::move(effects.back());
                effects.pop_back();
            } else {
                ++i;
            }
        }
        while (!ended.empty() && ended.front().first <= frame) {
            Free(ended.front().second);
            ended.pop_front();
        }
        if (load.spawn_every && frame % load.spawn_every == 0) {
            for (u32 i = 0; i < load.spawn; ++i) {
                Spawn(load.life);
            }
        }
        for (Effect& effect : effects) {
            Update(effect);
        }
        for (Effect& effect : effects) {
            Dispatch(effect);
        }
        if (version.counts_again) {
            CopyCountsAgain();
        }
        if (load.lag == 9 && frame % 5 == 0) {
            world.SubmitEarly();
        }
        world.Submit();
        ++frame;
        for (Effect& effect : effects) {
            // Two frames later at most, or an effect that ended is drawn and one that lives is not.
            late += version.mirror && frame - effect.born > 3 && world.Peek(Off(effect.args)) + 3 < effect.seen_args[0];
        }
        peak = std::max(peak, Used());
    }

    Result Finish() {
        Result result;
        Snapshot(result);
        world.Settle();
        for (const Effect& effect : effects) {
            Check(effect);
        }
        result.wrong = world.Seen();
        return result;
    }

    void Snapshot(Result& result) const {
        result.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        result.count = Since();
        result.downloads = AlnWriteThroughStats::Take(AlnWriteThroughStats::counters).downloads - downloads;
        result.frames = frame, result.spawned = spawned, result.failed = failed, result.late_counts = late;
        result.staging = world.staging_pool.Bytes(), result.heap_used = Used(), result.heap_peak = std::max(peak, Used());
        result.fragmentation = std::max(cpu.Now().Fragmentation(), gpu.Now().Fragmentation());
        result.held = world.renderer->Holding().gpu_ranges;
    }
    Count Since() const {
        Count c = world.count;
        c.blocked -= start.blocked, c.waits -= start.waits, c.faults -= start.faults, c.submissions -= start.submissions;
        c.readbacks -= start.readbacks, c.readback_bytes -= start.readback_bytes, c.upload_bytes -= start.upload_bytes;
        c.copies -= start.copies, c.round_trips -= start.round_trips, c.protections -= start.protections;
        c.guest_writes -= start.guest_writes, c.waited_work -= start.waited_work;
        return c;
    }

private:
    u64 Off(const GameAllocation& a) const {
        return a.address - world.At(0);
    }
    u64 Used() const {
        return WorldBytes - cpu.Now().left - gpu.Now().left;
    }

    GameAllocation Take(GameHeap& heap, u64 size, u32 alignment, bool own) {
        GameAllocation a;
        if (own && version.own_limits) {
            effect_counts_allocate(&a, &heap, size, alignment);
        } else {
            a = own ? heap.Take((size + Page - 1) / Page * Page, Page) : heap.Take(size, alignment);
        }
        failed += a.address == 0;
        return a;
    }

    void New(const GameAllocation& a, const std::vector<u8>& bytes) {
        version.fill ? world.Fill(Off(a), bytes) : world.Bulk(Off(a), bytes);
    }

    void Spawn(u32 life) {
        Effect e;
        e.seed = ++spawned, e.born = frame, e.dies = life ? frame + life : 0;
        e.particle_bytes = load.random ? 16 + 16 * sizes.Below(load.particles / 8) : load.particles;
        const bool gpu_buffers = version.buffers != Version::AsAsked;
        // In the order the game creates them: what the CPU writes, then the GPU's.
        for (auto& copy : e.constants) {
            copy = Take(cpu, load.constants, 16, false);
        }
        e.counter = Take(cpu, 8, 4, version.counters);
        e.args = Take(gpu, 48, 16, gpu_buffers);
        for (auto& copy : e.vertices) {
            if (load.vertices) {
                copy = Take(cpu, load.vertices, 16, false);
            }
        }
        e.particles = Take(gpu, e.particle_bytes, 16, gpu_buffers);
        // The game's static buffers lie between them; only the PR gave those pages of their own too.
        const auto neighbour = Take(gpu, 256, 16, version.buffers == Version::WholeHeap);
        New(neighbour, Pattern(256, e.seed));
        statics.push_back({e.seed, neighbour});
        if (!e.counter.address || !e.args.address || !e.particles.address) {
            return;
        }
        for (u32 i = 0; i < 3; ++i) {
            e.last_constants[i] = Pattern(load.constants, e.seed + i);
            New(e.constants[i], e.last_constants[i]);
        }
        if (version.clear) {
            world.ZeroCounter(Off(e.counter));
            world.Clear(Off(e.particles), e.particle_bytes);
        } else {
            version.fill ? world.ZeroCounter(Off(e.counter)) : world.Store(Off(e.counter), std::vector<u8>(8));
            world.BulkSet(Off(e.particles), 0, e.particle_bytes);
        }
        std::vector<u8> args(48);
        New(e.args, args);
        e.last_particles.assign(e.particle_bytes, 0);
        effects.push_back(std::move(e));
    }

    void Free(const Effect& e) {
        cpu.Give(e.counter), gpu.Give(e.args), gpu.Give(e.particles);
        for (u32 i = 0; i < 3; ++i) {
            cpu.Give(e.constants[i]), cpu.Give(e.vertices[i]);
        }
        const auto neighbour = std::ranges::find(statics, e.seed, [](const auto& entry) { return entry.first; });
        gpu.Give(neighbour->second);
        statics.erase(neighbour);
    }

    void Update(Effect& e) {
        const u32 copy = frame % 3;
        auto& bytes = e.last_constants[copy];
        bytes = Pattern(load.constants, e.seed * 5 + frame);
        if ((e.seed + frame) % load.stores == 0) {
            const std::vector<u8> first(bytes.begin(), bytes.begin() + 8);
            world.Store(Off(e.constants[copy]), first);
            world.Bulk(Off(e.constants[copy]) + 8, std::span{bytes}.subspan(8));
        } else {
            world.Bulk(Off(e.constants[copy]), bytes);
        }
        if (load.vertices) {
            world.Bulk(Off(e.vertices[copy]), Pattern(load.vertices, e.seed + frame));
        }
    }

    void Dispatch(Effect& e) {
        world.GpuRead(Off(e.constants[frame % 3]), load.constants);
        const u32 slot = e.count * 16 % e.particle_bytes / 16 * 16;
        const auto particle = Pattern(16, e.seed + e.count);
        world.GpuWrite(Off(e.particles) + slot, particle, {Off(e.particles), e.particle_bytes});
        std::copy(particle.begin(), particle.end(), e.last_particles.begin() + slot);
        world.GpuAdd(Off(e.counter), 1);
        ++e.count;
        e.seen_args = {e.count, 1, 1};
        if (version.mirror) {
            world.GpuWriteArgs(Off(e.args), e.seen_args);
        } else {
            world.GpuWrite(Off(e.args), BytesOf(e.seen_args));
        }
    }

    /// The PR's copy of every live counter at the end of a frame.
    void CopyCountsAgain() {
        world.OnGpuThread([&] {
            std::vector<std::pair<const VideoCore::Buffer*, u64>> sources;
            for (const Effect& e : effects) {
                if (world.renderer->IsGpuModified(e.counter.address, 4)) {
                    sources.push_back(world.renderer->Obtain(e.counter.address, 4, false));
                }
            }
            if (sources.empty()) {
                return;
            }
            const auto staging = world.staging_pool.Request(sources.size() * 4, VideoCore::MemoryType::HostCached, 16, true);
            for (std::size_t i = 0; i < sources.size();) {
                std::vector<vk::BufferCopy> copies;
                const auto* const buffer = sources[i].first;
                for (; i < sources.size() && sources[i].first == buffer; ++i) {
                    copies.push_back({sources[i].second, staging.offset + i * 4, 4});
                }
                world.runtime.CopyBuffer(buffer, staging.buffer, copies);
            }
            world.scheduler.DeferPriorityOperation([this, staging] {
                staging.Invalidate();
                world.staging_pool.FreeDeferred(staging);
            });
        });
    }

    /// After everything ran: the effect has its own bytes, whatever lies beside it.
    void Check(const Effect& e) {
        const auto same = [&](const GameAllocation& a, const std::vector<u8>& bytes, const char* what) {
            world.Expect(std::memcmp(reinterpret_cast<const void*>(a.address), bytes.data(), bytes.size()) == 0,
                         std::string{"an effect lost its "} + what);
        };
        world.Expect(world.Peek(Off(e.counter)) == e.count, "an effect lost particles: " + std::to_string(world.Peek(Off(e.counter))) +
                                                                " instead of " + std::to_string(e.count));
        world.Expect(world.Peek(Off(e.args)) == e.seen_args[0], "an effect lost its arguments");
        same(e.particles, e.last_particles, "particles");
        for (u32 i = 0; i < 3; ++i) {
            same(e.constants[i], e.last_constants[i], "constants");
        }
    }

    const Version& version;
    const Load& load;
    GameCode& code = Code();
    World world;
    GameHeap cpu, gpu;
    Random random{77}, sizes{99};
    std::vector<Effect> effects;
    std::deque<std::pair<u32, Effect>> ended;
    std::vector<std::pair<u32, GameAllocation>> statics;
    u32 frame = 0, spawned = 0;
    u64 failed = 0, late = 0, peak = 0, downloads = 0;
    Count start;
    std::chrono::steady_clock::time_point started;
};

unsigned long long Number(u64 value) {
    return value;
}

void Print(const char* load, const char* version, const Result& r, u64 heap_before) {
    std::printf("REPORT %-29s | %-2s | %6llu | %6.2f | %6llu | %6llu | %8llu | %8llu | %6llu | %7llu | %7llu | %8.1f | %+6lld | %5.1f | %6llu | %6llu | %s\n",
                load, version, Number(r.count.blocked), double(r.count.blocked) / double(std::max<u64>(r.frames, 1)),
                Number(r.count.faults), Number(r.downloads), Number(r.count.readback_bytes / 1024), Number(r.count.upload_bytes / 1024),
                Number(r.count.submissions), Number(r.count.round_trips), Number(r.count.copies), r.milliseconds,
                (static_cast<long long>(r.heap_used) - static_cast<long long>(heap_before)) / 1024, 100 * r.fragmentation,
                Number(r.staging / 1024), Number(r.heap_peak / 1024), r.wrong.empty() ? "none" : r.wrong.c_str());
}

void PrintHead(const char* text) {
    std::printf("REPORT %s\n", text);
    std::printf("REPORT %-29s | %-2s | %6s | %6s | %6s | %6s | %8s | %8s | %6s | %7s | %7s | %8s | %6s | %5s | %6s | %6s | %s\n", "load",
                "", "waits", "/frame", "faults", "downl.", "KiB back", "KiB up", "subm.", "GPU cmd", "copies", "CPU ms", "heap K",
                "frag%", "stag K", "peak K", "wrong bytes");
}

void TestLoads() {
    for (const Version& version : Versions) {
        std::printf("REPORT %-2s = %s\n", version.name, version.text);
    }
    PrintHead("180 frames of each load. Waits are for unfinished GPU work, counted without a GPU: no frame rate follows from it.");
    std::array<u64, VersionCount> waits{}, back{};
    for (const Load& load : Loads) {
        const CheckedInput input{load.name};
        std::array<Result, VersionCount> results;
        for (std::size_t i = 0; i < VersionCount; ++i) {
            Scene scene{Versions[i], load};
            for (u32 frame = 0; frame < load.frames; ++frame) {
                scene.Frame();
            }
            results[i] = scene.Finish();
            Print(load.name, Versions[i].name, results[i], results[0].heap_used);
            CHECK_SEEN(results[i].wrong.empty(), std::string{Versions[i].name} + ": " + results[i].wrong);
            CHECK_SEEN(results[i].failed == 0, Versions[i].name);
            CHECK_SEEN(results[i].late_counts == 0, std::string{Versions[i].name} + ": " + std::to_string(results[i].late_counts));
            CHECK(results[i].spawned == results[0].spawned);
            waits[i] += results[i].count.blocked, back[i] += results[i].count.readback_bytes;
        }
        const Result &before = results[1], &proposed = results[2], &now = results[3];
        CHECK_SEEN(now.count.blocked <= before.count.blocked, std::to_string(now.count.blocked));
        CHECK_SEEN(now.count.blocked <= proposed.count.blocked, std::to_string(now.count.blocked));
        CHECK_SEEN(now.count.readbacks <= proposed.count.readbacks, std::to_string(now.count.readbacks));
        CHECK_SEEN(now.heap_used <= proposed.heap_used, std::to_string(now.heap_used));
        CHECK_SEEN(now.count.submissions <= before.count.submissions, std::to_string(now.count.submissions));
    }
    std::printf("REPORT all loads, waits: A %llu, B %llu, C %llu, D %llu, D+ %llu; KiB back: A %llu, B %llu, C %llu, D %llu, D+ %llu\n",
                Number(waits[0]), Number(waits[1]), Number(waits[2]), Number(waits[3]), Number(waits[4]), Number(back[0] / 1024),
                Number(back[1] / 1024), Number(back[2] / 1024), Number(back[3] / 1024), Number(back[4] / 1024));
    CHECK_SEEN(waits[1] > 100, std::to_string(waits[1])); // the loads do show the issue
    CHECK_SEEN(waits[3] * 10 < waits[1], std::to_string(waits[3]));
}

/// Hours at one frame a second. Memory the GPU wrote stays marked until the game uses it again, so what is held grows until
/// the heap has gone round once; the integrated version plays on until then.
void TestSessions() {
    constexpr Load Session{"mixed session", 16, 2, 1, 40, 0x1000, 96, 0x200, 1, 2, true, 4, 7200};
    PrintHead("Two simulated hours, totals up to the minute.");
    for (const Version& version : Versions) {
        const CheckedInput input{std::string{"session, "} + version.name};
        Scene scene{version, Session};
        std::vector<Result> at;
        for (u32 frame = 1; frame <= Session.frames; ++frame) {
            scene.Frame();
            if (frame == 600 || frame == 1800 || frame == 3600 || frame == 7200) {
                Result now;
                scene.Snapshot(now);
                at.push_back(now);
                Print((std::to_string(frame / 60) + " minutes").c_str(), version.name, now, at[0].heap_used);
            }
        }
        std::vector<u64> later;
        for (u32 frame = Session.frames; &version == &Versions[Integrated] && frame < 5 * Session.frames; ++frame) {
            scene.Frame();
            if ((frame + 1) % Session.frames == 0) {
                Result now;
                scene.Snapshot(now);
                later.push_back(now.held);
            }
        }
        const Result end = scene.Finish();
        std::printf("REPORT %-29s | %-2s | GPU ranges held at 10, 30, 60 and 120 minutes: %llu, %llu, %llu, %llu\n", "", version.name,
                    Number(at[0].held), Number(at[1].held), Number(at[2].held), Number(at[3].held));
        CHECK_SEEN(end.wrong.empty(), end.wrong);
        CHECK_SEEN(end.failed == 0 && end.late_counts == 0, std::to_string(end.failed));
        if (&version != &Versions[Integrated]) {
            continue;
        }
        CHECK_SEEN(at[3].staging <= at[0].staging + 64_KB, std::to_string(at[3].staging));
        std::printf("REPORT %-29s | %-2s | and at 4, 6, 8 and 10 hours: %llu, %llu, %llu, %llu\n", "", version.name, Number(later[0]),
                    Number(later[1]), Number(later[2]), Number(later[3]));
        CHECK_SEEN(later[3] <= later[1] + later[1] / 10, std::to_string(later[3]));
        CHECK_SEEN(end.staging <= at[0].staging + 64_KB && end.heap_peak <= at[1].heap_peak + 512_KB, std::to_string(end.staging));
        CHECK_SEEN(at[3].heap_used <= at[0].heap_used + 512_KB, std::to_string(at[3].heap_used));
        CHECK_SEEN(at[3].heap_peak <= at[1].heap_peak + 512_KB, std::to_string(at[3].heap_peak));
    }
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
    TestScenarios();
    TestThreads();
    TestLoads();
    TestSessions();
    CheckMutants(Scenarios, Proofs);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
