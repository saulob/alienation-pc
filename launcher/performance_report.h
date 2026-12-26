#pragma once

// The performance section of a bug report: which of a run's incidents (gpu/shim/aln_perf_monitor.h) it holds whole, which
// as one line, in a bounded size.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aln {

inline constexpr char kPerformanceReportBegin[] = "PERFORMANCE REPORT BEGIN";
inline constexpr char kPerformanceReportEnd[] = "PERFORMANCE REPORT END";
inline constexpr size_t kPerformanceReportBytes = 24 * 1024;
inline constexpr size_t kMostIncidentBlocks = 300;
inline constexpr size_t kMostSideLines = 60;

struct IncidentBlock {
    std::vector<std::string> lines;
    bool severe = false, complete = false;
    double seconds = 0, worst_ms = 0;

    // The text after `marker` in the block's first line that has it.
    std::string_view After(std::string_view marker) const {
        for (const std::string& line : lines) {
            const size_t at = line.find(marker);
            if (at != std::string::npos) return std::string_view(line).substr(at + marker.size());
        }
        return {};
    }

    // When, how long, the worst frame and the likely cause, in one line.
    std::string Summary() const {
        const std::string_view first = lines.size() > 1 ? lines[1] : lines.front();
        std::string line(first.substr(0, first.find("; target ")));
        if (const size_t at = line.find(" (monotonic "); at != std::string::npos) line.erase(at, line.find(')', at) + 1 - at);
        if (const size_t at = line.find(", submissions "); at != std::string::npos) line.resize(at);
        if (line.size() > 160) line.resize(160);
        if (seconds > 0) line += "; " + Tenths(seconds) + " s degraded";
        if (worst_ms > 0) line += ", worst frame " + Tenths(worst_ms) + " ms";
        std::string_view cause = After(" likely cause: ");
        cause = cause.substr(0, std::min(cause.find(" ("), size_t(100)));
        if (!cause.empty()) line += "; likely cause: " + std::string(cause);
        return line + (complete ? "" : " [block cut off]");
    }

    static std::string Tenths(double value) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.1f", value);
        return text;
    }
};

class PerformanceReport {
public:
    void OneLine(std::string_view line) { Side(one_line_, line, one_line_dropped_); }
    void Note(std::string_view line) { Side(side_, line, side_dropped_); }
    void Aggregated(std::string_view line) { Side(aggregated_, line, aggregated_dropped_); }
    void Totals(std::string_view line) {
        totals_.emplace_back(line);
        if (totals_.size() > 4) totals_.erase(totals_.begin());
    }
    void SoFar(std::string_view line) { so_far_ = line; }

    // The least important incident gives way when the log holds more than can be kept; it stays as one line.
    void Keep(IncidentBlock block) {
        block.severe = block.lines.size() > 1 && block.lines[1].find(": severe") != std::string::npos;
        block.seconds = Number(block.After(" result: "));
        block.worst_ms = Number(block.After("worst frame "));
        blocks_.push_back(std::move(block));
        if (blocks_.size() <= kMostIncidentBlocks) return;
        const double worst = WorstFrame();
        const auto least = std::min_element(blocks_.begin(), blocks_.end(), [&](const IncidentBlock& a, const IncidentBlock& b) {
            const bool a_worst = a.worst_ms >= worst, b_worst = b.worst_ms >= worst;
            if (a_worst != b_worst) return b_worst;
            return a.severe != b.severe ? !a.severe : a.seconds < b.seconds;
        });
        Side(one_line_, least->Summary(), one_line_dropped_);
        blocks_.erase(least);
    }

    std::string Text() const {
        if (blocks_.empty() && one_line_.empty() && side_.empty() && totals_.empty() && aggregated_.empty()) return {};
        // A run that ended without its totals line (a crash) still has the last periodic one.
        std::vector<std::string> totals = totals_;
        if (totals.empty() && !so_far_.empty()) totals.push_back(so_far_);
        const std::string head = std::string(kPerformanceReportBegin) + "\n";
        const std::string end = std::string(kPerformanceReportEnd) + "\n";
        size_t used = head.size() + end.size() + 200;
        for (const std::string& t : totals) used += t.size() + 1;
        for (const std::string& g : aggregated_) used += g.size() + 1;
        // By importance: the worst frame of the run, the first and the last incident, then severe and long ones.
        const double worst = WorstFrame();
        std::vector<size_t> order(blocks_.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            const auto has_worst = [&](size_t i) { return worst > 0 && blocks_[i].worst_ms >= worst; };
            if (has_worst(a) != has_worst(b)) return has_worst(a);
            const auto edge = [&](size_t i) { return i == 0 || i + 1 == blocks_.size(); };
            if (edge(a) != edge(b)) return edge(a);
            if (blocks_[a].severe != blocks_[b].severe) return blocks_[a].severe;
            return blocks_[a].seconds > blocks_[b].seconds;
        });
        const auto bytes_of = [&](size_t i) {
            size_t bytes = 0;
            for (const std::string& line : blocks_[i].lines) bytes += line.size() + 1;
            return bytes;
        };
        // The most important incident whole, then a line for each of the others, then more of them whole.
        const size_t line_budget = kPerformanceReportBytes - 400, whole_budget = kPerformanceReportBytes * 3 / 4;
        std::vector<bool> whole(blocks_.size());
        std::vector<std::string> summary(blocks_.size());
        for (size_t n = 0; n < order.size(); ++n) {
            const size_t i = order[n];
            if (const size_t bytes = bytes_of(i); n == 0 && used + bytes <= whole_budget) {
                whole[i] = true;
                used += bytes;
                continue;
            }
            std::string line = blocks_[i].Summary() + "\n";
            if (used + line.size() > line_budget) continue;
            used += line.size();
            summary[i] = std::move(line);
        }
        for (const size_t i : order) {
            const size_t bytes = bytes_of(i);
            if (whole[i] || used - summary[i].size() + bytes > whole_budget) continue;
            used += bytes - summary[i].size();
            whole[i] = true;
        }
        std::string body;
        size_t summarized = 0, unlisted = 0;
        for (size_t i = 0; i < blocks_.size(); ++i) {
            if (whole[i]) {
                for (const std::string& line : blocks_[i].lines) body += line + "\n";
                if (!blocks_[i].complete) body += "(this incident's block was cut off: the game stopped while writing it)\n";
                continue;
            }
            body += summary[i];
            ++(summary[i].empty() ? unlisted : summarized);
        }
        std::string side;
        size_t side_unlisted = 0;
        for (const std::vector<std::string>* lines : {&one_line_, &side_}) {
            for (auto it = lines->rbegin(); it != lines->rend(); ++it) {
                if (used + it->size() + 1 > kPerformanceReportBytes - 200) {
                    ++side_unlisted;
                    continue;
                }
                side.insert(0, *it + "\n");
                used += it->size() + 1;
            }
        }
        std::string out = head;
        for (const std::string& t : totals) out += t + "\n";
        for (const std::string& g : aggregated_) out += g + "\n";
        if (aggregated_dropped_) out += "performance: " + std::to_string(aggregated_dropped_) + " older aggregated lines left out\n";
        out += "performance: " + std::to_string(blocks_.size()) + " incident blocks in the log, " +
               std::to_string(blocks_.size() - summarized - unlisted) + " shown whole, " + std::to_string(summarized) +
               " as one line, " + std::to_string(unlisted) + " not listed; " +
               std::to_string(side_unlisted + one_line_dropped_ + side_dropped_) +
               " older one-line records (stutters, transitions, later incidents) left out\n";
        return out + body + side + end;
    }

private:
    void Side(std::vector<std::string>& lines, std::string_view line, uint64_t& dropped) {
        lines.emplace_back(line);
        if (lines.size() > kMostSideLines) {
            lines.erase(lines.begin());
            ++dropped;
        }
    }

    // `text` ends where its line does, so there is always a terminator behind it.
    static double Number(std::string_view text) { return text.empty() ? 0 : std::atof(text.data()); }

    double WorstFrame() const {
        double worst = 0;
        for (const IncidentBlock& b : blocks_) worst = std::max(worst, b.worst_ms);
        return worst;
    }

    std::vector<IncidentBlock> blocks_;
    std::vector<std::string> one_line_, side_, totals_, aggregated_;
    std::string so_far_;
    uint64_t one_line_dropped_ = 0, side_dropped_ = 0, aggregated_dropped_ = 0;
};

} // namespace aln
