// The time the switched copies of the mouse aiming sources see: the test moves it (mouse_session_mutants.cmake).
#pragma once

#include <chrono>

struct TestClock {
    using duration = std::chrono::nanoseconds;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<TestClock>;
    static constexpr bool is_steady = true;
    static inline time_point now_value{std::chrono::hours{1}};
    static time_point now() { return now_value; }
};
