// Automatic performance incidents (ALN-4D9E72, ALN-7B3E91): simulated guest frames and clocks, no GPU, no window.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "aln_draw_load.h"
#include "aln_gpu_time.h"
#include "aln_perf_monitor.h"

namespace {

int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(cond)) {                                                                                                 \
            ++g_failures;                                                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                \
        }                                                                                                              \
    } while (0)

bool Has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::size_t Count(const std::string& text, const std::string& part) {
    std::size_t n = 0;
    for (std::size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++n;
    return n;
}

std::string ReadSource(const char* relative) {
    std::ifstream in(std::string(ALN_SOURCE_DIR) + "/" + relative, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

constexpr std::uint64_t Ms = 1000000;

// What a frame costs on top of a healthy one, in the units of the monitor's counters.
struct Extra {
    double readback_ms = 0, present_slot_ms = 0, acquire_ms = 0, upload_ms = 0, pipeline_ms = 0, background_ms = 0,
           file_ms = 0, save_ms = 0, idle_ms = 0, gpu_cpu_ms = 0, early_ms = 0, draw_busy_ms = 0;
    double gpu_busy_ms = -1, tick_wait_ms = 0; // GPU timestamps: -1 when the GPU has none
    std::uint64_t evictions = 0, recreations = 0, uploads = 0, pipelines = 0, saves = 0;
};

// A game as the monitor sees it: guest frames at a rate, per-frame costs, a poll every 50 ms of simulated time.
struct Sim {
    std::unique_ptr<AlnPerf::Monitor> owned;
    AlnPerf::Monitor& monitor;
    std::string log;
    std::uint64_t ns = 3600ull * 1000 * Ms, frame = 1000, next_poll = 0, jitter = 0;
    double target = 60;
    std::uint32_t ctx = 0;
    AlnPerf::Metrics m{};
    AlnPerf::StallProbe probe{};
    Extra extra;

    explicit Sim(AlnPerf::Options o = {}) : owned(std::make_unique<AlnPerf::Monitor>(o)), monitor(*owned) {
        monitor.SetSink([this](const std::string& line) { log += line + "\n"; });
        monitor.SetProbe([this] {
            AlnPerf::StallProbe p = probe;
            p.has_metrics = true;
            p.m = m;
            return p;
        });
        next_poll = ns;
        Frame(16.667);
    }

    void PollTo(std::uint64_t until) {
        while (next_poll <= until) {
            monitor.Poll(next_poll);
            next_poll += 50 * Ms;
        }
    }

    static std::uint64_t N(double ms) { return std::uint64_t(ms * 1e6); }

    void Frame(double frame_ms) {
        // A vblank-locked game is a little early or late, never exact.
        const double wobble = double(int(jitter++ % 7) - 3) * 0.08;
        ns += N(frame_ms + wobble);
        PollTo(ns - 1);
        using namespace AlnPerf;
        m[Steps] += 1;
        m[Draws] += 2100;
        m[Submissions] += 1;
        m[ReadbackWaits] += 3;
        m[Readbacks] += 3;
        m[ReadbackWaitNs] += N(0.44 + extra.readback_ms);
        m[GpuTickWaitNs] += N(0.64 + extra.readback_ms + extra.tick_wait_ms);
        if (extra.gpu_busy_ms >= 0) {
            m[GpuBusyNs] += N(extra.gpu_busy_ms);
            m[GpuTimedSubmissions] += 3;
        }
        m[GpuCpuUs] += std::uint64_t((9.0 + extra.upload_ms + extra.pipeline_ms + extra.gpu_cpu_ms) * 1e3);
        m[GpuCpuCycles] += std::uint64_t((9.0 + extra.upload_ms + extra.pipeline_ms + extra.gpu_cpu_ms) * 2e6);
        m[PresentWaits] += 1;
        m[PresentWaitNs] += N(0.6 + extra.present_slot_ms);
        m[AcquireNs] += N(0.2 + extra.acquire_ms);
        m[PresentNs] += N(0.3);
        m[QueueSubmitNs] += N(0.1);
        m[StepperUs] += 2700;
        m[GpuIdleNs] += N(extra.idle_ms);
        m[Uploads] += 2 + extra.uploads;
        m[UploadNs] += N(0.1 + extra.upload_ms);
        m[ImageUploadBytes] += 65536 * (2 + extra.uploads);
        m[Evictions] += extra.evictions;
        m[Recreations] += extra.recreations;
        m[GcPasses] += extra.evictions ? 1 : 0;
        m[PipelinesBlocking] += extra.pipelines;
        m[PipelineBlockingNs] += N(extra.pipeline_ms);
        m[PipelinesBackground] += extra.background_ms > 0;
        m[PipelineBackgroundNs] += N(extra.background_ms);
        m[FileReads] += extra.file_ms > 0 ? 4 : 0;
        m[FileReadBytes] += extra.file_ms > 0 ? 4 << 20 : 0;
        m[FileReadNs] += N(extra.file_ms);
        m[SaveOps] += extra.saves;
        m[SaveNs] += N(extra.save_ms);
        m[DrawRecordingBusyNs] += N(3.0 + extra.draw_busy_ms);
        m[RecorderBusyNs] += N(2.0);
        m[EarlySubmitNs] += N(extra.early_ms);
        monitor.OnFrame(ns, frame++, target, ctx | FrameContext(), m);
    }

    void Run(double seconds, double fps) {
        for (double t = 0; t < seconds; t += 1.0 / fps) Frame(1000.0 / fps);
    }

    // Time passes without a guest frame.
    void Wait(double ms) {
        ns += N(ms);
        PollTo(ns);
    }

    std::string Finish() {
        monitor.Finish(ns);
        return log;
    }
};

std::string Block(const std::string& log, const std::string& id) {
    const std::size_t a = log.find("PERFORMANCE INCIDENT BEGIN " + id + "\n");
    const std::size_t b = log.find("PERFORMANCE INCIDENT END " + id + "\n");
    if (a == std::string::npos || b == std::string::npos) return {};
    return log.substr(a, b - a + std::string("PERFORMANCE INCIDENT END ").size() + id.size() + 1);
}

void Show(const char* title, const std::string& block) {
    std::printf("--- %s ---\n%s", title, block.c_str());
}

void TestStable() {
    Sim sixty;
    sixty.Run(120, 60);
    const std::string a = sixty.Finish();
    CHECK(!Has(a, "PERFORMANCE INCIDENT") && Has(a, "Performance incidents this run: 0"));
    // 30 FPS gameplay (a flip every second vblank) presented at 60 Hz is the game's own pace.
    Sim thirty;
    thirty.target = 30;
    thirty.Run(120, 30);
    CHECK(!Has(thirty.Finish(), "PERFORMANCE INCIDENT"));
}

void TestShortDropsAt45() {
    // 60 to 45 FPS for 250 ms, 500 ms and 1 s: the 1 s average stays above 51 FPS for the first two.
    for (const double seconds : {0.25, 0.5, 1.0}) {
        Sim sim;
        sim.Run(10, 60);
        sim.extra.readback_ms = 1000.0 / 45 - 1000.0 / 60;
        sim.Run(seconds, 45);
        sim.extra = {};
        sim.Run(10, 60);
        const std::string log = sim.Finish();
        const std::string block = Block(log, "P1");
        CHECK(Count(log, "INCIDENT BEGIN") == 1 && Has(block, "P1: FPS drop at") && Has(block, "recovered at"));
        CHECK(Has(block, "likely cause: GPU buffer readback waits (measured on the GPU command thread"));
        if (seconds == 0.5) Show("60 -> 45 FPS for 500 ms", block);
    }
}

void TestDropsTo30() {
    {
        Sim sim;
        sim.Run(10, 60);
        sim.extra.readback_ms = 1000.0 / 30 - 1000.0 / 60;
        sim.Run(3, 30);
        sim.extra = {};
        sim.Run(10, 60);
        const std::string block = Block(sim.Finish(), "P1");
        CHECK(Has(block, "P1: severe FPS drop at") && Has(block, "P1 before 5.0 s: 60.0 FPS") &&
              Has(block, "P1 after 5.0 s: 60.0 FPS") && Has(block, "P1 during +") && Has(block, "status complete"));
        Show("60 -> 30 FPS for 3 s", block);
    }
    {
        // Short: a quarter second at 30 FPS.
        Sim sim;
        sim.Run(10, 60);
        sim.Run(0.25, 30);
        sim.Run(10, 60);
        CHECK(Has(sim.Finish(), "P1: severe FPS drop"));
    }
    {
        // Sustained: ten minutes at 30 FPS is one incident whose rows cover it all.
        Sim sim;
        sim.Run(10, 60);
        sim.Run(600, 30);
        const std::string log = sim.Finish();
        const std::string block = Block(log, "P1");
        CHECK(Count(log, "INCIDENT BEGIN") == 1 && Has(block, "rows: merged to") && Has(block, "INCOMPLETE") &&
              Count(block, "P1 during +") <= 48);
    }
}

void TestSingleFrames() {
    Sim sim;
    // 100.5 and 250.5: the simulated vblank jitter must not take them under 100 and 250 ms.
    for (const double ms : {35.0, 50.0, 75.0, 100.5, 250.5}) {
        sim.Run(12, 60);
        sim.Frame(ms);
    }
    sim.Run(12, 60);
    const std::string log = sim.Finish();
    CHECK(Count(log, "PERFORMANCE INCIDENT BEGIN") == 5);
    // Each slow frame keeps the 5 s before, itself and the 5 s after.
    for (const char* id : {"P1", "P2", "P3"}) {
        const std::string block = Block(log, id);
        CHECK(Has(block, std::string(id) + ": stutter at") && Has(block, std::string(id) + " before 5.0 s: ") &&
              Has(block, std::string(id) + " slowest frames: f") && Has(block, std::string(id) + " after 5.") &&
              Has(block, "GPU cycles "));
        CHECK(!Has(block, std::string(id) + " during +"));
    }
    CHECK(Has(Block(log, "P4"), "P4: stall at") && Has(Block(log, "P5"), "P5: severe stall at"));
    Show("a single 35 ms frame", Block(log, "P1"));
}

void TestStutterMerging() {
    // A missed vblank every 2 s: each falls within the 5 s after the last, so it is one incident.
    Sim sim;
    sim.Run(10, 60);
    for (int i = 0; i < 30; ++i) {
        sim.Frame(33.4);
        sim.Run(2, 60);
    }
    sim.Run(10, 60);
    const std::string log = sim.Finish();
    CHECK(Count(log, "INCIDENT BEGIN") == 1 && Has(log, "29 overlapping events merged") && Has(log, "30 slow frames"));
    CHECK(Count(Block(log, "P1"), "\n") <= 12);
}

void TestCausesMeasured() {
    {
        // Texture cache churn: evictions and recreations, uploads prepared on the GPU command thread.
        Sim sim;
        sim.Run(10, 60);
        sim.extra.upload_ms = 15;
        sim.extra.evictions = 12;
        sim.extra.recreations = 6;
        sim.extra.uploads = 40;
        sim.Run(1, 30);
        sim.extra = {};
        sim.Run(10, 60);
        const std::string block = Block(sim.Finish(), "P1");
        CHECK(Has(block, "likely cause: texture upload preparation (measured") && Has(block, "evictions 3") &&
              Has(block, "recreations 18") && Has(block, "slowest frames: f") && Has(block, "evictions 12,"));
        Show("texture cache churn", block);
    }
    {
        // A pipeline compiled on the GPU command thread holds back one frame for 120 ms.
        Sim sim;
        sim.Run(10, 60);
        sim.extra.pipeline_ms = 103;
        sim.extra.pipelines = 1;
        sim.Frame(120);
        sim.extra = {};
        sim.Run(10, 60);
        const std::string block = Block(sim.Finish(), "P1");
        CHECK(Has(block, "P1: stall at") &&
              Has(block, "likely cause: pipeline compilation on the GPU command thread (measured") &&
              Has(block, "pipelines compiled 1 on the GPU command thread"));
        Show("pipeline compilation stall", block);
    }
    {
        // Swapchain acquire stalls: the present thread waits, so the GPU command thread waits for a presentation slot.
        Sim sim;
        sim.Run(10, 60);
        sim.extra.acquire_ms = 16;
        sim.extra.present_slot_ms = 16;
        sim.Run(1, 30);
        sim.extra = {};
        sim.Run(10, 60);
        const std::string block = Block(sim.Finish(), "P1");
        CHECK(Has(block, "likely cause: presentation slot waits (measured") && Has(block, "swapchain acquire 0.20 -> "));
    }
    {
        // The game's threads read files and write a save while frames slow down; nothing on the GPU side grew.
        Sim sim;
        sim.Run(10, 60);
        sim.extra.file_ms = 16;
        sim.Run(1, 30);
        sim.extra = {};
        sim.Run(10, 60);
        sim.extra.save_ms = 40;
        sim.extra.saves = 1;
        sim.Frame(60);
        sim.extra = {};
        sim.Run(10, 60);
        const std::string log = sim.Finish();
        CHECK(Has(Block(log, "P1"), "likely cause: file reads (asset streaming) suspected") &&
              Has(Block(log, "P1"), "a relation, not a proof"));
        CHECK(Has(Block(log, "P2"), "likely cause: save data operations suspected"));
    }
    {
        // Background compilation at the same time is never the cause: here the readbacks are.
        Sim sim;
        sim.Run(10, 60);
        sim.extra.readback_ms = 16;
        sim.extra.background_ms = 40;
        sim.Run(1, 30);
        sim.extra = {};
        sim.Run(10, 60);
        const std::string block = Block(sim.Finish(), "P1");
        CHECK(Has(block, "likely cause: GPU buffer readback waits (measured") &&
              Has(block, "background pipeline compilation ran meanwhile") && Has(block, "not counted as the cause"));
        // Background work alone during a slowdown with no measured cost: unknown, not the background.
        Sim other;
        other.Run(10, 60);
        other.extra.background_ms = 40;
        other.Run(1, 30);
        other.extra = {};
        other.Run(10, 60);
        const std::string unknown = Block(other.Finish(), "P1");
        CHECK(Has(unknown, "likely cause: unknown") && Has(unknown, "not counted as the cause"));
    }
    {
        // ALN-XALW6H: flushes of early submission, or the draw recording thread, hold the frames back: said as the
        // draw pipeline threads', with the costs listed.
        Sim sim;
        sim.Run(10, 60);
        sim.extra.early_ms = 12;
        sim.Run(1, 30);
        sim.extra = {};
        sim.Run(10, 60);
        const std::string block = Block(sim.Finish(), "P1");
        CHECK(Has(block, "likely cause: early submissions (waits above included) (measured on the draw pipeline threads") &&
              Has(block, "early submissions (waits above included) 0.00 -> "));
        Sim busy;
        busy.Run(10, 60);
        busy.extra.draw_busy_ms = 12;
        busy.Run(1, 30);
        busy.extra = {};
        busy.Run(10, 60);
        const std::string recording = Block(busy.Finish(), "P1");
        CHECK(Has(recording, "likely cause: draw recording thread work (measured on the draw pipeline threads"));
    }
}

void TestStallsWithoutFrames() {
    {
        // The GPU command thread waits for the game and no frame comes: recorded while it lasts, cause unknown.
        Sim sim;
        sim.Run(10, 60);
        sim.probe.gpu_idle_since_ns = sim.ns + 1 * Ms;
        sim.Wait(6000);
        CHECK(Has(sim.log, "PERFORMANCE STALL ONGOING P1: 1.0 s without a guest frame") &&
              Has(sim.log, "PERFORMANCE STALL ONGOING P1: 5.0 s") && Has(sim.log, "the GPU command thread waits for the game") &&
              Has(sim.log, "cause unknown so far"));
        sim.extra.idle_ms = 5990;
        sim.Frame(16.7);
        sim.extra = {};
        sim.probe = {};
        sim.Run(10, 60);
        const std::string block = Block(sim.Finish(), "P1");
        CHECK(Has(block, "P1: severe frame gap at") && Has(block, "GPU thread idle 599") && Has(block, "recovered at"));
        Show("prolonged stall with an idle GPU command thread", block);
    }
    {
        // No frame ever comes again: the lines written so far stay, and the block is written at close, incomplete.
        Sim sim;
        sim.Run(10, 60);
        sim.Wait(31000);
        const std::string log = sim.Finish();
        CHECK(Has(log, "STALL ONGOING P1: 30.0 s") && Has(log, "no guest frame for 31.0 s when the game closed") &&
              Has(log, "INCOMPLETE") && Has(log, "the GPU command thread is busy or blocked"));
    }
}

void TestExpectedPauses() {
    // Verified states only: a video, an unfocused or minimized window, closing.
    Sim sim;
    sim.Run(5, 60);
    sim.ctx = AlnPerf::Video;
    sim.Run(3, 20);
    AlnPerf::SetContext(AlnPerf::Minimized, true);
    sim.Wait(2000);
    AlnPerf::SetContext(AlnPerf::Minimized, false);
    sim.ctx = 0;
    sim.Run(10, 60);
    const std::string log = sim.Finish();
    CHECK(!Has(log, "PERFORMANCE INCIDENT BEGIN") && Has(log, "PERFORMANCE TRANSITION"));
}

void TestTargetChange() {
    Sim sim;
    sim.Run(10, 60);
    sim.target = 30;
    sim.Run(10, 30);
    sim.target = 60;
    sim.Run(10, 60);
    CHECK(!Has(sim.Finish(), "PERFORMANCE INCIDENT"));
}

void TestRetention() {
    {
        // 250 severe drops: 200 in full, the rest one line each, every one counted.
        Sim sim;
        sim.Run(10, 60);
        for (int i = 0; i < 250; ++i) {
            sim.Run(0.5, 25);
            sim.Run(11, 60);
        }
        const std::string log = sim.Finish();
        CHECK(Count(log, "PERFORMANCE INCIDENT BEGIN") == 200 && Count(log, "(one line, 200 of this kind in full") == 50);
        CHECK(Has(log, "Performance incidents this run: 250 (250 severe") && Has(log, "Performance incidents so far: "));
        std::printf("perf: 250 severe drops: %zu bytes of log\n", log.size());
    }
    {
        // Past the one-line budget too: aggregated with times, worst values and causes, still counted.
        AlnPerf::Options o;
        o.full_stutters = 2;
        o.compact_lines = 3;
        Sim sim(o);
        sim.Run(10, 60);
        for (int i = 0; i < 40; ++i) {
            sim.Frame(40 + i);
            sim.Run(11, 60);
        }
        const std::string log = sim.Finish();
        CHECK(Count(log, "PERFORMANCE INCIDENT BEGIN") == 2 && Count(log, "(one line,") == 3 &&
              Has(log, "PERFORMANCE INCIDENTS AGGREGATED") && Has(log, "stutter") && Has(log, "worst frame 79.") &&
              Has(log, "Performance incidents this run: 40 ") && Has(log, "35 aggregated"));
    }
}

void TestSlowLogAndOverhead() {
    // A slow log (20 ms a line) on the monitor's thread: the GPU command thread's OnFrame never waits for it.
    auto monitor = std::make_unique<AlnPerf::Monitor>();
    std::atomic<std::size_t> lines{0};
    std::string last_line;
    monitor->SetSink([&](const std::string& line) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        last_line = line;
        ++lines;
    });
    AlnPerf::Metrics m{};
    std::vector<std::uint64_t> on_frame_ns;
    {
        AlnPerf::Runner runner(*monitor);
        runner.Start();
        std::uint64_t t = AlnPerf::Runner::NowNs();
        for (int i = 0; i < 2000; ++i) {
            t += (i % 400 == 399 ? 80 : 16) * Ms; // a slow frame now and then
            const std::uint64_t a = AlnPerf::Runner::NowNs();
            monitor->OnFrame(t, std::uint64_t(i), 60, 0, m);
            on_frame_ns.push_back(AlnPerf::Runner::NowNs() - a);
            if (i % 10 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        runner.Stop();
    }
    std::sort(on_frame_ns.begin(), on_frame_ns.end());
    // The slowest calls include the OS preempting the test thread; the 99th percentile is the call itself.
    const std::uint64_t p99 = on_frame_ns[on_frame_ns.size() * 99 / 100];
    CHECK(p99 < 200000 && lines.load() > 10 && monitor->Incidents() == 5 && Has(last_line, "0 frame samples lost"));
    if (monitor->Incidents() != 5) std::printf("%s\n", last_line.c_str());
    std::printf("perf: slow log (20 ms a line, %zu lines): OnFrame 99th percentile %.1f us, slowest %.1f us\n",
                lines.load(), double(p99) / 1e3, double(on_frame_ns.back()) / 1e3);

    auto owned = std::make_unique<AlnPerf::Monitor>();
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 400; ++i) owned->OnFrame(std::uint64_t(i) * 16 * Ms, std::uint64_t(i), 60, 0, m);
    const double on_frame = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 400;
    Sim sim;
    const auto t1 = std::chrono::steady_clock::now();
    sim.Run(600, 60);
    const double per_frame = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t1).count() / 36000;
    std::printf("perf overhead: OnFrame %.0f ns on the GPU command thread; detection %.0f ns a frame on the monitor's "
                "thread (simulation included); monitor %zu KiB, fixed\n",
                on_frame, per_frame, sizeof(AlnPerf::Monitor) / 1024);
    CHECK(sizeof(AlnPerf::Monitor) < 1024 * 1024);
}

void TestCommandThreadMetrics() {
    Sim sim;
    sim.Run(10, 60);
    sim.extra.gpu_cpu_ms = 20.0;
    sim.Run(3, 33);
    sim.extra = {};
    sim.Run(10, 60);
    const std::string block = Block(sim.Finish(), "P1");
    CHECK(!block.empty());
    CHECK(Has(block, "other GPU command thread CPU"));
    CHECK(Has(block, "submissions ") && !Has(block, "submissions 0-0"));
    CHECK(Has(block, "GPU thread CPU"));
}

namespace Load = AlnDrawLoad;

// One draw in eight is sampled; shaders are counted, ordered by samples, bounded to a fixed table.
void TestShaderSampler() {
    Load::ShaderSampler sampler;
    std::uint32_t due = 0;
    for (int i = 0; i < 800; ++i) {
        if (sampler.Due()) {
            ++due;
            sampler.Add(due % 4 ? Load::Kind::Draw : Load::Kind::GdsDispatch, 0x1000 + due % 4 / 2, 0x2000, 100 + due % 4);
        }
    }
    CHECK(due == 100 && sampler.Samples() == 100 && sampler.Dropped() == 0);
    const auto top = sampler.Top(8);
    CHECK(top.size() == 3);
    CHECK(top.size() == 3 && top[0].samples >= top[1].samples && top[1].samples >= top[2].samples);
    std::uint64_t total = 0;
    for (const auto& e : top) total += e.samples;
    CHECK(total == 100);
    sampler.Reset();
    CHECK(sampler.Samples() == 0 && sampler.Top(8).empty());

    // A scene with far more shaders than slots keeps its counts bounded and says how many it did not count.
    Load::ShaderSampler many;
    std::uint64_t added = 0;
    for (std::uint64_t shader = 0; shader < 4000; ++shader) {
        for (std::uint32_t i = 0; i < Load::ShaderSampler::Every; ++i) {
            if (many.Due()) {
                many.Add(Load::Kind::Draw, shader * 7919, shader * 104729, 3);
                ++added;
            }
        }
    }
    CHECK(added == 4000 && many.Samples() + many.Dropped() == added);
    CHECK(many.Dropped() > 0 && many.Top(1000).size() <= Load::ShaderSampler::Slots);
}

Load::Totals Heavy(std::uint64_t frames) {
    Load::Totals t;
    t.frames = frames;
    t.draws = frames * 4275;
    t.dispatches = frames * 63;
    t.indirect_draws = frames * 12;
    t.gds_dispatches = frames * 41;
    t.early_submits = frames / 2;
    t.early_ns = frames * 19'000;
    t.readbacks = frames;
    t.readback_waits = frames - 100;
    t.readback_wait_ns = frames * 570'000;
    t.draw_busy_ns = frames * 14'000'000;
    t.draw_wait_ns = frames * 1'600'000;
    t.recorder_busy_ns = frames * 7'200'000;
    return t;
}

// The line a minute and the heavy-scene profile: exact text, quiet when nothing ran, profile bounded and only heavy.
void TestDrawLoadReporter() {
    using Clock = Load::Reporter::Clock;
    Load::Reporter reporter;
    Load::ShaderSampler sampler;
    const Clock::time_point start{};
    CHECK(reporter.Due(start));
    CHECK(reporter.OnSubmit(start, {}, sampler, "").empty());
    CHECK(!reporter.Due(start + std::chrono::seconds(59)) && reporter.Due(start + std::chrono::seconds(60)));
    CHECK(reporter.OnSubmit(start + std::chrono::seconds(59), Heavy(3000), sampler, "").empty());

    for (std::uint32_t i = 0; i < 64; ++i) {
        if (sampler.Due()) sampler.Add(Load::Kind::Draw, 0xAAAA, 0xBBBB, 600);
    }
    for (std::uint32_t i = 0; i < 24; ++i) {
        if (sampler.Due()) sampler.Add(Load::Kind::GdsDispatch, 0xCCCC, 0, 4);
    }
    const auto lines = reporter.OnSubmit(start + std::chrono::seconds(60), Heavy(3300), sampler, "Fort_Itaipu_M01 (1401)");
    CHECK(lines.size() == 2);
    if (lines.size() == 2) {
        CHECK(lines[0] ==
              "Draw pipeline, last 60 s: 3300 frames, 4275 draws a frame (12.0 indirect), 63 dispatches a frame (41.0 "
              "with GDS); draw recording thread busy 77%, Vulkan recording thread busy 40%, GPU command thread waited "
              "for the draw recording thread 9%; early submissions 1650 (62.7 ms, 0.1% of the time); readbacks 3300 "
              "(3200 GPU waits, 1881.0 ms, 3.1%); mission Fort_Itaipu_M01 (1401); the map being open is not identified");
        CHECK(lines[1].rfind("Heavy scene draw profile, last 60 s: 4275 draws a frame, one in 8 sampled (11 samples, 0 "
                             "not counted); mission Fort_Itaipu_M01 (1401); top shaders: draw VS 000000000000aaaa PS "
                             "000000000000bbbb 72.7% (600 vertices); GDS dispatch CS 000000000000cccc 27.3% (4 groups);",
                             0) == 0);
        std::printf("  %s\n  %s\n", lines[0].c_str(), lines[1].c_str());
    }
    CHECK(sampler.Samples() == 0);

    // A light minute reports the load without a profile, whatever the sampler holds; no frames, no lines.
    sampler.Add(Load::Kind::Draw, 1, 2, 3);
    Load::Totals light = Heavy(3300);
    light.draws = 3300 * 1590;
    const auto quiet = reporter.OnSubmit(start + std::chrono::seconds(120), light, sampler, "");
    CHECK(quiet.empty());
    Load::Totals next = Heavy(6600);
    next.draws = light.draws + 3300 * 1590;
    const auto lightLines = reporter.OnSubmit(start + std::chrono::seconds(180), next, sampler, "");
    CHECK(lightLines.size() == 1 && lightLines[0].find("1590 draws a frame") != std::string::npos &&
          lightLines[0].find("mission not known") != std::string::npos);
    CHECK(reporter.OnSubmit(start + std::chrono::seconds(240), next, sampler, "").empty());

    // At most MaxProfiles profiles in a session.
    std::uint64_t frames = 6600;
    std::size_t profiles = 0;
    for (std::uint32_t minute = 5; minute < 40; ++minute) {
        frames += 3300;
        for (std::uint32_t i = 0; i < 16; ++i) {
            if (sampler.Due()) sampler.Add(Load::Kind::Draw, 5, 6, 7);
        }
        Load::Totals t = Heavy(frames);
        for (const auto& line : reporter.OnSubmit(start + std::chrono::seconds(60 * minute), t, sampler, "")) {
            profiles += line.rfind("Heavy scene draw profile", 0) == 0;
        }
    }
    CHECK(profiles + 1 == Load::Reporter::MaxProfiles);
}

void TestTickClock() {
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const double ns_per_tick = Load::tick_clock.NsPerTick();
    CHECK(ns_per_tick > 0.05 && ns_per_tick < 5.0);
    CHECK(Load::TicksToNs(0) == 0);
}

// ALN-8JRN3K: submissions overlap on the queue and the counter may wrap; busy time is their union on one 64-bit line.
void TestGpuTimeArithmetic() {
    using namespace AlnGpuTime;
    BusyUnion busy;
    CHECK(busy.Add(100, 200) == 100);
    CHECK(busy.Add(150, 260) == 60);  // starts before the previous one ended
    CHECK(busy.Add(300, 310) == 10);  // an idle gap is not busy
    CHECK(busy.Add(305, 309) == 0);   // inside the last one
    CHECK(busy.Add(400, 400) == 0 && busy.Add(500, 450) == 0);

    constexpr std::uint64_t mask36 = (std::uint64_t{1} << 36) - 1;
    Extender line{mask36};
    const std::uint64_t a = line.Extend(mask36 - 50);
    const std::uint64_t b = line.Extend(mask36 - 10);
    const std::uint64_t c = line.Extend(30); // wrapped
    const std::uint64_t d = line.Extend(20); // a little earlier, not a wrap
    CHECK(b - a == 40 && c - b == 41 && c - d == 10);
    const Clock clock{52.08, mask36};
    CHECK(clock.Ns(mask36 - 9, 10) == std::uint64_t(20 * 52.08));

    const std::uint64_t stamps[] = {1000, 1100, 1400, 1450, 2000};
    const Label labels[] = {{}, {Category::RenderPass}, {Category::GdsCompute, 0xabc}, {Category::Other}};
    Counters counters;
    ShaderTimes shaders;
    ChargeDetailed(stamps, labels, Clock{1.0, ~std::uint64_t{0}}, counters, shaders);
    CHECK(counters.category_ns[std::size_t(Category::Other)] == 100 + 550);
    CHECK(counters.category_ns[std::size_t(Category::RenderPass)] == 300);
    CHECK(counters.category_ns[std::size_t(Category::GdsCompute)] == 50);
    const auto top = shaders.Top(4);
    CHECK(top.size() == 1 && top[0].shader == 0xabc && top[0].gds && top[0].ns == 50 && top[0].segments == 1);
    // A full block writes no further marks: from its last mark to the End stamp everything goes to that label.
    const std::uint64_t full[] = {0, 10, 30};
    const Label last[] = {{}, {Category::Compute, 7}};
    Counters capped;
    ChargeDetailed(full, last, Clock{1.0, ~std::uint64_t{0}}, capped, shaders);
    CHECK(capped.category_ns[std::size_t(Category::Compute)] == 20 && capped.category_ns[0] == 10);
}

// Sampling by category only while an incident is open, one frame in eight, bounded per incident and per session.
void TestGpuTimeDetailPolicy() {
    using AlnGpuTime::DetailPolicy;
    DetailPolicy policy;
    std::uint32_t sampled = 0;
    for (int i = 0; i < 1000; ++i) sampled += policy.NextFrame(0);
    CHECK(sampled == 0);
    for (int i = 0; i < 80; ++i) sampled += policy.NextFrame(1);
    CHECK(sampled == 10 && policy.TakeNewIncident() && !policy.TakeNewIncident());
    for (int i = 0; i < 10000; ++i) sampled += policy.NextFrame(1);
    CHECK(sampled == DetailPolicy::FramesPerIncident);
    for (std::uint64_t incident = 2; incident < 200; ++incident)
        for (int i = 0; i < 1000; ++i) sampled += policy.NextFrame(incident);
    CHECK(sampled == DetailPolicy::FramesPerSession && policy.SessionFrames() == DetailPolicy::FramesPerSession);

    AlnGpuTime::ShaderTimes shaders;
    for (std::uint64_t shader = 1; shader <= 100; ++shader) shaders.Add(shader, shader % 2 == 0, shader * 1000);
    CHECK(shaders.Top(3).size() == 3 && shaders.Top(3)[0].ns >= shaders.Top(3)[1].ns);
    CHECK(shaders.DroppedNs() > 0);
    const std::string text = AlnGpuTime::TopShadersText(shaders, 10, 2);
    CHECK(Count(text, "cs ") == 2 && Has(text, "ms a sampled frame"));
    CHECK(AlnGpuTime::TopShadersText(shaders, 0, 2) == "none sampled");
}

// The report's P7: 24 FPS with readback and tick waits; GPU timestamps decide between a GPU busy for the whole frame
// and waits on a GPU that is mostly idle.
void TestGpuExecutionAttribution() {
    const auto degrade = [](Sim& sim, double busy_ms, double readback_ms, double tick_ms) {
        sim.extra.gpu_busy_ms = 12;
        sim.Run(10, 60);
        sim.extra.gpu_busy_ms = busy_ms;
        sim.extra.readback_ms = readback_ms;
        sim.extra.tick_wait_ms = tick_ms;
        sim.Run(8, 24);
        const bool open = sim.monitor.OpenIncident() == 1;
        sim.extra = {};
        sim.extra.gpu_busy_ms = 12;
        sim.Run(12, 60);
        return open;
    };
    {
        Sim sim;
        sim.monitor.SetExtras([] {
            return std::vector<std::string>{"GPU memory at the last texture GC sample: heaps 6144 MiB",
                                            "settings: render 3440x1440"};
        });
        CHECK(degrade(sim, 39, 18.5, 20.5));
        CHECK(sim.monitor.OpenIncident() == 0);
        const std::string block = Block(sim.Finish(), "P1");
        CHECK(Has(block, "likely cause: GPU execution (measured by GPU timestamps: busy 39.00 ms of the"));
        CHECK(Has(block, "P1 GPU execution: busy ") && Has(block, "no frame sampled by category"));
        CHECK(Has(block, "P1 GPU memory at the last texture GC sample: heaps 6144 MiB") &&
              Has(block, "P1 settings: render 3440x1440") && Has(block, "GPU busy 12.00 ms"));
        CHECK(!Has(block, "busy only"));
        Show("GPU-bound (timestamps)", block);
    }
    {
        Sim sim;
        CHECK(degrade(sim, 8, 30, 0));
        const std::string block = Block(sim.Finish(), "P1");
        CHECK(Has(block, "likely cause: GPU buffer readback waits (measured") &&
              Has(block, "; GPU timestamps: busy only 8.00 of the"));
        Show("serialized waits (timestamps)", block);
    }
    {
        Sim sim;
        sim.Run(10, 60);
        sim.extra.readback_ms = 30;
        sim.Run(8, 24);
        sim.extra = {};
        sim.Run(12, 60);
        const std::string block = Block(sim.Finish(), "P1");
        CHECK(Has(block, "likely cause: GPU buffer readback waits (measured") && !Has(block, "GPU timestamps: busy") &&
              Has(block, "P1 GPU execution: not measured (no GPU timestamps on this GPU)"));
    }
    {
        // Sampled frames: categories per sampled frame, and their busy time beside the unsampled frames'.
        AlnPerf::Span span;
        span.frames = 80;
        span.start_ns = 0;
        span.end_ns = 80 * 41 * Ms;
        span.busy_ns = span.end_ns;
        using namespace AlnPerf;
        span.d[GpuTimedSubmissions] = 240;
        span.d[GpuBusyNs] = 70 * 39 * Ms + 10 * 40 * Ms;
        span.d[GpuDetailFrames] = 10;
        span.d[GpuDetailBusyNs] = 10 * 40 * Ms;
        span.d[GpuRenderPassNs] = 10 * 20 * Ms;
        span.d[GpuComputeNs] = 10 * 3 * Ms;
        span.d[GpuGdsComputeNs] = 10 * 9 * Ms;
        span.d[GpuOtherNs] = 10 * 5 * Ms;
        span.d[GpuPostProcessNs] = 10 * 3 * Ms;
        const std::string text = GpuExecutionText(span);
        CHECK(Has(text, "sampled 10 frames by category: 40.00 ms busy a sampled frame against 39.00 ms unsampled"));
        CHECK(Has(text, "render passes 20.00, compute 12.00 (GDS 9.00), copies, barriers and other 5.00, "
                        "presentation post-processing 3.00 ms"));
    }
}

void TestSources() {
    const std::string header = ReadSource("gpu/shim/aln_perf_monitor.h");
    CHECK(!Has(header, "scheduler") && !Has(header, "fopen") && !Has(header, "vk::"));
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(Has(driver, "AlnPerf::monitor.OnFrame(") && Has(driver, "double(port->flip_rate + 1)") &&
          Has(driver, "runtime_file_perf(") && Has(driver, "runtime_savedata_perf(") &&
          Has(driver, "timed(C::pipeline_blocking"));
    const size_t locked = driver.find("std::scoped_lock lock{frame_boundary_mutex};");
    const size_t taken = driver.find("const auto boundary = std::chrono::steady_clock::now();");
    CHECK(locked != std::string::npos && taken != std::string::npos && taken > locked &&
          taken < driver.find("AlnPerf::monitor.OnFrame("));
    // The incident monitor reads the always-on submission counter, and Windows samples the GPU thread's CPU time.
    CHECK(Has(driver, "m[AlnPerf::Submissions] = load(visual[std::size_t(AlnVisualDiag::Count::Submissions)]);"));
    const std::string liverpool = ReadSource("gpu/shadps4/video_core/amdgpu/liverpool.cpp");
    CHECK(Has(liverpool, "GetThreadTimes(GetCurrentThread()") && !Has(liverpool, "seq != NoSeq && AlnStats::enabled"));
    CHECK(Has(liverpool, "QueryThreadCycleTime(GetCurrentThread()"));
    CHECK(Has(ReadSource("gpu/shim/aln_early_submit.h"), "MaxFlushesPerSubmission"));
    // ALN-XALW6H: the draw pipeline's load is counted where the threads work and read where the monitor samples.
    CHECK(Has(driver, "m[AlnPerf::DrawRecordingBusyNs] = AlnDrawLoad::TicksToNs(") &&
          Has(driver, "m[AlnPerf::RecorderBusyNs] = load(AlnDrawLoad::recorder_busy_ns);") &&
          Has(driver, "m[AlnPerf::EarlySubmitNs] = load(readbacks.early_submit_ns);"));
    CHECK(Has(ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_draw_pipe.h"),
              "AlnDrawLoad::draw_recording_wait_ticks.fetch_add(waited") &&
          Has(ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_draw_pipe.h"),
              "& busy_cycles = AlnDrawLoad::draw_recording_busy_ticks"));
    const std::string scheduler = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp");
    CHECK(scheduler.find("AlnDrawLoad::SteadyNs();\n        chunk->Execute(current_cmdbuf);") != std::string::npos &&
          Has(scheduler, "AlnDrawLoad::recorder_busy_ns.fetch_add("));
    const std::string raster = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp");
    CHECK(Count(raster, "if (draw_profile.Due()) {") == 4);
    CHECK(Has(raster, "draw_load_report.Due(now)") && Has(raster, "draw_load_report.OnSubmit(now, DrawLoadTotals()"));
    CHECK(Has(ReadSource("src/runtime_unx.cpp"), "extern \"C\" size_t runtime_mission_name(") &&
          Has(ReadSource("src/runtime_unx.cpp"), "NoteMission(request[\"data\"][\"current_level\"].as_string()") &&
          Has(ReadSource("src/aln_runtime_perf.h"), "size_t runtime_mission_name("));
    CHECK(Has(ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp"),
              "AlnPerfCounters::Scoped timing{AlnPerfCounters::acquire};"));
    CHECK(Has(ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp"), "AlnPerfCounters::queue_submit"));
    CHECK(Has(ReadSource("gpu/shadps4/video_core/texture_cache/texture_cache.cpp"), "AlnPerfCounters::evictions.fetch_add"));
    CHECK(Has(ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp"),
              "AlnPerfCounters::PipelineCompile()"));
    CHECK(Has(ReadSource("gpu/shadps4/video_core/amdgpu/liverpool.cpp"), "AlnPerfCounters::gpu_command_thread = true;"));
    CHECK(Has(ReadSource("src/runtime_file.c"), "void runtime_file_perf(") &&
          Has(ReadSource("src/runtime_savedata.c"), "count_save_op(start);"));

    // ALN-8JRN3K: timestamps bracket every draw-scheduler command buffer outside render passes and are read only for
    // ticks already complete; categories are stamped where passes and dispatches already begin and end.
    const auto order = [](const std::string& text, const char* first, const char* second) {
        const auto a = text.find(first);
        return a != std::string::npos && text.find(second, a) != std::string::npos;
    };
    CHECK(order(scheduler, "Check<\"begin a command buffer\">(current_cmdbuf.begin(begin_info));",
                "gpu_time->Begin(current_cmdbuf);"));
    CHECK(order(scheduler, "ReplayEndRendering(current_cmdbuf);\n    }\n    if (gpu_time) {\n        gpu_time->End("
                           "current_cmdbuf, signal_value);",
                "Check<\"end a command buffer\">(current_cmdbuf.end());"));
    CHECK(order(scheduler, "work_semaphore.Refresh();\n    if (gpu_time) {\n        gpu_time->Collect(work_semaphore);",
                "AllocateWorkerCommandBuffers();\n    direct_mode = false;"));
    CHECK(order(scheduler, "SyncReusedAttachments();\n    MarkGpuTime({AlnGpuTime::Category::RenderPass});",
                "ReplayBeginRendering(current_cmdbuf, rendering_info);"));
    CHECK(Has(scheduler, "Record([this](vk::CommandBuffer cmdbuf) { ReplayEndRendering(cmdbuf); });\n    "
                         "MarkGpuTime({AlnGpuTime::Category::Other});"));
    CHECK(Has(scheduler, "if (timeline == Common::GpuTrace::Timeline::Draw) {\n        gpu_time = GpuTimeQueries::Create"));
    const std::string queries = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_gpu_time.cpp");
    CHECK(!Has(queries, "eWait") && order(queries, "if (!semaphore.IsFree(block.tick)) {", "Read(block, index);"));
    CHECK(Has(queries, "if (block.pending) {") && Has(queries, "counters.untimed.fetch_add(1"));
    CHECK(Count(raster, "scheduler.MarkGpuTime({ComputeCategory(cs), cs.pgm_hash});") == 2 &&
          Count(raster, "});\n    scheduler.MarkGpuTime({AlnGpuTime::Category::Other});\n    DebugState.IncDispatch();") == 2);
    const std::string presenter = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    CHECK(order(presenter, "draw_scheduler.EndGpuTimeFrame(AlnPerf::monitor.OpenIncident());",
                "draw_scheduler.Flush(info);") &&
          Has(presenter, "draw_scheduler.MarkGpuTime({AlnGpuTime::Category::PostProcess});"));
    CHECK(Has(driver, "m[AlnPerf::GpuBusyNs] = load(gpu_time.busy_ns);") &&
          Has(driver, "m[AlnPerf::GpuOtherNs + c] = load(gpu_time.category_ns[c]);") &&
          Has(driver, "AlnPerf::monitor.SetExtras(IncidentExtras);"));
    CHECK(int(AlnPerf::GpuPostProcessNs) - int(AlnPerf::GpuOtherNs) + 1 == int(AlnGpuTime::NumCategories) &&
          int(AlnGpuTime::Category::PostProcess) + 1 == int(AlnGpuTime::NumCategories));
    CHECK(Has(ReadSource("gpu/shadps4/video_core/texture_cache/texture_cache.cpp"),
              "AlnGpuTime::shared.memory = std::move(text);"));
}

} // namespace

int main() {
    TestStable();
    TestShortDropsAt45();
    TestDropsTo30();
    TestSingleFrames();
    TestStutterMerging();
    TestCausesMeasured();
    TestStallsWithoutFrames();
    TestExpectedPauses();
    TestTargetChange();
    TestRetention();
    TestSlowLogAndOverhead();
    TestCommandThreadMetrics();
    TestShaderSampler();
    TestDrawLoadReporter();
    TestTickClock();
    TestGpuTimeArithmetic();
    TestGpuTimeDetailPolicy();
    TestGpuExecutionAttribution();
    TestSources();
    std::printf("perf monitor tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
