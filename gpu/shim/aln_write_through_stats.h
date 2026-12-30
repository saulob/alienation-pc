// SPDX-License-Identifier: GPL-2.0-or-later
// Issue #13, Issue #5 and ALN-SRRNAQ indicators in every log, whatever the diagnostics: counted only on paths that are
// already slow (a write fault, a GPU data download, a write-through, a submission) and summarized in at most three lines a
// minute, plus the part of a minute still unreported when the window closes.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <string>
#include <vector>

namespace AlnWriteThroughStats {

struct Counters {
    std::atomic<std::uint64_t> write_faults{0}, downloads{0}, read_downloads{0}, download_waits{0}, blocked_waits{0},
        download_bytes{0}, download_ns{0}, write_throughs{0}, write_through_bytes{0}, write_through_ns{0},
        source_fallbacks{0}, other_fallbacks{0};
    // ALN-SRRNAQ: downloads counts every readback request, split by cause into read_downloads, write_fault_downloads
    // and invalidate_downloads. wait_ns is scheduler.Finish alone; each report resets wait_max_ns. blocked_waits counts
    // the waits that actually held the GPU command thread.
    std::atomic<std::uint64_t> write_fault_downloads{0}, invalidate_downloads{0}, wait_ns{0}, wait_max_ns{0},
        batched_waits{0}, full_overwrites{0}, full_overwrite_bytes{0}, early_submits{0}, early_submit_ns{0},
        early_submit_limited{0};
    // Issue #13. avoided_waits: write faults on pages whose GPU data was already back. shared_waits: waits for a copy under
    // way instead of a submission of their own. window_bytes: guest memory the readback requests looked at.
    // ahead_fallbacks: requests the readback-ahead copies could not serve. live_ranges is a level, the rest are totals.
    std::atomic<std::uint64_t> avoided_waits{0}, shared_waits{0}, window_bytes{0}, ahead_fallbacks{0}, deferred_writes{0},
        deferred_write_bytes{0}, captures{0}, captured_bytes{0}, landed_bytes{0}, superseded_bytes{0},
        captures_refused{0}, live_ranges{0};
    // src/effect_counts.h: own_pages_refused counts the requests the game's heap had no whole pages for.
    std::atomic<std::uint64_t> new_buffers{0}, new_buffer_bytes{0}, own_pages{0}, own_pages_extra{0}, own_pages_refused{0};
};

inline void NoteNewBuffer(Counters& c, std::uint64_t bytes) {
    c.new_buffers.fetch_add(1, std::memory_order_relaxed);
    c.new_buffer_bytes.fetch_add(bytes, std::memory_order_relaxed);
}

inline void NoteOwnPages(Counters& c, std::uint64_t extra, bool placed) {
    (placed ? c.own_pages : c.own_pages_refused).fetch_add(1, std::memory_order_relaxed);
    c.own_pages_extra.fetch_add(extra, std::memory_order_relaxed);
}

inline void AddWait(Counters& c, std::uint64_t ns) {
    c.wait_ns.fetch_add(ns, std::memory_order_relaxed);
    std::uint64_t max = c.wait_max_ns.load(std::memory_order_relaxed);
    while (ns > max && !c.wait_max_ns.compare_exchange_weak(max, ns, std::memory_order_relaxed)) {
    }
}

inline Counters counters;

struct Snapshot {
    std::uint64_t write_faults = 0, downloads = 0, read_downloads = 0, download_waits = 0, blocked_waits = 0,
                  download_bytes = 0, download_ns = 0, write_throughs = 0, write_through_bytes = 0,
                  write_through_ns = 0, source_fallbacks = 0, other_fallbacks = 0;
    std::uint64_t write_fault_downloads = 0, invalidate_downloads = 0, wait_ns = 0, batched_waits = 0,
                  full_overwrites = 0, full_overwrite_bytes = 0, early_submits = 0, early_submit_ns = 0,
                  early_submit_limited = 0;
    std::uint64_t avoided_waits = 0, shared_waits = 0, window_bytes = 0, ahead_fallbacks = 0, deferred_writes = 0,
                  deferred_write_bytes = 0, captures = 0, captured_bytes = 0, landed_bytes = 0, superseded_bytes = 0,
                  captures_refused = 0;
    std::uint64_t new_buffers = 0, new_buffer_bytes = 0, own_pages = 0, own_pages_extra = 0, own_pages_refused = 0;

    bool Empty() const {
        return write_faults == 0 && downloads == 0 && write_throughs == 0 && source_fallbacks == 0 &&
               other_fallbacks == 0;
    }

    bool ReadbacksEmpty() const {
        return downloads == 0 && download_waits == 0 && full_overwrites == 0 && early_submits == 0;
    }

    bool AheadEmpty() const {
        return avoided_waits == 0 && shared_waits == 0 && ahead_fallbacks == 0 && deferred_writes == 0 && captures == 0 &&
               new_buffers == 0 && own_pages == 0 && own_pages_refused == 0;
    }
};

inline Snapshot Take(const Counters& c) {
    const auto load = [](const std::atomic<std::uint64_t>& value) { return value.load(std::memory_order_relaxed); };
    return {load(c.write_faults),         load(c.downloads),            load(c.read_downloads),
            load(c.download_waits),       load(c.blocked_waits),         load(c.download_bytes),
            load(c.download_ns),          load(c.write_throughs),        load(c.write_through_bytes),
            load(c.write_through_ns),     load(c.source_fallbacks),      load(c.other_fallbacks),
            load(c.write_fault_downloads), load(c.invalidate_downloads), load(c.wait_ns),
            load(c.batched_waits),        load(c.full_overwrites),       load(c.full_overwrite_bytes),
            load(c.early_submits),        load(c.early_submit_ns),       load(c.early_submit_limited),
            load(c.avoided_waits),        load(c.shared_waits),          load(c.window_bytes),
            load(c.ahead_fallbacks),      load(c.deferred_writes),       load(c.deferred_write_bytes),
            load(c.captures),             load(c.captured_bytes),        load(c.landed_bytes),
            load(c.superseded_bytes),     load(c.captures_refused),      load(c.new_buffers),
            load(c.new_buffer_bytes),     load(c.own_pages),             load(c.own_pages_extra),
            load(c.own_pages_refused)};
}

inline Snapshot Since(const Snapshot& now, const Snapshot& before) {
    return {now.write_faults - before.write_faults,
            now.downloads - before.downloads,
            now.read_downloads - before.read_downloads,
            now.download_waits - before.download_waits,
            now.blocked_waits - before.blocked_waits,
            now.download_bytes - before.download_bytes,
            now.download_ns - before.download_ns,
            now.write_throughs - before.write_throughs,
            now.write_through_bytes - before.write_through_bytes,
            now.write_through_ns - before.write_through_ns,
            now.source_fallbacks - before.source_fallbacks,
            now.other_fallbacks - before.other_fallbacks,
            now.write_fault_downloads - before.write_fault_downloads,
            now.invalidate_downloads - before.invalidate_downloads,
            now.wait_ns - before.wait_ns,
            now.batched_waits - before.batched_waits,
            now.full_overwrites - before.full_overwrites,
            now.full_overwrite_bytes - before.full_overwrite_bytes,
            now.early_submits - before.early_submits,
            now.early_submit_ns - before.early_submit_ns,
            now.early_submit_limited - before.early_submit_limited,
            now.avoided_waits - before.avoided_waits,
            now.shared_waits - before.shared_waits,
            now.window_bytes - before.window_bytes,
            now.ahead_fallbacks - before.ahead_fallbacks,
            now.deferred_writes - before.deferred_writes,
            now.deferred_write_bytes - before.deferred_write_bytes,
            now.captures - before.captures,
            now.captured_bytes - before.captured_bytes,
            now.landed_bytes - before.landed_bytes,
            now.superseded_bytes - before.superseded_bytes,
            now.captures_refused - before.captures_refused,
            now.new_buffers - before.new_buffers,
            now.new_buffer_bytes - before.new_buffer_bytes,
            now.own_pages - before.own_pages,
            now.own_pages_extra - before.own_pages_extra,
            now.own_pages_refused - before.own_pages_refused};
}

/// Adds the time from construction to destruction to `total`.
class ScopedNs {
public:
    explicit ScopedNs(std::atomic<std::uint64_t>& total) : total_{total} {}
    ~ScopedNs() {
        total_.fetch_add(std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - start_)
                                           .count()),
                         std::memory_order_relaxed);
    }
    ScopedNs(const ScopedNs&) = delete;
    ScopedNs& operator=(const ScopedNs&) = delete;

private:
    std::atomic<std::uint64_t>& total_;
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

// Downloads after read faults and those that found GPU data (each waits for the GPU) tell write faults apart from
// readbacks.
inline std::string Line(bool enabled, bool window_closed, int seconds, const Snapshot& window, const Snapshot& session) {
    const auto u = [](std::uint64_t value) { return static_cast<unsigned long long>(value); };
    char text[768];
    std::snprintf(text, sizeof(text),
                  "GPU Write-Through %s, %slast %d s: %llu write faults, %llu GPU data downloads (%llu after reads, "
                  "%llu waited for the GPU, %.1f KiB, %.1f ms waiting), "
                  "%llu write-throughs (%.1f KiB, %.1f ms), %llu fallbacks (%llu GPU-modified source, %llu other); "
                  "session: %llu write faults, %llu GPU data downloads (%.1f ms waiting), %llu write-throughs "
                  "(%.1f KiB), %llu fallbacks",
                  enabled ? "ON" : "OFF", window_closed ? "window closed, " : "", seconds, u(window.write_faults),
                  u(window.downloads), u(window.read_downloads), u(window.download_waits),
                  window.download_bytes / 1024.0, window.download_ns / 1e6, u(window.write_throughs),
                  window.write_through_bytes / 1024.0,
                  window.write_through_ns / 1e6, u(window.source_fallbacks + window.other_fallbacks),
                  u(window.source_fallbacks), u(window.other_fallbacks), u(session.write_faults),
                  u(session.downloads), session.download_ns / 1e6, u(session.write_throughs),
                  session.write_through_bytes / 1024.0, u(session.source_fallbacks + session.other_fallbacks));
    return text;
}

// Readback requests by cause, the scheduler.Finish waits they caused and what avoided or shortened them.
inline std::string ReadbackLine(bool window_closed, int seconds, const Snapshot& window, std::uint64_t window_max_ns,
                                const Snapshot& session, std::uint64_t session_max_ns) {
    const auto u = [](std::uint64_t value) { return static_cast<unsigned long long>(value); };
    const double avg_ms = window.download_waits ? window.wait_ns / 1e6 / double(window.download_waits) : 0.0;
    const std::uint64_t empty = window.downloads > window.download_waits ? window.downloads - window.download_waits : 0;
    char text[1024];
    std::snprintf(text, sizeof(text),
                  "GPU buffer readbacks, %slast %d s: %llu requests (%llu write faults, %llu reads, %llu invalidations), "
                  "%llu GPU waits (%llu blocked, %.1f ms, max %.2f ms, avg %.2f ms), %.1f KiB, %llu without GPU data, "
                  "%llu batched, %llu full overwrites (%.1f KiB), %llu early submissions (%.1f ms submitting, %llu "
                  "guest submissions at the time budget); session: %llu requests, %llu GPU waits (%.1f ms, max %.2f "
                  "ms), %llu full overwrites, %llu early submissions (%.1f ms submitting)",
                  window_closed ? "window closed, " : "", seconds, u(window.downloads), u(window.write_fault_downloads),
                  u(window.read_downloads), u(window.invalidate_downloads), u(window.download_waits),
                  u(window.blocked_waits), window.wait_ns / 1e6, window_max_ns / 1e6, avg_ms, window.download_bytes / 1024.0,
                  u(empty), u(window.batched_waits), u(window.full_overwrites), window.full_overwrite_bytes / 1024.0,
                  u(window.early_submits), window.early_submit_ns / 1e6, u(window.early_submit_limited),
                  u(session.downloads), u(session.download_waits), session.wait_ns / 1e6, session_max_ns / 1e6,
                  u(session.full_overwrites), u(session.early_submits), session.early_submit_ns / 1e6);
    return text;
}

/// The ten seconds of a window that waited longest for the GPU.
struct WorstPeriod {
    std::uint64_t waits = 0, wait_ns = 0, faults = 0;
};

// What spared guest writes a wait for the GPU. The readback time per write fault beside the first minute's shows a cost
// that grows with the session.
inline std::string AheadLine(bool window_closed, int seconds, const Snapshot& window, const WorstPeriod& worst,
                             std::uint64_t live_ranges, double first_us_per_fault, const Snapshot& session) {
    const auto u = [](std::uint64_t value) { return static_cast<unsigned long long>(value); };
    const double us_per_fault = window.write_faults ? window.download_ns / 1e3 / double(window.write_faults) : 0.0;
    char text[1024];
    std::snprintf(text, sizeof(text),
                  "GPU readback-ahead, %slast %d s: %llu write faults without a wait, %llu waits for a copy under way, %llu "
                  "guest writes not waiting (%.1f KiB), %llu copies (%.1f KiB, %.1f KiB written back, %.1f KiB replaced by "
                  "the GPU, %llu refused), %llu fallbacks, %.1f KiB looked at, %llu ranges held; worst 10 s: %llu waits, %.1f "
                  "ms, %llu write faults; %.1f us per write fault (first minute %.1f us); session: %llu write faults "
                  "without a wait, %llu guest writes not waiting, %llu fallbacks",
                  window_closed ? "window closed, " : "", seconds, u(window.avoided_waits), u(window.shared_waits),
                  u(window.deferred_writes), window.deferred_write_bytes / 1024.0, u(window.captures),
                  window.captured_bytes / 1024.0, window.landed_bytes / 1024.0, window.superseded_bytes / 1024.0,
                  u(window.captures_refused), u(window.ahead_fallbacks), window.window_bytes / 1024.0, u(live_ranges),
                  u(worst.waits), worst.wait_ns / 1e6, u(worst.faults), us_per_fault, first_us_per_fault,
                  u(session.avoided_waits), u(session.deferred_writes), u(session.ahead_fallbacks));
    if (!window.new_buffers && !window.own_pages && !window.own_pages_refused) {
        return text;
    }
    char buffers[192];
    std::snprintf(buffers, sizeof(buffers),
                  "; new buffers: %llu filled without a wait (%.1f KiB), %llu counters on own pages (+%.1f KiB), %llu refused",
                  u(window.new_buffers), window.new_buffer_bytes / 1024.0, u(window.own_pages),
                  window.own_pages_extra / 1024.0, u(window.own_pages_refused));
    return std::string{text} + buffers;
}

inline constexpr int ReportSeconds = 60;
inline constexpr int PeriodSeconds = 10;

/// One report per ReportSeconds while something was counted; quiet windows print nothing. Final reports what is left
/// when the window closes, so a session shorter than a minute still has its lines.
class Reporter {
public:
    using Clock = std::chrono::steady_clock;

    std::vector<std::string> Poll(Clock::time_point now, bool enabled, Counters& source = counters) {
        if (!started_) {
            started_ = true;
            window_start_ = period_start_ = now;
            last_ = Take(source);
            period_ = {last_.download_waits, last_.wait_ns, last_.write_faults};
            source.wait_max_ns.store(0, std::memory_order_relaxed);
            return {};
        }
        if (now - period_start_ >= std::chrono::seconds(PeriodSeconds)) {
            EndPeriod(now, source);
        }
        if (now - window_start_ < std::chrono::seconds(ReportSeconds)) {
            return {};
        }
        return Report(now, enabled, false, source);
    }

    std::vector<std::string> Final(Clock::time_point now, bool enabled, Counters& source = counters) {
        if (!started_) {
            return {};
        }
        return Report(now, enabled, true, source);
    }

private:
    void EndPeriod(Clock::time_point now, const Counters& source) {
        const WorstPeriod at{source.download_waits.load(std::memory_order_relaxed),
                             source.wait_ns.load(std::memory_order_relaxed),
                             source.write_faults.load(std::memory_order_relaxed)};
        const WorstPeriod period{at.waits - period_.waits, at.wait_ns - period_.wait_ns, at.faults - period_.faults};
        if (period.wait_ns >= worst_.wait_ns) {
            worst_ = period;
        }
        period_ = at;
        period_start_ = now;
    }

    std::vector<std::string> Report(Clock::time_point now, bool enabled, bool window_closed, Counters& source) {
        EndPeriod(now, source);
        const int seconds = int(std::chrono::duration_cast<std::chrono::seconds>(now - window_start_).count());
        const Snapshot session = Take(source);
        const Snapshot window = Since(session, last_);
        const std::uint64_t window_max = source.wait_max_ns.exchange(0, std::memory_order_relaxed);
        session_max_ns_ = std::max(session_max_ns_, window_max);
        window_start_ = now;
        last_ = session;
        std::vector<std::string> lines;
        if (!window.Empty()) {
            lines.push_back(Line(enabled, window_closed, seconds, window, session));
        }
        if (!window.ReadbacksEmpty()) {
            lines.push_back(ReadbackLine(window_closed, seconds, window, window_max, session, session_max_ns_));
        }
        if (first_us_per_fault_ == 0.0 && window.write_faults) {
            first_us_per_fault_ = window.download_ns / 1e3 / double(window.write_faults);
        }
        if (!window.AheadEmpty()) {
            lines.push_back(AheadLine(window_closed, seconds, window, worst_,
                                      source.live_ranges.load(std::memory_order_relaxed), first_us_per_fault_, session));
        }
        worst_ = {};
        return lines;
    }

    bool started_ = false;
    Clock::time_point window_start_{};
    Snapshot last_{};
    std::uint64_t session_max_ns_ = 0;
    Clock::time_point period_start_{};
    WorstPeriod period_{}; ///< totals when the period began
    WorstPeriod worst_{};
    double first_us_per_fault_ = 0.0;
};

} // namespace AlnWriteThroughStats
