// The four slow computers of bug report lot 03 in the simulated pipeline of issue #5, and what their reports have to say
// about it. The checks take the production classes or a changed copy (bugreports03_mutants.cmake). The times a frame are
// from the reports' logs where they had one; the game thread's own time was not in them and is chosen.
#pragma once

#include "issue5_pipeline.h"
#include "performance_report.h"

namespace BugReports03 {

using namespace Issue5;

inline constexpr double kStallMs = 5044;

/// The mission of ALN-NSELDD in its heavier seconds: an integrated GPU, 120 Hz, the GPU command thread at its limit.
inline constexpr Machine kIntel{.game = 15, .commands = 18, .gpu = 9, .display_hz = 119.95, .jitter = 0.05};
/// ALN-C7FG6B before its first mission: little work, and something shows fewer frames than the game makes; the rate is chosen.
inline constexpr Machine kDeck{.game = 4, .commands = 5, .gpu = 9, .display_hz = 89.89, .gamescope = true, .limit_hz = 40, .jitter = 0.05};
/// The mission of ALN-39TDJL when most is on the screen; the display runs at twice the game's rate.
inline constexpr Machine kUkraine{.game = 15, .commands = 17.5, .gpu = 10.8, .setting = 120, .display_hz = 120, .gamescope = true, .jitter = 0.05};
/// ALN-5SDHA5: a 50 Hz display and a computer with time to spare.
inline constexpr Machine kNvidia{.game = 6, .commands = 8, .gpu = 6, .display_hz = 50, .vsync = false, .jitter = 0.05};

inline Machine With(Machine machine, auto change) {
    change(machine);
    return machine;
}

template <typename Parts>
std::string FrameJustOverAVblank() {
    const double fps = Play<Parts>(kIntel, 20).Fps();
    return fps > 54 ? "" : "18 ms of work a frame gives " + Number(fps) + " frames a second";
}

template <typename Parts>
std::string LateFrameAmongRepeats() {
    const Totals t = Play<Parts>(kUkraine, 20);
    return t.Fps() > 55 && t.PresentsPerSecond() < 121
               ? ""
               : "17.5 ms of work a frame gives " + Number(t.Fps()) + " frames and " + Number(t.PresentsPerSecond()) + " presents a second";
}

template <typename Parts>
std::string LimitBelowTheGame() {
    for (const double limit : {30.0, 40.0, 45.0}) {
        const Totals t = Play<Parts>(With(kDeck, [&](Machine& m) { m.limit_hz = limit; }), 20);
        if (t.Fps() < 59 || std::abs(t.NewFramesShown() - limit) > 1) {
            return "limited to " + Number(limit, 0) + " the game runs at " + Number(t.Fps()) + " and shows " + Number(t.NewFramesShown());
        }
    }
    return "";
}

template <typename Parts>
std::string RepeatsBesideALimit() {
    const Totals t = Play<Parts>(With(kDeck, [](Machine& m) { m.setting = 120; }), 20);
    return t.NewFramesShown() > 39 ? "" : "only " + Number(t.NewFramesShown()) + " of 40 presents a second show a new frame";
}

template <typename Parts>
std::string NewestFrameIsShown() {
    typename Parts::template SwapQueue<int> queue;
    queue.PushFlip(1);
    queue.PushFlip(2);
    queue.PushFlip(3);
    const int shown = queue.Take();
    return shown == 3 ? "" : "frame " + std::to_string(shown) + " is shown although frame 3 is ready";
}

template <typename Parts>
std::string FrameComesBack() {
    typename Parts::template SwapQueue<int> queue;
    queue.PushFlip(1);
    const auto back = queue.PushFlip(2);
    return back == 1 ? "" : "the frame that is not shown is lost to the game";
}

template <typename Parts>
std::string DisplayBelowTheGame() {
    const Totals t = Play<Parts>(With(kNvidia, [](Machine& m) { m.vsync = true; }), 20);
    return t.Fps() > 59 && std::abs(t.NewFramesShown() - 50) < 1 ? "" : "with VSync on 50 Hz the game runs at " + Number(t.Fps());
}

template <typename Parts>
std::string LongFrameIsNotMadeUp() {
    Pipeline<Parts> pipeline{With(kNvidia, [](Machine& m) { m.long_frame_at = 5, m.long_frame = kStallMs; })};
    pipeline.Until(5);
    const std::uint64_t before = pipeline.Seen().flips;
    pipeline.Until(15);
    const Totals t = pipeline.Seen();
    const std::uint64_t flips = t.flips - before;
    if (!t.wrong.empty()) {
        return "after a frame of 5 s: " + t.wrong;
    }
    return flips >= 294 && flips <= 301 ? "" : std::to_string(flips) + " flips in the 5 s after a frame of 5 s";
}

template <typename Parts>
std::string GameplayAndMenuRates() {
    Pipeline<Parts> pipeline{With(kNvidia, [](Machine& m) { m.flip_rate = 1; })};
    pipeline.Until(10);
    const std::uint64_t gameplay = pipeline.Seen().flips;
    pipeline.m.flip_rate = 0;
    pipeline.Until(20);
    const std::uint64_t menu = pipeline.Seen().flips - gameplay;
    return gameplay < 304 && gameplay > 296 && menu < 604 && menu > 596
               ? ""
               : std::to_string(gameplay) + " frames in 10 s of gameplay, " + std::to_string(menu) + " in 10 s of a menu";
}

/// The incidents of a run as aln_perf_monitor.h writes them.
template <typename Report>
typename Report::Block Incident(int id, bool severe, double seconds, double worst_ms, const char* cause, std::size_t rows) {
    const std::string p = "P" + std::to_string(id);
    typename Report::Block block;
    block.lines = {"PERFORMANCE INCIDENT BEGIN " + p,
                   p + (severe ? ": severe frame gap at " : ": stutter at ") + Number(id * 30.0) + " s of play (monotonic " +
                       Number(5324 + id * 30.0, 3) + " s), guest frames " + std::to_string(id * 1000) + "-" + std::to_string(id * 1000 + 300) +
                       ", submissions 1-2; target 60.00 FPS (warning below 51.00, severe below 42.00, slow frame from 32.5 ms)",
                   p + " result: " + Number(seconds, 2) + " s degraded, recovered at " + Number(id * 30.0 + 2) + " s; min 40.0 FPS (250 ms), worst frame " +
                       Number(worst_ms) + " ms at guest frame " + std::to_string(id * 1000 + 7) + "; 3 slow frames"};
    for (std::size_t i = 0; i < rows; ++i) {
        block.lines.push_back(p + " during +" + std::to_string(i) + ".0 s: " + std::string(280, 'x'));
    }
    block.lines.push_back(p + " likely cause: " + cause + " (+30.00 ms a slow frame)");
    block.lines.push_back("PERFORMANCE INCIDENT END " + p);
    block.complete = true;
    return block;
}

inline constexpr const char* kCause = "pipeline compilation on the GPU command thread";

/// A session of ALN-5SDHA5's kind: many incidents, the worst frame in one that is neither first, last, severe nor long.
template <typename Report>
std::string Session(int incidents, std::size_t rows = 18) {
    typename Report::Section section;
    for (int id = 1; id <= incidents; ++id) {
        const bool worst = id == 20;
        section.Keep(Incident<Report>(id, !worst && id % 3 == 0, worst ? 0.1 : 2.0 + id % 5, worst ? kStallMs + 1.1 : 80.0 + id % 9, kCause, rows));
    }
    section.Totals("Performance incidents this run: " + std::to_string(incidents) + ", worst frame 5045.1 ms");
    return section.Text();
}

inline bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

template <typename Report>
std::string WorstFrameIsWhole() {
    const std::string text = Session<Report>(48);
    return Has(text, "\nP20 during +0.0 s: ") ? "" : "the incident of the worst frame has only its line";
}

template <typename Report>
std::string EveryIncidentIsListed() {
    const std::string text = Session<Report>(49);
    int missing = 0;
    for (int id = 1; id <= 49; ++id) {
        missing += !Has(text, "\nP" + std::to_string(id) + ": ");
    }
    if (text.size() > Report::kBytes) {
        return "the section has " + std::to_string(text.size()) + " bytes";
    }
    return missing == 0 && Has(text, ", 0 not listed;") ? "" : std::to_string(missing) + " of 49 incidents are missing";
}

template <typename Report>
std::string LinesNameTheCause() {
    const std::string text = Session<Report>(48);
    const std::size_t at = text.find("\nP7: ");
    const std::string line = at == std::string::npos ? "" : text.substr(at + 1, text.find('\n', at + 1) - at - 1);
    return Has(line, "at 210.0 s of play") && Has(line, "worst frame 87.0 ms") && Has(line, kCause) ? "" : "no cause in: " + line;
}

template <typename Report>
std::string WorstFrameSurvivesALongSession() {
    return Has(Session<Report>(460), "\nP20 during +0.0 s: ") ? "" : "the incident of the worst frame gave way to others";
}

struct ProductionReport {
    using Section = aln::PerformanceReport;
    using Block = aln::IncidentBlock;
    static constexpr std::size_t kBytes = aln::kPerformanceReportBytes;
};

template <typename Parts>
std::vector<Property> Pacing() {
    return {
        {"a frame just over a vblank costs no second one", FrameJustOverAVblank<Parts>},
        {"a late frame among repeats is shown at once", LateFrameAmongRepeats<Parts>},
        {"a frame limit below the game's rate leaves the game its speed", LimitBelowTheGame<Parts>},
        {"repeats take no present from a new frame", RepeatsBesideALimit<Parts>},
        {"the newest frame is the one shown", NewestFrameIsShown<Parts>},
        {"a frame that is not shown comes back at once", FrameComesBack<Parts>},
        {"a display below the game's rate leaves the game its speed", DisplayBelowTheGame<Parts>},
        {"a frame of five seconds is not made up", LongFrameIsNotMadeUp<Parts>},
        {"gameplay at 30 and menus at 60 keep their rates", GameplayAndMenuRates<Parts>},
    };
}

template <typename Report>
std::vector<Property> Reporting() {
    return {
        {"a bug report has the worst frame's incident whole", WorstFrameIsWhole<Report>},
        {"a bug report lists every incident", EveryIncidentIsListed<Report>},
        {"each listed incident has its worst frame and cause", LinesNameTheCause<Report>},
        {"the worst frame stays through a long session", WorstFrameSurvivesALongSession<Report>},
    };
}

} // namespace BugReports03
