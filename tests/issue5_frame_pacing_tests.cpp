// Issue #5: how many of the frames a computer can make reach the game and the screen. The pacing classes are the
// production ones over simulated time (issue5_pipeline.h) or real threads; no Vulkan, no display. Lines beginning with
// REPORT are the tables of the validation report.
#include "issue5_pipeline.h"

#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>

extern const std::vector<Issue5::Mutant> Issue5Mutants;

namespace {

using namespace Issue5;

std::string ReadSource(const char* path) {
    std::ifstream file(std::filesystem::path(ALN_SOURCE_DIR) / path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(file), {}};
    std::erase(text, '\r');
    return text;
}

bool Contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

bool InOrder(const std::string& text, std::initializer_list<const char*> parts) {
    std::size_t at = 0;
    for (const char* part : parts) {
        at = text.find(part, at);
        if (at == std::string::npos) {
            return false;
        }
        at += std::string_view(part).size();
    }
    return true;
}

std::string Change(double before, double after, int digits = 1) {
    return Number(before, digits) + " -> " + Number(after, digits);
}

Machine Before(Machine machine) {
    machine.before = true;
    return machine;
}

struct Pair {
    Totals before, after;
};

Pair Both(const Machine& machine, double seconds = 60) { return {Play(Before(machine), seconds), Play(machine, seconds)}; }

/// What must hold in every run of the production rules.
void CheckRules(const Machine& m, const Totals& t) {
    CHECK_SEEN(t.wrong.empty(), t.wrong);
    CHECK_SEEN(t.flips <= t.slots, std::to_string(t.flips) + " flips in " + std::to_string(t.slots) + " slots");
    // Ahead of real time only by the frames under way.
    CHECK_SEEN(double(t.frames) <= t.seconds * 60 / (m.flip_rate + 1) + 4, "game speed " + Number(GameSpeed(m, t), 4));
    CHECK_SEEN(t.frames - t.flips <= 4, std::to_string(t.frames - t.flips) + " frames under way");
    CHECK_SEEN(t.ready <= 3, std::to_string(t.ready) + " finished frames waiting");
}

void TestModes() {
    std::printf("REPORT Frame rate modes on a fast computer (simulated; 5 ms game, 8 ms GPU command thread, 5 ms GPU).\n");
    std::printf("REPORT %-12s | %-7s | %9s | %10s | %10s | %8s | %7s\n", "mode", "display", "new/s", "presents/s", "repeated/s",
                "speed", "skipped");
    struct Mode {
        const char* name;
        int setting, flip_rate;
    };
    for (const Mode mode : {Mode{"30 Original", 60, 1}, Mode{"60", 60, 0}, Mode{"90", 90, 0}, Mode{"120", 120, 0}, Mode{"144", 144, 0},
                            Mode{"165", 165, 0}, Mode{"240", 240, 0}, Mode{"Unlimited", 0, 0}}) {
        for (const double hz : {59.94, 60.0, 90.0, 119.95, 120.0, 144.0, 165.0}) {
            const Machine machine{.flip_rate = mode.flip_rate, .setting = mode.setting, .display_hz = hz, .vsync = false};
            const CheckedInput input{std::string(mode.name) + " on " + Number(hz, 2) + " Hz"};
            const Totals t = Play(machine, 20);
            CheckRules(machine, t);
            const double game = mode.flip_rate ? 30 : 60;
            const double wanted = mode.setting == 60 ? game : std::max(game, std::min(mode.setting ? mode.setting : 1e9, std::round(hz)));
            CHECK_SEEN(std::abs(t.Fps() - game) < 0.3, Number(t.Fps()));
            CHECK_SEEN(std::abs(t.PresentsPerSecond() - wanted) < 1, Number(t.PresentsPerSecond()));
            CHECK_SEEN(SkippedSteps(machine, t) <= 2, std::to_string(SkippedSteps(machine, t)));
            CHECK(t.presenter <= 2);
            if (hz == 60.0 || hz == 144.0 || hz == 165.0) {
                std::printf("REPORT %-12s | %4.0f Hz | %9.1f | %10.1f | %10.1f | %8.3f | %7llu\n", mode.name, hz, t.Fps(),
                            t.PresentsPerSecond(), double(t.repeats) / t.seconds, GameSpeed(machine, t),
                            static_cast<unsigned long long>(SkippedSteps(machine, t)));
            }
        }
    }
}

/// The slowest thread needs `ms` a frame; the others less. Nothing is faster than that or than the game's own rate.
void TestCosts() {
    std::printf("REPORT Frames a second by the time of the slowest thread, before -> after (simulated, 5%% jitter). Possible is the "
                "rate that time allows; what is missing to it was lost by the port. \"free\": the game has given up waiting for its "
                "flips.\n");
    std::printf("REPORT %8s | %-8s | %-15s | %-15s | %-8s | %-15s | %-15s\n", "ms", "60: can", "after waits", "free", "30: can",
                "after waits", "free");
    for (const double ms : {8.0, 12.0, 15.0, 16.0, 16.5, 16.67, 17.0, 18.0, 20.0, 23.0, 25.0, 30.0, 33.33, 40.0}) {
        std::string row;
        for (const int flip_rate : {0, 1}) {
            const double possible = std::min(60.0 / (flip_rate + 1), 1000 / ms);
            row += " | " + Number(possible);
            row.resize(row.size() + (8 - Number(possible).size()), ' ');
            for (const bool waits : {true, false}) {
                const Machine machine{.game = ms - 1, .commands = ms, .gpu = 0.6 * ms, .flip_rate = flip_rate, .engine_waits = waits,
                                      .jitter = 0.05};
                const CheckedInput input{Number(ms, 2) + " ms, flip rate " + std::to_string(flip_rate) + (waits ? "" : ", free")};
                const Pair run = Both(machine);
                CheckRules(machine, run.after);
                CHECK_SEEN(run.after.Fps() <= possible * 1.01, Number(run.after.Fps()));
                CHECK_SEEN(run.after.Fps() > run.before.Fps() - 0.3, Change(run.before.Fps(), run.after.Fps()));
                CHECK_SEEN(run.after.Fps() > possible * 0.93, Number(run.after.Fps()) + " of " + Number(possible));
                std::string cell = Change(run.before.Fps(), run.after.Fps());
                cell.resize(15, ' ');
                row += " | " + cell;
            }
        }
        std::printf("REPORT %8s%s\n", Number(ms, 2).c_str(), row.c_str());
    }
    // One wait for a vblank more than the work needs: the old rules lost a third of the frames of a 17 ms game.
    const Pair just_over = Both({.game = 16, .commands = 17, .gpu = 10, .jitter = 0.05});
    CHECK_SEEN(just_over.before.Fps() < 48 && just_over.after.Fps() > 56, Change(just_over.before.Fps(), just_over.after.Fps()));
    CHECK_SEEN(just_over.before.lost_ms > 100 * just_over.after.lost_ms, Change(just_over.before.lost_ms, just_over.after.lost_ms));
}

void PrintScenarioHead() {
    std::printf("REPORT %-44s | %-14s | %-16s | %-14s | %-12s | %-14s | %-12s | %-6s | %-16s\n", "scenario", "new/s", "presents/s",
                "game speed", "skipped/s", "lost waits/s", "missed/s", "queue", "drift s/min");
}

void PrintScenario(const char* name, const Machine& m, const Pair& run) {
    const auto missed = [](const Totals& t) { return double(t.slots - t.flips) / t.seconds; };
    std::printf("REPORT %-44s | %-14s | %-16s | %-14s | %-12s | %-14s | %-12s | %-6s | %-16s\n", name,
                Change(run.before.Fps(), run.after.Fps()).c_str(),
                Change(run.before.PresentsPerSecond(), run.after.PresentsPerSecond()).c_str(),
                Change(GameSpeed(m, run.before), GameSpeed(m, run.after), 2).c_str(),
                Change(double(SkippedSteps(m, run.before)) / run.before.seconds, double(SkippedSteps(m, run.after)) / run.after.seconds)
                    .c_str(),
                Change(double(run.before.stale_vblank_waits) / run.before.seconds,
                       double(run.after.stale_vblank_waits) / run.after.seconds)
                    .c_str(),
                Change(missed(run.before), missed(run.after)).c_str(),
                (std::to_string(run.before.ready) + " -> " + std::to_string(run.after.ready)).c_str(),
                Change(DriftPerMinute(m, run.before), DriftPerMinute(m, run.after)).c_str());
}

/// The rates of the reports, from times a computer of that kind may need. They show what the rules do with such times, not
/// what the reporters' computers did.
void TestScenarios() {
    std::printf("REPORT Scenarios, before -> after, 60 simulated seconds with 5%% jitter: chosen times, not measurements of the "
                "reporters' computers.\n");
    PrintScenarioHead();
    {
        const Machine m{.game = 45, .commands = 47, .gpu = 30, .flip_rate = 1, .jitter = 0.05};
        const Pair run = Both(m);
        PrintScenario("A 30 Original, 47 ms", m, run);
        CheckRules(m, run.after);
        CHECK_SEEN(run.before.Fps() > 15 && run.before.Fps() < 18.5, Number(run.before.Fps()));
        CHECK_SEEN(run.after.Fps() > 20.4, Number(run.after.Fps()));
        const Machine near{.game = 34, .commands = 36, .gpu = 25, .flip_rate = 1, .jitter = 0.05};
        const Pair close = Both(near);
        PrintScenario("A 30 Original, 36 ms", near, close);
        CHECK_SEEN(close.after.Fps() > close.before.Fps() + 5, Change(close.before.Fps(), close.after.Fps()));
    }
    {
        const Machine m{.game = 18, .commands = 20, .gpu = 14, .jitter = 0.05};
        const Pair run = Both(m);
        PrintScenario("B 60, 20 ms", m, run);
        CheckRules(m, run.after);
        CHECK_SEEN(run.before.Fps() > 30 && run.before.Fps() < 35, Number(run.before.Fps()));
        CHECK_SEEN(run.after.Fps() > 49, Number(run.after.Fps()));
    }
    {
        const Machine m{.game = 18, .commands = 20, .gpu = 14, .setting = 0, .display_hz = 165, .jitter = 0.05};
        const Pair run = Both(m);
        PrintScenario("C Unlimited on 165 Hz, 20 ms", m, run);
        CheckRules(m, run.after);
        CHECK_SEEN(run.before.PresentsPerSecond() > 120 && GameSpeed(m, run.before) < 0.6, Number(GameSpeed(m, run.before), 3));
        CHECK_SEEN(GameSpeed(m, run.after) > 0.8, Number(GameSpeed(m, run.after), 3));
        CHECK_SEEN(run.after.PresentsPerSecond() < 166, Number(run.after.PresentsPerSecond()));
    }
    {
        const Machine m{.game = 15, .commands = 20, .gpu = 16, .jitter = 0.05};
        const Pair run = Both(m);
        PrintScenario("D 60, 20 ms, GPU 16 ms", m, run);
        CheckRules(m, run.after);
        CHECK_SEEN(run.before.Fps() >= 39.5 && run.before.Fps() < 43.5, Number(run.before.Fps()));
        CHECK_SEEN(run.before.gpu_busy > 0.6 && run.before.gpu_busy < 0.7, Number(run.before.gpu_busy, 2));
        CHECK_SEEN(run.before.commands_busy < 0.85, Number(run.before.commands_busy, 2));
        CHECK_SEEN(run.after.Fps() > 49, Number(run.after.Fps()));
        std::printf("REPORT %-44s | GPU busy %.0f%% -> %.0f%%, GPU command thread busy %.0f%% -> %.0f%%\n", "  its threads",
                    run.before.gpu_busy * 100, run.after.gpu_busy * 100, run.before.commands_busy * 100,
                    run.after.commands_busy * 100);
    }
    {
        double fps[2][2];
        int at = 0;
        for (const double gpu : {16.0, 7.0}) {
            const Machine m{.game = 15, .commands = 20, .gpu = gpu, .jitter = 0.05};
            const Pair run = Both(m);
            PrintScenario(gpu > 10 ? "E as D at 1080p, GPU 16 ms" : "E the same at 720p, GPU 7 ms", m, run);
            CheckRules(m, run.after);
            fps[0][at] = run.before.Fps();
            fps[1][at++] = run.after.Fps();
        }
        // Work the resolution does not change sets the rate before and after.
        CHECK_SEEN(std::abs(fps[0][0] - fps[0][1]) < 1.5 && std::abs(fps[1][0] - fps[1][1]) < 1.5, Change(fps[0][0], fps[0][1]));
    }
    // The limit is on what is shown: the game keeps its speed, and half of its frames are not shown.
    for (const double hz : {60.0, 90.0, 120.0}) {
        const Machine m{.game = 8, .commands = 10, .gpu = 8, .setting = 60, .display_hz = hz, .gamescope = true, .limit_hz = 30,
                        .jitter = 0.05};
        const Pair run = Both(m);
        PrintScenario(("F Steam Deck, " + Number(hz, 0) + " Hz, limited to 30 outside").c_str(), m, run);
        const CheckedInput input{"limited to 30 on " + Number(hz, 0) + " Hz"};
        CheckRules(m, run.after);
        CHECK_SEEN(std::abs(run.after.PresentsPerSecond() - 30) < 0.5, Number(run.after.PresentsPerSecond()));
        CHECK_SEEN(run.before.Fps() < 30.5 && run.after.Fps() > 59.5, Change(run.before.Fps(), run.after.Fps()));
        CHECK_SEEN(run.after.presenter <= 1, std::to_string(run.after.presenter));
        CHECK_SEEN(run.after.shown_latency_ms < run.before.shown_latency_ms, Change(run.before.shown_latency_ms, run.after.shown_latency_ms));
    }
    {
        const Machine m{.game = 8, .commands = 10, .gpu = 8, .flip_rate = 1, .gamescope = true, .limit_hz = 30, .jitter = 0.05};
        const Pair run = Both(m);
        PrintScenario("F the same with 30 Original", m, run);
        CheckRules(m, run.after);
        CHECK_SEEN(std::abs(GameSpeed(m, run.after) - 1) < 0.01, Number(GameSpeed(m, run.after), 3));
    }
}

/// A computer that keeps up plays as before: the same rate, even presents, and as long from a frame's start to its flip;
/// a game that no longer waits for its flips may keep one display buffer more filled.
void TestComfortableGameIsUnchanged() {
    std::printf("REPORT A computer that keeps up, before -> after (simulated): frames a second and ms from a frame's start to its flip.\n");
    for (const int flip_rate : {0, 1}) {
        for (const double ms : {4.0, 8.0, 10.0, 12.0}) {
            for (const bool waits : {true, false}) {
                const Machine m{.game = ms, .commands = ms + 1, .gpu = ms, .flip_rate = flip_rate, .engine_waits = waits, .jitter = 0.05};
                const CheckedInput input{Number(ms) + " ms, flip rate " + std::to_string(flip_rate) + (waits ? "" : ", free")};
                const Pair run = Both(m);
                CheckRules(m, run.after);
                CHECK_SEEN(std::abs(run.after.Fps() - run.before.Fps()) < 0.3, Change(run.before.Fps(), run.after.Fps()));
                CHECK_SEEN(run.after.latency_ms < run.before.latency_ms + (waits ? 0.5 : 6), Change(run.before.latency_ms, run.after.latency_ms));
                CHECK_SEEN(run.after.present_p95_ms < run.before.present_p95_ms + 0.5, Change(run.before.present_p95_ms, run.after.present_p95_ms));
                std::printf("REPORT %5.0f ms at %d%s | %s | %s\n", ms, 60 / (flip_rate + 1), waits ? "      " : ", free",
                            Change(run.before.Fps(), run.after.Fps()).c_str(), Change(run.before.latency_ms, run.after.latency_ms).c_str());
            }
        }
    }
}

void TestDisturbances() {
    for (const double jitter : {0.0, 0.05, 0.15}) {
        for (const double oversleep : {0.0, 1.0, 3.0}) {
            for (const double ms : {8.0, 16.0, 17.0, 34.0}) {
                for (const int flip_rate : {0, 1}) {
                    const Machine m{.game = ms - 1, .commands = ms, .gpu = 0.6 * ms, .flip_rate = flip_rate, .jitter = jitter, .oversleep = oversleep};
                    const CheckedInput input{Number(ms) + " ms, jitter " + Number(jitter, 2) + ", oversleep " + Number(oversleep) +
                                             ", flip rate " + std::to_string(flip_rate)};
                    const Pair run = Both(m, 30);
                    CheckRules(m, run.after);
                    CHECK_SEEN(run.after.Fps() > run.before.Fps() - 0.5, Change(run.before.Fps(), run.after.Fps()));
                }
            }
        }
    }
    // Frames ready just before and just after the vblank.
    for (const double ms : {16.6, 16.7, 16.8}) {
        const Machine m{.game = 10, .commands = ms, .gpu = 8};
        const CheckedInput input{Number(ms) + " ms"};
        const Totals t = Play(m);
        CheckRules(m, t);
        CHECK_SEEN(t.Fps() > 59, Number(t.Fps()));
    }
}

/// After a stall, a pause or a change of the settings the game goes on at its rate and nothing is made up.
void TestInterruptions() {
    for (const double stall : {50.0, 300.0, 2500.0}) {
        const Machine m{.jitter = 0.05, .stall_at = 10.001, .stall = stall};
        const CheckedInput input{"a stall of " + Number(stall, 0) + " ms"};
        Pipeline pipeline = Pipeline<Production>{m};
        pipeline.Until(10);
        const Totals before = pipeline.Seen();
        pipeline.Until(20);
        const Totals after = pipeline.Seen();
        CheckRules(m, after);
        const double frames = double(after.flips - before.flips), possible = (10 - stall / 1000) * 60;
        CHECK_SEEN(frames <= possible + 4 && frames > possible - 6, Number(frames, 0) + " frames of " + Number(possible, 0));
    }
    {
        const Machine m{.jitter = 0.05, .pause_at = 5, .pause = 3};
        Pipeline pipeline = Pipeline<Production>{m};
        pipeline.Until(5.2);
        const std::uint64_t at_pause = pipeline.Seen().flips;
        pipeline.Until(7.9);
        CHECK_SEEN(pipeline.Seen().flips == at_pause, std::to_string(pipeline.Seen().flips - at_pause));
        pipeline.Until(18);
        const Totals after = pipeline.Seen();
        CHECK_SEEN(after.wrong.empty(), after.wrong);
        CHECK_SEEN(after.flips - at_pause <= 604 && after.flips - at_pause > 594, std::to_string(after.flips - at_pause));
    }
    {
        // Frame rate, VSync, display and window change while playing; the game does not notice.
        const Totals steady = Play({.jitter = 0.05}, 30);
        Pipeline pipeline = Pipeline<Production>{Machine{.jitter = 0.05}};
        double at = 0;
        for (const auto& [setting, hz, vsync, minimized] :
             {std::tuple{60, 60.0, true, false}, {120, 119.95, false, false}, {30, 119.95, true, false}, {0, 165.0, false, false},
              {0, 60.0, true, true}, {90, 90.0, true, false}}) {
            pipeline.m.setting = setting;
            pipeline.m.display_hz = hz;
            pipeline.m.vsync = vsync;
            pipeline.m.minimized = minimized;
            pipeline.SettingsChanged();
            at += 5;
            pipeline.Until(at);
        }
        const Totals changed = pipeline.Seen();
        CHECK_SEEN(changed.wrong.empty() && changed.ready <= 3, changed.wrong);
        CHECK_SEEN(changed.frames + 3 >= steady.frames && changed.frames <= steady.frames + 3,
                   std::to_string(changed.frames) + " of " + std::to_string(steady.frames));
    }
    {
        // Gameplay at 30 Original and menus at 60: the rate follows the engine's flip rate at once.
        Pipeline pipeline = Pipeline<Production>{Machine{.flip_rate = 1, .jitter = 0.05}};
        pipeline.Until(10);
        const std::uint64_t gameplay = pipeline.Seen().flips;
        pipeline.m.flip_rate = 0;
        pipeline.Until(20);
        const std::uint64_t menu = pipeline.Seen().flips - gameplay;
        CHECK_SEEN(gameplay >= 297 && gameplay <= 303 && menu >= 596 && menu <= 603, std::to_string(gameplay) + " and " + std::to_string(menu));
    }
}

void TestTwoHours() {
    std::printf("REPORT Two simulated hours: game speed in the first and the last ten minutes, longest queues, drift at the end.\n");
    for (const Machine& m : {Machine{.jitter = 0.05}, Machine{.flip_rate = 1, .jitter = 0.05},
                             Machine{.game = 18, .commands = 20, .gpu = 14, .setting = 0, .display_hz = 144, .vsync = false, .jitter = 0.05}}) {
        Pipeline pipeline = Pipeline<Production>{m};
        pipeline.Until(600);
        const Totals first = pipeline.Seen();
        pipeline.Until(6600);
        const Totals middle = pipeline.Seen();
        pipeline.Until(7200);
        const Totals end = pipeline.Seen();
        const double last = double(end.frames - middle.frames) / StepHz(m) / 600;
        const CheckedInput input{Number(m.commands) + " ms, flip rate " + std::to_string(m.flip_rate)};
        CheckRules(m, end);
        CHECK_SEEN(std::abs(last - GameSpeed(m, first)) < 0.003, Change(GameSpeed(m, first), last, 4));
        CHECK_SEEN(end.presenter <= 3 && end.ready <= 3, std::to_string(end.presenter));
        std::printf("REPORT %2.0f ms, %d FPS game | speed %.3f, %.3f | finished frames %zu, presenter %zu | %+.1f s\n", m.commands,
                    60 / (m.flip_rate + 1), GameSpeed(m, first), last, end.ready, end.presenter, DriftPerMinute(m, end) * 120);
    }
}

/// The lock between the submitting thread and the GPU command thread, on real threads.
void TestSubmitLockThreads() {
    constexpr int Frames = 4000;
    Bounded("submissions and the GPU command thread", [] {
        AlnFlipSlots::SubmitLock lock;
        AlnFlipSlots::Pace pace; // no slot kept: every closed answer is a wait for the opening
        std::mutex mutex;
        std::condition_variable work;
        int submitted = 0;
        std::atomic<int> finished{0};
        int early = 0, refused = 0;
        std::thread commands([&] {
            for (int done = 0; done < Frames; ++done) {
                {
                    std::unique_lock held{mutex};
                    work.wait(held, [&] { return submitted > done; });
                }
                finished.store(done + 1);
                lock.Open();
            }
        });
        for (int frame = 0; frame < Frames; ++frame) {
            refused += !lock.Allowed(pace);
            lock.Wait();
            early += finished.load() != frame;
            lock.Close();
            {
                std::scoped_lock held{mutex};
                submitted = frame + 1;
            }
            work.notify_one();
        }
        commands.join();
        CHECK_SEEN(early == 0, std::to_string(early) + " frames submitted before the last was finished");
        CHECK_SEEN(refused == 0, std::to_string(refused));
    });
}

/// Flips completed by the vblank thread and by the thread that finished the frame: one at a time, in order, none lost.
void TestFlipQueueThreads() {
    constexpr int Frames = 4000;
    Bounded("flips and the vblank thread", [] {
        AlnFlipSlots::Pace pace;
        AlnFlipSlots::FlipQueue<int> queue{pace};
        std::atomic<int> inside{0}, done{0};
        std::atomic<bool> stop{false};
        int overlaps = 0, disorder = 0, slot_flips = 0, twice = 0;
        std::uint64_t slot = 0;
        const auto complete = [&](int frame, const AlnFlipSlots::Slot& at) {
            overlaps += inside.fetch_add(1) != 0;
            disorder += frame != done.load();
            slot_flips = at.vblank == slot && done.load() > 0 ? slot_flips + 1 : 1;
            slot = at.vblank;
            twice += slot_flips > 1;
            inside.fetch_sub(1);
            done.fetch_add(1);
        };
        std::thread vblanks([&] {
            for (std::uint64_t count = 0; !stop.load(); ++count) {
                queue.AtVblank(count, 0, Clock::now(), complete);
                if (count % 64 == 0) {
                    const auto closed = queue.Hold();
                    overlaps += inside.load() != 0;
                }
                std::this_thread::yield();
            }
        });
        for (int frame = 0; frame < Frames; ++frame) {
            queue.Push(frame);
            queue.AtReady(Clock::now(), complete);
            while (done.load() + 3 <= frame) {
                std::this_thread::yield();
            }
        }
        while (done.load() < Frames) {
            std::this_thread::yield();
        }
        stop.store(true);
        vblanks.join();
        CHECK_SEEN(overlaps == 0 && disorder == 0 && twice == 0,
                   std::to_string(overlaps) + " at once, " + std::to_string(disorder) + " out of order, " + std::to_string(twice) + " in one slot");
        CHECK(pace.ready == 0 && pace.on_time + pace.late == std::uint64_t(Frames));
    });
}

void TestStatistics() {
    using namespace AlnPacingStats;
    {
        Histogram h;
        for (int ms = 1; ms <= 100; ++ms) {
            h.Add(std::uint64_t(ms) * 1'000'000 - 1);
        }
        const Summary s = h.Take();
        CHECK(s.count == 100 && std::abs(s.average_ms - 50.5) < 0.01 && std::abs(s.total_ms - 5050) < 0.01);
        CHECK_SEEN(s.p95_ms == 95 && s.p99_ms == 99, Number(s.p95_ms, 2) + " " + Number(s.p99_ms, 2));
        CHECK(std::abs(s.worst_ms - 100) < 0.001);
        h.Add(5'000'000'000);
        const Summary stall = h.Take();
        CHECK(stall.count == 1 && stall.worst_ms == 5000 && stall.p95_ms == 5000);
        const Summary none = h.Take();
        CHECK(none.count == 0 && none.average_ms == 0 && none.p99_ms == 0 && none.worst_ms == 0);
    }
    Bounded("counting while the log takes its window", [] {
        Histogram h;
        std::atomic<bool> stop{false};
        constexpr int Each = 20'000;
        std::vector<std::thread> threads;
        for (int i = 0; i < 3; ++i) {
            threads.emplace_back([&] {
                for (int n = 0; n < Each; ++n) {
                    h.Add(1'000'000);
                }
            });
        }
        std::uint64_t seen = 0;
        double total = 0;
        std::thread log([&] {
            while (!stop.load()) {
                const Summary s = h.Take();
                seen += s.count;
                total += s.total_ms;
                std::this_thread::yield();
            }
        });
        for (std::thread& thread : threads) {
            thread.join();
        }
        stop.store(true);
        log.join();
        const Summary rest = h.Take();
        CHECK_SEEN(seen + rest.count == 3 * Each, std::to_string(seen + rest.count));
        CHECK(std::abs(total + rest.total_ms - 3 * Each) < 0.5);
    });
    {
        TakeWindow();
        Span span;
        span.End(CommandFinish);
        span.Begin();
        span.End(CommandFinish);
        span.End(CommandFinish);
        NotePresentQueue(2);
        NotePresentQueue(1);
        const Window w = TakeWindow();
        CHECK(w.s[CommandFinish].count == 1 && w.present_queue == 2 && TakeWindow().present_queue == 0);
    }
    {
        Window w;
        w.s[GameWork] = {3600, 50400, 14.0, 17.5, 21.0, 44.2};
        w.s[LabelWait].count = 7;
        w.s[FlipLate] = {120, 480, 4.0, 9.0, 11.0, 12.5};
        w.on_time = 3400;
        w.late = 120;
        w.missed = 80;
        w.present_queue = 2;
        w.present_mode = 2;
        w.display_hz = 119.95;
        const std::string frame = FrameLine(w), pace = PaceLine(w);
        CHECK_SEEN(Contains(frame, "game thread work 14.0/17.5/21.0/44.2 (50.4 s)") && Contains(frame, "in 7 frames"), frame);
        CHECK_SEEN(Contains(pace, "3400 flips on their vblank, 120 after it by 4.0/9.0/11.0/12.5 (0.5 s) ms, 80 slots missed"), pace);
        CHECK_SEEN(Contains(pace, "present queue at most 2; present mode Fifo, display 119.95 Hz"), pace);
        CHECK(Contains(PaceLine(Window{}), "present mode not known"));
        for (Summary& s : w.s) {
            s = {999999999, 999999999, 99999.9, 99999.9, 99999.9, 99999.9};
        }
        w.on_time = w.late = w.missed = ~0ull;
        CHECK(FrameLine(w).ends_with("the threads overlap") && PaceLine(w).ends_with("119.95 Hz"));
    }
}

/// Where the game's calls, the vblank thread and the GPU command thread reach the classes tested above.
void TestWiring() {
    const std::string gnm = ReadSource("gpu/shadps4/core/libraries/gnmdriver/gnmdriver.cpp");
    CHECK(InOrder(gnm, {"static void ResetSubmissionLock(", "submission_lock.Open();", "static void WaitGpuIdle() {", "submission_lock.Wait();",
                        "int PS4_SYSV_ABI sceGnmAreSubmitsAllowed() {", "return submission_lock.Allowed(AlnFlipSlots::pace);"}));
    CHECK(InOrder(gnm, {"s32 PS4_SYSV_ABI sceGnmSubmitDone() {", "WaitGpuIdle();", "if (!liverpool->IsGpuIdle()) {", "submission_lock.Close();",
                        "liverpool->SubmitDone();", "AlnPacingStats::game_frame.End("}));
    CHECK(Contains(gnm, "Register(Platform::InterruptId::GpuIdle, ResetSubmissionLock,"));

    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, {"void VideoOutDriver::SubmitFlipInternal(", "flips.Push({", "flips.AtReady(",
                           "if (Flip(request, slot)) {", "late_frame.Shown();"}));
    CHECK(InOrder(driver, {"if (DebugState.IsGuestThreadsPaused()) {", "flips.CloseSlot();", "continue;", "flips.AtVblank(",
                           "vblank_status.count, main_port.flip_rate, tick_start,",
                           "new_frame = true;", "Flip(request, flip_slot);", "vblank_status.count++;", "main_port.vblank_cv.notify_all();"}));
    CHECK(InOrder(driver, {"void VideoOutDriver::Close(s32 handle) {", "flips.Hold();", "main_port.is_open = false;"}));
    CHECK(InOrder(driver, {"void VideoOutDriver::RepeatLastFrame() {", "if (late_frame.TakesRepeat()) {", "return;", "RunPresenter("}));
    CHECK(InOrder(driver, {"swap_queue.Finished();", "swap_cv.wait(", "work = swap_queue.Take().run;", "work();"}));
    CHECK(InOrder(driver, {"void VideoOutDriver::RunPresenter(", "replaced = swap_queue.PushFlip(", "if (replaced) {",
                           "presenter->RetireFrame(replaced->flip);", "return;", "swap_cv.notify_one();"}));
    // One log window a minute and one line in a performance incident; nothing a frame.
    CHECK(InOrder(driver, {"void PrintFrameRate(", "AlnPacingStats::TakeWindow();", "AlnPacingStats::FrameLine(window)", "AlnPacingStats::PaceLine(window)",
                           "void Restart(", "AlnPacingStats::TakeWindow();"}));
    CHECK(InOrder(driver, {"std::vector<std::string> IncidentExtras() {", "\"guest flips (session): ", "return lines;"}));

    CHECK(InOrder(ReadSource("gpu/shadps4/core/libraries/videoout/video_out.cpp"),
                  {"sceVideoOutWaitVblank(s32 handle) {", "GameWait wait{AlnPacingStats::VblankWait};", "vblank_cv.wait("}));
    CHECK(InOrder(ReadSource("gpu/shadps4/core/libraries/kernel/equeue.cpp"),
                  {"sceKernelWaitEqueue(", "GameWait wait{AlnPacingStats::FlipWait};", "equeue->WaitForEvents(ev, num, timo);"}));
    CHECK(InOrder(ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp"),
                  {"void Scheduler::SubmitExecution(", "std::unique_lock lk{submit_mutex, std::try_to_lock};", "if (!lk) {",
                   "contended{AlnPacingStats::QueueLock};", "lk.lock();", "work_semaphore.NextTick();"}));
}

struct Proof {
    CounterProof proof;
    const char* id() const { return proof.mutant; }
};

const CounterProof Proofs[] = {
    {"late-flip-waits-for-a-vblank", "a frame that just missed its vblank flips as soon as it is ready", "waits for the next vblank"},
    {"submissions-always-wait-for-a-vblank", "a frame of 17 ms costs 17 ms", "frames a second"},
    {"lost-slot-not-noticed", "a frame of 17 ms costs 17 ms", "frames a second"},
    {"settled-game-leaves-the-vblank", "a game that keeps its slots submits at the vblank as before", "no longer submits at the vblank"},
    {"slot-takes-every-flip", "one slot takes one flip", "flips in one slot"},
    {"lost-slots-made-up", "lost slots are never made up", "flips at once after a stall"},
    {"newest-frame-first", "frames flip in the game's order", "frame 2 flips first"},
    {"presenter-holds-the-game", "a slow presenter does not hold the game back", "behind a 30 Hz presenter"},
    {"original-rate-flips-every-vblank", "30 Original stays at 30", "the original 30 FPS game runs at"},
    {"pause-keeps-the-slot", "nothing flips in a pause", "flips while the game is paused"},
    {"opening-wakes-nobody", "opening submissions wakes the waiting game", "sleeps on"},
    {"repeat-counted-as-a-new-frame", "a repeated frame is no new one", "handed back as a new one"},
    {"late-frame-adds-a-present", "late frames add no presents", "at a cadence of 120"},
    {"slow-game-halved", "a slow game is shown whole at 30", "50 of 100 frames"},
    {"repeats-ignore-the-display", "repeats follow the display", "on a 120 Hz display presents 240"},
    {"window-keeps-old-values", "each log window counts its own values", "from the window before"},
    {"waits-counted-as-work", "the game's work is counted without its waits", "20.0 ms of work"},
};

void TestCounterProofs() {
    std::vector<std::string> baselines;
    const std::vector<Property> source = Properties<Production>();
    for (const Property& property : source) {
        baselines.push_back(CheckProperty(property.name, property.check));
    }
    CHECK(std::size(Proofs) == Issue5Mutants.size());
    for (const CounterProof& proof : Proofs) {
        std::size_t at = 0;
        while (at < source.size() && std::string_view(source[at].name) != proof.property) {
            ++at;
        }
        const auto mutant = std::find_if(Issue5Mutants.begin(), Issue5Mutants.end(),
                                         [&](const Mutant& m) { return std::string_view(m.id) == proof.mutant; });
        CheckMutant(proof, at < source.size() ? baselines[at] : "no such property", [&]() -> std::string {
            if (mutant == Issue5Mutants.end()) {
                throw std::runtime_error("no such copy");
            }
            return mutant->properties[at].check();
        });
    }
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
    TestModes();
    TestCosts();
    TestScenarios();
    TestComfortableGameIsUnchanged();
    TestDisturbances();
    TestInterruptions();
    TestTwoHours();
    TestSubmitLockThreads();
    TestFlipQueueThreads();
    TestStatistics();
    TestWiring();
    TestCounterProofs();
    if (g_failures) {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("issue #5 frame pacing: %d checks passed\n", g_checks);
    return 0;
}
