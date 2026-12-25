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
#include <utility>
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

struct Sample {
    std::uint64_t address = 0;
    std::uint32_t count = 0;
    bool from_gpu = false; ///< false: the GPU holds no newer data, the guest's own value counts
};

struct Totals {
    std::uint64_t frames = 0;    ///< with an effect in use
    std::uint64_t reads = 0;     ///< effects asked about
    std::uint64_t empty = 0;     ///< of these, the newest copy says no particles
    std::uint64_t ended = 0;     ///< ends a copy confirmed
    std::uint64_t gave_up = 0;   ///< no copy came: the guest's value decided
    std::uint64_t cut_short = 0; ///< effects that ended with particles left on the GPU
};

struct Answer {
    std::uint32_t count = 0; ///< for the game
    int countdown = 0;       ///< what the effect's countdown becomes; 0 leaves it
};

class Mirror {
public:
    /// The count for the effect at `address`; `countdown` is what is left of its Refresh frames, `guest_value` what the
    /// game would have read. Guest thread, once a frame for each effect in use.
    Answer Read(std::uint64_t address, int countdown, std::uint32_t guest_value, std::uint64_t frame) {
        std::scoped_lock lock{mutex_};
        const auto [it, added] = entries_.try_emplace(address);
        Entry& e = it->second;
        if (added || e.last_read + Forget < frame) {
            e = Entry{.start = frame, .refreshed = frame};
        }
        e.last_read = frame;
        // One less than Refresh: since the last read the game added particles, or a count that was not zero kept it.
        if (countdown >= Refresh - 1) {
            e.refreshed = frame;
        }

        const bool known = e.sampled && e.sample_frame + Stale >= frame; // a copy can be newer than `frame`
        const std::uint32_t count = !known ? 0 : e.from_gpu ? e.count : guest_value;
        totals_.frames += totals_.reads == 0 || frame != last_frame_;
        last_frame_ = frame;
        ++totals_.reads;
        totals_.empty += known && count == 0;
        if (count != 0) {
            return {count};
        }
        if (countdown > 1) {
            return {}; // changes nothing yet
        }
        // The game drops the effect next frame. The newest copy can be older than its last particles, so it stays until a
        // copy that has them is empty.
        if (known && e.sample_frame >= e.refreshed + Cover) {
            ++totals_.ended;
            return {};
        }
        if (e.refreshed + Stale < frame) {
            ++totals_.gave_up;
            return {guest_value};
        }
        return {0, 2}; // asked again next frame, and still below what a refresh by the game leaves
    }

    /// The addresses to copy at the end of this frame. GPU command thread.
    std::vector<std::uint64_t> Watched(std::uint64_t frame) {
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
    void Publish(std::uint64_t frame, const std::vector<Sample>& samples) {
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
            e.sampled = true;
            e.from_gpu = sample.from_gpu;
            e.count = sample.count;
            e.sample_frame = frame;
        }
    }

    /// What was counted since the last call.
    Totals Take() {
        std::scoped_lock lock{mutex_};
        return std::exchange(totals_, {});
    }

private:
    struct Entry {
        std::uint64_t start = 0;     ///< frame of the first read of this effect
        std::uint64_t last_read = 0;
        std::uint64_t refreshed = 0; ///< frame of the first read after the effect last got its full countdown
        std::uint64_t sample_frame = 0;
        std::uint32_t count = 0;
        bool sampled = false, from_gpu = false;
    };
    std::mutex mutex_;
    std::unordered_map<std::uint64_t, Entry> entries_;
    Totals totals_;
    std::uint64_t last_frame_ = 0;
};

inline Mirror mirror;

inline std::string Line(double seconds, const Totals& t) {
    const double frames = std::max<double>(1.0, double(t.frames));
    char text[256];
    std::snprintf(text, sizeof(text),
                  "Effects, last %.0f s: %.1f in use a frame, %.1f of them without particles; %llu ended, %llu more without a "
                  "count from the GPU, %llu with particles left",
                  seconds, double(t.reads) / frames, double(t.empty) / frames, static_cast<unsigned long long>(t.ended),
                  static_cast<unsigned long long>(t.gave_up), static_cast<unsigned long long>(t.cut_short));
    return text;
}

} // namespace AlnEffectCounts
