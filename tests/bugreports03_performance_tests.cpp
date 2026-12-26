// Bug report lot 03 (ALN-NSELDD, ALN-C7FG6B, ALN-39TDJL, ALN-5SDHA5): the reported computers in simulated time, by the
// rules of 0.3.0, of the fixes since and of now, and the part of a bug report that has to explain such a session. Lines
// beginning with REPORT are the tables of the validation report; every rate in them is simulated unless it says measured.
#include "bugreports03_performance.h"

#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>

extern const std::vector<Issue5::Mutant> BugReports03Mutants;

namespace {

using namespace BugReports03;

enum Part { Intel, Deck, Ukraine, Nvidia, PartCount };

const struct {
    const char* ticket;
    Part part;
} Tickets[] = {
    {"ALN-NSELDD", Intel},
    {"ALN-C7FG6B", Deck},
    {"ALN-39TDJL", Ukraine},
    {"ALN-5SDHA5", Nvidia},
};

struct Environment {
    Part part;
    const char* name;
    const char* measured; ///< frames a second in the report, version 0.3.0
    Machine machine;
    double readbacks; ///< of the command thread's time: waits for data from the GPU, which issue #13 takes out
    double least;     ///< frames a second now
};

const Environment Environments[] = {
    {Intel, "Intel, mission", "47.2", {.game = 15, .commands = 16.3, .gpu = 9, .display_hz = 119.95, .jitter = 0.05}, 4.9, 59.5},
    {Intel, "Intel, heavier seconds", "40-43 (player)", kIntel, 4.9, 59.5},
    {Deck, "Deck, before a mission, shown at 30", "31", With(kDeck, [](Machine& m) { m.limit_hz = 30; }), 0, 59.5},
    {Deck, "Deck, before a mission, shown at 40", "-", kDeck, 0, 59.5},
    {Deck, "Deck, before a mission, shown at 45", "-", With(kDeck, [](Machine& m) { m.limit_hz = 45; }), 0, 59.5},
    {Deck, "Deck, before a mission, shown at 60", "60.0", With(kDeck, [](Machine& m) { m.limit_hz = 0; }), 0, 59.5},
    {Deck, "Deck, mission", "39.7", {.game = 15, .commands = 19.4, .gpu = 14, .display_hz = 89.89, .gamescope = true, .jitter = 0.05}, 5.5, 58.5},
    {Ukraine, "Ukraine, 2400 draws", "54.8",
     {.game = 15, .commands = 16.2, .gpu = 10.8, .setting = 120, .display_hz = 120, .gamescope = true, .jitter = 0.05}, 2.8, 59.5},
    {Ukraine, "Ukraine, 2900 draws", "50.4", kUkraine, 3.5, 59},
    {Nvidia, "NVIDIA, 30 Original", "30.0", With(kNvidia, [](Machine& m) { m.flip_rate = 1; }), 4.5, 29.9},
    {Nvidia, "NVIDIA, menu", "60.0", kNvidia, 0, 59.5},
    {Nvidia, "NVIDIA, menu, VSync on 50 Hz", "-", With(kNvidia, [](Machine& m) { m.vsync = true; }), 0, 59.5},
};

void CheckRules(const Machine& m, const Totals& t) {
    CHECK_SEEN(t.wrong.empty(), t.wrong);
    CHECK_SEEN(double(t.frames) <= t.seconds * 60 / (m.flip_rate + 1) + 4, "game speed " + Number(GameSpeed(m, t), 4));
    CHECK_SEEN(t.frames - t.flips <= 4, std::to_string(t.frames - t.flips) + " frames under way");
    CHECK_SEEN(t.presenter <= 1, std::to_string(t.presenter) + " waiting for the presenter");
}

void TestEnvironments(Part part) {
    std::printf("REPORT Game frames a second / new frames shown a second by the rules of each version, 60 simulated seconds. The "
                "readbacks column takes out all the time those waits had, which is the most issue #13 can give back.\n");
    std::printf("REPORT %-36s | %-14s | %-13s | %-13s | %-13s | %-13s | %-13s | %s\n", "environment", "measured 0.3.0", "0.3.0",
                "only #5", "only #13", "#5 and #13", "now", "ms to the screen, 0.3.0 -> now");
    for (const Environment& e : Environments) {
        if (e.part != part) {
            continue;
        }
        const CheckedInput input{e.name};
        const auto play = [&](bool pacing, bool readbacks, bool presenter) {
            return Play(With(e.machine, [&](Machine& m) {
                m.before = !pacing;
                m.every_frame = !presenter;
                m.commands -= readbacks ? e.readbacks : 0;
            }));
        };
        const Totals released = play(false, false, false), pacing = play(true, false, false), readbacks = play(false, true, false),
                     both = play(true, true, false), now = play(true, true, true);
        CheckRules(e.machine, now);
        for (const Totals* earlier : {&released, &pacing, &readbacks, &both}) {
            CHECK_SEEN(now.Fps() > earlier->Fps() - 0.3, Number(now.Fps()) + " after " + Number(earlier->Fps()));
            CHECK_SEEN(now.NewFramesShown() > earlier->NewFramesShown() - 0.5, Number(now.NewFramesShown()) + " after " + Number(earlier->NewFramesShown()));
        }
        CHECK_SEEN(now.Fps() > e.least, Number(now.Fps()));
        CHECK_SEEN(now.shown_latency_ms < released.shown_latency_ms + 1, Number(released.shown_latency_ms) + " -> " + Number(now.shown_latency_ms));
        const auto cell = [](const Totals& t) { return Number(t.Fps()) + " / " + Number(t.NewFramesShown()); };
        std::printf("REPORT %-36s | %-14s | %-13s | %-13s | %-13s | %-13s | %-13s | %s -> %s\n", e.name, e.measured, cell(released).c_str(),
                    cell(pacing).c_str(), cell(readbacks).c_str(), cell(both).c_str(), cell(now).c_str(),
                    Number(released.shown_latency_ms).c_str(), Number(now.shown_latency_ms).c_str());
    }
}

/// Every Frame rate mode on every display, with and without a limit outside: the game keeps its rate, the display gets as
/// many new frames as it can show, and the presents in all follow the display.
void TestModes() {
    struct Mode {
        const char* name;
        int setting, flip_rate;
    };
    for (const Mode mode : {Mode{"30 Original", 60, 1}, Mode{"60", 60, 0}, Mode{"120", 120, 0}, Mode{"Unlimited", 0, 0}}) {
        for (const double hz : {50.0, 60.0, 90.0, 120.0}) {
            for (const double limit : {0.0, 30.0, 40.0, 45.0}) {
                for (const bool gamescope : {false, true}) {
                    const Machine m{.game = 6, .commands = 8, .gpu = 6, .flip_rate = mode.flip_rate, .setting = mode.setting,
                                    .display_hz = hz, .gamescope = gamescope, .limit_hz = limit, .jitter = 0.05};
                    const CheckedInput input{std::string(mode.name) + ", " + Number(hz, 0) + " Hz, limit " + Number(limit, 0) +
                                             (gamescope ? ", Gamescope" : "")};
                    const Totals t = Play(m, 20);
                    CheckRules(m, t);
                    const double game = mode.flip_rate ? 30 : 60, display = limit > 0 ? std::min(limit, hz) : hz;
                    CHECK_SEEN(std::abs(t.Fps() - game) < 0.3, Number(t.Fps()));
                    CHECK_SEEN(std::abs(t.NewFramesShown() - std::min(game, display)) < 1.5, Number(t.NewFramesShown()));
                    CHECK_SEEN(t.PresentsPerSecond() < display + 1, Number(t.PresentsPerSecond()));
                }
            }
        }
    }
}

/// 30, 60 and 120 minutes: the same speed at the end as at the start and no queue that grows.
void TestSessions(Part part) {
    for (const Environment& e : Environments) {
        if (e.part != part) {
            continue;
        }
        const CheckedInput input{std::string(e.name) + ", two hours"};
        Pipeline pipeline = Pipeline<Production>{e.machine};
        pipeline.Until(600);
        const double first = pipeline.Seen().Fps();
        double from = 600;
        for (const double minutes : {30.0, 60.0, 120.0}) {
            const std::uint64_t flips = pipeline.Seen().flips;
            pipeline.Until(minutes * 60);
            const Totals t = pipeline.Seen();
            CheckRules(e.machine, t);
            const double rate = double(t.flips - flips) / (minutes * 60 - from);
            CHECK_SEEN(std::abs(rate - first) < 0.3, Number(first, 2) + " -> " + Number(rate, 2) + " after " + Number(minutes, 0) + " minutes");
            from = minutes * 60;
        }
    }
}

/// A limit switched on and off, another display, a minimized window and a pause while playing: the game does not notice.
void TestChangesWhilePlaying() {
    Pipeline pipeline = Pipeline<Production>{With(kDeck, [](Machine& m) { m.pause_at = 26, m.pause = 2; })};
    double at = 0;
    for (const auto& [limit, hz, setting, minimized] : {std::tuple{40.0, 89.89, 60, false}, {0.0, 89.89, 120, false}, {30.0, 60.0, 0, false},
                                                        {0.0, 50.0, 60, false}, {0.0, 50.0, 60, true}, {45.0, 120.0, 120, false}}) {
        pipeline.m.limit_hz = limit;
        pipeline.m.display_hz = hz;
        pipeline.m.setting = setting;
        pipeline.m.minimized = minimized;
        pipeline.SettingsChanged();
        at += 5;
        pipeline.Until(at);
    }
    const Totals t = pipeline.Seen();
    CheckRules(pipeline.m, t);
    CHECK_SEEN(t.flips >= 28 * 60 - 6, std::to_string(t.flips) + " of " + std::to_string(28 * 60));
}

/// Frames handed over, replaced and shown on two threads: each comes back exactly once, in order, and three are enough.
void TestPresenterThreads() {
    constexpr int Frames = 20'000;
    Bounded("the game's flips and the presenter", [] {
        AlnPresent::SwapQueue<int> queue;
        std::mutex mutex;
        std::condition_variable changed;
        std::vector<int> returned(Frames);
        int free = 3, shown = 0, last = -1, disorder = 0;
        bool over = false;
        std::thread presenter([&] {
            std::unique_lock lock{mutex};
            while (true) {
                queue.Finished();
                changed.wait(lock, [&] { return over || !queue.Empty(); });
                if (queue.Empty()) {
                    return;
                }
                const int frame = queue.Take();
                lock.unlock();
                std::this_thread::yield();
                lock.lock();
                disorder += frame <= last;
                last = frame;
                ++shown;
                ++returned[frame];
                ++free;
                changed.notify_all();
            }
        });
        for (int frame = 0; frame < Frames; ++frame) {
            std::unique_lock lock{mutex};
            changed.wait(lock, [&] { return free > 0; });
            --free;
            if (const auto replaced = queue.PushFlip(frame)) {
                ++returned[*replaced];
                ++free;
            }
            changed.notify_all();
        }
        {
            std::scoped_lock lock{mutex};
            over = true;
        }
        changed.notify_all();
        presenter.join();
        CHECK(std::all_of(returned.begin(), returned.end(), [](int times) { return times == 1; }));
        CHECK_SEEN(free == 3 && disorder == 0 && last == Frames - 1 && shown > 0,
                   std::to_string(free) + " free, " + std::to_string(disorder) + " out of order, last " + std::to_string(last));
    });
}

std::string ReadSource(const char* path) {
    std::ifstream file(std::filesystem::path(ALN_SOURCE_DIR) / path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(file), {}};
    std::erase(text, '\r');
    return text;
}

/// The log tells such a session from a slow computer.
void TestLog() {
    AlnPacingStats::Window window;
    window.replaced = 1187;
    CHECK(Has(AlnPacingStats::PaceLine(window), "1187 frames not shown (the presenter still had an older one)"));
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(Has(driver, "window.replaced = AlnPacingStats::replaced.load() - replaced_;"));
    CHECK(Has(driver, "AlnPacingStats::replaced.fetch_add(1, std::memory_order_relaxed);"));
    CHECK(Has(ReadSource("launcher/incident_report.cpp"), "out.performance = performance_.Text();"));
}

/// Sections of any session stay in their size and say what they leave out.
void TestReportSizes() {
    for (const int incidents : {1, 2, 20, 49, 120, 460}) {
        for (const std::size_t rows : {std::size_t(0), std::size_t(18), std::size_t(33), std::size_t(90)}) {
            const CheckedInput input{std::to_string(incidents) + " incidents of " + std::to_string(rows) + " rows"};
            const std::string text = Session<ProductionReport>(incidents, rows);
            CHECK_SEEN(text.size() <= aln::kPerformanceReportBytes, std::to_string(text.size()));
            CHECK(text.starts_with("PERFORMANCE REPORT BEGIN\n") && text.ends_with("PERFORMANCE REPORT END\n"));
            CHECK(Has(text, "Performance incidents this run: ") && Has(text, " incident blocks in the log, "));
        }
    }
}

struct Proof {
    CounterProof proof;
    Part part;
};

const Proof Proofs[] = {
    {{"slow-game-waits-for-a-vblank", "a frame just over a vblank costs no second one", "18 ms of work"}, Intel},
    {{"heavy-game-counts-as-settled", "a frame just over a vblank costs no second one", "18 ms of work"}, Intel},
    {{"heavy-frame-waits-for-a-vblank", "a late frame among repeats is shown at once", "17.5 ms of work"}, Ukraine},
    {{"every-frame-waits-its-turn", "a frame limit below the game's rate leaves the game its speed", "limited to 30 the game runs at 30"}, Deck},
    {{"older-frame-shown", "the newest frame is the one shown", "frame 1 is shown"}, Deck},
    {{"replaced-frame-lost", "a frame that is not shown comes back at once", "lost to the game"}, Deck},
    {{"repeats-queue-up", "repeats take no present from a new frame", "show a new frame"}, Deck},
    {{"every-frame-waits-its-turn", "a display below the game's rate leaves the game its speed", "with VSync on 50 Hz the game runs at 50"}, Nvidia},
    {{"long-frame-made-up", "a frame of five seconds is not made up", "a second flip in one slot"}, Nvidia},
    {{"gameplay-flips-every-vblank", "gameplay at 30 and menus at 60 keep their rates", "in 10 s of gameplay"}, Nvidia},
    {{"worst-frame-not-first", "a bug report has the worst frame's incident whole", "has only its line"}, Nvidia},
    {{"line-without-a-cause", "each listed incident has its worst frame and cause", "no cause in: P7"}, Nvidia},
    {{"worst-frame-gives-way", "the worst frame stays through a long session", "gave way to others"}, Nvidia},
    {{"whole-incidents-take-the-room", "a bug report lists every incident", "of 49 incidents are missing"}, Ukraine},
};

Check Find(const std::vector<Property>& properties, std::string_view name) {
    for (const Property& property : properties) {
        if (property.name == name) {
            return property.check;
        }
    }
    return nullptr;
}

void TestCounterProofs(std::span<const Part> parts) {
    std::vector<Property> source = Pacing<Production>();
    for (const Property& property : Reporting<ProductionReport>()) {
        source.push_back(property);
    }
    for (const Mutant& mutant : BugReports03Mutants) {
        CHECK_SEEN(std::any_of(std::begin(Proofs), std::end(Proofs), [&](const Proof& p) { return std::string_view(p.proof.mutant) == mutant.id; }),
                   std::string(mutant.id) + " has no check");
    }
    for (const Proof& proof : Proofs) {
        if (std::find(parts.begin(), parts.end(), proof.part) == parts.end()) {
            continue;
        }
        const Check check = Find(source, proof.proof.property);
        const std::string baseline = check ? CheckProperty(proof.proof.property, check) : "no such property";
        CheckMutant(proof.proof, baseline, [&]() -> std::string {
            for (const Mutant& mutant : BugReports03Mutants) {
                if (std::string_view(mutant.id) == proof.proof.mutant) {
                    if (const Check changed = Find(mutant.properties, proof.proof.property)) {
                        return changed();
                    }
                }
            }
            throw std::runtime_error("no such copy");
        });
    }
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
    std::vector<Part> parts{Intel, Deck, Ukraine, Nvidia};
    if (argc > 1) {
        parts.clear();
        for (const auto& ticket : Tickets) {
            if (argc == 3 && std::string_view(argv[1]) == "--report" && std::string_view(argv[2]) == ticket.ticket) {
                parts.push_back(ticket.part);
            }
        }
        if (parts.empty()) {
            std::printf("usage: %s [--report TICKET]\n", argv[0]);
            return 2;
        }
    }
    const auto has = [&](Part part) { return std::find(parts.begin(), parts.end(), part) != parts.end(); };
    for (const Part part : parts) {
        TestEnvironments(part);
        TestSessions(part);
    }
    if (has(Deck)) {
        TestModes();
        TestChangesWhilePlaying();
        TestPresenterThreads();
        TestLog();
    }
    if (has(Nvidia)) {
        TestReportSizes();
    }
    TestCounterProofs(parts);
    if (g_failures) {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("bug report lot 03: %d checks passed\n", g_checks);
    return 0;
}
