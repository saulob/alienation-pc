// SPDX-FileCopyrightText: 2013 Dolphin Emulator Project
// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <chrono>
#include "common/types.h"

namespace Common {

enum class ThreadPriority : u32 {
    Low = 0,
    Normal = 1,
    High = 2,
    VeryHigh = 3,
    Critical = 4,
};

void SetCurrentThreadRealtime(std::chrono::nanoseconds period_ns);

void SetCurrentThreadPriority(ThreadPriority new_priority);

void SetCurrentThreadName(const char* name);

void SetThreadName(void* thread, const char* name);

bool AccurateSleep(std::chrono::nanoseconds duration, std::chrono::nanoseconds* remaining,
                   bool interruptible);

// The sleep a periodic timer still owes; lateness beyond max_lag (0: no bound) is forgiven, so a long stall is not
// repaid by running ticks back to back.
constexpr std::chrono::nanoseconds BoundTimerLag(std::chrono::nanoseconds total_wait,
                                                 std::chrono::nanoseconds max_lag) {
    return max_lag.count() > 0 && total_wait < -max_lag ? -max_lag : total_wait;
}

class AccurateTimer {
    std::chrono::nanoseconds target_interval{};
    std::chrono::nanoseconds max_lag{};
    std::chrono::nanoseconds total_wait{};

    std::chrono::steady_clock::time_point start_time;

public:
    explicit AccurateTimer(std::chrono::nanoseconds target_interval,
                           std::chrono::nanoseconds max_lag = {});

    void Start();

    void End();

    std::chrono::nanoseconds GetTotalWait() const {
        return total_wait;
    }
};

std::string GetCurrentThreadName();

} // namespace Common
