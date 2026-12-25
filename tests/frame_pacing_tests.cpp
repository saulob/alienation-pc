// Focused tests of the Frame rate setting: the mode table, which flips reach the window, the repeat cadence and its
// per-vblank plan (aln_frame_pacing.h), the vblank clock's stall bound (common/thread.h), the frame counter, title and
// log line (aln_frame_report.h, aln_title.h), and a model of the game's own timing driven through them at every setting.
// No window, no GPU and no game files.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aln_fault_mark.h"
#include "aln_flip_stall.h"
#include "aln_frame_pacing.h"
#include "aln_frame_report.h"
#include "aln_stall_probe.h"
#include "aln_title.h"
#include "common/thread.h"
#include "log_line.h"
#include "stepper_diag.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++g_checks;                                             \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

namespace Pacing = AlnFramePacing;
using Clock = std::chrono::steady_clock;

std::string ReadSource(const char* path) {
    std::ifstream file(std::string(ALN_SOURCE_DIR) + "/" + path, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    std::string result = text.str();
    std::erase(result, '\r');
    return result;
}

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

bool InOrder(const std::string& text, const std::string& first, const std::string& second) {
    const std::size_t a = text.find(first);
    return a != std::string::npos && text.find(second, a + first.size()) != std::string::npos;
}

Clock::time_point At(double seconds) {
    return Clock::time_point{} + std::chrono::nanoseconds(std::llround(seconds * 1e9));
}

void TestModeTable() {
    const int expected[] = {30, 60, 90, 120, 144, 165, 240, 0};
    CHECK(Pacing::kFrameRateModes.size() == std::size(expected));
    for (std::size_t i = 0; i < std::size(expected); ++i) {
        CHECK(Pacing::kFrameRateModes[i] == expected[i]);
        CHECK(Pacing::IsFrameRateMode(expected[i]));
    }
    CHECK(!Pacing::IsFrameRateMode(-1) && !Pacing::IsFrameRateMode(45) && !Pacing::IsFrameRateMode(1000));
    CHECK(Pacing::RenderFps(45) == 60 && Pacing::RenderFps(-1) == 60);
    CHECK(Pacing::RenderFps(0) == 0 && Pacing::RenderFps(144) == 144);
}

void TestParseFrameRate() {
    for (const int mode : Pacing::kFrameRateModes) {
        CHECK(Pacing::ParseFrameRate(std::to_string(mode)) == mode);
    }
    for (const char* invalid : {"", "abc", "45", "-1", "090", "+90", "90.0", "90fps", "0x5a", "00", " 90", "1000"}) {
        CHECK(Pacing::ParseFrameRate(invalid) == 60);
    }
    CHECK(Pacing::ModeName(0) == "Unlimited" && Pacing::ModeName(144) == "144");
}

void TestOriginalRateAddsNothing() {
    CHECK(!Pacing::IsHighRate(60) && !Pacing::IsHighRate(30) && !Pacing::IsHighRate(-1));
    for (const double display : {0.0, 59.94, 60.0, 144.0, 240.0}) {
        CHECK(Pacing::RepeatCadenceHz(60, display) == 0);
        CHECK(Pacing::RepeatCadenceHz(30, display) == 0);
    }
    Pacing::FlipFilter filter;
    for (std::uint64_t vblank = 0; vblank < 8; ++vblank) {
        CHECK(filter.Presents(60, vblank));
    }
}

int ShownAtThirty(const std::vector<std::uint64_t>& flip_vblanks) {
    Pacing::FlipFilter filter;
    int shown = 0;
    for (const std::uint64_t vblank : flip_vblanks) {
        shown += filter.Presents(30, vblank) ? 1 : 0;
    }
    return shown;
}

std::vector<std::uint64_t> FlipsEvery(std::uint64_t vblanks, int count, std::uint64_t first = 0) {
    std::vector<std::uint64_t> flips;
    for (int i = 0; i < count; ++i) {
        flips.push_back(first + vblanks * std::uint64_t(i));
    }
    return flips;
}

void TestThirtyShowsEverySecondFlip() {
    CHECK(ShownAtThirty(FlipsEvery(1, 100)) == 50);
    CHECK(ShownAtThirty(FlipsEvery(1, 100, 7)) == 50);
    // A game already at 30 or slower, by its flip rate or its frame time, is shown whole.
    CHECK(ShownAtThirty(FlipsEvery(2, 100)) == 100 && ShownAtThirty(FlipsEvery(2, 100, 1)) == 100);
    CHECK(ShownAtThirty(FlipsEvery(3, 100)) == 100 && ShownAtThirty(FlipsEvery(4, 100)) == 100);
    // A port reopened restarts its vblank count: the first flip after it is shown.
    Pacing::FlipFilter filter;
    CHECK(filter.Presents(30, 500) && !filter.Presents(30, 501) && filter.Presents(30, 0) && !filter.Presents(30, 1));
    CHECK(filter.Presents(30, 2));
    // Another setting shows every flip and leaves 30 to count from the last flip shown.
    CHECK(filter.Presents(60, 3) && !filter.Presents(30, 4) && filter.Presents(30, 5));
}

void TestRepeatCadence() {
    for (const int fps : {90, 120, 144, 165, 240}) {
        CHECK(Pacing::RepeatCadenceHz(fps) == static_cast<unsigned>(fps));
        Pacing::FlipFilter filter;
        CHECK(filter.Presents(fps, 1) && filter.Presents(fps, 2));
    }
    // Unknown refresh: the setting, Unlimited up to 480.
    CHECK(Pacing::RepeatCadenceHz(0) == static_cast<unsigned>(Pacing::kUnlimitedCadenceHz));
    CHECK(Pacing::RepeatCadenceHz(240, 0.0) == 240);
    // A known refresh bounds the cadence; a display at the game's rate leaves nothing to repeat.
    CHECK(Pacing::RepeatCadenceHz(120, 60.0) == 0 && Pacing::RepeatCadenceHz(0, 59.94) == 0);
    CHECK(Pacing::RepeatCadenceHz(120, 144.0) == 120);
    CHECK(Pacing::RepeatCadenceHz(240, 143.856) == 144);
    CHECK(Pacing::RepeatCadenceHz(0, 165.0) == 165);
    CHECK(Pacing::RepeatCadenceHz(240, 144.0) == 144);
    CHECK(Pacing::RepeatCadenceHz(0, 1000.0) == static_cast<unsigned>(Pacing::kUnlimitedCadenceHz));
}

using std::chrono::nanoseconds;

constexpr int kSettings[] = {30, 60, 90, 120, 144, 165, 240, 0};

// The vblank period as driver.cpp computes it from GetVblankFrequency().
constexpr nanoseconds kVblank{1'000'000'000 / Pacing::kGameHz};

// One vblank interval as the present thread runs it: the new frame at the start, then every repeat the plan gives.
std::vector<Clock::time_point> RunInterval(Pacing::RepeatPlan& plan, Clock::time_point start, bool new_frame) {
    std::vector<Clock::time_point> presents;
    if (new_frame) {
        presents.push_back(start);
    }
    plan.BeginInterval(start, kVblank, new_frame);
    while (const auto slot = plan.NextRepeat()) {
        presents.push_back(*slot);
        plan.Repeated(*slot);
    }
    return presents;
}

void TestRepeatPlan() {
    const auto start = At(1.0);
    Pacing::RepeatPlan off;
    CHECK(!off.Enabled());
    off.BeginInterval(start, kVblank, true);
    CHECK(!off.NextRepeat() && off.Presents() == 0);
    CHECK(!Pacing::RepeatPlan(60, 60).Enabled() && !Pacing::RepeatPlan(90, 0).Enabled());

    Pacing::RepeatPlan plan{120, 60};
    plan.BeginInterval(start, kVblank, true);
    CHECK(plan.Presents() == 2 && plan.NextRepeat() == start + kVblank / 2);
    plan.Repeated(start + kVblank / 2 + std::chrono::microseconds(50));
    CHECK(!plan.NextRepeat());

    Pacing::RepeatPlan ninety{90, 60};
    std::vector<unsigned> counts;
    for (int k = 0; k < 6; ++k) {
        RunInterval(ninety, start + k * kVblank, true);
        counts.push_back(ninety.Presents());
    }
    CHECK((counts == std::vector<unsigned>{1, 2, 1, 2, 1, 2}));

    // No new frame in the interval: the repeats start with it.
    Pacing::RepeatPlan idle{240, 60};
    idle.BeginInterval(start, kVblank, false);
    CHECK(idle.Presents() == 4 && idle.NextRepeat() == start);

    // A late wake shows one repeat and drops the slots it missed.
    Pacing::RepeatPlan late{240, 60};
    late.BeginInterval(start, kVblank, true);
    CHECK(late.NextRepeat() == start + kVblank / 4);
    late.Repeated(start + kVblank * 3 / 4 + std::chrono::microseconds(10));
    CHECK(!late.NextRepeat());
    late.BeginInterval(start + kVblank, kVblank, true);
    late.Repeated(start + kVblank + kVblank / 2);
    CHECK(late.NextRepeat() == start + kVblank + kVblank * 3 / 4);
}

struct PlanRun {
    long long presents = 0;
    unsigned min_per_interval = ~0u, max_per_interval = 0;
    nanoseconds min_gap = nanoseconds::max(), max_gap{};
    bool inside_interval = true;
};

PlanRun RunPlan(unsigned cadence, long long vblanks, const std::function<bool(long long)>& new_frame) {
    Pacing::RepeatPlan plan{cadence, Pacing::kGameHz};
    PlanRun run;
    bool any = false;
    Clock::time_point last{};
    for (long long k = 0; k < vblanks; ++k) {
        const auto start = At(0.0) + k * kVblank;
        const auto presents = RunInterval(plan, start, new_frame(k));
        run.presents += static_cast<long long>(presents.size());
        run.min_per_interval = std::min(run.min_per_interval, unsigned(presents.size()));
        run.max_per_interval = std::max(run.max_per_interval, unsigned(presents.size()));
        for (const auto at : presents) {
            run.inside_interval = run.inside_interval && at >= start && at < start + kVblank;
            if (any) {
                run.min_gap = std::min(run.min_gap, at - last);
                run.max_gap = std::max(run.max_gap, at - last);
            }
            last = at;
            any = true;
        }
    }
    return run;
}

PlanRun RunPlan(unsigned cadence, long long vblanks) {
    return RunPlan(cadence, vblanks, [](long long) { return true; });
}

// The scheduler this plan replaced, as a reference: one slot per 1/cadence on an absolute grid, the new frame taking
// the next slot, repeats in whatever slots were left before the next vblank.
nanoseconds PreviousSchedulerMinGap(unsigned cadence, long long vblanks) {
    const nanoseconds period{1'000'000'000LL / cadence};
    Clock::time_point next = At(0.0), last{};
    bool any = false;
    nanoseconds min_gap = nanoseconds::max();
    const auto release = [&](Clock::time_point now) { next = now - next > period ? now + period : next + period; };
    const auto present = [&](Clock::time_point at) {
        if (any) {
            min_gap = std::min(min_gap, at - last);
        }
        last = at;
        any = true;
    };
    for (long long k = 0; k < vblanks; ++k) {
        const auto start = At(0.0) + k * kVblank;
        release(start);
        present(start);
        while (next < start + kVblank) {
            const auto slot = next;
            present(slot);
            release(slot);
        }
    }
    return min_gap;
}

double Ms(nanoseconds value) {
    return value.count() / 1e6;
}

// Every setting on every display: an exact whole number of presents a second, each interval within one present of the
// ratio, never a present past the next vblank, and the gaps as even as an interval of that count allows.
void TestCadenceAtEverySettingAndDisplay() {
    for (const int setting : kSettings) {
        for (const double display : {0.0, 60.0, 90.0, 120.0, 144.0, 165.0, 240.0}) {
            const unsigned cadence = Pacing::RepeatCadenceHz(setting, display);
            const PlanRun run = RunPlan(cadence, Pacing::kGameHz);
            const long long expected = cadence ? cadence : Pacing::kGameHz;
            CHECK(run.presents == expected);
            CHECK(display == 0.0 || cadence <= unsigned(Pacing::NominalHz(display)));
            const unsigned low = unsigned(expected / Pacing::kGameHz);
            const unsigned high = low + (expected % Pacing::kGameHz ? 1 : 0);
            CHECK(run.min_per_interval == low && run.max_per_interval == high);
            CHECK(run.inside_interval);
            CHECK(run.min_gap >= kVblank / high - nanoseconds(1));
            CHECK(run.max_gap <= kVblank / low + nanoseconds(1));
        }
    }
}

// 90 FPS on the 60 Hz vblank: 3 presents every 2 vblanks, the repeat half way through every second interval. The
// previous scheduler put it 1/90 s after the new frame, 5.6 ms before the next one; 144 and 165 had gaps under 3 ms.
void TestNinetyAndUnevenRatios() {
    const PlanRun ninety = RunPlan(90, 2 * Pacing::kGameHz);
    CHECK(ninety.presents == 180 && ninety.min_per_interval == 1 && ninety.max_per_interval == 2);
    CHECK(ninety.min_gap == kVblank / 2 && ninety.max_gap == kVblank);
    std::printf("  90 on the 60 Hz vblank: 1 and 2 presents per interval, gaps %.2f and %.2f ms (90 a second, 60 new)\n",
                Ms(ninety.min_gap), Ms(ninety.max_gap));
    for (const unsigned cadence : {90u, 120u, 144u, 165u, 240u, 480u}) {
        const PlanRun run = RunPlan(cadence, 10 * Pacing::kGameHz);
        const nanoseconds before = PreviousSchedulerMinGap(cadence, 10 * Pacing::kGameHz);
        CHECK(run.min_gap >= before);
        if (cadence % Pacing::kGameHz != 0) {
            CHECK(run.min_gap > before + std::chrono::milliseconds(1));
        }
        std::printf("  %u a second: shortest gap %.2f ms, previous scheduler %.2f ms\n", cadence, Ms(run.min_gap),
                    Ms(before));
    }
    // A 90 Hz display with the setting at 90 or above gets 90; a 60 Hz display none; 120+ Hz displays the setting.
    CHECK(Pacing::RepeatCadenceHz(90, 90.0) == 90 && Pacing::RepeatCadenceHz(144, 90.0) == 90);
    CHECK(Pacing::RepeatCadenceHz(90, 60.0) == 0 && Pacing::RepeatCadenceHz(90, 59.94) == 0);
    for (const double display : {120.0, 144.0, 165.0, 240.0}) {
        CHECK(Pacing::RepeatCadenceHz(90, display) == 90);
    }
}

// An hour of vblanks gives exactly the cadence times 3600 presents: integer credit, no drift, no growing state.
void TestNoDriftOverAnHour() {
    for (const unsigned cadence : {75u, 90u, 120u, 144u, 165u, 240u, 480u}) {
        CHECK(RunPlan(cadence, 3600LL * Pacing::kGameHz).presents == cadence * 3600LL);
    }
    // A game flipping at 30 (or stalling): the intervals without a new frame are filled with repeats at the same rate.
    const PlanRun thirty = RunPlan(144, 60LL * Pacing::kGameHz, [](long long k) { return k % 2 == 0; });
    CHECK(thirty.presents == 144LL * 60 && thirty.inside_interval);
}

// Live changes: each new plan starts from zero credit and the next second follows the new setting.
void TestPlanFollowsRateChanges() {
    std::vector<long long> per_second;
    for (const int setting : {60, 90, 60, 144, 0, 90}) {
        per_second.push_back(RunPlan(Pacing::RepeatCadenceHz(setting, 240.0), Pacing::kGameHz).presents);
    }
    CHECK((per_second == std::vector<long long>{60, 90, 60, 144, 240, 90}));
}

// A present thread that missed vblanks (a stall) resumes with an ordinary interval: no repeats are made up.
void TestPlanAfterStall() {
    Pacing::RepeatPlan plan{165, Pacing::kGameHz};
    for (int k = 0; k < 10; ++k) {
        RunInterval(plan, At(0.0) + k * kVblank, true);
    }
    const auto resumed = At(0.0) + 40 * kVblank;
    CHECK(RunInterval(plan, resumed, true).size() <= 3);
    // Woken late inside an interval: one repeat at the wake, the missed slots dropped, none at the same instant.
    plan.BeginInterval(resumed + kVblank, kVblank, true);
    const unsigned planned = plan.Presents();
    const auto wake = resumed + kVblank + kVblank * 9 / 10;
    plan.Repeated(wake);
    CHECK(!plan.NextRepeat() && planned <= 3);
}

// The vblank thread's clock (Common::AccurateTimer) on a simulated clock: Start sleeps what the last tick left over,
// End books the tick's lateness through the production bound.
struct VblankClock {
    nanoseconds interval = kVblank, max_lag{};
    nanoseconds total_wait{};
    long long now = 0;
    std::vector<long long> starts;

    void Tick(long long work_ns, const std::function<long long(long long)>& sleep_for = [](long long ns) { return ns; }) {
        const long long begin = now;
        if (total_wait.count() > 0) {
            now += sleep_for(total_wait.count());
        }
        const long long start = now;
        total_wait -= nanoseconds(start - begin);
        starts.push_back(start);
        now += work_ns;
        total_wait = Common::BoundTimerLag(total_wait + interval - nanoseconds(now - start), max_lag);
    }

    int BackToBack(std::size_t from) const {
        int count = 0;
        for (std::size_t i = std::max<std::size_t>(from, 1); i < starts.size(); ++i) {
            count += starts[i] - starts[i - 1] < interval.count() / 2;
        }
        return count;
    }
};

void TestVblankClockAfterStall() {
    const auto run = [](nanoseconds max_lag, long long stall_ns) {
        VblankClock clock;
        clock.max_lag = max_lag;
        for (int k = 0; k < 600; ++k) {
            clock.Tick(k == 300 ? stall_ns : 200'000);
        }
        return clock;
    };
    const VblankClock bounded = run(2 * kVblank, 500'000'000), unbounded = run(nanoseconds(0), 500'000'000);
    std::printf("  vblanks back to back after a 500 ms stall: %d bounded, %d before\n", bounded.BackToBack(300),
                unbounded.BackToBack(300));
    CHECK(bounded.BackToBack(300) <= 2 && unbounded.BackToBack(300) >= 25);
    // An hour away (a debugger, a suspended process): still at most two.
    CHECK(run(2 * kVblank, 3'600'000'000'000LL).BackToBack(300) <= 2);
    CHECK(Common::BoundTimerLag(nanoseconds(-5), nanoseconds(0)) == nanoseconds(-5));
    CHECK(Common::BoundTimerLag(-10 * kVblank, 2 * kVblank) == -2 * kVblank);
    CHECK(Common::BoundTimerLag(kVblank, 2 * kVblank) == kVblank);

    // Ordinary oversleep is still repaid in full: a 15.625 ms system timer keeps 60.00 vblanks a second on average.
    VblankClock coarse;
    coarse.max_lag = 2 * kVblank;
    const auto system_tick = [](long long ns) {
        constexpr long long tick = 15'625'000;
        return (ns + tick - 1) / tick * tick;
    };
    for (int k = 0; k < 6000; ++k) {
        coarse.Tick(200'000, system_tick);
    }
    const double seconds = (coarse.starts.back() - coarse.starts.front()) / 1e9;
    CHECK(std::abs((coarse.starts.size() - 1) / seconds - 60.0) < 0.01);

    const std::string thread = ReadSource("gpu/shadps4/common/thread.cpp");
    CHECK(InOrder(thread, "void AccurateTimer::End() {", "total_wait = BoundTimerLag("));
    CHECK(Contains(thread, "thread_local ThreadTimer thread_timer;"));
    CHECK(InOrder(thread, "struct ThreadTimer {", "CREATE_WAITABLE_TIMER_HIGH_RESOLUTION"));
    CHECK(Contains(thread, "    if (owned) {\n        ::CloseHandle(timer);\n    }"));
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(Contains(driver, "Common::AccurateTimer timer{vblank_period, 2 * vblank_period};"));
}

// The refresh that caps the repeats follows the window to another display and a mode change of its own display.
void TestDisplayRefreshFollowsTheDisplay() {
    const std::string window = ReadSource("gpu/shim/window.cpp");
    for (const char* event : {"case SDL_EVENT_WINDOW_DISPLAY_CHANGED:", "case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:",
                              "case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:"}) {
        CHECK(InOrder(window, event, "UpdateDisplayRefresh();"));
    }
    CHECK(InOrder(window, "void WindowSDL::UpdateDisplayRefresh() {",
                  "AlnSettings::Get().display_refresh_hz = mode->refresh_rate;"));
}

void TestTitle() {
    CHECK(AlnTitle::Compose({.base = "Alienation", .show_fps = true, .fps = 60.0}) == "Alienation | FPS: 60.00");
    CHECK(AlnTitle::Compose({.base = "Alienation", .show_fps = true, .fps = 59.99, .presented_fps = 143.98}) ==
          "Alienation | FPS: 59.99 (presented 143.98)");
    CHECK(AlnTitle::Compose({.base = "Alienation", .show_fps = true, .fps = 59.99, .presented_fps = 59.6}) ==
          "Alienation | FPS: 59.99");
    CHECK(AlnTitle::Compose({.base = "Alienation", .show_fps = false, .fps = 60.0, .presented_fps = 144.0}) ==
          "Alienation");
    CHECK(AlnTitle::Compose({.base = "Alienation", .show_resolution = true, .width = 2560, .height = 1440}) ==
          "Alienation | 2560x1440");
    CHECK(AlnTitle::Compose({.base = "Alienation", .show_resolution = true, .width = 2560, .height = 1440,
                             .show_fps = true, .fps = 60.0}) == "Alienation | 2560x1440 | FPS: 60.00");
}

// The game's frame stepper (CUSA00062 1.00 0xf1b90, 1.06 0xf48f0, CUSA04430 0xf2750): one fixed step always, more while
// the wall-clock lag is a step or more, at most 1 + max frame skip, none after a step slower than real time; the rest
// of the lag is dropped. Every script that sets the rate also sets max frame skip 0, so the game never catches up; 4 is
// the engine's default before the first script call (tests/patch_site_tests.py checks both on every build).
struct GameStepper {
    double step = 1.0 / 59.94;
    int max_frame_skip = 0;
    double sim_time = 0.0;
    double game_time = 0.0; ///< simulated: the sum of the steps run
    long long steps = 0, dropped = 0;

    int Tick(double now, double step_cost) {
        int run = 0;
        bool stop = false, first = true;
        double lag = 0.0, t = now;
        do {
            if (stop) {
                ++dropped;
            } else {
                t += step_cost;
                stop = !(step_cost <= step && run < max_frame_skip);
                ++run;
                game_time += step;
            }
            if (first) {
                lag = t - sim_time;
                first = false;
            }
            sim_time += step;
            lag -= step;
        } while (lag >= step);
        steps += run;
        return run;
    }
};

struct Scenario {
    int setting = 60;
    double display_hz = 0.0;
    double seconds = 10.0;
    double vblank_hz = 60.0;
    double step_cost = 0.0005;
    std::function<double(long long frame)> work = [](long long) { return 0.008; }; // frame start to flip submit
    std::function<double(long long vblank)> jitter = [](long long) { return 0.0; };
    std::function<int(double now)> setting_at{};
    double fps = 59.94;                        ///< the engine's rate (SetFps): its step and flip rate
    std::function<double(double now)> fps_at{}; ///< script rate changes, read at each frame start
    int max_frame_skip = 0;
    std::function<double(double start)> work_at{}; ///< replaces `work` when set: the frame's work by its start time
    bool old_thirty = false; ///< ALN-ISSUE5: 30 as before, every second flip by its index
};

// The rule 30 used before ALN-ISSUE5, kept to show what the regression tests catch.
bool OldThirtyPresents(int setting, std::uint64_t flip_index, int flip_rate) {
    return Pacing::RenderFps(setting) != 30 || flip_rate > 0 || flip_index % 2 == 0;
}

// SetFps also sets the display's flip rate (0x1fbc20): clamp(round(1 / (fps * vblank period)) - 1, 0, 2).
int FlipRate(double fps, double vblank_hz) {
    return std::clamp(static_cast<int>(std::lround(vblank_hz / fps)) - 1, 0, 2);
}

struct Outcome {
    long long ticks = 0, steps = 0, dropped = 0, max_steps = 0, pump_calls = 0;
    long long flips = 0, shown = 0, repeats = 0, max_presents_per_vblank = 0;
    double max_flip_wait = 0.0; ///< from a flip's submit to its completion
    double lead = 0.0;      ///< stepper clock minus the wall time of the game's last frame
    double game_time = 0.0; ///< time the game simulated
    std::vector<int> steps_per_tick;
    std::vector<double> flip_times;
    std::vector<double> frame_starts, game_time_after; ///< per frame: its start and the game time once it stepped
    StepperWindow stepper{}; ///< every frame through the Issue5Diag accounting
};

// The port's vblank thread (driver.cpp) with the game behind it: each vblank takes a submitted flip and wakes the game,
// whose next frame starts there; then the repeats due before the next vblank are shown, as the present thread does.
Outcome Simulate(const Scenario& s) {
    Outcome out;
    GameStepper game;
    game.max_frame_skip = s.max_frame_skip;
    const double period = 1.0 / s.vblank_hz;
    int flip_rate = 0;
    const auto set_fps = [&](double fps) {
        game.step = 1.0 / fps;
        flip_rate = FlipRate(fps, Pacing::kGameHz);
    };
    set_fps(s.fps);
    long long frame = 0;
    double last_frame = 0.0;
    const auto run_frame = [&](double start) {
        last_frame = start;
        if (s.fps_at) {
            set_fps(s.fps_at(start));
        }
        const long long dropped_before = game.dropped;
        const int steps = game.Tick(start, s.step_cost);
        stepper_window_add(&out.stepper, steps, static_cast<int>(game.dropped - dropped_before),
                           static_cast<float>(steps * s.step_cost * 1000.0), static_cast<float>(game.step));
        ++out.ticks;
        ++out.pump_calls; // sceNpCheckCallback: once per game frame
        out.max_steps = std::max<long long>(out.max_steps, steps);
        out.steps_per_tick.push_back(steps);
        out.frame_starts.push_back(start);
        out.game_time_after.push_back(game.game_time);
        const double work = s.work_at ? s.work_at(start) : s.work(frame);
        ++frame;
        return start + work;
    };
    double submit = run_frame(0.0);
    int setting = s.setting;
    Pacing::RepeatPlan plan{Pacing::RepeatCadenceHz(setting, s.display_hz), Pacing::kGameHz};
    const auto vblank_period = std::chrono::nanoseconds(std::llround(period * 1e9));
    Pacing::FlipFilter filter;
    std::uint64_t consumed = 0;
    for (long long k = 1;; ++k) {
        const double vblank = k * period + s.jitter(k);
        if (vblank >= s.seconds) {
            break;
        }
        if (s.setting_at && s.setting_at(vblank) != setting) {
            setting = s.setting_at(vblank);
            plan = Pacing::RepeatPlan{Pacing::RepeatCadenceHz(setting, s.display_hz), Pacing::kGameHz};
        }
        long long presents = 0;
        bool new_frame = false;
        if (submit <= vblank && k % (flip_rate + 1) == 0) {
            ++out.flips;
            out.flip_times.push_back(vblank);
            out.max_flip_wait = std::max(out.max_flip_wait, vblank - submit);
            const bool show = s.old_thirty ? OldThirtyPresents(setting, consumed++, flip_rate)
                                           : filter.Presents(setting, std::uint64_t(k));
            if (show) {
                ++out.shown;
                ++presents;
                new_frame = true;
            }
            submit = run_frame(vblank);
        }
        plan.BeginInterval(At(vblank), vblank_period, new_frame);
        while (const auto slot = plan.NextRepeat()) {
            plan.Repeated(*slot);
            ++out.repeats;
            ++presents;
        }
        out.max_presents_per_vblank = std::max(out.max_presents_per_vblank, presents);
    }
    out.steps = game.steps;
    out.dropped = game.dropped;
    out.lead = game.sim_time - last_frame;
    out.game_time = game.game_time;
    return out;
}

void TestGameSpeedIsTheSameAtEveryRate() {
    const Outcome base = Simulate({.setting = 60});
    CHECK(base.ticks >= 599 && base.ticks <= 601);
    CHECK(base.steps == base.ticks && base.max_steps == 1);
    CHECK(base.repeats == 0 && base.shown == base.flips);
    for (const int setting : kSettings) {
        for (const double display : {0.0, 60.0, 119.95, 144.0, 240.0}) {
            const Outcome run = Simulate({.setting = setting, .display_hz = display});
            CHECK(run.steps == base.steps && run.ticks == base.ticks && run.flips == base.flips);
            CHECK(run.steps_per_tick == base.steps_per_tick);
            CHECK(std::abs(run.lead - base.lead) < 1e-9);
        }
    }
}

void TestPresentationRates() {
    for (const int setting : {90, 120, 144, 165, 240}) {
        const Outcome run = Simulate({.setting = setting});
        const long long presents = run.shown + run.repeats;
        CHECK(run.shown == run.flips);
        CHECK(presents >= setting * 10 - 61 && presents <= setting * 10 + 61);
    }
    const Outcome unlimited = Simulate({.setting = 0});
    CHECK(unlimited.shown + unlimited.repeats <= Pacing::kUnlimitedCadenceHz * 10 + 61);
    CHECK(unlimited.max_presents_per_vblank <= Pacing::kUnlimitedCadenceHz / 60 + 1);
    const Outcome display165 = Simulate({.setting = 0, .display_hz = 165.0});
    CHECK(std::abs(display165.shown + display165.repeats - 1650) <= 61);
    const Outcome display60 = Simulate({.setting = 240, .display_hz = 60.0});
    CHECK(display60.repeats == 0);
}

void TestThirtyKeepsGameSpeed() {
    const Outcome base = Simulate({.setting = 60});
    const Outcome thirty = Simulate({.setting = 30});
    CHECK(thirty.steps == base.steps && thirty.flips == base.flips);
    CHECK(thirty.shown * 2 >= thirty.flips - 1 && thirty.shown * 2 <= thirty.flips + 1);
    CHECK(thirty.repeats == 0);
}

// Online and local co-op run inside the game's frame: the determinism layer steps with the simulation and the NP
// callbacks (Matching2, sessions) are pumped once per frame. Equal wall time gives equal work at every rate.
void TestNetworkWorkFollowsGameFrames() {
    const Outcome base = Simulate({.setting = 60, .seconds = 30.0});
    for (const int setting : kSettings) {
        const Outcome run = Simulate({.setting = setting, .seconds = 30.0});
        CHECK(run.steps == base.steps && run.pump_calls == base.pump_calls);
    }
    CHECK(base.steps >= 1798 && base.steps <= 1801);
}

// A host that cannot reach 60: one step a frame and the rest of the wall time dropped, the same at every setting.
void TestSlowHostDropsGameTime() {
    for (const double work : {0.020, 0.030, 0.045}) {
        const Outcome base = Simulate({.setting = 60, .work = [work](long long) { return work; }});
        CHECK(base.ticks < 600 && base.max_steps == 1 && base.dropped > 0);
        CHECK(std::abs(base.game_time - base.flips / 59.94) < 2.0 / 59.94);
        CHECK(std::abs(base.lead) < 2.0 / 59.94);
        for (const int setting : kSettings) {
            const Outcome run = Simulate({.setting = setting, .work = [work](long long) { return work; }});
            CHECK(run.steps == base.steps && std::abs(run.lead - base.lead) < 1e-9);
        }
    }
    const Outcome uneven = Simulate({.setting = 144, .work = [](long long f) { return f % 3 ? 0.010 : 0.020; }});
    CHECK(std::abs(uneven.lead) < 2.0 / 59.94 && uneven.max_steps == 1);
}

void TestStallIsBounded() {
    const Outcome run = Simulate({.setting = 144, .work = [](long long f) { return f == 300 ? 0.5 : 0.008; }});
    CHECK(run.max_steps == 1);
    CHECK(run.dropped >= 26 && run.dropped <= 28);
    // The engine's own default before the scripts run: at most 5 steps, and a step slower than real time stops the
    // catch-up at once.
    const Outcome engine = Simulate({.setting = 144, .work = [](long long f) { return f == 300 ? 0.5 : 0.008; },
                                     .max_frame_skip = 4});
    CHECK(engine.max_steps == 5 && engine.dropped > 20);
    for (std::size_t i = 302; i < engine.steps_per_tick.size(); ++i) {
        CHECK(engine.steps_per_tick[i] == 1);
    }
    const Outcome slow_steps = Simulate({.setting = 60, .step_cost = 0.020, .work = [](long long) { return 0.025; },
                                         .max_frame_skip = 4});
    CHECK(slow_steps.max_steps == 1);
}

void TestJitteredVblank() {
    const auto jitter = [](long long k) { return ((k * 7919) % 11 - 5) * 0.0002; };
    const Outcome base = Simulate({.setting = 60, .jitter = jitter});
    CHECK(base.max_steps == 1 && base.steps == base.ticks);
    for (const int setting : kSettings) {
        const Outcome run = Simulate({.setting = setting, .jitter = jitter});
        CHECK(run.steps_per_tick == base.steps_per_tick);
    }
}

void TestRateChangesWhilePlaying() {
    const Outcome base = Simulate({.setting = 60, .seconds = 20.0});
    const auto schedule = [](double now) { return now < 4 ? 60 : now < 8 ? 144 : now < 12 ? 30 : now < 16 ? 0 : 240; };
    const Outcome run = Simulate({.setting = 60, .seconds = 20.0, .setting_at = schedule});
    CHECK(run.steps_per_tick == base.steps_per_tick);
    CHECK(run.max_presents_per_vblank <= Pacing::kUnlimitedCadenceHz / 60 + 1);
}

// Why the vblank and the flips stay at 60 Hz: the game runs at least one step per frame, so frames flipped faster
// than its step make the whole game faster.
void TestFasterGuestFlipsWouldSpeedUpTheGame() {
    const Outcome flips120 = Simulate({.vblank_hz = 120.0, .work = [](long long) { return 0.004; }});
    CHECK(flips120.steps >= 1190 && flips120.max_steps == 1);
    CHECK(flips120.lead > 9.0);
}

// The port's 60 Hz vblank against the game's 59.94 step: game time runs 0.1% ahead of wall time. Pre-existing; the
// Frame rate setting neither causes nor changes it.
void TestVblankLeadIsTheSameAtEveryRate() {
    const Outcome base = Simulate({.setting = 60, .seconds = 600.0});
    CHECK(std::abs(base.lead - 600.0 * (60.0 / 59.94 - 1.0)) < 0.05);
    for (const int setting : {30, 144, 0}) {
        const Outcome run = Simulate({.setting = setting, .seconds = 600.0});
        CHECK(std::abs(run.lead - base.lead) < 1e-9 && run.steps == base.steps);
    }
}

void TestWiring() {
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, "flip_filter.Presents(AlnSettings::Get().frame_rate.load(), slot.vblank);",
                  "presenter->RetireFrame(frame);"));
    CHECK(InOrder(driver, "new_frame = true;", "Flip(request, flip_slot);"));
    CHECK(Contains(driver, "flips.AtVblank(\n            vblank_status.count, main_port.flip_rate, tick_start, "
                           "[this] { return FlipWaitsForPresenter(); },"));
    CHECK(Contains(ReadSource("gpu/shim/aln_flip_slots.h"),
                   "const bool due = vblank % (static_cast<std::uint64_t>(flip_rate) + 1) == 0;"));
    CHECK(Contains(driver, "repeats = AlnFramePacing::RepeatPlan{cadence, EmulatorSettings.GetVblankFrequency()};"));
    CHECK(InOrder(driver, "main_port.vblank_cv.notify_all();",
                  "repeats.BeginInterval(tick_start, vblank_period, new_frame);"));
    CHECK(InOrder(driver, "repeats.BeginInterval(tick_start, vblank_period, new_frame);",
                  "const auto slot = repeats.NextRepeat();"));
    CHECK(InOrder(driver, "const auto slot = repeats.NextRepeat();",
                  "RepeatLastFrame();\n            repeats.Repeated(std::chrono::steady_clock::now());"));
    CHECK(Contains(driver, "repeats.Repeated(std::chrono::steady_clock::now());\n        }\n\n        timer.End();"));
    CHECK(!Contains(driver, "FrameLimiter") && !Contains(ReadSource("gpu/shim/aln_frame_pacing.h"), "FrameLimiter"));
    CHECK(InOrder(driver, "if (!presenter->CanRepeatFrames()) {", "return 0u;"));
    CHECK(Contains(driver, "unsigned RepeatCadence(int frame_rate, double display_hz) {"));
    CHECK(InOrder(driver, "if (!presenter->CanRepeatFrames()) {",
                  "return AlnFramePacing::RepeatCadenceHz(frame_rate, display_hz);"));
    CHECK(Contains(ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.h"),
                   "bool CanRepeatFrames() const override { return true; }"));
    CHECK(Contains(ReadSource("gpu/shadps4/video_core/renderer_opengl/gl_presenter.h"),
                   "bool CanRepeatFrames() const override { return false; }"));
    // Flip completion (status, events, labels) is signalled whether or not the frame is shown.
    CHECK(InOrder(driver, "presenter->RetireFrame(frame);", "flip_status.count++;"));
    CHECK(InOrder(driver, "flip_status.count++;", "port->SignalVoLabel();"));

    const std::string emulator = ReadSource("gpu/shim/core/emulator_settings.h");
    CHECK(Contains(emulator, "u32 GetVblankFrequency() { return 60; }"));
    const std::string loader = ReadSource("src/loader.c");
    CHECK(!Contains(loader, "AlnFramePacing") && !Contains(loader, "\"frame_rate\""));

    const std::string settings = ReadSource("gpu/shim/aln_settings.cpp");
    CHECK(Contains(settings, "key == \"frame_rate\"") && Contains(settings, "ParseFrameRate(value)"));
    const std::string menu = ReadSource("gpu/shim/aln_options_menu.h");
    CHECK(Contains(menu, "{Id::FrameRate, Page::Gameplay, \"frame_rate\", \"Frame rate\","));
    CHECK(InOrder(menu, "{Id::FrameRate, Page::Gameplay", "Apply::Live, kFrameRates}"));
    const std::string presenter = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    CHECK(InOrder(presenter, "void Presenter::RetireFrame(Frame* frame) {", "free_queue.push_back(frame);"));
    CHECK(Contains(presenter, "AlnOverlay::LogPresent(is_reusing_frame);"));

    const std::string launcher_settings = ReadSource("launcher/settings.cpp");
    CHECK(Contains(launcher_settings, "{kFrameRateKey, \"60\"},"));
    CHECK(Contains(launcher_settings, "one_of({\"30\", \"60\", \"90\", \"120\", \"144\", \"165\", \"240\", \"0\"})"));
    const std::string launcher = ReadSource("launcher/launcher.cpp");
    CHECK(InOrder(launcher, "ui.Row(\"Frame rate\", frame_rate::kHelp);", "FrameRateCombo();"));
    CHECK(Contains(launcher, "ChooseFrameRate(settings_, choice);"));
}

// The Steam Deck under Gamescope: VSync off in the settings, but the compositor shows one image per refresh.
struct GamescopeRun {
    long long vblanks = 0, flips = 0, delayed_flips = 0, presents = 0, repeats = 0, dropped_repeats = 0;
    long long max_pending = 0;
};

// The present thread (driver.cpp SwapThread) on Gamescope's Mailbox swapchain, where a present returns at once: new
// frames queue, a repeat only starts on an idle presenter (RunPresenter if_idle), and a due flip waits while a new
// frame is still queued (FlipWaitsForPresenter).
GamescopeRun SimulateGamescope(unsigned cadence, double seconds) {
    GamescopeRun run;
    const double vblank = 1.0 / Pacing::kGameHz;
    const double present_time = 0.001;
    const double dt = 1e-5;
    Pacing::RepeatPlan plan{cadence, Pacing::kGameHz};
    double busy_until = 0.0;
    double frame_ready = 0.008;
    long long pending = 0;
    long long next_vblank = 1;
    for (double t = 0.0; t < seconds; t += dt) {
        if (t >= busy_until && pending > 0) {
            --pending;
            busy_until = t + present_time;
            ++run.presents;
        }
        if (t >= next_vblank * vblank) {
            ++run.vblanks;
            bool flipped = false;
            if (t >= frame_ready) {
                if (pending > 0) {
                    ++run.delayed_flips;
                } else {
                    ++run.flips;
                    ++pending;
                    frame_ready = t + 0.008;
                    flipped = true;
                }
            }
            plan.BeginInterval(At(t), kVblank, flipped);
            ++next_vblank;
        }
        if (const auto slot = plan.NextRepeat(); slot && At(t) >= *slot) {
            plan.Repeated(At(t));
            if (t >= busy_until && pending == 0) {
                busy_until = t + present_time;
                ++run.presents;
                ++run.repeats;
            } else {
                ++run.dropped_repeats;
            }
        }
        run.max_pending = std::max(run.max_pending, pending);
    }
    return run;
}

// ALN-U3T5UQ: Steam Deck, Gamescope, 59.81 Hz, Frame rate 120, VSync off, Mailbox. Gamescope paces presents like VSync,
// so the repeat cadence is bounded by the display: no repeats on a 60 Hz panel, the difference on 90 and 120 Hz ones.
void TestGamescopePresentsFollowTheDisplay() {
    const auto cadence = [](int setting, double display) { return Pacing::RepeatCadenceHz(setting, display); };
    CHECK(cadence(60, 59.81) == 0 && cadence(120, 59.81) == 0 && cadence(0, 59.81) == 0);
    CHECK(cadence(120, 90.0) == 90 && cadence(120, 120.0) == 120);
    // The schedule before the fix: VSync off on a 59.81 Hz Deck still asked for 120 presents a second.
    const unsigned uncapped_120 = Pacing::RepeatCadenceHz(120);
    CHECK(uncapped_120 == 120);

    struct Case {
        int setting;
        double display;
        long long presents_per_second;
    };
    for (const Case c : {Case{60, 59.81, 60}, Case{120, 59.81, 60}, Case{120, 90.0, 90}, Case{120, 120.0, 120}}) {
        const Outcome run = Simulate({.setting = c.setting, .display_hz = c.display});
        const long long presents = run.shown + run.repeats;
        CHECK(std::abs(presents - c.presents_per_second * 10) <= 61);
        CHECK(run.shown == run.flips);
    }

    const GamescopeRun before = SimulateGamescope(uncapped_120, 60.0);
    const GamescopeRun after = SimulateGamescope(cadence(120, 59.81), 60.0);
    std::printf("  Gamescope 59.81 Hz, 60 s: cadence 120: %lld presents (%lld repeats, %lld dropped), %lld flips of "
                "%lld vblanks, %lld delayed; display cadence: %lld presents, %lld flips, %lld delayed\n",
                before.presents, before.repeats, before.dropped_repeats, before.flips, before.vblanks,
                before.delayed_flips, after.presents, after.flips, after.delayed_flips);
    CHECK(before.presents > 59.81 * 60.0 * 1.9);
    CHECK(after.repeats == 0 && after.dropped_repeats == 0);
    CHECK(after.presents == after.flips && after.presents <= 59.81 * 60.0 + 61);
    CHECK(after.flips == before.flips && after.delayed_flips == 0 && after.max_pending <= 1);
    for (const double display : {90.0, 120.0}) {
        const GamescopeRun run = SimulateGamescope(cadence(120, display), 60.0);
        CHECK(std::abs(run.presents - static_cast<long long>(display * 60.0)) <= 61);
        CHECK(run.delayed_flips == 0 && run.max_pending <= 1);
    }
}


// Issue #5: a guest making `fps` frames a second. It waits for each flip, which completes on the 60 Hz vblank, so a
// frame lasts whole vblanks: `extra` of every `fps` frames take one vblank more than the rest.
std::function<double(long long)> WorkForFlipRate(int fps) {
    const int vblanks = Pacing::kGameHz / fps, extra = Pacing::kGameHz - vblanks * fps;
    return [=](long long frame) {
        const int k = static_cast<int>(frame % fps) < extra ? vblanks + 1 : vblanks;
        return (k - 0.5) / Pacing::kGameHz;
    };
}

long long Presents(const Outcome& run) {
    return run.shown + run.repeats;
}

constexpr double kReportDisplayHz = 119.95; // Virtual-sunshine-vmon in the Issue #5 logs

// The player's numbers: a game making about 34 frames a second showed ~17 at 30 (ALN-ISSUE5 fixed that), 34 at 60, and
// Unlimited adds repeats of the same frames. An overlay counting presents (MangoHud) counts those repeats as frames.
void TestIssue5PlayerNumbers() {
    std::printf("  Issue #5 model, %.2f Hz display, 10 s: presents (new frames + repeats) by game FPS and setting\n",
                kReportDisplayHz);
    for (const int fps : {16, 30, 34, 60}) {
        const Outcome base = Simulate({.setting = 60, .work = WorkForFlipRate(fps)});
        CHECK(std::llabs(base.flips - fps * 10) <= 1);
        std::string row = "    game " + std::to_string(fps) + " FPS:";
        for (const int setting : {30, 60, 90, 120, 0}) {
            const Outcome run = Simulate({.setting = setting, .display_hz = kReportDisplayHz, .work = WorkForFlipRate(fps)});
            CHECK(run.flips == base.flips && run.steps == base.steps && run.steps_per_tick == base.steps_per_tick);
            if (setting == 30) {
                CHECK(run.shown <= 301 && (fps == 60 ? std::llabs(run.shown * 2 - run.flips) <= 1 : run.shown * 4 >= run.flips * 3));
            } else {
                CHECK(run.shown == run.flips);
            }
            const unsigned cadence = Pacing::RepeatCadenceHz(setting, kReportDisplayHz);
            if (cadence == 0) {
                CHECK(run.repeats == 0);
            } else {
                CHECK(Presents(run) <= cadence * 10 + 61);
            }
            row += "  " + Pacing::ModeName(setting) + " " + std::to_string(run.shown) + "+" + std::to_string(run.repeats);
        }
        std::printf("%s\n", row.c_str());
    }

    const auto work = WorkForFlipRate(34);
    const Outcome at30 = Simulate({.setting = 30, .display_hz = kReportDisplayHz, .work = work});
    const Outcome at60 = Simulate({.setting = 60, .display_hz = kReportDisplayHz, .work = work});
    CHECK(at30.shown >= 250 && at30.shown <= 301 && at30.flips == at60.flips && at30.repeats == 0);
    CHECK(std::llabs(at60.shown - 340) <= 1 && at60.repeats == 0);
    // The report's run: VSync off, Mailbox, no Gamescope, so the old rule asked for 480 a second.
    const Outcome before = Simulate({.setting = 0, .work = work});
    const Outcome after = Simulate({.setting = 0, .display_hz = kReportDisplayHz, .work = work});
    CHECK(before.shown == at60.shown && after.shown == at60.shown);
    CHECK(before.flips == at60.flips && after.flips == at60.flips && after.steps == at60.steps);
    CHECK(Presents(before) > 4000 && std::llabs(Presents(after) - 1200) <= 61);
    std::printf("    game 34 FPS, Unlimited: old schedule %lld presents (%lld repeats), display cap %lld (%lld repeats); "
                "unique frames %lld in both\n",
                Presents(before), before.repeats, Presents(after), after.repeats, after.shown);
}

// 30 shows every second flip and takes all of them: 60 completions a second, 30 new frames, one step per flip.
void TestIssue5ThirtyKeepsSixtyFlips() {
    const double one_second = 1.0 + 0.5 / Pacing::kGameHz;
    const Outcome sixty = Simulate({.setting = 60, .seconds = one_second});
    const Outcome thirty = Simulate({.setting = 30, .seconds = one_second});
    CHECK(sixty.flips == 60 && sixty.shown == 60);
    CHECK(thirty.flips == 60 && thirty.shown == 30 && thirty.repeats == 0);
    CHECK(thirty.steps == sixty.steps && thirty.max_steps == 1 && thirty.steps_per_tick == sixty.steps_per_tick);
    CHECK(thirty.ticks == 61);
}

// The counters behind the frame counter and the title: the game's flips first, presents only when they differ.
void TestIssue5CounterSemantics() {
    const auto counters = [](const Outcome& run) {
        return AlnFrameReport::Counters{.guest_flips = std::uint64_t(run.flips),
                                        .presents = std::uint64_t(Presents(run)),
                                        .repeats = std::uint64_t(run.repeats)};
    };
    const auto work = WorkForFlipRate(34);
    const AlnFrameReport::Counters zero{};
    const auto rates = [&](int setting) {
        return AlnFrameReport::RatesBetween(
            zero, counters(Simulate({.setting = setting, .display_hz = kReportDisplayHz, .work = work})), 10.0);
    };
    const AlnFrameReport::Rates at60 = rates(60), at30 = rates(30), unlimited = rates(0);
    CHECK(std::abs(at60.game_fps - 34.0) < 0.2 && std::abs(at30.game_fps - 34.0) < 0.2);
    CHECK(std::abs(unlimited.game_fps - 34.0) < 0.2 && std::abs(unlimited.new_fps - 34.0) < 0.2);
    CHECK(std::abs(unlimited.presented_fps - 120.0) < 6.2 && unlimited.repeat_fps > 80.0);
    CHECK(!AlnFrameReport::PresentationDiffers(at60) && AlnFrameReport::PresentationDiffers(at30));
    CHECK(AlnFrameReport::PresentationDiffers(unlimited));
    CHECK(AlnFrameReport::CounterText(AlnFrameReport::RatesBetween(zero, {34, 34, 0}, 1.0)) == "34 FPS  29.4 ms");
    CHECK(AlnFrameReport::CounterText(AlnFrameReport::RatesBetween(zero, {34, 17, 0}, 1.0)) ==
          "34 FPS  29.4 ms  (17 presented)");

    // What the report's overlay saw: 34 game frames and ~170 presents.
    const AlnFrameReport::Rates mango = AlnFrameReport::RatesBetween(zero, {34, 170, 136}, 1.0);
    CHECK(mango.game_fps == 34.0 && mango.new_fps == 34.0 && mango.repeat_fps == 136.0);
    CHECK(AlnFrameReport::CounterText(mango) == "34 FPS  29.4 ms  (170 presented)");
    CHECK(AlnTitle::Compose({.base = "Alienation", .show_fps = true, .fps = mango.game_fps,
                             .presented_fps = mango.presented_fps}) == "Alienation | FPS: 34.00 (presented 170.00)");
    const AlnFrameReport::Rates thirty = AlnFrameReport::RatesBetween(zero, {60, 30, 0}, 1.0);
    CHECK(AlnFrameReport::CounterText(thirty) == "60 FPS  16.7 ms  (30 presented)");

    const AlnFrameReport::Rates none = AlnFrameReport::RatesBetween({10, 10, 0}, {10, 10, 0}, 1.0);
    CHECK(none.game_fps == 0.0 && AlnFrameReport::CounterText(none) == "0 FPS  0.0 ms");
    const AlnFrameReport::Rates backwards = AlnFrameReport::RatesBetween({10, 10, 5}, {5, 5, 9}, 1.0);
    CHECK(backwards.game_fps == 0.0 && backwards.presented_fps == 0.0 && backwards.repeat_fps == 0.0);
    CHECK(AlnFrameReport::RatesBetween(zero, {34, 34, 0}, 0.0).game_fps == 0.0);
}

// Repeats are capped at a known refresh in every present mode; guest flips and new frames never are.
void TestIssue5DisplayCap() {
    const Outcome base = Simulate({.setting = 60, .seconds = 5.0});
    for (const double display : {60.0, 59.94, 75.0, 90.0, 119.95, 120.0, 143.856, 144.0, 165.0, 240.0, 360.0}) {
        const int refresh = Pacing::NominalHz(display);
        for (const int setting : kSettings) {
            const unsigned cadence = Pacing::RepeatCadenceHz(setting, display);
            const int wanted = Pacing::IsUnlimited(setting) ? refresh : std::min(Pacing::RenderFps(setting), refresh);
            const unsigned expected = Pacing::IsHighRate(setting) && wanted > Pacing::kGameHz ? unsigned(wanted) : 0u;
            CHECK(cadence == expected && cadence <= unsigned(refresh));
            const Outcome run = Simulate({.setting = setting, .display_hz = display, .seconds = 5.0});
            CHECK(run.flips == base.flips && run.steps == base.steps);
            CHECK(run.shown == (setting == 30 ? (base.flips + 1) / 2 : base.flips));
            CHECK(Presents(run) <= std::max<long long>(refresh, Pacing::kGameHz) * 5 + 31);
        }
    }
    CHECK(Pacing::RepeatCadenceHz(0, 240.0) == 240 && Pacing::RepeatCadenceHz(0, 360.0) == 360);
    CHECK(Pacing::RepeatCadenceHz(165, 144.0) == 144 && Pacing::RepeatCadenceHz(144, 165.0) == 144);
    CHECK(Pacing::RepeatCadenceHz(0, 75.0) == 75 && Pacing::RepeatCadenceHz(90, 75.0) == 75);

    // VSync on or off, Gamescope, other Linux sessions and Windows reach the same rule: the driver asks only the
    // presenter and the refresh.
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    const std::size_t at = driver.find("unsigned RepeatCadence(int frame_rate, double display_hz) {");
    const std::string body = at == std::string::npos ? "" : driver.substr(at, driver.find("\n}\n", at) - at);
    CHECK(!body.empty() && !Contains(body, "vsync") && !Contains(body, "Gamescope") && !Contains(body, "_WIN32"));
    CHECK(InOrder(driver, "settings.display_refresh_hz.load() != display_hz", "start_pacing();"));
}

// Unlimited on the report's 119.95 Hz display: at most ~120 presentation slots a second, not 480; a 240 Hz display
// still gets ~240; every game frame is shown in both.
void TestIssue5UnlimitedLoad() {
    const auto work = WorkForFlipRate(34);
    const double seconds = 60.0;
    const Outcome old_rule = Simulate({.setting = 0, .seconds = seconds, .work = work});
    const Outcome capped = Simulate({.setting = 0, .display_hz = kReportDisplayHz, .seconds = seconds, .work = work});
    const Outcome high = Simulate({.setting = 0, .display_hz = 240.0, .seconds = seconds, .work = work});
    const Outcome none = Simulate({.setting = 60, .display_hz = kReportDisplayHz, .seconds = seconds, .work = work});
    CHECK(Pacing::RepeatCadenceHz(0) == 480 && Pacing::RepeatCadenceHz(0, kReportDisplayHz) == 120);
    CHECK(std::abs(Presents(capped) / seconds - 120.0) <= 1.1);
    CHECK(std::abs(Presents(high) / seconds - 240.0) <= 1.1);
    CHECK(Presents(old_rule) / seconds > 470.0 && none.repeats == 0);
    for (const Outcome* run : {&old_rule, &capped, &high}) {
        CHECK(run->shown == none.shown && run->flips == none.flips && run->steps == none.steps);
    }
    const double unseen = (Presents(old_rule) - Presents(capped)) / seconds;
    std::printf("  Issue #5 Unlimited, game 34 FPS, presents a second: old rule %.1f, 119.95 Hz cap %.1f, 240 Hz %.1f, "
                "none %.1f; %.1f a second beyond the refresh removed\n",
                Presents(old_rule) / seconds, Presents(capped) / seconds, Presents(high) / seconds,
                Presents(none) / seconds, unseen);
    CHECK(unseen > 340.0);
}

// Slow motion is the scripts' rule: max frame skip 0, so a frame slower than one step loses game time whatever the step
// costs. Only with the engine's default (4) would fast steps catch up.
void TestIssue5SlowMotionFollowsTheFrameRate() {
    const double seconds = 20.0;
    for (const int fps : {30, 34}) {
        const auto work = WorkForFlipRate(fps);
        const Outcome fast_steps = Simulate({.setting = 60, .seconds = seconds, .step_cost = 0.005, .work = work});
        const Outcome slow_steps = Simulate({.setting = 60, .seconds = seconds, .step_cost = 0.017, .work = work});
        const Outcome engine_default = Simulate({.setting = 60, .seconds = seconds, .step_cost = 0.005, .work = work,
                                                 .max_frame_skip = 4});
        const double step = 1.0 / 59.94;
        const double fast_speed = fast_steps.steps * step / seconds, slow_speed = slow_steps.steps * step / seconds;
        CHECK(fast_steps.steps == slow_steps.steps && fast_steps.max_steps == 1 && fast_steps.dropped > 0);
        CHECK(std::abs(fast_speed - fps / 59.94) < 0.01);
        CHECK(engine_default.steps * step / seconds > 0.99 && engine_default.dropped == 0);
        CHECK(slow_steps.steps == slow_steps.flips + 1 && slow_steps.max_steps == 1);
        CHECK(std::abs(slow_speed - fps / 59.94) < 0.01);
        for (const int setting : kSettings) {
            const Outcome run = Simulate({.setting = setting, .display_hz = kReportDisplayHz, .seconds = seconds,
                                          .step_cost = 0.017, .work = work});
            CHECK(run.steps == slow_steps.steps && run.flips == slow_steps.flips);
        }
        std::printf("  Issue #5 game %d FPS: game speed %.0f%% with 5 ms steps, %.0f%% with 17 ms steps "
                    "(%.0f%% only with the engine's unused frame skip 4)\n",
                    fps, fast_speed * 100.0, slow_speed * 100.0, engine_default.steps * step / seconds * 100.0);
    }
}

// The default log line: once a minute, not while nothing flips, and not with ALN_FRAME_STATS.
void TestIssue5SummaryLine() {
    const AlnFrameReport::Rates rates = AlnFrameReport::RatesBetween({}, {2040, 7200, 5160}, 60.0);
    const AlnFrameReport::GpuThreadLoad load{.cpu = 91.6, .idle = 3.2, .gpu_wait = 4.9, .recorder = 0.4,
                                             .host_copies = 0.0, .draws_per_frame = 2950.4};
    CHECK(AlnFrameReport::SummaryLine(rates, load) ==
          "Frame rate: game 34.0 FPS; presented 120.0 a second (34.0 new, 86.0 repeats); GPU command thread: CPU 92%, "
          "idle 3%, waiting for the GPU 5%, recorder 0%, host copies 0%; 2950 draws a frame");

    AlnFrameReport::SummaryClock clock{At(0.0)};
    int lines = 0;
    for (long long vblank = 1; vblank <= 600 * Pacing::kGameHz; ++vblank) {
        const auto now = At(double(vblank) / Pacing::kGameHz);
        if (clock.Due(now)) {
            CHECK(std::abs(clock.Seconds(now) - 60.0) < 1e-6);
            clock.Restart(now);
            ++lines;
        }
    }
    CHECK(lines == 10);
    CHECK(!AlnFrameReport::SummaryClock{At(5.0)}.Due(At(64.999)) && AlnFrameReport::SummaryClock{At(5.0)}.Due(At(65.0)));

    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, "if (!AlnStats::enabled) {", "PrintFrameRate(seconds, final);"));
    CHECK(InOrder(driver, "if (rates.game_fps > 0.0) {", "AlnFrameReport::SummaryLine(rates, load)"));
    CHECK(InOrder(driver, "main_port.vblank_cv.notify_all();", "summary.Tick(tick_start);"));
    CHECK(InOrder(driver, "summary.Tick(tick_start);", "repeats.BeginInterval(tick_start, vblank_period, new_frame);"));
}

// The counters are taken where the game's flips and the window's presents happen.
void TestIssue5CounterWiring() {
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, "flip_filter.Presents(", "AlnOverlay::LogGuestFlip();"));
    CHECK(InOrder(driver, "AlnOverlay::LogGuestFlip();", "if (!present) {"));
    const std::string overlay = ReadSource("gpu/shim/aln_overlay.cpp");
    CHECK(Contains(overlay, "AlnFrameReport::CounterText(AlnFrameReport::RatesBetween(from, to, seconds))"));
    CHECK(InOrder(overlay, "bool BeginPresent() {", "UpdateCounterText(now);"));
    CHECK(!Contains(overlay, "frame_ms_avg"));
    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(Contains(window, "fps = rates.game_fps;") && Contains(window, "presented_fps = rates.presented_fps;"));
    CHECK(Contains(window, ".presented_fps = presented_fps,"));
    CHECK(Contains(ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp"),
                   "AlnOverlay::LogPresent(is_reusing_frame);"));
}


// 90 on a 144 Hz display: the counter names 60 game frames and 90 presents, of which 30 repeats.
void TestCountersAtNinety() {
    const Outcome run = Simulate({.setting = 90, .display_hz = 144.0, .seconds = 10.0});
    const AlnFrameReport::Rates rates = AlnFrameReport::RatesBetween(
        {}, {std::uint64_t(run.flips), std::uint64_t(Presents(run)), std::uint64_t(run.repeats)}, 10.0);
    CHECK(std::abs(rates.game_fps - 60.0) < 0.2 && std::abs(rates.new_fps - 60.0) < 0.2);
    CHECK(std::abs(rates.presented_fps - 90.0) < 0.3 && std::abs(rates.repeat_fps - 30.0) < 0.3);
    CHECK(AlnFrameReport::CounterText(AlnFrameReport::RatesBetween({}, {60, 90, 30}, 1.0)) ==
          "60 FPS  16.7 ms  (90 presented)");
    CHECK(run.max_presents_per_vblank == 2);
}

bool SameStepper(const StepperWindow& a, const StepperWindow& b) {
    return a.frames == b.frames && a.steps == b.steps && a.skipped == b.skipped &&
           a.skipping_frames == b.skipping_frames && a.rejected == b.rejected && a.step_seconds == b.step_seconds;
}

double StepsPerSecond(const Outcome& run, double seconds) {
    return run.stepper.steps / seconds;
}

// Issue #5 Issue5Diag: game speed is the stepper's own steps run of the steps its clock advanced by, whatever the
// frame rate shown.
void TestIssue5StepperGameSpeed() {
    const double seconds = 20.0;
    const Outcome full = Simulate({.setting = 60, .seconds = seconds});
    CHECK(std::abs(stepper_window_game_speed(&full.stepper) - 100.0) < 1e-9 && full.stepper.skipped == 0);
    CHECK(std::abs(StepsPerSecond(full, seconds) - 60.0) < 0.2 && full.stepper.rejected == 0);
    CHECK(std::abs(1.0 / full.stepper.step_seconds - 59.94) < 1e-3);

    const auto slow = [&](int fps, int setting, double display) {
        return Simulate({.setting = setting, .display_hz = display, .seconds = seconds, .step_cost = 0.017,
                         .work = WorkForFlipRate(fps)});
    };
    const Outcome thirty = slow(30, 60, 0.0), thirty_four = slow(34, 60, 0.0);
    CHECK(std::abs(stepper_window_game_speed(&thirty.stepper) - 50.0) < 0.2);
    CHECK(std::abs(stepper_window_game_speed(&thirty_four.stepper) - 100.0 * 34 / 60) < 0.2);
    CHECK(std::abs(StepsPerSecond(thirty_four, seconds) - 34.0) < 0.1);
    CHECK(thirty_four.stepper.skipping_frames > 0 && thirty_four.stepper.steps == thirty_four.stepper.frames);

    // Fast steps drop the same lag: the scripts' max frame skip 0 never lets a second step run.
    const Outcome fast = Simulate({.setting = 60, .seconds = seconds, .step_cost = 0.005, .work = WorkForFlipRate(34)});
    CHECK(SameStepper(fast.stepper, thirty_four.stepper) && fast.stepper.steps == fast.stepper.frames);

    // Presentation never enters the accounting: every setting and display, Unlimited's 480 repeats included.
    const Outcome unlimited60 = Simulate({.setting = 0, .seconds = seconds});
    CHECK(unlimited60.repeats > 8000 && SameStepper(unlimited60.stepper, full.stepper));
    for (const int setting : kSettings) {
        for (const double display : {0.0, 60.0, 119.95, 240.0}) {
            CHECK(SameStepper(Simulate({.setting = setting, .display_hz = display, .seconds = seconds}).stepper,
                              full.stepper));
            CHECK(SameStepper(slow(34, setting, display).stepper, thirty_four.stepper));
        }
    }
    const auto schedule = [](double now) { return now < 4 ? 60 : now < 8 ? 144 : now < 12 ? 30 : now < 16 ? 0 : 240; };
    const Outcome switching = Simulate({.setting = 60, .seconds = seconds, .step_cost = 0.017,
                                        .work = WorkForFlipRate(34), .setting_at = schedule});
    CHECK(SameStepper(switching.stepper, thirty_four.stepper));

    char line[320];
    CHECK(stepper_window_format(&thirty_four.stepper, seconds, line, sizeof(line)));
    std::printf("  %s\n", line);
    CHECK(stepper_window_format(&unlimited60.stepper, seconds, line, sizeof(line)));
    std::printf("  60 FPS, Unlimited: %s\n", line);
}

// The live window is reported on the minute summary's clock: nothing before a minute, ten lines in ten minutes.
void TestIssue5StepperReportRate() {
    stepper_diag_take();
    AlnFrameReport::SummaryClock clock{At(0.0)};
    int lines = 0;
    double first = -1.0;
    char line[320];
    for (long long vblank = 1; vblank <= 600 * Pacing::kGameHz; ++vblank) {
        const auto now = At(double(vblank) / Pacing::kGameHz);
        stepper_diag_record(1, vblank % 2 ? 1 : 0, 25.0f, static_cast<float>(1.0 / 59.94));
        if (clock.Due(now)) {
            if (stepper_diag_report(clock.Seconds(now), line, sizeof(line))) {
                ++lines;
                if (first < 0.0) {
                    first = double(vblank) / Pacing::kGameHz;
                }
            }
            clock.Restart(now);
        }
    }
    CHECK(lines == 10 && std::abs(first - 60.0) < 1e-9);
    CHECK(Contains(line, "game speed 66.7%"));

    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, "AlnFrameReport::ReportDue(clock_, now, final_summary.Pending());",
                  "PrintFrameRate(seconds, final);"));
    CHECK(InOrder(driver, "PrintFrameRate(seconds, final);", "stepper_diag_report(seconds, stepper, sizeof(stepper))"));
    CHECK(InOrder(driver, "stepper_diag_report(seconds, stepper, sizeof(stepper))", "Restart(now);"));
    const std::string loader = ReadSource("src/loader.c");
    CHECK(InOrder(loader, "const size_t stepper_bytes = known_build ? stepper_diag_stub_bytes() : 0;",
                  "stepper_diag_install(image,size,build_key,game_build.label,"));
    CHECK(Contains(loader, "puts(\"Issue5Diag: stepper unavailable for an unknown game build: not a supported build\");"));
}

// ALN-BCTMSR: the report's Frame rate settings on its 120 Hz display. A game making 39 to 47 frames a second keeps its
// flips, steps and game speed at 60, 90 and 120, and when switched between them; only repeats differ, never past the
// cadence. With one step a frame the game speed is the frame rate over 59.94, as the report's lines show.
void TestBctmsrPresentationKeepsGameSpeed() {
    constexpr double kDisplay = 120.0, seconds = 20.0;
    for (const int fps : {39, 43, 47}) {
        const auto work = WorkForFlipRate(fps);
        const auto run = [&](int setting) {
            return Simulate({.setting = setting, .display_hz = kDisplay, .seconds = seconds, .step_cost = 0.017,
                             .work = work});
        };
        const Outcome at60 = run(60), at90 = run(90), at120 = run(120);
        CHECK(at60.repeats == 0 && at60.shown == at60.flips && std::llabs(at60.flips - fps * 20) <= 1);
        CHECK(std::abs(stepper_window_game_speed(&at60.stepper) - 100.0 * fps / 59.94) < 0.3);
        CHECK(at60.max_steps == 1 && at60.stepper.steps == at60.stepper.frames);
        for (const Outcome* other : {&at90, &at120}) {
            CHECK(other->flips == at60.flips && other->shown == at60.flips && other->steps == at60.steps);
            CHECK(SameStepper(other->stepper, at60.stepper));
        }
        CHECK(std::abs(Presents(at90) / seconds - 90.0) <= 1.1 && at90.max_presents_per_vblank <= 2);
        CHECK(std::abs(Presents(at120) / seconds - 120.0) <= 1.1 && at120.max_presents_per_vblank == 2);
        CHECK(std::abs(at120.repeats / seconds - (120.0 - fps)) <= 1.1);

        const auto schedule = [](double now) { return now < 7 ? 120 : now < 14 ? 90 : 60; };
        const Outcome switching = Simulate({.setting = 120, .display_hz = kDisplay, .seconds = seconds,
                                            .step_cost = 0.017, .work = work, .setting_at = schedule});
        CHECK(switching.flips == at60.flips && switching.shown == at60.flips && SameStepper(switching.stepper, at60.stepper));
        CHECK(switching.repeats < at120.repeats && switching.repeats > at90.repeats / 3);
    }
}

// ALN-AWMHBY: the scripts' own rates, max frame skip 0 with both. A host frame takes `work` from its start to the flip
// submit; Enhanced is the port's engine_set_fps no-op, which keeps 59.94 in gameplay.
constexpr double kGameplayFps = 29.97, kMenuFps = 59.94;

double GameSpeed(const Outcome& run, double seconds) {
    return run.game_time / seconds;
}

std::function<double(long long)> HostFps(double fps) {
    return [fps](long long) { return 1.0 / fps - 0.0005; };
}

double GameTimeBetween(const Outcome& run, double from, double to) {
    const auto at = [&](double t) {
        const auto it = std::upper_bound(run.frame_starts.begin(), run.frame_starts.end(), t);
        return it == run.frame_starts.begin() ? 0.0 : run.game_time_after[std::size_t(it - run.frame_starts.begin()) - 1];
    };
    return at(to) - at(from);
}

long long FlipsBetween(const Outcome& run, double from, double to) {
    return std::count_if(run.flip_times.begin(), run.flip_times.end(), [&](double t) { return t >= from && t < to; });
}

void TestAwmhbyOriginalRates() {
    const double seconds = 10.0;
    const Outcome menu = Simulate({.seconds = seconds, .fps = kMenuFps});
    const Outcome gameplay = Simulate({.seconds = seconds, .fps = kGameplayFps});
    CHECK(FlipRate(kMenuFps, 60.0) == 0 && FlipRate(kGameplayFps, 60.0) == 1);
    CHECK(std::llabs(menu.flips - 600) <= 1 && std::llabs(gameplay.flips - 300) <= 1);
    CHECK(menu.max_steps == 1 && gameplay.max_steps == 1 && menu.dropped == 0 && gameplay.dropped == 0);
    CHECK(std::abs(GameSpeed(menu, seconds) - 60.0 / 59.94) < 0.002);
    CHECK(std::abs(GameSpeed(gameplay, seconds) - 30.0 / 29.97) < 0.002);
    for (std::size_t i = 1; i < gameplay.flip_times.size(); ++i) {
        CHECK(std::abs(gameplay.flip_times[i] - gameplay.flip_times[i - 1] - 2.0 / 60.0) < 1e-9);
    }
    // Every fixed step advances the same delta: physics, animation, timers and cooldowns see 1 / fps per step.
    CHECK(std::abs(gameplay.game_time - gameplay.steps / kGameplayFps) < 1e-9);
    CHECK(std::abs(menu.game_time - menu.steps / kMenuFps) < 1e-9);
}

// Simulated host rates: game speed is the game's frames times its step, never above real time; at 29.97 a host that
// keeps 30 plays at full speed.
void TestAwmhbyHostRates() {
    const double seconds = 20.0;
    std::printf("  ALN-AWMHBY game speed by host frame rate (one step a frame, max frame skip 0):\n");
    for (const double host : {20.0, 25.0, 30.0, 40.0, 60.0}) {
        const Outcome enhanced = Simulate({.seconds = seconds, .work = HostFps(host), .fps = kMenuFps});
        const Outcome original = Simulate({.seconds = seconds, .work = HostFps(host), .fps = kGameplayFps});
        const double enhanced_speed = GameSpeed(enhanced, seconds), original_speed = GameSpeed(original, seconds);
        const double enhanced_fps = enhanced.flips / seconds, original_fps = original.flips / seconds;
        CHECK(enhanced.max_steps == 1 && original.max_steps == 1);
        CHECK(std::abs(enhanced_speed - enhanced_fps / kMenuFps) < 0.01);
        CHECK(std::abs(original_speed - original_fps / kGameplayFps) < 0.01);
        CHECK(enhanced_speed < 1.002 && original_speed < 1.002);
        CHECK(original_speed >= enhanced_speed - 0.002);
        if (host >= 30.0) {
            CHECK(original_speed > 0.99 && original.dropped == 0);
        }
        if (host < 60.0) {
            CHECK(enhanced_speed < 0.51 && enhanced.dropped > 0);
        } else {
            CHECK(enhanced_speed > 0.99 && enhanced.dropped == 0);
        }
        std::printf("    host %2.0f FPS: Enhanced %4.1f FPS at %3.0f%%, Original %4.1f FPS at %3.0f%%\n", host,
                    enhanced_fps, enhanced_speed * 100.0, original_fps, original_speed * 100.0);
    }
}

// The report's windows: 20.8 to 31.2 game FPS with fast steps (stepper 4 to 9 ms) gave 34.7% to 52.1%, one step a
// frame. The model reproduces them through the Issue5Diag accounting, and gives what the same frames make at 29.97.
void TestAwmhbyReportNumbers() {
    const double seconds = 60.0;
    std::printf("  ALN-AWMHBY report frames at Enhanced (log) and Original:\n");
    for (const int fps : {21, 24, 26, 31}) {
        const auto work = WorkForFlipRate(fps);
        const Outcome enhanced = Simulate({.seconds = seconds, .step_cost = 0.007, .work = work});
        const Outcome original = Simulate({.seconds = seconds, .step_cost = 0.007, .work = work, .fps = kGameplayFps});
        CHECK(std::abs(stepper_window_game_speed(&enhanced.stepper) - 100.0 * fps / 59.94) < 0.5);
        CHECK(enhanced.stepper.steps == enhanced.stepper.frames && enhanced.stepper.skipping_frames > 0);
        CHECK(GameSpeed(original, seconds) > GameSpeed(enhanced, seconds) + 0.15);
        CHECK(original.max_steps == 1 && GameSpeed(original, seconds) < 1.002);
        char line[320];
        CHECK(stepper_window_format(&original.stepper, seconds, line, sizeof(line)));
        CHECK(Contains(line, "target 29.97/s"));
        std::printf("    game %d FPS at 59.94: %.1f%%; same frames at 29.97: %.1f FPS, %.1f%%\n", fps,
                    stepper_window_game_speed(&enhanced.stepper), original.flips / seconds,
                    GameSpeed(original, seconds) * 100.0);
    }
}

// Menu to gameplay to menu, as the scripts switch: 60 flips a second, then 30, then 60; game time stays on wall time and
// no step is dropped at a switch. A gameplay stretch the host cannot hold slows only that stretch.
void TestAwmhbyTransitions() {
    const double seconds = 30.0;
    const auto script = [](double now) { return now < 10.0 ? kMenuFps : now < 20.0 ? kGameplayFps : kMenuFps; };
    const Outcome run = Simulate({.seconds = seconds, .fps_at = script});
    CHECK(std::llabs(FlipsBetween(run, 1.0, 9.0) - 480) <= 1);
    CHECK(std::llabs(FlipsBetween(run, 11.0, 19.0) - 240) <= 1);
    CHECK(std::llabs(FlipsBetween(run, 21.0, 29.0) - 480) <= 1);
    CHECK(run.max_steps == 1 && run.dropped == 0);
    CHECK(std::abs(run.game_time - seconds) < 0.05);
    for (const auto& [from, to] : {std::pair{1.0, 9.0}, std::pair{11.0, 19.0}, std::pair{21.0, 29.0}}) {
        CHECK(std::abs(GameTimeBetween(run, from, to) - (to - from)) < 0.05);
    }

    const auto heavy = [](double start) { return start >= 10.0 && start < 20.0 ? 0.040 : 0.008; };
    const Outcome original = Simulate({.seconds = seconds, .fps_at = script, .work_at = heavy});
    const Outcome enhanced = Simulate({.seconds = seconds, .work_at = heavy});
    for (const Outcome* slow : {&original, &enhanced}) {
        CHECK(std::abs(GameTimeBetween(*slow, 1.0, 9.0) - 8.0) < 0.05);
        CHECK(std::abs(GameTimeBetween(*slow, 21.0, 29.0) - 8.0) < 0.05);
        CHECK(slow->max_steps == 1);
    }
    const double original_gameplay = GameTimeBetween(original, 11.0, 19.0) / 8.0;
    const double enhanced_gameplay = GameTimeBetween(enhanced, 11.0, 19.0) / 8.0;
    CHECK(std::abs(original_gameplay - 0.5) < 0.02 && std::abs(enhanced_gameplay - 1.0 / 3.0) < 0.02);
}

// Presentation over the original 30: every flip is shown at every Frame rate (30 never halves it), repeats only fill
// the cadence up to the display, and the game's flips and steps never change. The report's 89.89 Hz Steam Deck included.
void TestAwmhbyPresentationAtTheOriginalRate() {
    const double seconds = 10.0;
    const Outcome base = Simulate({.setting = 60, .seconds = seconds, .fps = kGameplayFps});
    for (const int setting : {30, 60, 90, 120}) {
        for (const double display : {60.0, 89.89, 120.0}) {
            const Outcome run = Simulate({.setting = setting, .display_hz = display, .seconds = seconds,
                                          .fps = kGameplayFps});
            CHECK(run.flips == base.flips && run.steps == base.steps && run.shown == run.flips);
            CHECK(std::abs(run.game_time - base.game_time) < 1e-9);
            const unsigned cadence = Pacing::RepeatCadenceHz(setting, display);
            if (cadence == 0) {
                CHECK(run.repeats == 0);
            } else {
                CHECK(std::abs(Presents(run) / seconds - cadence) <= 1.1);
                CHECK(std::abs(run.repeats / seconds - (cadence - 30.0)) <= 1.1);
            }
        }
    }
}

// Peers: whatever each one's gameplay frame rate, a host that keeps up simulates the same game time a second, each step
// with its fixed delta; the NP callbacks are pumped once a frame (30 a second in original gameplay, as on the console).
void TestAwmhbyPeersKeepTheSameGameTime() {
    const double seconds = 30.0;
    const Outcome original = Simulate({.seconds = seconds, .fps = kGameplayFps});
    const Outcome enhanced = Simulate({.seconds = seconds});
    CHECK(std::abs(original.game_time - enhanced.game_time) < 0.002 * seconds);
    CHECK(std::llabs(original.pump_calls - 900) <= 2 && std::llabs(enhanced.pump_calls - 1800) <= 2);
    const Outcome again = Simulate({.seconds = seconds, .fps = kGameplayFps});
    CHECK(again.steps_per_tick == original.steps_per_tick && again.flip_times == original.flip_times);
}

void TestAwmhbyWiring() {
    const std::string loader = ReadSource("src/loader.c");
    CHECK(InOrder(loader, "const int gameplay_fps = aln_gameplay_frame_rate(settings_file);",
                  "aln_apply_gameplay_frame_rate(image,size,game_build.frame_rate,gameplay_fps,error,sizeof(error))"));
    CHECK(!Contains(loader, "aln_apply_frame_rate("));
    const std::string menu = ReadSource("gpu/shim/aln_options_menu.h");
    // ALN-FPS-UI: one Frame rate row saves the gameplay rate with the presentation rate.
    CHECK(!Contains(menu, "Id::GameplayFrameRate") && !Contains(menu, "\"Gameplay frame rate\""));
    CHECK(InOrder(menu, "return {{\"gameplay_frame_rate\", std::to_string(choice.gameplay)},",
                  "{\"frame_rate\", std::to_string(choice.presented)}};"));
    CHECK(!Contains(ReadSource("launcher/launcher.cpp"), "Gameplay frame rate"));
    CHECK(InOrder(ReadSource("launcher/settings.cpp"), "settings.Set(kGameplayFrameRateKey, std::to_string(choice.gameplay));",
                  "settings.Set(kFrameRateKey, std::to_string(choice.presented));"));
}

using Waits = Vulkan::WaitDiagnostics;

// The minute summary of GPU waits: ranked by time waited, three sites by name, the rest summed, and the presentation
// frames the GPU command thread waited for.
void TestBctmsrWaitSummaryLine() {
    Waits waits;
    for (int i = 0; i < 3; ++i) {
        waits.Add("s:\\repo\\gpu\\shadps4\\video_core\\renderer_vulkan\\vk_presenter.cpp", 443, 1000, 11'000'000);
    }
    waits.Add("/home/user/alienation-pc/gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp", 247, 0, 40'000'000);
    waits.Add("vk_rasterizer.cpp", 1289, 0, 2'000'000);
    waits.Add("vk_rasterizer.cpp", 1289, 0, 1'000'000);
    waits.Add("buffer.cpp", 315, 0, 500'000);
    waits.Add("fault_manager.cpp", 89, 0, 100'000);
    const std::string line = Waits::SummaryLine(waits.Take(), 3, 12'000'000);
    CHECK(line == "GPU waits: 0.08 s in 8, longest 40.0 ms; buffer_cache.cpp:247 0.04 s in 1 (max 40.0 ms); "
                  "vk_presenter.cpp:443 0.03 s in 3 (max 11.0 ms); vk_rasterizer.cpp:1289 0.00 s in 2 (max 2.0 ms); "
                  "2 more sites 0.00 s; presentation frame waits 0.01 s over 3 frames");
    CHECK(Waits::SummaryLine(waits.Take(), 0, 0) == "GPU waits: none; presentation frame waits 0.00 s over 0 frames");

    // A tick already done waits 0 ns and still counts; it never hides behind empty slots.
    for (int i = 0; i < 5; ++i) {
        waits.Add("buffer.cpp", 315, 0, 0);
    }
    CHECK(Waits::SummaryLine(waits.Take(), 1, 0) ==
          "GPU waits: 0.00 s in 5, longest 0.0 ms; buffer.cpp:315 0.00 s in 5 (max 0.0 ms); "
          "presentation frame waits 0.00 s over 1 frames");
}

// More distinct sites than slots: the extra ones share one row, and nothing is lost.
void TestBctmsrWaitSiteOverflow() {
    Waits waits;
    for (unsigned line = 1; line <= 70; ++line) {
        waits.Add("many.cpp", line, 0, line > 63 ? 9'000'000 : 1'000);
    }
    const Waits::Entries rows = waits.Take();
    unsigned calls = 0;
    for (const auto& row : rows) {
        calls += row.calls;
    }
    CHECK(calls == 70 && rows.back().file == "other wait sites" && rows.back().line == 0 && rows.back().calls == 7);
    const std::string line = Waits::SummaryLine(rows, 0, 0);
    CHECK(Contains(line, "GPU waits: 0.06 s in 70, longest 9.0 ms; other wait sites 0.06 s in 7 (max 9.0 ms); "));
    CHECK(Contains(line, "; 61 more sites 0.00 s;"));
}

// The GPU command thread, the recording thread and readbacks on behalf of guest threads all wait: no update is lost.
void TestBctmsrWaitSummaryConcurrent() {
    Waits waits;
    const char* files[] = {"vk_presenter.cpp", "buffer_cache.cpp", "texture_cache.cpp", "vk_rasterizer.cpp"};
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < 4; ++t) {
        threads.emplace_back([&waits, &files, t] {
            for (unsigned i = 0; i < 20000; ++i) {
                waits.Add(files[(t + i) % 4], 100 + (t + i) % 4, 10, 1000);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    std::uint64_t calls = 0, wait = 0, submit = 0;
    unsigned used = 0;
    for (const auto& row : waits.Take()) {
        calls += row.calls;
        wait += row.wait_ns;
        submit += row.submit_ns;
        used += row.calls != 0;
    }
    CHECK(calls == 80000 && wait == 80000ull * 1000 && submit == 80000ull * 10 && used == 4);
}

// The report's 39.4 FPS minute, as the line would show it if the frame-ahead bound took most of the wait: one line,
// well under the log line limit, the bound first.
void TestBctmsrWaitSummaryReportMinute() {
    Waits waits;
    for (int frame = 0; frame < 2363; ++frame) {
        waits.Add("vk_presenter.cpp", 443, 2'000, 9'000'000 + (frame % 7) * 1'000'000);
        if (frame % 8 == 0) {
            waits.Add("buffer_cache.cpp", 247, 5'000, 3'000'000);
        }
        if (frame % 3 == 0) {
            waits.Add("buffer.cpp", 315, 0, 50'000);
        }
    }
    const std::string line = Waits::SummaryLine(waits.Take(), 2363, 2363ull * 20'000);
    std::printf("  %s\n", line.c_str());
    CHECK(line.size() < 400 && line.size() + 2 < ALN_LOG_LINE_MAX && line.find('\n') == std::string::npos);
    CHECK(Contains(line, "GPU waits: 29.28 s in 3447, longest 15.0 ms; vk_presenter.cpp:443 28.35 s in 2363 (max 15.0 ms); "
                         "buffer_cache.cpp:247 0.89 s in 296 (max 3.0 ms); buffer.cpp:315 0.04 s in 788 (max 0.1 ms); "
                         "presentation frame waits 0.05 s over 2363 frames"));
}

std::string FunctionBody(const std::string& source, const std::string& signature) {
    const std::size_t at = source.find(signature);
    return at == std::string::npos ? "" : source.substr(at, source.find("\n}\n", at) - at);
}

// Every tick wait is attributed, not only under ALN_PERF_DIAG, and the line follows the Frame rate line once a minute.
void TestBctmsrWaitWiring() {
    const std::string scheduler = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp");
    const std::string wait = FunctionBody(scheduler, "void Scheduler::Wait(u64 tick, std::source_location caller, u64 submit_ns) {");
    CHECK(!wait.empty() && !Contains(wait, "Enabled()") && !Contains(wait, "if (diagnose)"));
    CHECK(InOrder(wait, "work_semaphore.Wait(tick);", "AlnStats::tick_wait_ns.fetch_add(wait_ns"));
    CHECK(InOrder(wait, "AlnStats::tick_wait_ns.fetch_add(wait_ns", "WaitDiagnostics::Get().Add(caller.file_name(), caller.line(),"));
    const std::string finish = FunctionBody(scheduler, "void Scheduler::Finish(std::source_location caller) {");
    CHECK(Contains(finish, "Wait(presubmit_tick, caller, submit_ns);") && !Contains(finish, "Enabled()"));

    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, "aln_log_line(stdout, AlnFrameReport::SummaryLine(rates, load).c_str());",
                  "aln_log_line(stdout, Vulkan::WaitDiagnostics::SummaryLine("));
    CHECK(InOrder(driver, "if (!AlnStats::enabled) {\n            Vulkan::WaitDiagnostics::Get().Take();", "counters_ = AlnOverlay::FrameCounters();"));

    const std::string presenter = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    const std::string render_frame = FunctionBody(presenter, "Frame* Presenter::GetRenderFrame() {");
    CHECK(InOrder(render_frame, "const auto wait_start = std::chrono::steady_clock::now();", "free_cv.wait(lock"));
    CHECK(InOrder(render_frame, "WaitFrameFence(frame, \"prsfence\");", "AlnStats::present_frame_wait_ns.fetch_add("));
}

// ALN-VECBNJ: the GPU side of the stall snapshot. A GPU command thread idle for 5 s means the game stopped submitting;
// a busy one with a pipeline build running points at the GPU side.
void TestVecbnjStallProbe() {
    constexpr std::uint64_t kNow = 100'000'000'000ULL;
    AlnStats::guest_flip_requests = 40;
    AlnStats::draws = 9000;
    AlnStats::pipelines_built = 5;
    AlnStats::tick_wait_ns = 3'500'000'000ULL;
    AlnStats::gpu_idle_since_ns = 0;
    AlnStats::pipeline_builds_running = 0;
    AlnStats::pipeline_builds_since_ns = 0;
    AlnDiagGpu sample = AlnStallProbe::Sample(kNow);
    CHECK(sample.flip_requests == 40 && sample.draws == 9000 && sample.pipelines_built == 5 && sample.tick_wait_ms == 3500);
    CHECK(sample.gpu_idle_ms == -1 && sample.pipeline_build_ms == -1);
    AlnStats::gpu_idle_since_ns = kNow - 5'000'000'000ULL;
    CHECK(AlnStallProbe::Sample(kNow).gpu_idle_ms == 5000);
    AlnStats::gpu_idle_since_ns = kNow + 1'000'000ULL; // stamped after the watchdog read its clock
    CHECK(AlnStallProbe::Sample(kNow).gpu_idle_ms == 0);
    AlnStats::gpu_idle_since_ns = 0;
    {
        const AlnStats::PipelineBuild build;
        CHECK(AlnStats::pipeline_builds_running == 1 && AlnStats::pipeline_builds_since_ns != 0);
        AlnStats::pipeline_builds_since_ns = kNow - 4'800'000'000ULL;
        CHECK(AlnStallProbe::Sample(kNow).pipeline_build_ms == 4800);
        {
            const AlnStats::PipelineBuild overlapping;
            CHECK(AlnStats::pipeline_builds_running == 2);
            CHECK(AlnStats::pipeline_builds_since_ns == kNow - 4'800'000'000ULL);
        }
        CHECK(AlnStats::pipeline_builds_running == 1 && AlnStats::pipelines_built == 6);
    }
    CHECK(AlnStats::pipeline_builds_running == 0 && AlnStats::pipeline_builds_since_ns == 0 && AlnStats::pipelines_built == 7);
    CHECK(AlnStallProbe::Sample(kNow).pipeline_build_ms == -1);
    AlnStats::pipeline_builds_running = 1; // counted, start not stored yet: never a stale age
    CHECK(AlnStallProbe::Sample(kNow).pipeline_build_ms == 0);
    AlnStats::pipeline_builds_running = 0;
    AlnDiagGpu probed{};
    AlnStallProbe::Probe(&probed);
    CHECK(probed.pipelines_built == 7 && probed.flip_requests == 40);
}

void TestVecbnjStallProbeWiring() {
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(Contains(driver, "aln_boot_diag_set_gpu_probe(&AlnStallProbe::Probe);"));
    CHECK(InOrder(driver, "bool VideoOutDriver::SubmitFlip(", "AlnStats::guest_flip_requests.fetch_add(1"));
    const std::string liverpool = ReadSource("gpu/shadps4/video_core/amdgpu/liverpool.cpp");
    CHECK(InOrder(liverpool, "AlnStats::gpu_idle_since_ns.store(AlnStats::SteadyNs()", "Common::CondvarWait(submit_cv, lk, stoken,"));
    CHECK(InOrder(liverpool, "Common::CondvarWait(submit_cv, lk, stoken,", "AlnStats::gpu_idle_since_ns.store(0"));
    const std::string serialization = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    CHECK(InOrder(serialization, "const AlnStats::PipelineBuild build;", "return create_raw(used_cache, used_info);"));
    const std::string runtime = ReadSource("src/runtime.c");
    CHECK(Contains(runtime, "return runtime_thread_track_import(name, alngpu_resolve(name));"));
}

// ALN-8EWF87: the report's Frame rate 144 on a 119.98 Hz Gamescope display repeats at 120. A planned repeat is never
// due at the next vblank, where a queued present would hold the guest's flip back; a wake later than the whole
// interval drops the rest of it.
void Test8ewf87RepeatsStayInsideTheInterval() {
    CHECK(Pacing::RepeatCadenceHz(144, 119.98) == 120 && Pacing::RepeatCadenceHz(120, 119.98) == 120);
    CHECK(Pacing::RepeatCadenceHz(165, 119.98) == 120 && Pacing::RepeatCadenceHz(240, 119.98) == 120);
    CHECK(Pacing::RepeatCadenceHz(0, 119.98) == 120 && Pacing::RepeatCadenceHz(90, 119.98) == 90);
    CHECK(Pacing::RepeatCadenceHz(60, 119.98) == 0 && Pacing::RepeatCadenceHz(30, 119.98) == 0);
    CHECK(Pacing::RepeatCadenceHz(144, 60.0) == 0 && Pacing::RepeatCadenceHz(144, 144.0) == 144);
    const double displays[] = {60.0, 90.0, 119.98, 144.0, 165.0, 240.0};
    for (const int setting : Pacing::kFrameRateModes) {
        for (const double display : displays) {
            const unsigned cadence = Pacing::RepeatCadenceHz(setting, display);
            for (const bool new_frames : {true, false}) {
                Pacing::RepeatPlan plan{cadence, 60};
                for (int k = 0; k < 600; ++k) {
                    const auto start = At(1.0) + k * kVblank;
                    plan.BeginInterval(start, kVblank, new_frames);
                    while (const auto slot = plan.NextRepeat()) {
                        CHECK(*slot >= start && *slot + kVblank / (2 * plan.Presents()) < start + kVblank);
                        plan.Repeated(*slot);
                    }
                }
            }
        }
    }
    Pacing::RepeatPlan late{120, 60};
    const auto start = At(2.0);
    late.BeginInterval(start, kVblank, false);
    CHECK(late.Presents() == 2 && late.NextRepeat() == start);
    late.Repeated(start + kVblank + std::chrono::milliseconds(1));
    CHECK(!late.NextRepeat());
}

// ALN-8EWF87: the line the flip-wait timeout prints, with the report's counts.
void Test8ewf87FlipStallLine() {
    namespace Stall = AlnFlipStall;
    constexpr std::uint64_t kNow = 500'000'000'000ULL;
    Stall::request_pushed_ns = kNow - 2'412'000'000ULL;
    Stall::flip_taken_ns = kNow - 2'420'000'000ULL;
    Stall::deferrals = 1;
    Stall::deferred_since_ns = 0;
    Stall::swap_busy_since_ns = kNow - 3'000'000ULL;
    Stall::label_wait_since_ns = kNow - 2'400'000'000ULL;
    Stall::frame_wait_since_ns = 0;
    Stall::tick_waits_running = 0;
    Stall::tick_wait_since_ns = 0;
    Stall::DriverState state;
    state.flips = 308;
    state.pending = 1;
    state.gc_queue = 1;
    state.requests = 0;
    state.swap_queue = 0;
    state.vblanks = 1700;
    state.frame_rate = 144;
    state.cadence = 120;
    state.display_hz = 119.98;
    state.gamescope = true;
    char line[768];
    Stall::Format(state, kNow, line, sizeof(line));
    const std::string text = line;
    CHECK(text == "VideoOut flips 308, pending 1 (EOP 1), requests queued 0, last request 2412 ms ago, last flip taken "
                  "2420 ms ago, vblank 1700, flip rate 0; presenter queue 0, busy 3 ms; Gamescope deferrals 1 "
                  "(deferring for not now); GPU command thread: display buffer label wait 2400 ms, free frame wait no; "
                  "GPU tick waits none; frame rate 144, repeat cadence 120, Gamescope yes, display 119.98 Hz");
    CHECK(text.size() < 400);

    Stall::request_pushed_ns = 0;
    Stall::flip_taken_ns = 0;
    Stall::swap_busy_since_ns = 0;
    Stall::label_wait_since_ns = kNow + 5'000'000ULL; // stamped after the reader's clock: never negative
    const Stall::DriverState unread_state; // its locks were busy: counts not read
    Stall::Format(unread_state, kNow, line, sizeof(line));
    const std::string unread = line;
    CHECK(Contains(unread, "pending -1 (EOP -1), requests queued -1, last request never, last flip taken never"));
    CHECK(Contains(unread, "presenter queue -1, busy idle;") && Contains(unread, "display buffer label wait 0 ms"));
    Stall::label_wait_since_ns = 0;

    {
        const Stall::Waiting frame{Stall::frame_wait_since_ns};
        CHECK(Stall::frame_wait_since_ns != 0);
    }
    CHECK(Stall::frame_wait_since_ns == 0);
    {
        const Stall::TickWait first;
        const std::uint64_t since = Stall::tick_wait_since_ns;
        {
            const Stall::TickWait second;
            CHECK(Stall::tick_waits_running == 2 && Stall::tick_wait_since_ns == since);
        }
        Stall::tick_wait_since_ns = kNow - 7'000'000ULL;
        Stall::Format(state, kNow, line, sizeof(line));
        CHECK(Contains(line, "GPU tick waits 1 for 7 ms;"));
    }
    CHECK(Stall::tick_waits_running == 0 && Stall::tick_wait_since_ns == 0);
    {
        // Waits ending and starting on other threads at the same moment: a running wait always has its start stamp.
        std::atomic<int> unstamped{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&unstamped] {
                for (int i = 0; i < 20000; ++i) {
                    const Stall::TickWait wait;
                    if (Stall::tick_wait_since_ns.load(std::memory_order_relaxed) == 0) {
                        unstamped.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
        CHECK(unstamped == 0);
        CHECK(Stall::tick_waits_running == 0 && Stall::tick_wait_since_ns == 0);
    }

    Stall::NoteDeferral(true);
    const std::uint64_t first_deferral = Stall::deferred_since_ns;
    Stall::NoteDeferral(true);
    CHECK(Stall::deferrals == 3 && first_deferral != 0 && Stall::deferred_since_ns == first_deferral);
    Stall::NoteDeferral(false);
    CHECK(Stall::deferrals == 3 && Stall::deferred_since_ns == 0);
}

void Test8ewf87Wiring() {
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, "aln_boot_diag_set_gpu_probe(&AlnStallProbe::Probe);",
                  "aln_boot_diag_set_videoout_probe(&FlipStallProbe);"));
    CHECK(InOrder(driver, "VideoOutDriver::~VideoOutDriver() {", "aln_boot_diag_set_videoout_probe(nullptr);"));
    CHECK(InOrder(driver, "bool VideoOutDriver::DescribeFlipStall(",
                  "std::unique_lock lock{main_port.port_mutex, std::try_to_lock}"));
    // The count of queued flips is read without the lock that is held while one of them completes.
    CHECK(InOrder(driver, "state.requests = AlnFlipSlots::pace.ready.load(std::memory_order_relaxed);",
                  "std::unique_lock lock{swap_mutex, std::try_to_lock}"));
    CHECK(InOrder(driver, "AlnFlipStall::NoteDeferral(false);\n            return false;",
                  "AlnFlipStall::NoteDeferral(true);\n    if (AlnFlipSlots::pace.ready.load("));
    CHECK(InOrder(driver, "work = swap_queue.Take();",
                  "const AlnFlipStall::Waiting busy{AlnFlipStall::swap_busy_since_ns};\n        work();"));
    CHECK(InOrder(driver, "bool VideoOutDriver::Flip(const Request& req, const AlnFlipSlots::Slot& slot) {",
                  "AlnFlipStall::flip_taken_ns.store("));
    CHECK(InOrder(driver, "flips.Push({", "AlnFlipStall::request_pushed_ns.store("));
    CHECK(InOrder(driver, "repeats = AlnFramePacing::RepeatPlan{cadence,", "repeat_cadence.store(cadence"));
    const std::string liverpool = ReadSource("gpu/shadps4/video_core/amdgpu/liverpool.cpp");
    CHECK(InOrder(liverpool, "const AlnFlipStall::Waiting label_wait{AlnFlipStall::label_wait_since_ns};",
                  "vo_port->WaitVoLabel("));
    const std::string presenter = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    CHECK(InOrder(presenter, "const AlnFlipStall::Waiting frame_wait{AlnFlipStall::frame_wait_since_ns};",
                  "free_cv.wait(lock, [this] { return !free_queue.empty(); });"));
    const std::string scheduler = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp");
    CHECK(InOrder(scheduler, "const AlnFlipStall::TickWait tick_wait;", "work_semaphore.Wait(tick);"));
    const std::string threads = ReadSource("src/runtime_thread.c");
    CHECK(InOrder(threads, "const uint64_t token=timed_out && begin ? begin() : 0;", "if (r==ORBIS_KERNEL_ETIMEDOUT"));
    const std::string boot = ReadSource("src/boot_diagnostic.c");
    CHECK(InOrder(boot, "runtime_thread_track_waits(1);",
                  "runtime_thread_set_equeue_timeout_hook(aln_boot_diag_flips, report_equeue_timeout);"));
}

// ALN-EXMWMN: a guest thread inside the GPU cache's fault handler is marked for the stall snapshot, once per fault,
// and the hooks are installed only by the VideoOut driver; without them the scope does nothing.
std::vector<std::pair<std::uintptr_t, int>> fault_enters;
int fault_leaves;
void FakeFaultEnter(std::uintptr_t address, int write) { fault_enters.emplace_back(address, write); }
void FakeFaultLeave() { ++fault_leaves; }

void TestExmwmnFaultMark() {
    AlnFaultMark::Install(nullptr, nullptr);
    { const AlnFaultMark::Scope unmarked{0x10f6001000, true}; }
    CHECK(fault_enters.empty() && fault_leaves == 0);
    AlnFaultMark::Install(&FakeFaultEnter, &FakeFaultLeave);
    {
        const AlnFaultMark::Scope read{0x10f6001000, false};
        CHECK(fault_enters.size() == 1 && fault_enters[0] == std::make_pair(std::uintptr_t{0x10f6001000}, 0));
        CHECK(fault_leaves == 0);
        { const AlnFaultMark::Scope write{0x10f6002008, true}; }
        CHECK(fault_enters.size() == 2 && fault_enters[1].second == 1 && fault_leaves == 1);
    }
    CHECK(fault_leaves == 2);
    AlnFaultMark::Install(&FakeFaultEnter, nullptr);
    { const AlnFaultMark::Scope half{0x1000, true}; }
    CHECK(fault_enters.size() == 2 && fault_leaves == 2);
    AlnFaultMark::Install(nullptr, nullptr);

    const std::string pages = ReadSource("gpu/shadps4/video_core/page_manager.cpp");
    CHECK(InOrder(pages, "static bool GuestFaultSignalHandler(", "const AlnFaultMark::Scope marked{addr, write};"));
    CHECK(InOrder(pages, "const AlnFaultMark::Scope marked{addr, write};", "rasterizer->OnWriteFault(addr, is_gpu_thread);"));
    CHECK(InOrder(pages, "const AlnFaultMark::Scope marked{addr, write};", "return rasterizer->ReadMemory(addr, 8, is_gpu_thread);"));
    CHECK(InOrder(pages, "PageManager::PageManager(", "impl = std::make_unique<SignalImpl>(rasterizer_);"));
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, "aln_boot_diag_set_gpu_probe(&AlnStallProbe::Probe);",
                  "AlnFaultMark::Install(&runtime_thread_fault_enter, &runtime_thread_fault_leave);"));
}

// ALN-ISSUE5: Frame rate 30 halved any game that was already at 30 or below, because it showed every second flip by
// index. The game flips on the 60 Hz vblank, so a frame of 17 to 33 ms lasts two vblanks: 30 FPS became 15, and the
// report's ~34 became ~17. Only presentation changed; flips, steps and game speed are the same as before.
void TestIssue5ThirtyNeverHalvesASlowGame() {
    const double seconds = 10.0;
    std::printf("  ALN-ISSUE5 Frame rate 30, %.2f Hz display, game at 59.94 (flip rate 0), 10 s: new frames shown\n",
                kReportDisplayHz);
    for (const int fps : {16, 20, 30, 34, 40, 60}) {
        const auto run = [&](int setting, bool old_thirty) {
            return Simulate({.setting = setting, .display_hz = kReportDisplayHz, .seconds = seconds,
                             .work = WorkForFlipRate(fps), .old_thirty = old_thirty});
        };
        const Outcome at60 = run(60, false), before = run(30, true), now = run(30, false);
        CHECK(std::llabs(at60.flips - fps * 10) <= 1 && at60.shown == at60.flips);
        for (const Outcome* o : {&before, &now}) {
            CHECK(o->flips == at60.flips && o->steps == at60.steps && o->steps_per_tick == at60.steps_per_tick);
            CHECK(o->max_flip_wait == at60.max_flip_wait && o->repeats == 0);
        }
        CHECK(std::llabs(before.shown * 2 - before.flips) <= 1);
        CHECK(now.shown <= 30 * seconds + 1);
        if (fps <= 30) {
            CHECK(now.shown == now.flips);
        } else if (fps == 60) {
            CHECK(now.shown == before.shown);
        } else {
            CHECK(now.shown >= 29 * seconds && now.shown > before.shown);
        }
        std::printf("    game %d FPS: before %lld, now %lld (Frame rate 60 shows %lld)\n", fps, before.shown, now.shown,
                    at60.shown);
    }
    // The original 29.97 flips every second vblank by itself: both rules show it whole, a slow host included.
    for (const double work : {0.008, 0.040}) {
        const auto run = [&](bool old_thirty) {
            return Simulate({.setting = 30, .display_hz = kReportDisplayHz, .seconds = seconds,
                             .work = [work](long long) { return work; }, .fps = kGameplayFps, .old_thirty = old_thirty});
        };
        const Outcome before = run(true), now = run(false);
        CHECK(before.shown == before.flips && now.shown == now.flips && now.flips == before.flips);
    }
}

// Every Frame rate on 60 to 144 Hz displays, both gameplay rates, a host that keeps up and one that does not: the game's
// flips, steps, flip waits and speed never depend on the setting or the display; 30 never shows fewer new frames than
// the game makes up to 30; repeats fill exactly the cadence, which never passes the refresh.
void TestIssue5PacingMatrix() {
    const double seconds = 10.0;
    struct Host {
        const char* name;
        double work;
    };
    struct Simulation {
        const char* name;
        double fps;
    };
    const Host hosts[] = {{"normal", 0.008}, {"slow", 0.040}};
    const Simulation simulations[] = {{"30 Original", kGameplayFps}, {"60 Enhanced", kMenuFps}};
    std::printf("  ALN-ISSUE5 matrix, 10 s: per Frame rate, new frames shown / presents a second\n");
    for (const Simulation& sim : simulations) {
        for (const Host& host : hosts) {
            const auto work = [w = host.work](long long) { return w; };
            for (const double display : {60.0, 75.0, 90.0, 119.95, 120.0, 144.0}) {
                const Outcome base = Simulate({.setting = 60, .display_hz = display, .seconds = seconds, .work = work,
                                               .fps = sim.fps});
                const double game_fps = base.flips / seconds;
                char head[96];
                std::snprintf(head, sizeof(head), "    %s, %s host, %.2f Hz: game %.0f FPS", sim.name, host.name,
                              display, game_fps);
                std::string row = head;
                for (const int setting : {30, 60, 90, 120, 0}) {
                    const Outcome run = Simulate({.setting = setting, .display_hz = display, .seconds = seconds,
                                                  .work = work, .fps = sim.fps});
                    CHECK(run.flips == base.flips && run.steps == base.steps && run.steps_per_tick == base.steps_per_tick);
                    CHECK(run.max_flip_wait == base.max_flip_wait && run.max_steps == 1);
                    CHECK(std::abs(GameSpeed(run, seconds) - GameSpeed(base, seconds)) < 1e-9);
                    if (setting == 30) {
                        const long long expected = game_fps > 31.0 ? (run.flips + 1) / 2 : run.flips;
                        CHECK(run.shown == expected && run.shown <= 30 * seconds + 1);
                    } else {
                        CHECK(run.shown == run.flips);
                    }
                    const unsigned cadence = Pacing::RepeatCadenceHz(setting, display);
                    CHECK(cadence <= unsigned(Pacing::NominalHz(display)));
                    if (cadence == 0) {
                        CHECK(run.repeats == 0);
                    } else {
                        CHECK(std::abs(Presents(run) / seconds - cadence) <= 1.1);
                    }
                    char cell[64];
                    std::snprintf(cell, sizeof(cell), "  %s %.0f/%.0f", Pacing::ModeName(setting).c_str(),
                                  run.shown / seconds, Presents(run) / seconds);
                    row += cell;
                }
                const double speed = GameSpeed(base, seconds);
                if (host.work < 1.0 / 60.0) {
                    CHECK(std::abs(speed - 1.0) < 0.003);
                } else {
                    // 40 ms frames: 3 vblanks at 59.94 (20 FPS, 33%); at 29.97 the next even vblank after 33.3 ms is the
                    // 4th (15 FPS, 50%).
                    const double expected = sim.fps == kMenuFps ? 20.0 / 59.94 : 15.0 / 29.97;
                    CHECK(std::abs(speed - expected) < 0.01);
                }
                std::printf("%s; speed %.0f%%\n", row.c_str(), speed * 100.0);
            }
        }
    }
}

// The three rates a log has to keep apart: steps the game simulates, new frames it renders (guest flips, the ones
// shown), presents the window makes (repeats included). 30 Original at Unlimited on the report's display: 30 / 30 / 120.
void TestIssue5ThreeRates() {
    const double seconds = 60.0;
    const auto rates_of = [&](const Outcome& run) {
        return AlnFrameReport::RatesBetween(
            {}, {std::uint64_t(run.flips), std::uint64_t(Presents(run)), std::uint64_t(run.repeats)}, seconds);
    };
    const Outcome original = Simulate({.setting = 0, .display_hz = kReportDisplayHz, .seconds = seconds,
                                       .fps = kGameplayFps});
    const AlnFrameReport::Rates r = rates_of(original);
    CHECK(std::abs(original.stepper.steps / seconds - 30.0) < 0.1 && std::abs(r.game_fps - 30.0) < 0.1);
    CHECK(std::abs(r.new_fps - 30.0) < 0.1 && std::abs(r.presented_fps - 120.0) < 1.1);
    CHECK(std::abs(r.repeat_fps - 90.0) < 1.1);
    CHECK(std::abs(stepper_window_game_speed(&original.stepper) - 100.0) < 1e-9);

    // The report's build (59.94 forced) on a ~34 FPS host at Frame rate 30: 34 steps and frames, ~57% speed, and the
    // new frames shown are no longer half of them.
    const Outcome report = Simulate({.setting = 30, .display_hz = kReportDisplayHz, .seconds = seconds,
                                     .step_cost = 0.007, .work = WorkForFlipRate(34)});
    const AlnFrameReport::Rates rr = rates_of(report);
    CHECK(std::abs(report.stepper.steps / seconds - 34.0) < 0.1 && std::abs(rr.game_fps - 34.0) < 0.1);
    CHECK(rr.new_fps >= 25.0 && rr.new_fps <= 30.1 && rr.repeat_fps == 0.0);
    CHECK(std::abs(stepper_window_game_speed(&report.stepper) - 100.0 * 34.0 / 59.94) < 0.3);
    char line[320];
    CHECK(stepper_window_format(&report.stepper, seconds, line, sizeof(line)) && Contains(line, "target 59.94/s"));
    std::printf("  ALN-ISSUE5 rates: 30 Original at Unlimited: steps %.1f/s, new %.1f, presents %.1f; the report's "
                "build at 30: steps %.1f/s, game %.1f, new %.1f, speed %.1f%%\n",
                original.stepper.steps / seconds, r.new_fps, r.presented_fps, report.stepper.steps / seconds,
                rr.game_fps, rr.new_fps, stepper_window_game_speed(&report.stepper));
}

// The report's runs ended under a minute after the first flip, before the first minute line. Closing the window now
// asks the present thread for the minute in progress, bounded in time.
void TestIssue5WindowCloseSummary() {
    using AlnFrameReport::Report;
    const AlnFrameReport::SummaryClock clock{At(0.0)};
    CHECK(AlnFrameReport::ReportDue(clock, At(37.0), false) == Report::None);
    CHECK(AlnFrameReport::ReportDue(clock, At(60.0), false) == Report::Minute);
    CHECK(AlnFrameReport::ReportDue(clock, At(37.0), true) == Report::Final);
    CHECK(AlnFrameReport::ReportDue(clock, At(10.0), true) == Report::Final);
    CHECK(AlnFrameReport::ReportDue(clock, At(9.9), true) == Report::FinalTooShort);
    CHECK(AlnFrameReport::ReportDue(clock, At(75.0), true) == Report::Final);
    CHECK(AlnFrameReport::FinalHeader(37.04) == "Frame rate: window closed, the last 37.0 s:");

    {
        AlnFrameReport::FinalSummary summary;
        summary.Done(); // nothing asked yet: no answer is recorded
        CHECK(!summary.Pending());
        int served = 0;
        std::atomic<bool> stop{false};
        std::thread present([&] {
            while (!stop.load()) {
                if (summary.Pending()) {
                    ++served;
                    summary.Done();
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        const auto start = Clock::now();
        CHECK(summary.RequestAndWait(std::chrono::milliseconds(5000)));
        CHECK(Clock::now() - start < std::chrono::milliseconds(2000));
        CHECK(!summary.Pending() && summary.RequestAndWait(std::chrono::milliseconds(5000)));
        stop.store(true);
        present.join();
        CHECK(served == 1);
    }
    {
        AlnFrameReport::FinalSummary summary;
        const auto start = Clock::now();
        CHECK(!summary.RequestAndWait(std::chrono::milliseconds(20)));
        const auto waited = Clock::now() - start;
        CHECK(waited >= std::chrono::milliseconds(20) && waited < std::chrono::milliseconds(2000));
        CHECK(!summary.Pending()); // a present thread that wakes later writes nothing more
        summary.Done();
        CHECK(!summary.RequestAndWait(std::chrono::milliseconds(5000)));
    }

    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, "AlnFrameReport::ReportDue(clock_, now, final_summary.Pending());",
                  "if (report != AlnFrameReport::Report::FinalTooShort) {"));
    CHECK(InOrder(driver, "stepper_diag_report(seconds, stepper, sizeof(stepper))", "final_summary.Done();"));
    CHECK(InOrder(driver, "aln_log_line(stdout, AlnFrameReport::FinalHeader(seconds).c_str());",
                  "AlnFrameReport::SummaryLine(rates, load)"));
    const std::string gpu = ReadSource("gpu/shim/alngpu.cpp");
    CHECK(InOrder(gpu,
                  "Common::DeviceLost::Global().Observe(\"closing the window\");\n        } else {\n"
                  "            AlnFrameReport::WindowCloseSummary().RequestAndWait(std::chrono::milliseconds(250));",
                  "runtime_log_finalize();"));
}

void TestIssue5FlipFilterWiring() {
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, "bool VideoOutDriver::Flip(const Request& req, const AlnFlipSlots::Slot& slot) {",
                  "flip_filter.Presents(AlnSettings::Get().frame_rate.load(), slot.vblank);"));
    // The count is that of the vblank whose slot the flip takes, also when the flip completes after it.
    CHECK(InOrder(driver, "flips.AtVblank(\n            vblank_status.count,", "vblank_status.count++;"));
    CHECK(InOrder(ReadSource("gpu/shim/aln_flip_slots.h"), "vblank_ = vblank;", "const Slot slot{vblank_,"));
    CHECK(!Contains(driver, "flips_consumed") && !Contains(ReadSource("gpu/shim/aln_frame_pacing.h"), "PresentsFlip"));
    CHECK(Contains(ReadSource("gpu/shadps4/core/libraries/videoout/driver.h"),
                   "AlnFramePacing::FlipFilter flip_filter; ///< inside flips only: one flip at a time"));
}

} // namespace

int Report() {
    if (g_failures) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("frame pacing tests passed, %d checks\n", g_checks);
    return 0;
}

int main(int argc, char** argv) {
    TestIssue5PlayerNumbers();
    TestIssue5ThirtyKeepsSixtyFlips();
    TestIssue5CounterSemantics();
    TestIssue5DisplayCap();
    TestIssue5UnlimitedLoad();
    TestIssue5SlowMotionFollowsTheFrameRate();
    TestIssue5SummaryLine();
    TestIssue5CounterWiring();
    TestIssue5StepperGameSpeed();
    TestIssue5StepperReportRate();
    TestIssue5ThirtyNeverHalvesASlowGame();
    TestIssue5PacingMatrix();
    TestIssue5ThreeRates();
    TestIssue5WindowCloseSummary();
    TestIssue5FlipFilterWiring();
    TestWiring();
    if (argc == 2 && std::string(argv[1]) == "--issue5") {
        return Report();
    }
    TestModeTable();
    TestParseFrameRate();
    TestOriginalRateAddsNothing();
    TestThirtyShowsEverySecondFlip();
    TestRepeatCadence();
    TestRepeatPlan();
    TestCadenceAtEverySettingAndDisplay();
    TestNinetyAndUnevenRatios();
    TestNoDriftOverAnHour();
    TestPlanFollowsRateChanges();
    TestPlanAfterStall();
    TestVblankClockAfterStall();
    TestDisplayRefreshFollowsTheDisplay();
    TestTitle();
    TestGameSpeedIsTheSameAtEveryRate();
    TestPresentationRates();
    TestThirtyKeepsGameSpeed();
    TestNetworkWorkFollowsGameFrames();
    TestSlowHostDropsGameTime();
    TestStallIsBounded();
    TestJitteredVblank();
    TestRateChangesWhilePlaying();
    TestFasterGuestFlipsWouldSpeedUpTheGame();
    TestVblankLeadIsTheSameAtEveryRate();
    TestGamescopePresentsFollowTheDisplay();
    TestCountersAtNinety();
    TestBctmsrPresentationKeepsGameSpeed();
    TestBctmsrWaitSummaryLine();
    TestBctmsrWaitSiteOverflow();
    TestBctmsrWaitSummaryConcurrent();
    TestBctmsrWaitSummaryReportMinute();
    TestBctmsrWaitWiring();
    TestVecbnjStallProbe();
    TestVecbnjStallProbeWiring();
    TestAwmhbyOriginalRates();
    TestAwmhbyHostRates();
    TestAwmhbyReportNumbers();
    TestAwmhbyTransitions();
    TestAwmhbyPresentationAtTheOriginalRate();
    TestAwmhbyPeersKeepTheSameGameTime();
    TestAwmhbyWiring();
    Test8ewf87RepeatsStayInsideTheInterval();
    Test8ewf87FlipStallLine();
    Test8ewf87Wiring();
    TestExmwmnFaultMark();
    return Report();
}
