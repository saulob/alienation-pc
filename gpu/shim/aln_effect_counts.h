// SPDX-License-Identifier: GPL-2.0-or-later
// How many particles the game's GPU effects still have. The game keeps an effect while a count the GPU wrote is not zero,
// and reads that count straight from the buffer: on the PS4 the CPU and the GPU share the memory. Here the CPU sees only
// what the last download of that page left, so an effect whose last seen count was not zero never ends, and its compute
// work stays every frame until the level changes (Issue #13). The counts the game asks for are copied out at the end of
// each frame without waiting for the GPU, and the game gets the newest copy (src/effect_counts.c hooks its read).
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace AlnEffectCounts {

/// Frames the game has finished submitting (sceGnmSubmitDone).
inline std::atomic<std::uint64_t> frames_submitted{0};


/// The countdown an effect gets when it is seen in use; the game takes 1 off each frame and drops the effect at 0.
inline constexpr int Refresh = 4;
/// A copy this many frames after a read holds everything the game had asked the GPU for before that read: the
/// game can prepare a frame while the last one is submitted, a copy can miss work submitted as it is recorded, and one more.
inline constexpr std::uint64_t Cover = 3;
/// Frames without a read after which a count is a new effect's, in memory the game reused.
inline constexpr std::uint64_t Forget = 8;
/// A copy older than this many frames says nothing, and an effect without a newer one follows the guest's own value.
inline constexpr std::uint64_t Stale = 120;
/// An effect the guest's value keeps although the GPU has had no particles for this many frames is stuck.
inline constexpr std::uint64_t Stuck = 60;

struct Sample {
    std::uint64_t address = 0;
    std::uint32_t count = 0;
    bool from_gpu = false; ///< false: the GPU holds no newer data, the guest's own value counts
};

struct Totals {
    std::uint64_t reads = 0;       ///< effects asked about
    std::uint64_t empty = 0;       ///< of these, the newest copy says no particles
    std::uint64_t unknown = 0;     ///< of these, no copy yet
    std::uint64_t stuck = 0;       ///< of these, in use by the guest's value, empty for Stuck frames
    std::uint64_t kept = 0;        ///< of these, the count was zero, but the game or a parent effect started it again
    std::uint64_t held = 0;        ///< frames effects were kept until a copy confirmed the end
    std::uint64_t ended = 0;       ///< ends confirmed
    std::uint64_t ended_stuck = 0; ///< of these, effects the guest's value would have kept
    std::uint64_t gave_up = 0;     ///< no copy came: the guest's value decided
    std::uint64_t cut_short = 0;   ///< effects that ended with particles left on the GPU
    std::uint64_t samples = 0, sample_frames = 0; ///< copies that arrived and the frames they took in all
};

struct Answer {
    std::uint32_t count = 0; ///< for the game
    int countdown = 0;       ///< what the effect's countdown becomes; 0 leaves it
};

class Mirror {
public:
    /// The count for the effect at `address`; `countdown` is what is left of its Refresh frames, `guest_value` what the
    /// game would have read, and what it gets without `fix`. Guest thread, once a frame for each effect in use.
    Answer Read(std::uint64_t address, int countdown, std::uint32_t guest_value, std::uint64_t frame, bool fix) {
        std::scoped_lock lock{mutex_};
        Entry& e = entries_[address];
        if (e.reads == 0 || e.last_read + Forget < frame) {
            e = Entry{.start = frame, .refreshed = frame};
        }
        ++e.reads;
        e.last_read = frame;
        // One less than Refresh: since the last read the game added particles, or a count that was not zero kept it.
        if (countdown >= Refresh - 1) {
            e.refreshed = frame;
            totals_.kept += e.answered_zero;
        }

        const bool known = e.sampled && e.sample_frame + Stale >= frame; // a copy can be newer than `frame`
        const std::uint32_t count = !known ? 0 : e.from_gpu ? e.count : guest_value;
        ++totals_.reads;
        totals_.empty += known && count == 0;
        totals_.unknown += !known;
        totals_.stuck += guest_value != 0 && known && count == 0 && e.sample_frame - e.empty_since >= Stuck;

        e.answered_zero = (fix ? count : guest_value) == 0;
        if (!fix || count != 0) {
            return {fix ? count : guest_value};
        }
        if (countdown > 1) {
            return {}; // changes nothing yet
        }
        // The game drops the effect next frame. The newest copy can be older than its last particles, so it stays until a
        // copy that has them is empty.
        if (known && e.sample_frame >= e.refreshed + Cover) {
            ++totals_.ended;
            totals_.ended_stuck += guest_value != 0;
            return {};
        }
        if (e.refreshed + Stale < frame) {
            ++totals_.gave_up;
            return {guest_value};
        }
        ++totals_.held;
        return {0, 2}; // asked again next frame, and still below what a refresh by the game leaves
    }

    /// The addresses to copy at the end of this frame. GPU command thread.
    std::vector<std::uint64_t> Watched(std::uint64_t frame) {
        copied_.store(true, std::memory_order_relaxed);
        std::scoped_lock lock{mutex_};
        std::vector<std::uint64_t> addresses;
        for (auto it = entries_.begin(); it != entries_.end();) {
            // The guest thread can be a frame ahead of `frame`.
            if (const Entry& e = it->second; e.last_read + Forget < frame) {
                totals_.cut_short += e.sampled && e.from_gpu && e.count != 0;
                it = entries_.erase(it);
                continue;
            }
            addresses.push_back(it->first);
            ++it;
        }
        std::sort(addresses.begin(), addresses.end());
        return addresses;
    }

    /// Copies recorded at the end of frame `frame`, now finished. Any thread.
    void Publish(std::uint64_t frame, const std::vector<Sample>& samples, std::uint64_t now) {
        std::scoped_lock lock{mutex_};
        for (const Sample& sample : samples) {
            const auto it = entries_.find(sample.address);
            if (it == entries_.end() || frame < it->second.start || (it->second.sampled && frame < it->second.sample_frame)) {
                continue; // another effect's memory, or overtaken
            }
            Entry& e = it->second;
            if (e.last_read + Refresh < frame) {
                continue; // the game is done with the effect and about to free its memory
            }
            const bool empty = sample.from_gpu && sample.count == 0;
            if (!empty || !e.sampled || !e.from_gpu || e.count != 0) {
                e.empty_since = frame;
            }
            e.sampled = true;
            e.from_gpu = sample.from_gpu;
            e.count = sample.count;
            e.sample_frame = frame;
            ++totals_.samples;
            totals_.sample_frames += now > frame ? now - frame : 0;
        }
    }

    /// False where nothing copies the counts (the OpenGL renderer): the game keeps its own.
    bool Copied() const {
        return copied_.load(std::memory_order_relaxed);
    }

    Totals Take() {
        std::scoped_lock lock{mutex_};
        return totals_;
    }

private:
    struct Entry {
        std::uint64_t start = 0;     ///< frame of the first read of this effect
        std::uint64_t last_read = 0;
        std::uint64_t reads = 0;
        std::uint64_t refreshed = 0; ///< frame of the first read after the effect last got its full countdown
        std::uint64_t sample_frame = 0, empty_since = 0;
        std::uint32_t count = 0;
        bool sampled = false, from_gpu = false;
        bool answered_zero = false; ///< at the last read
    };
    std::atomic<bool> copied_{false};
    std::mutex mutex_;
    std::unordered_map<std::uint64_t, Entry> entries_;
    Totals totals_;
};

inline Mirror mirror;

/// The counters of other parts the report puts next to the effects.
struct Work {
    std::uint64_t frames = 0, dispatches = 0, gds_dispatches = 0, waits = 0, wait_ns = 0, gpu_busy_ns = 0;
};

inline std::string Line(bool fix, double seconds, const Totals& t, const Work& w) {
    const double frames = std::max<double>(1.0, double(w.frames));
    char text[1024];
    std::snprintf(text, sizeof(text),
                  "Effects, fix %s, last %.0f s: %.1f FPS; %.1f effects in use a frame, %.1f of them without particles on the "
                  "GPU, %.1f stuck (in use by the game's own value, empty for over a second), %.1f empty but started again by the game, "
                  "%.1f not copied yet; %llu ends confirmed "
                  "(%llu the game's own value would have kept, held for %llu frames in all, %llu without a copy), %llu ended "
                  "with particles left; copies took %.1f frames; "
                  "%.1f dispatches a frame (%.1f with GDS), %.1f GPU waits a frame (%.2f ms), GPU busy "
                  "%.2f ms a frame",
                  fix ? "ON" : "OFF", seconds, double(w.frames) / std::max(seconds, 0.001), double(t.reads) / frames,
                  double(t.empty) / frames, double(t.stuck) / frames, double(t.kept) / frames, double(t.unknown) / frames,
                  static_cast<unsigned long long>(t.ended), static_cast<unsigned long long>(t.ended_stuck),
                  static_cast<unsigned long long>(t.held), static_cast<unsigned long long>(t.gave_up),
                  static_cast<unsigned long long>(t.cut_short),
                  t.samples ? double(t.sample_frames) / double(t.samples) : 0.0, double(w.dispatches) / frames,
                  double(w.gds_dispatches) / frames, double(w.waits) / frames, double(w.wait_ns) / 1e6 / frames,
                  double(w.gpu_busy_ns) / 1e6 / frames);
    return text;
}

inline Totals Since(const Totals& now, const Totals& before) {
    return {now.reads - before.reads,
            now.empty - before.empty,
            now.unknown - before.unknown,
            now.stuck - before.stuck,
            now.kept - before.kept,
            now.held - before.held,
            now.ended - before.ended,
            now.ended_stuck - before.ended_stuck,
            now.gave_up - before.gave_up,
            now.cut_short - before.cut_short,
            now.samples - before.samples,
            now.sample_frames - before.sample_frames};
}

inline Work Since(const Work& now, const Work& before) {
    return {now.frames - before.frames, now.dispatches - before.dispatches, now.gds_dispatches - before.gds_dispatches,
            now.waits - before.waits, now.wait_ns - before.wait_ns, now.gpu_busy_ns - before.gpu_busy_ns};
}

} // namespace AlnEffectCounts
