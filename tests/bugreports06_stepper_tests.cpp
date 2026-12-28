// ALN-M6M8EG: the game's own stepper of each prepared build, with the port's step recovery, over the frame rates, step
// costs, interruptions and session lengths of the report.
//   aln-bugreports06-stepper-tests [--report ALN-M6M8EG]
#include <cstdio>
#include <map>
#include <random>

#include "bugreports06_engine.h"

int mutant_on(const char* id) {
    return MutantOn(id);
}
int most_extra_steps(int in_the_source) {
    return g_most_extra < 0 ? in_the_source : g_most_extra;
}

namespace {

using namespace m6m8eg;

std::string Text(const char* format, auto... values) {
    char text[256];
    std::snprintf(text, sizeof(text), format, values...);
    return text;
}

struct Game {
    std::string build;
    std::vector<std::uint8_t> image;
    std::unique_ptr<Engine> enhanced, original;
};

Outcome Play(Engine& engine, float fps, const Load& load, double seconds, bool keep = false) {
    engine.Restart();
    engine.SetStep(fps);
    return engine.Run(seconds, load, keep);
}

/// What holds in every run: the steps are the game's own, in its order, and one frame has one variable update.
std::string Sound(const Outcome& o) {
    if (o.wrong_length) return Text("%llu steps of another length", (unsigned long long)o.wrong_length);
    if (o.wrong_order) return Text("%llu steps out of order", (unsigned long long)o.wrong_order);
    if (o.wrong_variable) return Text("%llu frames without their one measured update", (unsigned long long)o.wrong_variable);
    if (o.wrong_render) return Text("%llu frames without their one render", (unsigned long long)o.wrong_render);
    if (o.most > 1 + STEP_RECOVERY_MOST_EXTRA) return Text("%d steps in one frame", o.most);
    return {};
}

std::string SpeedBetween(const Outcome& o, double least, double most, const char* what) {
    if (const std::string wrong = Sound(o); !wrong.empty()) return wrong;
    if (o.Speed() < least) return Text("too slow: %.2f%% at %s", o.Speed(), what);
    if (o.Speed() > most) return Text("too fast: %.2f%% at %s", o.Speed(), what);
    return {};
}

constexpr double Rates[] = {15, 18, 20, 24, 25, 28, 29.97, 30, 32, 35, 37, 40, 45, 48, 50, 55, 58, 59, 59.94, 60};
constexpr double FasterDisplays[] = {61, 72, 75, 90, 120, 144, 165, 240};
constexpr double Fastest = 100.3; ///< 60.000 vblanks for steps of 1 / 59.94, and the lead paid back

std::string SteadyRates(Engine& engine) {
    for (const double fps : Rates) {
        const Outcome o = Play(engine, Enhanced, Paced(fps), 60);
        if (const std::string wrong = SpeedBetween(o, 99.7, Fastest, Text("%.2f FPS", fps).c_str()); !wrong.empty()) return wrong;
    }
    const Outcome slow = Play(engine, Enhanced, Paced(12), 60);
    return SpeedBetween(slow, 79.0, 81.0, "12 FPS, more than the limit");
}

/// Frames whose pacing jitters, around rates that need a whole number of steps and others.
std::string UnevenFrames(Engine& engine) {
    for (const double fps : {15.0, 20.0, 30.0, 35.0, 40.0, 45.0, 50.0}) {
        for (const double jitter : {0.001, 0.003, 0.006}) {
            std::mt19937 random{7};
            Load load = Paced(fps);
            double grid = 10.0;
            load.flip = [&](double, double ready) {
                grid += 1.0 / fps;
                return std::max(ready, grid + jitter * (double(random() % 2001) / 1000.0 - 1.0));
            };
            const Outcome o = Play(engine, Enhanced, load, 120);
            const std::string what = Text("%.0f FPS with %.0f ms of jitter", fps, jitter * 1e3);
            if (const std::string wrong = SpeedBetween(o, 99.6, Fastest, what.c_str()); !wrong.empty()) return wrong;
        }
    }
    return {};
}

std::string ChangingRates(Engine& engine) {
    struct Change {
        const char* name;
        std::function<double(double)> fps;
    };
    const auto swing = [](double a, double b, double period) {
        return [=](double t) { return a + (b - a) * (0.5 + 0.5 * std::sin(6.283185 * t / period)); };
    };
    const auto step = [](double a, double b, double at) { return [=](double t) { return t - 10.0 < at ? a : b; }; };
    const Change changes[] = {
        {"60 to 45", step(60, 45, 20)},    {"60 to 35", step(60, 35, 20)},         {"60 to 30", step(60, 30, 20)},
        {"35 to 60", step(35, 60, 20)},    {"30 to 60", step(30, 60, 20)},         {"35 to 50 and back", swing(35, 50, 7)},
        {"45 to 60 and back", swing(45, 60, 3)}, {"30 and 60 in turns", [](double t) { return int(t * 2) % 2 ? 30.0 : 60.0; }},
        {"a frame of 30 after each of 60", [n = 0](double) mutable { return ++n % 2 ? 30.0 : 60.0; }},
        {"peaks of 40 ms", [n = 0](double) mutable { return ++n % 40 ? 60.0 : 25.0; }},
        {"hordes of 12 s at 33", [](double t) { return std::fmod(t, 30.0) < 12.0 ? 33.0 : 58.0; }},
    };
    for (const Change& change : changes) {
        Load load = Paced(60);
        load.flip = [fps = change.fps](double start, double ready) mutable { return std::max(ready, start + 1.0 / fps(start)); };
        const Outcome o = Play(engine, Enhanced, load, 60);
        if (const std::string wrong = SpeedBetween(o, 99.6, Fastest, change.name); !wrong.empty()) return wrong;
    }
    return {};
}

/// Presents that repeat a frame, or that a frame generator makes, are not frames of the game.
std::string FasterThanSixty(Engine& engine) {
    for (const double display : FasterDisplays) {
        const Outcome o = Play(engine, Enhanced, OnVblanks(0, 0.0005, 0.004), 60);
        const auto presents = std::uint64_t(display * o.seconds);
        if (presents <= o.frames) return Text("%.0f presents a second are no more than the frames", display);
        if (const std::string wrong = SpeedBetween(o, 99.9, Fastest, Text("%.0f presents", display).c_str()); !wrong.empty()) return wrong;
        if (o.most != 1) return Text("%d steps in a frame at full rate", o.most);
    }
    return {};
}

/// Loading, a pause of the computer, a shader: the time is gone, as in the original, and nothing is owed afterwards.
std::string Interruptions(Engine& engine) {
    for (const double stall : {0.016, 0.033, 0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 5.0, 30.0}) {
        Load load = Paced(59.94);
        bool stalled = false;
        load.flip = [&](double start, double ready) {
            if (!stalled && start > 12.0) {
                stalled = true;
                return start + 1.0 / 59.94 + stall;
            }
            return std::max(ready, start + 1.0 / 59.94);
        };
        const Outcome o = Play(engine, Enhanced, load, 34 + 2 * stall, true);
        if (const std::string wrong = Sound(o); !wrong.empty()) return wrong;
        const auto at = std::find_if(o.each.begin(), o.each.end(), [](const Frame& f) { return f.start > 12.0; }) - o.each.begin();
        const Frame& next = o.each[std::size_t(at) + 1];
        const double length = stall + 1.0 / 59.94;
        if (length > 0.1 && next.steps != 1) return Text("%d steps recovered after %.0f ms", next.steps, length * 1e3);
        if (length <= 0.05 && next.dropped) return Text("%d steps lost after %.0f ms", next.dropped, length * 1e3);
        int extra = 0;
        for (std::size_t i = std::size_t(at) + 2; i < o.each.size(); ++i) extra += o.each[i].steps - 1;
        if (extra > 1) return Text("%d steps still paid later after %.0f ms", extra, length * 1e3);
    }
    return {};
}

/// The extra steps cost time in the next frame, as they do in the game.
std::string StepCosts(Engine& engine) {
    for (const double cost : {1, 2, 4, 6, 8, 10, 12, 15, 16, 20, 25, 30}) {
        for (const double render : {2, 6, 12, 20}) {
            const Outcome o = Play(engine, Enhanced, OnVblanks(0, cost / 1e3, render / 1e3), 60);
            if (const std::string wrong = Sound(o); !wrong.empty()) return wrong;
            const double most_ms = std::max(58.05, cost);
            // The first frames of a session have no measured cost yet.
            if (cost > 1000.0 / 59.94 && o.most != 1) return Text("overload: %d steps of %.0f ms in one frame", o.most, cost);
            if (o.stepper / double(o.frames) * 1e3 > most_ms) return Text("overload: %.1f ms of steps a frame at %.0f ms each", o.stepper / double(o.frames) * 1e3, cost);
            // Fits when the frame that recovers one step for each vblank it spans stays inside them.
            for (int spans = 1; spans <= 4; ++spans) {
                if (spans * cost > 58.0 || spans * cost + render > spans * Vblank * 1e3 - 0.1) continue;
                if (o.Speed() < 99.5) return Text("too slow: %.2f%% with steps of %.0f ms and %.0f ms of rendering", o.Speed(), cost, render);
            }
            if (o.Speed() > Fastest) return Text("too fast: %.2f%% with steps of %.0f ms", o.Speed(), cost);
        }
    }
    return {};
}

/// The extra steps lengthen the frame that runs them. After a slow frame the game is back at the frame rate it had.
std::string Settling(Engine& engine) {
    for (const double cost : {2, 4, 5, 6, 7, 8, 10, 12}) {
        for (const double render : {4, 6, 8, 10, 14, 16, 20}) {
            int spans = 1;
            while (spans <= 4 && spans * cost + render > spans * Vblank * 1e3 - 0.1) ++spans;
            if (spans > 4 || spans * cost > 58.0) continue;
            Load load = OnVblanks(0, cost / 1e3, render / 1e3);
            load.render = [render, n = 0](double) mutable { return render / 1e3 + (++n == 100 ? 0.04 : 0.0); };
            engine.Restart();
            engine.SetStep(Enhanced);
            engine.Run(20, load);
            const Outcome later = engine.Run(20, load);
            if (later.Fps() < 0.97 * 60.0 / spans) {
                return Text("%.1f frames a second long after one slow frame, %.0f before it (steps of %.0f ms, rendering %.0f ms)", later.Fps(),
                            60.0 / spans, cost, render);
            }
            if (later.Speed() < 99.5) return Text("too slow: %.2f%% (steps of %.0f ms, rendering %.0f ms)", later.Speed(), cost, render);
        }
    }
    return {};
}

/// One frame with a costly step does not stop recovery for more than a moment.
std::string AfterACostlyStep(Engine& engine) {
    Load load = Paced(32);
    load.step = [](double now) { return std::fmod(now, 20.0) < 0.02 ? 1.4 : 0.004; };
    const Outcome o = Play(engine, Enhanced, load, 120, true);
    std::uint64_t dropped = 0;
    for (const Frame& f : o.each) dropped += f.stepper < 0.5 && std::fmod(f.start, 20.0) > 1.5 ? std::uint64_t(f.dropped) : 0;
    if (dropped > 6) return Text("%llu steps lost long after a costly one", (unsigned long long)dropped);
    return Sound(o);
}

/// Hours on 60.000 vblanks, then a slow stretch: it is recovered from its first second.
std::string LongSessions(Engine& engine, const std::vector<double>& minutes) {
    for (const double length : minutes) {
        engine.Restart();
        engine.SetStep(Enhanced);
        const Outcome smooth = engine.Run(length * 60.0, OnVblanks(0, 0.0005, 0.004));
        if (const std::string wrong = SpeedBetween(smooth, 99.9, Fastest, Text("%.0f minutes", length).c_str()); !wrong.empty()) return wrong;
        const Outcome slow = engine.Run(1.0, OnVblanks(1, 0.0005, 0.004));
        if (slow.steps < 55) return Text("only %llu steps in the first slow second after %.0f minutes", (unsigned long long)slow.steps, length);
        const Outcome mixed = engine.Run(length * 60.0, Paced(41.7));
        if (const std::string wrong = SpeedBetween(mixed, 99.9, 100.1, Text("%.0f minutes at 41.7 FPS", length).c_str()); !wrong.empty()) return wrong;
    }
    return {};
}

/// Bursts of quick frames after a slow one keep the game at its speed: the lead they gain is not thrown away.
std::string QuickFrames(Engine& engine) {
    Load load = Paced(60);
    load.flip = [n = 0](double start, double ready) mutable { return std::max(ready, start + (++n % 4 ? 0.005 : 0.0517)); };
    const Outcome o = Play(engine, Enhanced, load, 120);
    return SpeedBetween(o, 99.7, 100.5, "bursts of quick frames");
}

/// 30 FPS (Original): the same recovery with steps of 1 / 29.97, and never more frames or steps than the original's.
std::string OriginalSteps(const Game& game) {
    Engine& engine = *game.original;
    for (const double fps : {10.0, 12.0, 15.0, 18.0, 20.0, 22.0, 24.0, 25.0, 27.0, 28.0, 29.0, 29.97, 30.0, 31.0, 35.0, 40.0, 60.0}) {
        const Outcome o = Play(engine, Original, OriginalFlips(fps), 60);
        if (const std::string wrong = SpeedBetween(o, 99.6, Fastest, Text("%.2f FPS of 30", fps).c_str()); !wrong.empty()) return wrong;
        if (const double rate = double(o.steps) / o.seconds; rate > 30.1) return Text("%.1f original steps a second at %.0f FPS", rate, fps);
        if (fps >= 30 && o.most != 1) return Text("%d original steps in a frame at %.0f FPS", o.most, fps);
    }
    for (const auto& [from, to] : {std::pair{30, 25}, std::pair{30, 20}, std::pair{30, 15}, std::pair{25, 30}, std::pair{20, 30}, std::pair{15, 30}}) {
        const Outcome o = Play(engine, Original, OriginalFlips([=](double t) { return t < 20.0 ? from : to; }), 30, true);
        const std::string what = Text("%d to %d FPS of 30", from, to);
        if (const std::string wrong = SpeedBetween(o, 99.4, Fastest, what.c_str()); !wrong.empty()) return wrong;
        double ahead = 0.0;
        for (const Frame& f : o.each) {
            if (f.start < 20.5) continue;
            ahead = std::max(0.0, ahead + (f.steps - 1.0));
            if (to == 30 && ahead > 1.0) return "steps still paid later, " + what;
        }
    }
    return {};
}

/// 30 FPS (Original) with steps as costly as a slow processor makes them, and the stalls that are no slow frames.
std::string OriginalCosts(const Game& game) {
    Engine& engine = *game.original;
    for (const double cost : {2, 5, 10, 13, 16, 20, 25, 28, 40}) {
        for (const double render : {4, 8, 12, 20, 30}) {
            const Outcome o = Play(engine, Original, OnVblanks(1, cost / 1e3, render / 1e3), 60);
            if (const std::string wrong = Sound(o); !wrong.empty()) return wrong;
            if (o.stepper / double(o.frames) * 1e3 > std::max(58.05, cost)) return Text("overload: %.0f ms of steps a frame", o.stepper / double(o.frames) * 1e3);
            for (int spans = 2; spans <= 8; ++spans) { // vblanks
                const int steps = (spans + 1) / 2;
                if (steps > 4 || steps * cost > 58.0 || steps * cost + render > spans * Vblank * 1e3 - 0.1) continue;
                if (o.Speed() < 99.4) return Text("too slow: %.2f%% with original steps of %.0f ms and %.0f ms of rendering", o.Speed(), cost, render);
            }
        }
    }
    for (const double stall : {0.05, 0.1, 0.15, 0.25, 1.0, 5.0}) {
        Load load = OriginalFlips(30);
        load.flip = [&, own = load.flip, done = false](double start, double ready) mutable {
            const double shown = own(start, ready);
            if (done || start < 12.0) return shown;
            done = true;
            return shown + stall;
        };
        const Outcome o = Play(engine, Original, load, 20 + stall, true);
        const auto at = std::size_t(std::find_if(o.each.begin(), o.each.end(), [](const Frame& f) { return f.start >= 12.0; }) - o.each.begin());
        const double length = o.each[at + 1].start - o.each[at].start;
        if (length > 0.21 && o.each[at + 1].steps != 1) return Text("%d original steps recovered after %.0f ms", o.each[at + 1].steps, length * 1e3);
        int extra = 0;
        for (std::size_t i = at + 2; i < o.each.size(); ++i) extra += o.each[i].steps - 1;
        if (extra > 1) return Text("%d original steps still paid later", extra);
    }
    return {};
}

/// A load the computer can carry loses no step after its first seconds: what a trial puts off is run later.
std::string NothingLost(const Game& game) {
    for (Engine* engine : {game.enhanced.get(), game.original.get()}) {
        const bool original = engine == game.original.get();
        for (const double fps : {15.0, 20.0, 25.0, 30.0, 35.0, 40.0, 45.0, 50.0, 55.0, 60.0}) {
            if (original && fps > 30) continue;
            engine->Restart();
            engine->SetStep(original ? Original : Enhanced);
            const Load load = original ? OriginalFlips(fps) : Paced(fps, 0.004);
            engine->Run(5, load);
            const Outcome o = engine->Run(300, load);
            if (o.dropped > 2) return Text("%.1f steps a minute lost at a steady %.0f FPS", double(o.dropped) / 5.0, fps);
        }
    }
    return {};
}

/// What the log says is what the stepper did.
std::string Accounting(Engine& engine) {
    Load load = Paced(33);
    load.flip = [n = 0](double start, double ready) mutable {
        ++n;
        return std::max(ready, start + (n % 90 == 0 ? 0.099 : n % 700 == 0 ? 0.4 : 1.0 / 33));
    };
    const Outcome o = Play(engine, Enhanced, load, 60);
    const StepperWindow w = stepper_diag_take();
    if (w.frames != o.frames || w.steps != o.steps) return "frames or steps differ";
    if (w.skipped != o.dropped || !o.dropped) return Text("%llu dropped steps told, %llu lost", (unsigned long long)w.skipped, (unsigned long long)o.dropped);
    const double due = o.seconds * 59.94;
    if (std::abs(due - double(o.steps + w.skipped)) > 3.0) {
        return Text("%.0f steps due, %.0f run and told as dropped steps", due, double(o.steps + w.skipped));
    }
    if (w.recovered != o.steps - o.frames || w.recovering_frames != o.frames - o.one) {
        return Text("%llu recovered steps told of %llu", (unsigned long long)w.recovered, (unsigned long long)(o.steps - o.frames));
    }
    if (w.dropped_at[STEP_RECOVERY_READY] + w.dropped_at[STEP_RECOVERY_STALL] + w.dropped_at[STEP_RECOVERY_OVERLOAD] +
                w.dropped_at[STEP_RECOVERY_TRIAL] != w.skipping_frames ||
        !w.dropped_at[STEP_RECOVERY_READY] || !w.dropped_at[STEP_RECOVERY_STALL]) return "reasons of the dropped steps do not add up";
    if (std::abs(w.update_ms_sum / 1e3 - o.stepper) > 0.01 * o.stepper + 0.01) return "the stepper's time differs";
    char line[512];
    if (!stepper_recovery_format(&w, 1, o.seconds, line, sizeof(line)) || std::string{line}.find("% of real time") == std::string::npos) return line;
    return {};
}

/// The hooks on the image: only on the game's own code, whole or not at all, and only where they belong.
std::string Installing(const Game& game) {
    const StepperDiagSite& site = *stepper_diag_site(game.build.c_str());
    const std::size_t room = stepper_diag_stub_bytes();
    g_installed = nullptr;
    std::vector<std::uint8_t> image(game.image.begin(), game.image.begin() + long(game.image.size()));
    const std::size_t size = image.size();
    image.resize(size + room);
    const std::vector<std::uint8_t> before = image;
    const auto install = [&](const char* build, std::size_t stubs) {
        stepper_recovery_enable(1);
        return stepper_diag_install(image.data(), size, build, build, image.data() + size, stubs);
    };
    const char* const other = game.build == Builds[0] ? Builds[1] : Builds[0];
    if (install("CUSA00000-1.00", room) || image != before) return "an unknown build is patched";
    if (install(other, room) || image != before) return "another build's sites are patched";
    if (install(game.build.c_str(), room - 1) || image != before) return "half of the hooks stay when there is no room for both";
    for (const std::uint32_t at : {site.frame_update + 0x9a, site.frame_update + 0x102, site.stepper + 0x14e}) {
        image[at] ^= 0x40;
        std::vector<std::uint8_t> changed = image;
        if (install(game.build.c_str(), room) || image != changed) return Text("code changed at %#x is patched", at);
        image[at] ^= 0x40;
    }
    if (!install(game.build.c_str(), room)) return "the game's own code is refused";
    for (std::size_t i = 0; i < size; ++i) {
        const std::size_t offset = i - site.frame_update;
        const bool ours = i >= site.frame_update && ((offset >= STEPPER_RECOVERY_HOOK && offset < STEPPER_RECOVERY_HOOK + 5) ||
                                                     (offset >= STEPPER_DIAG_HOOK && offset < STEPPER_DIAG_HOOK + 5));
        if (image[i] != before[i] && !ours) return Text("%#x is written too", unsigned(i));
    }
    const std::vector<std::uint8_t> once = image;
    if (install(game.build.c_str(), room) || image != once) return "installed twice";
    return {};
}

/// Each choice of the limit over the report's rates, with steps and rendering as costly as on a slow computer.
void CompareLimits(Engine& engine) {
    std::printf("  extra steps allowed:        0        1        2        3        4   (speed %%, at even / uneven frames)\n");
    std::map<int, double> uneven_at_30;
    for (const double fps : {15, 20, 25, 30, 35, 40, 45, 50, 55, 60}) {
        std::string line = Text("  %2.0f FPS                ", fps);
        for (int limit = 0; limit <= 4; ++limit) {
            g_most_extra = limit;
            const double even = Play(engine, Enhanced, Paced(fps, 0.004), 60).Speed();
            std::mt19937 random{3};
            Load load = Paced(fps, 0.004);
            double grid = 10.0;
            load.flip = [&](double, double ready) { return std::max(ready, (grid += 1.0 / fps) + 0.004 * (double(random() % 2001) / 1000.0 - 1.0)); };
            const double uneven = Play(engine, Enhanced, load, 60).Speed();
            if (fps == 30) uneven_at_30[limit] = uneven;
            line += Text(" %5.1f/%-5.1f", even, uneven);
        }
        std::puts(line.c_str());
    }
    std::printf("  slowest frames with steps of 11 ms and 12 ms of rendering:");
    for (int limit = 0; limit <= 4; ++limit) {
        g_most_extra = limit;
        const Outcome o = Play(engine, Enhanced, OnVblanks(0, 0.011, 0.012), 60);
        std::printf(" %d: %.0f FPS %.0f%%;", limit, o.Fps(), o.Speed());
    }
    std::puts("");
    g_most_extra = -1;
    CHECK_SEEN(uneven_at_30[0] < 51.0 && uneven_at_30[2] > 99.5, Text("%.1f %.1f", uneven_at_30[1], uneven_at_30[2]));
}

/// Table 3 of the report: what a player gets at each rate, before and after.
void Table(Engine& engine) {
    std::puts("  FPS | steps a frame | speed before | after | steps' CPU time before | after (ms a second, steps of 4 ms) | dropped a minute before | after");
    for (const double fps : {15, 20, 25, 30, 35, 40, 45, 50, 55, 60}) {
        g_most_extra = 0;
        const Outcome before = Play(engine, Enhanced, Paced(fps, 0.004), 60);
        g_most_extra = -1;
        const Outcome after = Play(engine, Enhanced, Paced(fps, 0.004), 60);
        std::printf("  %3.0f | %.2f to %.2f | %5.1f%% | %5.1f%% | %5.0f | %5.0f | %5llu | %llu\n", fps, double(before.steps) / double(before.frames),
                    double(after.steps) / double(after.frames), before.Speed(), after.Speed(), before.stepper / before.seconds * 1e3,
                    after.stepper / after.seconds * 1e3, (unsigned long long)before.dropped, (unsigned long long)after.dropped);
        CHECK_SEEN(std::abs(before.Speed() - std::min(100.1, 100.0 * fps / 59.94)) < 0.5, Text("%.1f", before.Speed()));
        CHECK_SEEN(after.Speed() > 99.7, Text("%.1f", after.Speed()));
    }
}
void OriginalTable(Engine& engine) {
    std::puts("  30 FPS (Original), steps of 4 ms: FPS | speed before | after | steps' CPU time before | after | dropped a minute before | after");
    for (const double fps : {10, 12, 15, 18, 20, 22, 24, 25, 27, 28, 29, 30}) {
        g_most_extra = 0;
        const Outcome before = Play(engine, Original, OriginalFlips(fps), 60);
        g_most_extra = -1;
        const Outcome after = Play(engine, Original, OriginalFlips(fps), 60);
        std::printf("  %3.0f | %5.1f%% | %5.1f%% | %5.0f | %5.0f | %5llu | %llu\n", fps, before.Speed(), after.Speed(), before.stepper / before.seconds * 1e3,
                    after.stepper / after.seconds * 1e3, (unsigned long long)before.dropped, (unsigned long long)after.dropped);
        CHECK_SEEN(after.Speed() > 99.6 && after.Speed() < Fastest, Text("%.1f", after.Speed()));
    }
}

/// Hordes as the report shows them: frames of 33 ms on average with peaks, steps of 8 to 14 ms, and readbacks in them.
void Hordes(Engine& engine) {
    struct Horde {
        const char* name;
        double step, render, peak;
        int every;
    };
    std::puts("  horde (vblank 60 Hz) | recovery off: FPS, speed, slowest stepper | on");
    for (const Horde& h : {Horde{"steps 4 ms, rendering 14 ms", 0.004, 0.014, 0.030, 45}, Horde{"steps 7 ms, rendering 16 ms", 0.007, 0.016, 0.035, 30},
                           Horde{"steps 10 ms, rendering 10 ms", 0.010, 0.010, 0.030, 40}, Horde{"steps 13 ms, rendering 12 ms", 0.013, 0.012, 0.030, 40},
                           Horde{"steps 18 ms, rendering 8 ms", 0.018, 0.008, 0.020, 40}}) {
        Outcome runs[2];
        for (int on = 0; on < 2; ++on) {
            g_most_extra = on ? -1 : 0;
            Load load = OnVblanks(0, h.step, h.render);
            load.render = [h, n = 0](double) mutable { return h.render + (++n % h.every ? 0.0 : h.peak); };
            runs[on] = Play(engine, Enhanced, load, 120);
        }
        g_most_extra = -1;
        std::printf("  %s | %.1f, %.1f%%, %.0f ms | %.1f, %.1f%%, %.0f ms\n", h.name, runs[0].Fps(), runs[0].Speed(), runs[0].longest_stepper * 1e3,
                    runs[1].Fps(), runs[1].Speed(), runs[1].longest_stepper * 1e3);
        CHECK(Sound(runs[1]).empty());
        CHECK_SEEN(runs[1].Speed() >= runs[0].Speed() - 0.1, Text("%.1f %.1f", runs[0].Speed(), runs[1].Speed()));
        CHECK_SEEN(runs[1].Fps() > 14.0, Text("%.1f", runs[1].Fps()));
    }
}

struct Property {
    const char* name;
    std::function<std::string(const Game&)> check;
};

void Counterproofs(const Game& game, const std::map<std::string, Property>& properties) {
    const std::pair<const char*, CounterProof> proofs[] = {
        {"steady", {"recovery-off", "", "too slow"}},
        {"steady", {"debt-forgotten", "", "too slow"}},
        {"steady", {"fraction-lost", "", "too slow"}},
        {"steady", {"clock-rounded", "", "too slow"}},
        {"uneven", {"one-step-too-few", "", "too slow"}},
        {"steady", {"one-step-too-many", "", "5 steps in one frame"}},
        {"steady", {"no-limit", "", "steps in one frame"}},
        {"steady", {"debt-paid-twice", "", "too fast"}},
        {"steady", {"steps-not-passed-on", "", "too slow"}},
        {"steady", {"runs-ahead", "", "too fast"}},
        {"steady", {"falls-behind", "", "too slow"}},
        {"steady", {"step-length-changed", "", "steps of another length"}},
        {"steady", {"delta-changed", "", "frames without their one measured update"}},
        {"steps", {"budget-ignored", "", "overload"}},
        {"steps", {"cost-never-measured", "", "overload"}},
        {"costly", {"one-slow-step-stops-it", "", "lost long after a costly one"}},
        {"settle", {"no-trial", "", "frames a second long after one slow frame"}},
        {"steady", {"trial-every-time", "", "too slow"}},
        {"stalls", {"stall-recovered", "", "steps recovered after"}},
        {"sessions", {"lead-kept", "", "in the first slow second"}},
        {"quick", {"lead-dropped-at-once", "", "too fast"}},
        {"original", {"original-left-out", "", "too slow"}},
        {"original", {"original-at-60", "", "steps of another length"}},
        {"original", {"wrong-limit", "", "too slow"}},
        {"originalcost", {"stall-recovered", "", "original steps recovered after"}},
        {"lost", {"trial-loses-its-step", "", "a minute lost"}},
        {"lost", {"never-paid-back", "", "a minute lost"}},
        {"horde", {"budget-of-two-steps", "", "too slow"}},
        {"install", {"another-build-accepted", "", "patched"}},
        {"install", {"half-installed", "", "half of the hooks stay"}},
        {"beside", {"hook-beside-the-call", "", "too slow"}},
        {"accounting", {"dropped-steps-hidden", "", "dropped steps told"}},
        {"accounting", {"recovered-steps-hidden", "", "recovered steps told"}},
    };
    std::map<std::string, std::string> baselines;
    for (auto [key, proof] : proofs) {
        const Property& property = properties.at(key);
        if (!baselines.contains(key)) baselines[key] = property.check(game);
        proof.property = property.name;
        CheckMutant(proof, baselines[key], [&] {
            const ActiveMutant mutant{proof.mutant};
            return property.check(game);
        });
    }
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool report = argc == 3 && std::string{argv[1]} == "--report" && std::string{argv[2]} == "ALN-M6M8EG";
    if (argc > 1 && !report) {
        std::puts("usage: aln-bugreports06-stepper-tests [--report ALN-M6M8EG]");
        return 2;
    }
    const auto on = [](std::string (*check)(Engine&)) { return [check](const Game& game) { return check(*game.enhanced); }; };
    const std::map<std::string, Property> properties = {
        {"steady", {"the game keeps its speed from 20 to 60 frames a second", on(SteadyRates)}},
        {"uneven", {"uneven frames keep the game at its speed", on(UnevenFrames)}},
        {"changing", {"changing frame rates keep the game at its speed", on(ChangingRates)}},
        {"faster", {"faster displays, repeats and generated frames add no step", on(FasterThanSixty)}},
        {"stalls", {"what is no slow frame is not recovered, and nothing is owed after it", on(Interruptions)}},
        {"steps", {"steps the computer cannot repeat are not repeated", on(StepCosts)}},
        {"settle", {"one slow frame does not keep the frame rate low", on(Settling)}},
        {"costly", {"one costly step does not end the recovery", on(AfterACostlyStep)}},
        {"sessions", {"a slow stretch is recovered at once after a long session", [](const Game& game) { return LongSessions(*game.enhanced, {5}); }}},
        {"quick", {"quick frames after a slow one do not make the game faster", on(QuickFrames)}},
        {"original", {"30 FPS (Original) keeps its speed from 10 to 60 frames a second", OriginalSteps}},
        {"originalcost", {"30 FPS (Original) keeps its speed with costly steps, and pays no stall", OriginalCosts}},
        {"lost", {"a load the computer can carry loses no steps", NothingLost}},
        {"horde", {"a horde of 13 ms steps and 12 ms of rendering keeps its speed", [](const Game& game) {
             return SpeedBetween(Play(*game.enhanced, Enhanced, OnVblanks(0, 0.013, 0.012), 60), 99.4, Fastest, "13 + 12 ms");
         }}},
        {"accounting", {"the log tells the steps as they were", on(Accounting)}},
        {"install", {"the hooks are installed whole, on the game's own code only", Installing}},
        {"beside", {"the hook is the stepper call itself", [](const Game& game) {
             Engine engine{game.build, game.image, ALN_GAMEPLAY_FPS_ENHANCED};
             return engine.installed ? SpeedBetween(Play(engine, Enhanced, Paced(35), 30), 99.7, Fastest, "35 FPS") : std::string{"not installed"};
         }}},
    };
    for (const char* build : Builds) {
        if (report && std::string{build} != Builds[0]) continue;
        const CheckedInput input{build};
        Game game{build, BuildImage(build), nullptr, nullptr};
        CHECK_SEEN(!game.image.empty(), "UNAVAILABLE GAME DATA: build/image/.../boot.bin");
        if (game.image.empty()) continue;
        game.enhanced = std::make_unique<Engine>(game.build, game.image, ALN_GAMEPLAY_FPS_ENHANCED);
        game.original = std::make_unique<Engine>(game.build, game.image, ALN_GAMEPLAY_FPS_ORIGINAL);
        CHECK(game.enhanced->installed && game.original->installed);
        if (!game.enhanced->installed || !game.original->installed) continue;
        std::printf("%s\n", build);
        for (const auto& [key, property] : properties) {
            CheckProperty(property.name, [&] { return property.check(game); });
        }
        if (game.build == Builds[0]) {
            CheckProperty("sessions of 1 minute to 10 hours", [&] { return LongSessions(*game.enhanced, {1, 30, 60, 120, 600}); });
            CompareLimits(*game.enhanced);
            Table(*game.enhanced);
            OriginalTable(*game.original);
            Hordes(*game.enhanced);
        }
        Counterproofs(game, properties);
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
