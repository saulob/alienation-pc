// The launcher's startup in numbers: what each step before the first frame took, then how the shown window handled
// its first input and its longest UI block. Logic only; the launcher passes SDL's milliseconds.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace aln::launcher {

class StartupSteps {
public:
    explicit StartupSteps(uint64_t start_ms) : last_ms_(start_ms), start_ms_(start_ms) {}

    void Done(const char* step, uint64_t now_ms) {
        steps_.emplace_back(step, now_ms >= last_ms_ ? now_ms - last_ms_ : 0);
        last_ms_ = now_ms;
    }

    uint64_t Total() const { return last_ms_ - start_ms_; }

    // "pages ready in 3915 ms: displays 2, fonts 3, ..., updater 3850"
    std::string Line() const {
        std::string line = "pages ready in " + std::to_string(Total()) + " ms";
        for (size_t i = 0; i < steps_.size(); ++i)
            line += (i ? ", " : ": ") + steps_[i].first + " " + std::to_string(steps_[i].second);
        return line;
    }

private:
    std::vector<std::pair<std::string, uint64_t>> steps_;
    uint64_t last_ms_, start_ms_;
};

enum class InputEvent { kFocus, kMotion, kButtonDown, kButtonUp, kKey, kGamepad, kCount };

// The shown window's first interaction, all in ms after showing: when each kind of input first arrived (its SDL
// timestamp) and when the UI thread handled it, what the first left click released on, when the first page change was
// presented, and the longest gap between two presented frames. Two lines per opening at most.
class InteractionTrace {
public:
    static constexpr uint64_t kSettleMs = 10000;

    struct Segment {
        const char* name;
        uint64_t ms;
    };

    InteractionTrace(uint64_t shown_ms, bool focused_at_show) : shown_ms_(shown_ms), last_end_ms_(shown_ms) {
        if (focused_at_show) firsts_[size_t(InputEvent::kFocus)] = {0, 0, false};
    }

    bool Done() const { return input_reported_ && block_reported_; }

    void Event(InputEvent kind, uint64_t arrived_ms, uint64_t handled_ms, bool imgui) {
        First& first = firsts_[size_t(kind)];
        if (first.handled_ms >= 0) return;
        first = {After(arrived_ms), After(handled_ms), imgui};
    }

    // The frame in which ImGui first saw the left button released.
    void Release(uint64_t at_ms, float x, float y, bool item_hovered, bool disabled, bool popup) {
        if (release_.at_ms >= 0) return;
        release_ = {After(at_ms), int(x), int(y), item_hovered, disabled, popup};
    }

    // Returns the input line once, at the first page change.
    std::string PageShown(uint64_t presented_ms, const std::string& page) {
        if (input_reported_) return {};
        page_ = page;
        page_ms_ = After(presented_ms);
        return InputLine();
    }

    // One loop iteration that presented at `end_ms`; `segments` is where its time went. Returns the block line once,
    // after kSettleMs.
    std::string Frame(uint64_t end_ms, std::initializer_list<Segment> segments) {
        ++frames_;
        const uint64_t gap = end_ms >= last_end_ms_ ? end_ms - last_end_ms_ : 0;
        if (gap > longest_.gap_ms) {
            longest_ = {gap, After(last_end_ms_), "", 0};
            for (const Segment& segment : segments) {
                if (segment.ms >= longest_.segment_ms) {
                    longest_.segment = segment.name;
                    longest_.segment_ms = segment.ms;
                }
            }
        }
        last_end_ms_ = end_ms;
        if (block_reported_ || end_ms - shown_ms_ < kSettleMs) return {};
        return BlockLine(end_ms);
    }

    // The lines not given yet, when the launcher closes.
    std::vector<std::string> Close(uint64_t now_ms) {
        std::vector<std::string> lines;
        if (!input_reported_) lines.push_back(InputLine());
        if (!block_reported_) lines.push_back(BlockLine(now_ms));
        return lines;
    }

private:
    struct First {
        int64_t arrived_ms = -1, handled_ms = -1;
        bool imgui = false;
    };
    struct ReleaseFacts {
        int64_t at_ms = -1;
        int x = 0, y = 0;
        bool item_hovered = false, disabled = false, popup = false;
    };
    struct Block {
        uint64_t gap_ms = 0;
        int64_t at_ms = 0;
        const char* segment = "";
        uint64_t segment_ms = 0;
    };

    int64_t After(uint64_t ms) const { return int64_t(ms) - int64_t(shown_ms_); }

    std::string Describe(InputEvent kind, const char* name) const {
        const First& first = firsts_[size_t(kind)];
        if (first.handled_ms < 0) return std::string(name) + " none";
        std::string text = std::string(name) + " " + std::to_string(first.arrived_ms);
        if (first.handled_ms != first.arrived_ms) text += " (handled " + std::to_string(first.handled_ms) + ")";
        if (kind != InputEvent::kFocus && !first.imgui) text += " not in imgui";
        return text;
    }

    std::string InputLine() {
        input_reported_ = true;
        std::string line = "input after showing (ms): " + Describe(InputEvent::kFocus, "focus") + ", " +
                           Describe(InputEvent::kMotion, "motion") + ", " + Describe(InputEvent::kButtonDown, "down") +
                           ", " + Describe(InputEvent::kButtonUp, "up") + ", " + Describe(InputEvent::kKey, "key") + ", " +
                           Describe(InputEvent::kGamepad, "pad");
        if (release_.at_ms >= 0) {
            line += "; release " + std::to_string(release_.at_ms) + " at " + std::to_string(release_.x) + "," +
                    std::to_string(release_.y) + (release_.item_hovered ? " on an item" : " on no item") +
                    (release_.disabled ? ", disabled" : "") + (release_.popup ? ", popup open" : "");
        }
        line += page_ms_ < 0 ? "; no page change" : "; page " + page_ + " shown " + std::to_string(page_ms_);
        return line;
    }

    std::string BlockLine(uint64_t now_ms) {
        block_reported_ = true;
        std::string line = "startup: longest UI block " + std::to_string(longest_.gap_ms) + " ms at " +
                           std::to_string(longest_.at_ms) + " ms after showing";
        if (*longest_.segment) line += " (" + std::string(longest_.segment) + " " + std::to_string(longest_.segment_ms) + " ms)";
        return line + ", " + std::to_string(frames_) + " frames in " + std::to_string(now_ms - shown_ms_) + " ms";
    }

    uint64_t shown_ms_;
    uint64_t last_end_ms_;
    uint64_t frames_ = 0;
    First firsts_[size_t(InputEvent::kCount)];
    ReleaseFacts release_;
    std::string page_;
    int64_t page_ms_ = -1;
    Block longest_;
    bool input_reported_ = false;
    bool block_reported_ = false;
};

} // namespace aln::launcher
