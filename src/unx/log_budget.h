#pragma once
#include <cstdint>
#include <mutex>

namespace aln::unx {

// Always-on log lines of one kind: a few per window, the rest only counted, so a busy or looping game cannot fill the
// session log or the tail kept for crash reports.
class LineBudget {
public:
    constexpr LineBudget(unsigned lines, int64_t window_ms) : lines_(lines), window_ms_(window_ms) {}

    // Whether a line may be written now; `skipped` receives the lines held back since the last one that was.
    bool Allow(int64_t now_ms, unsigned* skipped) {
        std::lock_guard<std::mutex> lock(m_);
        if (!started_ || now_ms - window_start_ >= window_ms_) {
            started_ = true;
            window_start_ = now_ms;
            used_ = 0;
        }
        if (used_ >= lines_) {
            ++held_;
            return false;
        }
        ++used_;
        *skipped = held_;
        held_ = 0;
        return true;
    }

private:
    const unsigned lines_;
    const int64_t window_ms_;
    std::mutex m_;
    bool started_ = false;
    int64_t window_start_ = 0;
    unsigned used_ = 0;
    unsigned held_ = 0;
};

}  // namespace aln::unx
