// What kept the game below its frame rate over a stretch of the log, from numbers the log already has. A likely reason, not a
// proven one.
#pragma once

#include <cstdio>
#include <string>

namespace AlnFrameLimit {

struct Window {
    double seconds = 0.0;
    double new_fps = 0.0;
    double target_fps = 0.0;
    double present_wait_seconds = 0.0; ///< the presenter waiting for its last frame to be taken
    double gpu_wait_share = 0.0;       ///< of the GPU command thread's time, 0 to 1
    double stepper_seconds = 0.0;      ///< the game's simulation
};

enum class Limit { None, Presentation, Gpu, Simulation, Unknown };

inline Limit Find(const Window& w) {
    if (w.seconds <= 0.0 || w.target_fps <= 0.0 || w.new_fps <= 0.0 || w.new_fps >= 0.95 * w.target_fps) {
        return Limit::None;
    }
    if (w.stepper_seconds >= 0.6 * w.seconds) {
        return Limit::Simulation;
    }
    if (w.gpu_wait_share >= 0.4) {
        return Limit::Gpu;
    }
    return w.present_wait_seconds >= 0.4 * w.seconds ? Limit::Presentation : Limit::Unknown;
}

inline std::string Line(const Window& w) {
    const char* reason = "";
    switch (Find(w)) {
    case Limit::None:
        return {};
    case Limit::Presentation:
        reason = "presentation: the presenter mostly waited to show a frame, as with a frame limit, frame generation or a "
                 "display slower than the game";
        break;
    case Limit::Gpu:
        reason = "the GPU: the game's command thread mostly waited for it";
        break;
    case Limit::Simulation:
        reason = "the CPU: the game's own simulation took most of the time";
        break;
    case Limit::Unknown:
        reason = "not decided by these numbers";
        break;
    }
    char text[320];
    std::snprintf(text, sizeof(text), "Frame limit: %.1f of %.1f frames a second; likely %s", w.new_fps, w.target_fps, reason);
    return text;
}

} // namespace AlnFrameLimit
