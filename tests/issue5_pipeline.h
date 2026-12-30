// A frame's way from the game to the screen in simulated time, for the issue #5 suite. The rules under test are the
// production classes, handed in as Parts so that changed copies of them (issue5_mutants.cmake) can take their place. The
// game's frame loop, the time each thread needs and the display are a model.
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aln_flip_slots.h"
#include "aln_frame_pacing.h"
#include "aln_pacing_stats.h"
#include "aln_present.h"
#include "common/thread.h"
#include "issue26_check.h"

namespace Issue5 {

using Clock = std::chrono::steady_clock;
using Nanoseconds = std::int64_t;

inline constexpr Nanoseconds kVblank = 1'000'000'000 / 60;
inline constexpr double kStepHz = 59.94;

#define ISSUE5_PARTS(Name, Slots, Pacing, Presenting, Stats)                                                           \
    struct Name {                                                                                                      \
        using Pace = Slots::Pace;                                                                                      \
        using Slot = Slots::Slot;                                                                                      \
        using SubmitLock = Slots::SubmitLock;                                                                          \
        template <typename Request>                                                                                    \
        using FlipQueue = Slots::FlipQueue<Request>;                                                                   \
        using FlipFilter = Pacing::FlipFilter;                                                                         \
        using RepeatPlan = Pacing::RepeatPlan;                                                                         \
        using LateFrame = Pacing::LateFrame;                                                                           \
        template <typename Work>                                                                                       \
        using SwapQueue = Presenting::SwapQueue<Work>;                                                                 \
        using Histogram = Stats::Histogram;                                                                            \
        using GameFrame = Stats::GameFrame;                                                                            \
        static unsigned Cadence(int setting, double display_hz) {                                                      \
            return Pacing::RepeatCadenceHz(setting, display_hz);                                                       \
        }                                                                                                              \
        static double WorkOfOneFrame(std::uint64_t frame_ns, std::uint64_t flip_ns, std::uint64_t vblank_ns) {         \
            GameFrame frame;                                                                                           \
            frame.End(1'000'000);                                                                                      \
            Stats::TakeWindow();                                                                                       \
            frame.Waited(Stats::FlipWait, flip_ns);                                                                    \
            frame.Waited(Stats::VblankWait, vblank_ns);                                                                \
            frame.End(1'000'000 + frame_ns);                                                                           \
            return Stats::TakeWindow().s[Stats::GameWork].total_ms;                                                    \
        }                                                                                                              \
    }

ISSUE5_PARTS(Production, AlnFlipSlots, AlnFramePacing, AlnPresent, AlnPacingStats);

/// One computer, display and set of options. Times are milliseconds a frame.
struct Machine {
    double game = 5, commands = 8, gpu = 5;
    int flip_rate = 0; ///< 1: gameplay at the original 30 FPS
    int setting = 60;  ///< the Frame rate setting; 0 is Unlimited
    double display_hz = 60;
    bool vsync = true;
    bool gamescope = false;
    double limit_hz = 0;      ///< a frame limit outside the port
    bool engine_waits = true; ///< false: the game has given up waiting for its flips, as it does after one long wait
    double jitter = 0;        ///< spread of the times above, 0.05 is 5 percent
    double oversleep = 0;     ///< the vblank thread wakes up to this late
    double stall_at = -1, stall = 0;  ///< second, milliseconds: every thread stands still
    double long_frame_at = -1, long_frame = 0; ///< second, milliseconds: one frame of the game's own, all else goes on
    double pause_at = -1, pause = 0;  ///< seconds
    bool minimized = false;
    bool before = false; ///< the rules up to 0.3.0
    /// The presenter gets every frame, as it did up to the fix of issue #5 and that included; part of `before`. The flips
    /// that waited under Gamescope then held the game back as much as the frames that queue here.
    bool every_frame = false;
    std::uint64_t seed = 5;
};

struct Totals {
    double seconds = 0;
    std::uint64_t frames = 0, flips = 0, shown = 0, presents = 0, repeats = 0, slots = 0;
    std::uint64_t replaced = 0; ///< frames a newer one replaced before the presenter took them
    std::uint64_t late = 0, vblank_waits = 0, stale_vblank_waits = 0;
    double lost_ms = 0; ///< in vblank waits, after submissions were open again
    std::size_t ready = 0, presenter = 0; ///< the longest queues
    double latency_ms = 0; ///< from the start of a frame to its flip, on average
    double gpu_busy = 0, commands_busy = 0; ///< shares of the time
    double present_ms = 0, present_p95_ms = 0;
    double shown_latency_ms = 0; ///< from the start of a frame to its present, on average, of the frames shown
    std::string wrong;

    double Fps() const { return double(flips) / seconds; }
    double PresentsPerSecond() const { return double(presents) / seconds; }
    double NewFramesShown() const { return double(presents - repeats) / seconds; }
};

/// The engine runs one fixed step a frame and drops the time a longer frame took.
inline double StepHz(const Machine& m) { return kStepHz / (m.flip_rate + 1); }
inline double GameSpeed(const Machine& m, const Totals& t) { return double(t.frames) / StepHz(m) / t.seconds; }
inline std::uint64_t SkippedSteps(const Machine& m, const Totals& t) {
    const auto due = std::uint64_t(t.seconds * StepHz(m));
    return due > t.frames ? due - t.frames : 0;
}
inline double DriftPerMinute(const Machine& m, const Totals& t) { return (GameSpeed(m, t) - 1.0) * 60.0; }

template <typename Parts>
class Pipeline {
public:
    explicit Pipeline(const Machine& machine) : m(machine), random_(machine.seed) {
        m.every_frame |= m.before;
        repeats_ = Plan();
        StartFrame();
    }

    Machine m;

    /// After a change of m that the video-out driver notices at the next vblank.
    void SettingsChanged() { repeats_ = Plan(); }

    void Until(double seconds) {
        const Nanoseconds end = Ns(seconds * 1000);
        while (true) {
            while (RunCommands() || RunGame() || RunPresenter()) {
            }
            const Nanoseconds next = Next();
            if (next >= end) {
                break;
            }
            now_ = std::max(now_, next);
            if (next_refresh_ <= now_) {
                Refresh();
            }
            if (next_repeat_ && *next_repeat_ <= now_) {
                Repeat();
            }
            if (next_vblank_ <= now_) {
                Vblank();
            }
        }
        now_ = end;
    }

    Totals Seen() const {
        Totals t = t_;
        t.seconds = double(now_) / 1e9;
        t.latency_ms = t.flips ? latency_ / double(t.flips) / 1e6 : 0;
        t.shown_latency_ms = t.presents > t.repeats ? shown_latency_ / double(t.presents - t.repeats) / 1e6 : 0;
        t.gpu_busy = std::min(1.0, gpu_ns_ / double(now_));
        t.commands_busy = std::min(1.0, commands_ns_ / double(now_));
        std::vector<Nanoseconds> gaps = present_gaps_;
        std::sort(gaps.begin(), gaps.end());
        if (!gaps.empty()) {
            t.present_ms = double(gaps[gaps.size() / 2]) / 1e6;
            t.present_p95_ms = double(gaps[gaps.size() * 95 / 100]) / 1e6;
        }
        return t;
    }

private:
    enum class Game { Work, Vblank, Open, Submit, Flip };
    enum class Commands { Idle, Label, Run, Gpu, FreeFrame };
    struct Shown {
        bool flip, show;
        Nanoseconds started = 0;
    };

    static constexpr int kDisplayBuffers = 3;
    static constexpr int kPresenterFrames = 3;
    static constexpr int kQueuedImages = 2;
    static constexpr std::size_t kGapsKept = 200'000;

    static Nanoseconds Ns(double ms) { return Nanoseconds(ms * 1e6); }
    static Clock::time_point At(Nanoseconds ns) { return Clock::time_point{std::chrono::nanoseconds(ns)}; }

    typename Parts::RepeatPlan Plan() const { return {Parts::Cadence(m.setting, m.display_hz), 60}; }

    double Uniform() { return double(random_() >> 11) * 0x1.0p-53; }

    /// Normally distributed, the same on every platform.
    Nanoseconds Spread(double ms) {
        if (m.jitter <= 0) {
            return Ns(ms);
        }
        double sum = -6;
        for (int i = 0; i < 12; ++i) {
            sum += Uniform();
        }
        return std::max<Nanoseconds>(Ns(0.1), Ns(ms * (1 + m.jitter * sum)));
    }

    bool Paused() const { return m.pause > 0 && now_ >= Ns(m.pause_at * 1e3) && now_ < Ns((m.pause_at + m.pause) * 1e3); }

    /// A stall holds whatever runs across it.
    Nanoseconds Finish(Nanoseconds work) const {
        const Nanoseconds end = now_ + work, stall = Ns(m.stall_at * 1e3);
        return m.stall > 0 && now_ <= stall && end > stall ? end + Ns(m.stall) : end;
    }

    Nanoseconds Next() const {
        Nanoseconds next = std::min(next_vblank_, next_refresh_);
        if (next_repeat_) {
            next = std::min(next, *next_repeat_);
        }
        for (const Nanoseconds until : {game_ == Game::Work ? game_until_ : now_,
                                        commands_ == Commands::Run || commands_ == Commands::Gpu ? commands_until_ : now_}) {
            if (until > now_) {
                next = std::min(next, until);
            }
        }
        return next;
    }

    void StartFrame() {
        started_.push_back(now_);
        game_until_ = Finish(Spread(m.game));
        if (m.long_frame > 0 && now_ >= Ns(m.long_frame_at * 1e3)) {
            game_until_ += Ns(std::exchange(m.long_frame, 0));
        }
        game_ = Game::Work;
    }

    bool RunGame() {
        if (Paused()) {
            return false;
        }
        switch (game_) {
        case Game::Work: {
            if (now_ < game_until_) {
                return false;
            }
            using Answer = typename Parts::SubmitLock::Answer;
            const Answer answer = m.before ? (closed_ ? Answer::WaitForVblank : Answer::Allowed)
                                           : Parts::SubmitLock::Ask(closed_, pace_);
            if (answer == Answer::WaitForVblank) {
                ++t_.vblank_waits;
                waited_vblank_ = vblanks_;
                game_ = Game::Vblank;
            } else {
                game_ = answer == Answer::Allowed ? Game::Submit : Game::Open;
            }
            return true;
        }
        case Game::Vblank:
            if (vblanks_ == waited_vblank_) {
                return false;
            }
            if (!closed_) {
                ++t_.stale_vblank_waits;
                t_.lost_ms += double(now_ - opened_) / 1e6;
            }
            game_ = Game::Open;
            return true;
        case Game::Open:
            if (closed_) {
                return false;
            }
            game_ = Game::Submit;
            return true;
        case Game::Submit:
            submitted_.push_back(t_.frames);
            closed_ = true;
            if (++t_.frames > 1 && m.engine_waits && (m.flip_rate + 1) * kVblank > last_flip_wait_) {
                flip_wait_began_ = now_;
                game_ = Game::Flip;
            } else {
                StartFrame();
            }
            return true;
        case Game::Flip:
            if (!flip_event_) {
                return false;
            }
            flip_event_ = false;
            last_flip_wait_ = now_ - flip_wait_began_;
            StartFrame();
            return true;
        }
        return false;
    }

    bool RunCommands() {
        switch (commands_) {
        case Commands::Idle:
            if (submitted_.empty()) {
                return false;
            }
            commands_ = Commands::Label;
            return true;
        case Commands::Label:
            if (shown_label_[submitted_.front() % kDisplayBuffers]) {
                return false;
            }
            shown_label_[submitted_.front() % kDisplayBuffers] = true;
            commands_until_ = Finish(Spread(m.commands));
            commands_ns_ += double(commands_until_ - now_);
            commands_ = Commands::Run;
            return true;
        case Commands::Run: {
            if (now_ < commands_until_) {
                return false;
            }
            const Nanoseconds gpu = Spread(m.gpu);
            commands_until_ = gpu_done_;
            gpu_done_ = std::max(gpu_done_, now_) + gpu;
            gpu_ns_ += double(gpu);
            commands_ = Commands::Gpu;
            return true;
        }
        case Commands::Gpu:
            if (now_ < commands_until_) {
                return false;
            }
            commands_ = Commands::FreeFrame;
            return true;
        case Commands::FreeFrame: {
            if (free_frames_ == 0) {
                return false;
            }
            --free_frames_;
            const std::uint64_t frame = submitted_.front();
            submitted_.pop_front();
            commands_ = Commands::Idle;
            closed_ = false;
            opened_ = now_;
            t_.ready = std::max(t_.ready, ++ready_);
            if (m.before) {
                old_ready_.push_back(frame);
                return true;
            }
            flips_.Push(frame);
            flips_.AtReady(At(now_), [this](std::uint64_t done, const typename Parts::Slot& slot) {
                if (Complete(done, slot.vblank)) {
                    late_frame_.Shown();
                }
                ++t_.late;
            });
            return true;
        }
        }
        return false;
    }

    void PushFlip(Shown work) {
        if (m.every_frame) {
            every_.push_back(work);
        } else if (!work.show) {
            ++free_frames_;
        } else if (const auto replaced = presenter_.PushFlip(work)) {
            ++t_.replaced;
            ++free_frames_;
        }
        t_.presenter = std::max(t_.presenter, std::max(presenter_.Size(), every_.size()));
    }

    void PushRedraw() {
        if (!m.every_frame) {
            presenter_.PushRedraw({false, true});
        } else if (every_.empty() && !presenting_) {
            every_.push_back({false, true});
        }
    }

    bool Complete(std::uint64_t frame, std::uint64_t vblank) {
        if (frame != t_.flips && t_.wrong.empty()) {
            t_.wrong = "frame " + std::to_string(frame) + " flips in the place of frame " + std::to_string(t_.flips);
        }
        --ready_;
        ++t_.flips;
        ++slot_flips_;
        if (slot_flips_ > 1 && t_.wrong.empty()) {
            t_.wrong = "a second flip in one slot, at frame " + std::to_string(frame);
        }
        const Nanoseconds started = started_.front();
        latency_ += double(now_ - started);
        started_.pop_front();
        flip_event_ = true;
        if (frame > 0) {
            shown_label_[(frame - 1) % kDisplayBuffers] = false;
        }
        const bool show = filter_.Presents(m.setting, vblank);
        t_.shown += show;
        PushFlip({true, show, started});
        return show;
    }

    void Vblank() {
        const Nanoseconds period = kVblank;
        const std::chrono::nanoseconds owed = Common::BoundTimerLag(std::chrono::nanoseconds(due_vblank_ - now_),
                                                                    std::chrono::nanoseconds(2 * period));
        due_vblank_ = now_ + owed.count() + period;
        next_vblank_ = Finish(std::max<Nanoseconds>(due_vblank_ - now_, 0) + Ns(m.oversleep * Uniform()));

        if (Paused()) {
            flips_.CloseSlot();
            PushRedraw();
            return;
        }
        bool new_frame = false;
        const bool due = vblanks_ % std::uint64_t(m.flip_rate + 1) == 0;
        if (due) {
            ++t_.slots;
            slot_flips_ = 0;
        }
        if (!m.before) {
            flips_.AtVblank(vblanks_, m.flip_rate, At(now_), [&](std::uint64_t frame, const typename Parts::Slot& slot) {
                new_frame = true;
                Complete(frame, slot.vblank);
            });
        } else if (due && !old_ready_.empty() && !(m.gamescope && !every_.empty())) {
            new_frame = true;
            const std::uint64_t frame = old_ready_.front();
            old_ready_.pop_front();
            Complete(frame, vblanks_);
        }
        ++vblanks_;
        repeats_.BeginInterval(At(now_), std::chrono::nanoseconds(period), new_frame);
        PlanRepeat();
    }

    void PlanRepeat() {
        next_repeat_.reset();
        if (const auto slot = repeats_.NextRepeat()) {
            next_repeat_ = std::max<Nanoseconds>(
                now_, std::chrono::duration_cast<std::chrono::nanoseconds>(slot->time_since_epoch()).count());
        }
    }

    void Repeat() {
        if (m.before || !late_frame_.TakesRepeat()) {
            PushRedraw();
        }
        repeats_.Repeated(At(now_));
        PlanRepeat();
    }

    bool RunPresenter() {
        const bool display_paces = !m.minimized && (m.vsync || m.gamescope);
        if (!presenting_) {
            presenter_.Finished();
            if (!every_.empty()) {
                presenting_ = every_.front();
                every_.pop_front();
            } else if (!presenter_.Empty()) {
                presenting_ = presenter_.Take();
            } else {
                return false;
            }
        }
        if (presenting_->show) {
            if (display_paces && queued_images_ >= kQueuedImages) {
                return false;
            }
            queued_images_ += display_paces;
            t_.presents += !m.minimized;
            t_.repeats += !m.minimized && !presenting_->flip;
            shown_latency_ += !m.minimized && presenting_->flip ? double(now_ - presenting_->started) : 0;
            if (last_present_ >= 0 && present_gaps_.size() < kGapsKept) {
                present_gaps_.push_back(now_ - last_present_);
            }
            last_present_ = now_;
        }
        free_frames_ += presenting_->flip;
        presenting_.reset();
        return true;
    }

    void Refresh() {
        const double hz = m.limit_hz > 0 ? std::min(m.limit_hz, m.display_hz) : m.display_hz;
        next_refresh_ += Nanoseconds(1e9 / hz);
        queued_images_ -= queued_images_ > 0;
    }

    std::mt19937_64 random_;
    Totals t_;
    Nanoseconds now_ = 0, next_vblank_ = 0, due_vblank_ = 0, next_refresh_ = 3'000'000;
    std::optional<Nanoseconds> next_repeat_;
    std::uint64_t vblanks_ = 0, slot_flips_ = 0;

    Game game_ = Game::Work;
    Nanoseconds game_until_ = 0, opened_ = 0, flip_wait_began_ = 0, last_flip_wait_ = 0;
    std::uint64_t waited_vblank_ = 0;
    bool closed_ = false, flip_event_ = false;
    std::deque<Nanoseconds> started_;

    Commands commands_ = Commands::Idle;
    Nanoseconds commands_until_ = 0, gpu_done_ = 0;
    std::deque<std::uint64_t> submitted_, old_ready_;
    std::array<bool, kDisplayBuffers> shown_label_{};
    std::size_t ready_ = 0;
    int free_frames_ = kPresenterFrames, queued_images_ = 0;

    typename Parts::Pace pace_;
    typename Parts::template FlipQueue<std::uint64_t> flips_{pace_};
    typename Parts::FlipFilter filter_;
    typename Parts::RepeatPlan repeats_;
    typename Parts::LateFrame late_frame_;
    typename Parts::template SwapQueue<Shown> presenter_;
    std::deque<Shown> every_; ///< in place of presenter_ when it gets every frame
    std::optional<Shown> presenting_;

    Nanoseconds last_present_ = -1;
    std::vector<Nanoseconds> present_gaps_;
    double latency_ = 0, shown_latency_ = 0, gpu_ns_ = 0, commands_ns_ = 0;
};

template <typename Parts = Production>
Totals Play(const Machine& machine, double seconds = 60) {
    Pipeline<Parts> pipeline{machine};
    pipeline.Until(seconds);
    return pipeline.Seen();
}

/// Ends the program when `work` does not end: nothing can be said about a thread that never comes back.
template <typename Work>
void Bounded(const char* what, Work&& work, std::chrono::seconds limit = std::chrono::seconds(20)) {
    std::mutex mutex;
    std::condition_variable ended;
    bool done = false;
    std::thread watch([&] {
        std::unique_lock lock{mutex};
        if (!ended.wait_for(lock, limit, [&] { return done; })) {
            std::printf("FAIL %s: not over after %lld s\n", what, static_cast<long long>(limit.count()));
            std::fflush(stdout);
            std::_Exit(1);
        }
    });
    work();
    {
        std::scoped_lock lock{mutex};
        done = true;
    }
    ended.notify_all();
    watch.join();
}

inline std::string Number(double value, int digits = 1) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.*f", digits, value);
    return text;
}

// What each property check saw wrong; nothing when the property holds.

template <typename Parts>
struct Slots {
    typename Parts::Pace pace;
    typename Parts::template FlipQueue<int> queue{pace};
    std::vector<int> done;
    std::chrono::nanoseconds last_late{};

    static Clock::time_point At(double ms) { return Clock::time_point{std::chrono::nanoseconds(Nanoseconds(ms * 1e6))}; }

    void Vblank(std::uint64_t count, int flip_rate = 0) {
        queue.AtVblank(count, flip_rate, At(double(count) * 16.7),
                       [this](int frame, const typename Parts::Slot& slot) { Done(frame, slot); });
    }
    void Ready(int frame, double ms) {
        queue.Push(frame);
        queue.AtReady(At(ms), [this](int ready, const typename Parts::Slot& slot) { Done(ready, slot); });
    }
    void Done(int frame, const typename Parts::Slot& slot) {
        done.push_back(frame);
        last_late = slot.late;
    }
};

template <typename Parts>
std::string LateFlip() {
    Slots<Parts> s;
    s.Vblank(0);
    s.Ready(0, 1);
    if (s.done.empty()) {
        return "a frame ready 1 ms after its vblank waits for the next vblank";
    }
    return s.last_late == std::chrono::milliseconds(1) ? "" : "the flip is not 1 ms late";
}

template <typename Parts>
std::string SlowGame() {
    const double fps = Play<Parts>({.game = 16, .commands = 17, .gpu = 10, .engine_waits = false, .jitter = 0.05}, 20).Fps();
    return fps > 56 ? "" : "17 ms of work a frame gives " + Number(fps) + " frames a second";
}

template <typename Parts>
std::string SettledGame() {
    using Answer = typename Parts::SubmitLock::Answer;
    Slots<Parts> s;
    if (Parts::SubmitLock::Ask(true, s.pace) != Answer::WaitForOpen || Parts::SubmitLock::Ask(false, s.pace) != Answer::Allowed) {
        return "a game that has kept no slot yet waits for a vblank";
    }
    for (int i = 0; i <= int(Parts::Pace::kSettledSlots); ++i) {
        s.queue.Push(i);
        s.Vblank(std::uint64_t(i));
    }
    return Parts::SubmitLock::Ask(true, s.pace) == Answer::WaitForVblank
               ? ""
               : "a game that keeps its slots no longer submits at the vblank";
}

template <typename Parts>
std::string OneFlipASlot() {
    Slots<Parts> s;
    for (int i = 0; i < 3; ++i) {
        s.queue.Push(i);
    }
    s.Vblank(0);
    s.Ready(3, 5);
    return s.done.size() == 1 ? "" : std::to_string(s.done.size()) + " flips in one slot";
}

template <typename Parts>
std::string LostSlots() {
    Slots<Parts> s;
    for (std::uint64_t i = 0; i < 10; ++i) {
        s.Vblank(i);
    }
    s.Ready(0, 151);
    s.Ready(1, 152);
    s.Ready(2, 153);
    return s.done.size() == 1 ? "" : std::to_string(s.done.size()) + " flips at once after a stall";
}

template <typename Parts>
std::string FlipOrder() {
    Slots<Parts> s;
    for (int i = 0; i < 3; ++i) {
        s.queue.Push(i);
    }
    for (std::uint64_t i = 0; i < 3; ++i) {
        s.Vblank(i);
    }
    return s.done == std::vector<int>{0, 1, 2} ? "" : "frame " + std::to_string(s.done.front()) + " flips first";
}

template <typename Parts>
std::string PresenterRoom() {
    const Totals t = Play<Parts>({.display_hz = 90, .gamescope = true, .limit_hz = 30}, 20);
    return t.presenter <= 1 && t.Fps() > 59 ? "" : "the game runs at " + Number(t.Fps()) + " behind a 30 Hz presenter";
}

template <typename Parts>
std::string OriginalRate() {
    const Totals t = Play<Parts>({.flip_rate = 1}, 20);
    return t.Fps() < 30.2 ? "" : "the original 30 FPS game runs at " + Number(t.Fps());
}

template <typename Parts>
std::string PauseClosesSlot() {
    Slots<Parts> s;
    s.Vblank(0);
    s.queue.CloseSlot();
    s.Ready(0, 5);
    return s.done.empty() ? "" : "a frame flips while the game is paused";
}

template <typename Parts>
std::string RepeatsAreNoBacklog() {
    typename Parts::template SwapQueue<int> queue;
    queue.PushRedraw(1);
    if (queue.PushFlip(2)) {
        return "a repeated frame is handed back as a new one";
    }
    return queue.Take() == 1 && queue.Take() == 2 ? "" : "the new frame is not shown";
}

template <typename Parts>
std::string CadenceKept() {
    const Machine machine{.game = 18, .commands = 20, .gpu = 12, .setting = 120, .display_hz = 120, .vsync = false, .jitter = 0.05};
    const double presents = Play<Parts>(machine, 20).PresentsPerSecond();
    return presents < 121 ? "" : Number(presents) + " presents a second at a cadence of 120";
}

template <typename Parts>
std::string SlowGameShownWhole() {
    typename Parts::FlipFilter filter;
    int shown = 0;
    for (std::uint64_t vblank = 0; vblank < 300; vblank += 3) {
        shown += filter.Presents(30, vblank);
    }
    return shown == 100 ? "" : std::to_string(shown) + " of 100 frames of a 20 FPS game are shown";
}

template <typename Parts>
std::string RepeatsFollowTheDisplay() {
    const unsigned fast = Parts::Cadence(240, 120), unlimited = Parts::Cadence(0, 144), same = Parts::Cadence(120, 60);
    return fast == 120 && unlimited == 144 && same == 0 ? "" : "240 on a 120 Hz display presents " + std::to_string(fast);
}

template <typename Parts>
std::string SeparateWindows() {
    typename Parts::Histogram histogram;
    histogram.Add(50'000'000);
    histogram.Take();
    histogram.Add(1'000'000);
    const auto window = histogram.Take();
    return window.count == 1 ? "" : "a window counts " + std::to_string(window.count) + " values, one is from the window before";
}

template <typename Parts>
std::string WorkWithoutWaits() {
    const double work = Parts::WorkOfOneFrame(20'000'000, 5'000'000, 3'000'000);
    return work == 12.0 ? "" : Number(work) + " ms of work in a frame of 20 ms with 8 ms of waits";
}

template <typename Parts>
std::string OpeningWakesTheGame() {
    struct State {
        typename Parts::SubmitLock lock;
        typename Parts::Pace pace;
        std::mutex mutex;
        std::condition_variable changed;
        bool waiting = false, through = false;
    };
    const auto state = std::make_shared<State>();
    state->lock.Close();
    std::thread game([state] {
        {
            std::scoped_lock lock{state->mutex};
            state->waiting = true;
        }
        state->changed.notify_all();
        const bool allowed = state->lock.Allowed(state->pace);
        std::scoped_lock lock{state->mutex};
        state->through = allowed;
        state->changed.notify_all();
    });
    std::unique_lock lock{state->mutex};
    state->changed.wait(lock, [&] { return state->waiting; });
    if (state->changed.wait_for(lock, std::chrono::milliseconds(20), [&] { return state->through; })) {
        lock.unlock();
        game.join();
        return "the game submits while submissions are closed";
    }
    lock.unlock();
    state->lock.Open();
    lock.lock();
    const bool through = state->changed.wait_for(lock, std::chrono::seconds(2), [&] { return state->through; });
    lock.unlock();
    if (!through) {
        game.detach();
        return "the game sleeps on although submissions are open";
    }
    game.join();
    return "";
}

using Check = std::string (*)();
struct Property {
    const char* name;
    Check check;
};

template <typename Parts>
std::vector<Property> Properties() {
    return {
        {"a frame that just missed its vblank flips as soon as it is ready", LateFlip<Parts>},
        {"a frame of 17 ms costs 17 ms", SlowGame<Parts>},
        {"a game that keeps its slots submits at the vblank as before", SettledGame<Parts>},
        {"one slot takes one flip", OneFlipASlot<Parts>},
        {"lost slots are never made up", LostSlots<Parts>},
        {"frames flip in the game's order", FlipOrder<Parts>},
        {"a slow presenter does not hold the game back", PresenterRoom<Parts>},
        {"30 Original stays at 30", OriginalRate<Parts>},
        {"nothing flips in a pause", PauseClosesSlot<Parts>},
        {"a repeated frame is no new one", RepeatsAreNoBacklog<Parts>},
        {"late frames add no presents", CadenceKept<Parts>},
        {"a slow game is shown whole at 30", SlowGameShownWhole<Parts>},
        {"repeats follow the display", RepeatsFollowTheDisplay<Parts>},
        {"each log window counts its own values", SeparateWindows<Parts>},
        {"the game's work is counted without its waits", WorkWithoutWaits<Parts>},
        {"opening submissions wakes the waiting game", OpeningWakesTheGame<Parts>},
    };
}

struct Mutant {
    const char* id;
    std::vector<Property> properties;
};

} // namespace Issue5
