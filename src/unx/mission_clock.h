// When the running mission began, for the missions and scores of a recovered character (docs/UNX.md). script_hook.cpp calls
// Began and Ended on the game's thread, the UNX and NpScore requests read from theirs. No link dependency.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#ifdef __linux__
#include <time.h>
#endif

#include "net/json.h"

namespace aln::unx {

// Milliseconds that also pass while the computer sleeps, unlike CLOCK_MONOTONIC.
inline int64_t elapsed_ms() {
#ifdef __linux__
    timespec t{};
    if (clock_gettime(CLOCK_BOOTTIME, &t) == 0) return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1'000'000;
#endif
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The game's main machine enters Game_Init for a mission and again for each of its levels, and Shutdown_Game once when the
// mission is over, however it ends. Between the two it is one mission, whatever the player does meanwhile.
class MissionClock {
public:
    static constexpr int64_t kNever = INT64_MIN;
    void Began(int64_t now = elapsed_ms()) {
        if (running_) return;
        began_ = now;
        running_ = true;
    }
    void Ended() { running_ = false; }
    bool running() const { return running_; }
    // Of the running mission, else of the last one, which is reported while the game shows its result.
    int64_t began() const { return began_; }

    // The Worker answered a login at `time` of its clock. The answer that took the least time is the closest one, and none
    // makes a mission look younger than it is.
    void WorkerSaid(int64_t time, int64_t now = elapsed_ms()) {
        int64_t known = ahead_;
        while (time - now > known && !ahead_.compare_exchange_weak(known, time - now)) {}
    }
    // Adds to a request when what it reports began: `began` by the Worker's clock, or `age` before any login was answered.
    void Tell(net::Json& request, int64_t began, int64_t now = elapsed_ms()) const {
        if (began == kNever) return;
        const int64_t ahead = ahead_;
        if (ahead != kNever) request.set("began", began + ahead);
        else request.set("age", now > began ? now - began : 0);
    }

private:
    std::atomic<bool> running_{false};
    std::atomic<int64_t> began_{kNever};
    std::atomic<int64_t> ahead_{kNever};
};

inline MissionClock& GameMission() {
    static MissionClock clock;
    return clock;
}

} // namespace aln::unx
