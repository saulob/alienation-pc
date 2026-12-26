// SPDX-License-Identifier: GPL-2.0-or-later
// ALN-GNXP8B: visual-effects counters for a line a minute, a bounded event history in guest frames, the Visual
// Diagnostics session with its captures and final summary. Free of Vulkan and of guest memory: only identifiers,
// sizes and outcomes are kept.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <map>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#include "aln_visual_timeline.h"

namespace AlnVisualDiag {

enum class Count : unsigned {
    GdsDispatches,
    GdsIndirectDispatches,
    GdsFills,
    GdsCopiesIn,
    GdsCopiesOut,
    GdsStoreReads,
    IndirectDraws,
    IndirectDrawsGpuArgs,
    IndirectDispatches,
    DispatchArgsCopies, ///< GPU-written dispatch arguments copied to guest memory
    DispatchArgsEmpty,    ///< of these, lists without a particle: the game gives their buffers back
    DispatchArgsReplaced, ///< of these, dropped because the game wrote the memory first
    DispatchArgsLate,     ///< of these, landed after more frames than the game waits for them
    ReplacedMetadataClears, ///< dispatches the renderer did itself
    ReplacedImageCopies,
    ReplacedImageClears,
    MetadataReused, ///< dispatches that wrote where a released surface had its metadata
    FeedbackLoopPasses,
    FeedbackLoopGeneral,
    PartialPageChecks,
    OnePageChecks,
    RewrittenChecks,
    // Texture recheck outcomes (Discrepancy).
    MissedInvalidations,
    StaleNoUpload,
    ChangedAfterUpload,
    ChangeAlreadyUploaded,
    ChangeAmbiguous,
    PendingGpuUpdates,
    UnchangedReuploads,
    SessionPasses,
    SessionClearPasses,
    SessionFeedbackPasses,
    SessionGeneralPasses,
    CapturesRequested,
    GuestFrames,
    Submissions,
    DroppedEvents,
    Num
};

using Counters = std::array<std::atomic<std::uint64_t>, std::size_t(Count::Num)>;
using Snapshot = std::array<std::uint64_t, std::size_t(Count::Num)>;

inline Counters counters{};
/// A confirmed stale finding or a general-layout feedback loop requests one automatic detailed capture. Read and
/// cleared by Session::AutoCapture.
inline std::atomic<std::uint64_t> capture_stale_hint{0};

inline void Add(Count count, std::uint64_t n = 1, Counters& c = counters) {
    c[std::size_t(count)].fetch_add(n, std::memory_order_relaxed);
}

inline Snapshot Take(const Counters& c = counters) {
    Snapshot s{};
    for (std::size_t i = 0; i < s.size(); ++i) {
        s[i] = c[i].load(std::memory_order_relaxed);
    }
    return s;
}

inline Snapshot Since(const Snapshot& now, const Snapshot& before) {
    Snapshot s{};
    for (std::size_t i = 0; i < s.size(); ++i) {
        s[i] = now[i] - before[i];
    }
    return s;
}

inline std::uint64_t Get(const Snapshot& s, Count count) {
    return s[std::size_t(count)];
}

inline unsigned long long U(std::uint64_t v) {
    return static_cast<unsigned long long>(v);
}

/// The largest values since the last minute line.
struct Peaks {
    std::atomic<std::uint64_t> args_frames{0}; ///< guest frames until copied dispatch arguments landed
    std::atomic<std::uint64_t> args_known{0};  ///< particle lists dispatched lately
};

inline Peaks peaks{};

inline void Raise(std::atomic<std::uint64_t>& peak, std::uint64_t value) {
    std::uint64_t seen = peak.load(std::memory_order_relaxed);
    while (seen < value && !peak.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
    }
}

inline std::uint64_t GuestFrame() {
    return counters[std::size_t(Count::GuestFrames)].load(std::memory_order_relaxed);
}

/// The game hides an effect whose thread group count does not come back within this many frames.
inline constexpr std::uint64_t ArgsFramesInTime = 4;

/// What one finished copy of dispatch arguments gave back to the game.
struct ArgsReturn {
    std::uint64_t written = 0;
    std::uint64_t empty = 0;

    void Note(const void* args) {
        std::uint32_t groups;
        std::memcpy(&groups, args, sizeof(groups));
        ++written;
        empty += groups == 0;
    }

    void Report(std::uint64_t copies, std::uint64_t frames, Counters& c = counters, Peaks& p = peaks) const {
        Add(Count::DispatchArgsEmpty, empty, c);
        Add(Count::DispatchArgsReplaced, copies - written, c);
        Add(Count::DispatchArgsLate, frames > ArgsFramesInTime ? copies : 0, c);
        Raise(p.args_frames, frames);
    }
};

// Compute shaders that bind the GDS buffer, by use. Keys are kept for the session; a full table counts the rest apart.
class ShaderTally {
public:
    static constexpr std::size_t Slots = 256;
    static constexpr std::size_t Probes = 16;

    void Note(std::uint64_t hash) noexcept {
        if (hash == 0) {
            hash = ~0ull;
        }
        for (std::size_t i = 0; i < Probes; ++i) {
            Slot& slot = slots_[(hash + i) % Slots];
            std::uint64_t key = slot.key.load(std::memory_order_acquire);
            if (key == 0 && slot.key.compare_exchange_strong(key, hash, std::memory_order_acq_rel)) {
                key = hash;
            }
            if (key == hash) {
                slot.uses.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
        untracked_.fetch_add(1, std::memory_order_relaxed);
    }

    struct Entry {
        std::uint64_t hash;
        std::uint64_t uses;
    };

    // Uses since `previous` (indexed like the slots, updated), most used first.
    std::vector<Entry> TopSince(std::array<std::uint64_t, Slots>& previous, std::size_t most) const {
        std::vector<Entry> out;
        for (std::size_t i = 0; i < Slots; ++i) {
            const std::uint64_t key = slots_[i].key.load(std::memory_order_acquire);
            const std::uint64_t uses = slots_[i].uses.load(std::memory_order_relaxed);
            if (key != 0 && uses > previous[i]) {
                out.push_back({key, uses - previous[i]});
            }
            previous[i] = uses;
        }
        std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
            return a.uses != b.uses ? a.uses > b.uses : a.hash < b.hash;
        });
        if (out.size() > most) {
            out.resize(most);
        }
        return out;
    }

    std::uint64_t Keys() const noexcept {
        std::uint64_t n = 0;
        for (const Slot& slot : slots_) n += slot.key.load(std::memory_order_relaxed) != 0;
        return n;
    }

    std::uint64_t Untracked() const noexcept {
        return untracked_.load(std::memory_order_relaxed);
    }

private:
    struct Slot {
        std::atomic<std::uint64_t> key{0};
        std::atomic<std::uint64_t> uses{0};
    };
    std::array<Slot, Slots> slots_{};
    std::atomic<std::uint64_t> untracked_{0};
};

inline ShaderTally gds_shaders;

enum class Kind : std::uint8_t {
    GdsDispatch,      ///< a: cs hash, b: groups (0 for indirect), c: indirect args address
    GdsFill,          ///< a: GDS byte offset, b: bytes, c: value
    GdsCopyIn,        ///< a: GDS byte offset, b: bytes, c: source address
    GdsCopyOut,       ///< a: GDS byte offset, b: bytes, c: destination address
    GdsStoreRead,     ///< a: GDS dword index, c: destination address
    IndirectDraw,     ///< a: vs hash, b: ps hash, c: args address; detail bit 0: GPU-written args, bit 1: count buffer
    IndirectDispatch, ///< a: cs hash, c: args address; detail bit 0: GPU-written args
    TextureCheck,     ///< a: image address, b: bytes | image uid << 32, c: PackImage; detail: CheckDetail
    Pass,             ///< a: color 0 address, b: PackImage of color 0, c: depth address; detail: PassFlags
    BufferWrite,      ///< a: shader hash, b: address, c: size; a buffer bound for writing (session only)
    FrameEnd,         ///< a: the guest frame that ended; detail 1: a blank flip
    PassShaders,      ///< a: vs hash, b: ps hash, c: color 0 address; the first draw of a pass state (follows its Pass)
};
inline constexpr int KindCount = 12;

enum class Check : std::uint8_t { PartialPage, OnePage, Rewritten };
enum PassFlags : std::uint8_t { PassFeedbackLoop = 1, PassGeneralLayout = 2, PassClear = 4, PassColors = 0xF0 };

// What a texture recheck found. Only StaleNoUpload and ChangedAfterUpload show that the GPU held older bytes than the
// guest at a use; MissedInvalidation is a write next to the image caught before its use.
enum class Discrepancy : std::uint8_t {
    Unchanged,
    MissedInvalidation,
    StaleNoUpload,
    ChangedAfterUpload,
    ChangeAlreadyUploaded,
    ChangeAmbiguous,
    PendingGpuUpdate,
    UnchangedReupload,
    Count
};

inline const char* DiscrepancyName(Discrepancy d) {
    switch (d) {
    case Discrepancy::Unchanged: return "unchanged";
    case Discrepancy::MissedInvalidation: return "missed invalidation caught before use";
    case Discrepancy::StaleNoUpload: return "stale: changed with no upload since the last check";
    case Discrepancy::ChangedAfterUpload: return "stale: changed after its last upload";
    case Discrepancy::ChangeAlreadyUploaded: return "normal change, already uploaded";
    case Discrepancy::ChangeAmbiguous: return "changed, uploaded in between (content not compared)";
    case Discrepancy::PendingGpuUpdate: return "pending GPU-side update";
    case Discrepancy::UnchangedReupload: return "upload of unchanged content";
    case Discrepancy::Count: break;
    }
    return "?";
}

inline bool IsStale(Discrepancy d) {
    return d == Discrepancy::StaleNoUpload || d == Discrepancy::ChangedAfterUpload;
}

// The rewritten-table check: the bytes changed since the last check with nothing pending. `uploaded_hash_known` is
// only true while a session hashes small uploads.
inline Discrepancy ClassifyRewrite(bool changed, bool gpu_dirty, bool uploaded_since, bool uploaded_hash_known,
                                   bool equals_uploaded) {
    if (gpu_dirty) return Discrepancy::PendingGpuUpdate;
    if (!changed) return Discrepancy::Unchanged;
    if (!uploaded_since) return Discrepancy::StaleNoUpload;
    if (!uploaded_hash_known) return Discrepancy::ChangeAmbiguous;
    return equals_uploaded ? Discrepancy::ChangeAlreadyUploaded : Discrepancy::ChangedAfterUpload;
}

inline constexpr Count DiscrepancyCount(Discrepancy d) {
    switch (d) {
    case Discrepancy::MissedInvalidation: return Count::MissedInvalidations;
    case Discrepancy::StaleNoUpload: return Count::StaleNoUpload;
    case Discrepancy::ChangedAfterUpload: return Count::ChangedAfterUpload;
    case Discrepancy::ChangeAlreadyUploaded: return Count::ChangeAlreadyUploaded;
    case Discrepancy::ChangeAmbiguous: return Count::ChangeAmbiguous;
    case Discrepancy::PendingGpuUpdate: return Count::PendingGpuUpdates;
    case Discrepancy::UnchangedReupload: return Count::UnchangedReuploads;
    default: return Count::Num;
    }
}

inline constexpr std::uint64_t PackImage(std::uint32_t format, std::uint32_t width, std::uint32_t height) {
    return std::uint64_t(format & 0xFFFF) | std::uint64_t(std::min(width, 0xFFFFu)) << 16 |
           std::uint64_t(std::min(height, 0xFFFFu)) << 32;
}

inline constexpr std::uint8_t CheckDetail(Check check, Discrepancy d) {
    return std::uint8_t(std::uint8_t(check) << 4 | std::uint8_t(d));
}

struct Event {
    std::uint64_t seq = 0; ///< position in the history, from 1
    std::uint64_t submit = 0;
    std::uint64_t frame = 0; ///< the guest frame in progress when it was recorded
    std::uint64_t a = 0, b = 0, c = 0;
    Kind kind{};
    std::uint8_t detail = 0;
};

// Kept whatever the detailed ring holds: texture findings, feedback loops in the general layout and frame ends.
inline bool Important(Kind kind, std::uint8_t detail) {
    if (kind == Kind::TextureCheck) return Discrepancy(detail & 0x0F) != Discrepancy::Unchanged;
    if (kind == Kind::Pass) return (detail & PassGeneralLayout) != 0;
    return kind == Kind::FrameEnd;
}

// What one guest frame did, counted as its events are recorded: it survives the detailed history being overwritten.
struct FrameSummary {
    enum class Detail : std::uint8_t { Full, Partial, SummaryOnly, Incomplete, Unavailable, BeforeSession };
    std::uint64_t frame = 0, first_submit = 0, last_submit = 0, submits = 0;
    std::uint64_t first_seq = 0, last_seq = 0;
    std::array<std::uint64_t, KindCount> kinds{};
    std::array<std::uint64_t, KindCount> budget_dropped{};
    std::array<std::uint64_t, std::size_t(Discrepancy::Count)> findings{};
    std::uint64_t clears = 0, feedback = 0, general = 0;
    bool ended = false, blank = false;
    Detail detail = Detail::Unavailable;

    std::uint64_t BudgetDropped() const {
        std::uint64_t n = 0;
        for (std::uint64_t v : budget_dropped) n += v;
        return n;
    }
};

inline const char* DetailName(FrameSummary::Detail d) {
    switch (d) {
    case FrameSummary::Detail::Full: return "full";
    case FrameSummary::Detail::Partial: return "partial";
    case FrameSummary::Detail::SummaryOnly: return "summary";
    case FrameSummary::Detail::Incomplete: return "incomplete";
    case FrameSummary::Detail::Unavailable: return "unavailable";
    case FrameSummary::Detail::BeforeSession: return "before-diagnostics";
    }
    return "?";
}

// Lock-free event rings. A writer claims its slot with a compare-and-swap, so two writers never fill one slot together;
// a writer that finds its slot still being written, or already reused, drops its event (counted). While a session runs
// the detailed ring is a larger allocation, freed once no writer uses it any more; each frame may only take a share of
// it, so one busy frame cannot evict the frames before it.
class History {
public:
    static constexpr std::size_t Capacity = 8192;        ///< always present
    static constexpr std::size_t SessionCapacity = 131072; ///< while a session runs
    static constexpr std::size_t ImportantCapacity = 16384;
    static constexpr std::size_t SummaryFrames = 128;
    static constexpr std::size_t FrameShareDivisor = 40;  ///< a frame takes at most capacity / 40 ordinary events
    static constexpr std::uint64_t Busy = 1ull << 63;

    struct Slot {
        std::atomic<std::uint64_t> seq{0}, frame_submit{0}, a{0}, b{0}, c{0};
        std::atomic<std::uint32_t> kind_detail{0};
    };

    History() : base_(Capacity) {}
    ~History() {
        Shrink();
    }
    History(const History&) = delete;
    History& operator=(const History&) = delete;

    void Record(Kind kind, std::uint8_t detail, std::uint64_t a, std::uint64_t b = 0, std::uint64_t c = 0) noexcept {
        const std::uint64_t frame = frame_.load(std::memory_order_relaxed);
        const std::uint64_t submit = submit_.load(std::memory_order_relaxed);
        FrameSlot& summary = frames_[frame % SummaryFrames];
        const bool important = Important(kind, detail);
        Storage* storage = Acquire(current_);
        if (!storage) return;
        // An event over its frame's share takes no sequence number, so it cannot push older frames out of the ring.
        if (!important && summary.detailed.fetch_add(1, std::memory_order_relaxed) >= storage->capacity / FrameShareDivisor) {
            Release(storage);
            Count(summary, kind, detail, 0);
            summary.budget_dropped[std::size_t(kind)].fetch_add(1, std::memory_order_relaxed);
            budget_dropped_[std::size_t(kind)].fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const std::uint64_t seq = head_.fetch_add(1, std::memory_order_relaxed) + 1;
        Count(summary, kind, detail, seq);
        if (important) Publish(important_, seq, frame, submit, kind, detail, a, b, c);
        Write(*storage, seq, frame, submit, kind, detail, a, b, c);
        Release(storage);
    }

    std::uint64_t Head() const noexcept {
        return head_.load(std::memory_order_acquire);
    }
    std::uint64_t Submit() const noexcept {
        return submit_.load(std::memory_order_relaxed);
    }
    std::uint64_t Frame() const noexcept {
        return frame_.load(std::memory_order_acquire);
    }
    std::uint64_t Dropped() const noexcept {
        return dropped_.load(std::memory_order_relaxed);
    }
    std::array<std::uint64_t, KindCount> BudgetDropped() const noexcept {
        std::array<std::uint64_t, KindCount> out{};
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = budget_dropped_[i].load(std::memory_order_relaxed);
        return out;
    }
    std::size_t DetailCapacity() const noexcept {
        Storage* s = Acquire(current_);
        if (!s) {
            return 0;
        }
        const std::size_t capacity = s->capacity;
        Release(s);
        return capacity;
    }
    /// Bytes the rings hold now.
    std::size_t Bytes() const noexcept {
        std::size_t bytes = sizeof(*this) + base_.capacity * sizeof(Slot);
        std::lock_guard lock{grow_mutex_};
        if (large_) bytes += sizeof(Storage) + large_->capacity * sizeof(Slot);
        if (important_store_) bytes += sizeof(Storage) + important_store_->capacity * sizeof(Slot);
        return bytes;
    }

    /// Ends the current guest submission: returns its index, which its events carry.
    std::uint64_t NextSubmit() noexcept {
        const std::uint64_t submit = submit_.fetch_add(1, std::memory_order_relaxed);
        FrameSlot& slot = frames_[frame_.load(std::memory_order_relaxed) % SummaryFrames];
        if (slot.submits.fetch_add(1, std::memory_order_relaxed) == 0) slot.first_submit.store(submit, std::memory_order_relaxed);
        slot.last_submit.store(submit, std::memory_order_relaxed);
        return submit;
    }

    /// GPU command thread, at a guest flip: ends the guest frame in progress and returns its index.
    std::uint64_t EndFrame(bool blank) noexcept {
        const std::uint64_t frame = frame_.load(std::memory_order_relaxed);
        Record(Kind::FrameEnd, blank ? 1 : 0, frame);
        FrameSlot& slot = frames_[frame % SummaryFrames];
        slot.blank.store(blank, std::memory_order_relaxed);
        slot.ended.store(true, std::memory_order_release);
        Begin(frames_[(frame + 1) % SummaryFrames], frame + 1);
        return frame_.fetch_add(1, std::memory_order_acq_rel);
    }

    /// While a session runs: the larger detailed ring and the ring of important events. Writers in flight finish in
    /// whichever ring they took; what the old ring held is carried over.
    void Grow() {
        std::lock_guard lock{grow_mutex_};
        if (large_) return;
        large_ = std::make_unique<Storage>(SessionCapacity);
        important_store_ = std::make_unique<Storage>(ImportantCapacity);
        for (const Event& e : ReadStorage(base_, 0)) {
            Write(*large_, e.seq, e.frame, e.submit, e.kind, e.detail, e.a, e.b, e.c);
        }
        important_.store(important_store_.get(), std::memory_order_release);
        current_.store(large_.get(), std::memory_order_release);
        session_from_.store(Frame(), std::memory_order_release);
    }

    // The first frame recorded with the session's history; earlier frames had only the small idle one.
    std::uint64_t SessionFrom() const noexcept { return session_from_.load(std::memory_order_acquire); }

    /// Back to the permanent ring; the session rings are freed once no writer or reader uses them.
    void Shrink() {
        std::unique_ptr<Storage> large, important;
        {
            // No Acquire can pass the pointer switch: one that did already holds a user, one that follows sees base_.
            std::lock_guard acquire{acquire_mutex_};
            std::lock_guard lock{grow_mutex_};
            if (!large_) return;
            current_.store(&base_, std::memory_order_release);
            important_.store(nullptr, std::memory_order_release);
            session_from_.store(0, std::memory_order_release);
            large = std::move(large_);
            important = std::move(important_store_);
        }
        // Writers in flight may still publish; they no longer take the old rings, and Release needs no lock.
        for (Storage* s : {large.get(), important.get()}) {
            while (s->users.load(std::memory_order_acquire) != 0) std::this_thread::yield();
        }
    }

    // Events still held whose frame is at least `first_frame`, in order, important ones included.
    std::vector<Event> Read(std::uint64_t first_frame) const {
        std::vector<Event> out;
        if (Storage* s = Acquire(current_)) {
            out = ReadStorage(*s, first_frame);
            Release(s);
        }
        if (Storage* s = Acquire(important_)) {
            for (const Event& e : ReadStorage(*s, first_frame)) out.push_back(e);
            Release(s);
            std::sort(out.begin(), out.end(), [](const Event& x, const Event& y) { return x.seq < y.seq; });
            out.erase(std::unique(out.begin(), out.end(), [](const Event& x, const Event& y) { return x.seq == y.seq; }),
                      out.end());
        }
        return out;
    }

    /// The oldest sequence number the detailed ring can still hold.
    std::uint64_t OldestDetailed() const noexcept {
        const std::uint64_t head = Head();
        const std::size_t capacity = DetailCapacity();
        return head > capacity ? head - capacity + 1 : 1;
    }

    // Frame summaries of [from, to); a frame whose slot was reused since is Unavailable.
    std::vector<FrameSummary> Summaries(std::uint64_t from, std::uint64_t to) const {
        std::vector<FrameSummary> out;
        const std::uint64_t current = Frame();
        if (to > current + 1) to = current + 1;
        if (to > from && to - from > SummaryFrames) from = to - SummaryFrames;
        const std::uint64_t oldest = OldestDetailed();
        for (std::uint64_t f = from; f < to; ++f) {
            const FrameSlot& slot = frames_[f % SummaryFrames];
            FrameSummary s;
            s.frame = f;
            if (slot.frame.load(std::memory_order_acquire) != f) {
                out.push_back(s);
                continue;
            }
            s.ended = slot.ended.load(std::memory_order_acquire);
            s.blank = slot.blank.load(std::memory_order_relaxed);
            s.submits = slot.submits.load(std::memory_order_relaxed);
            s.first_submit = slot.first_submit.load(std::memory_order_relaxed);
            s.last_submit = slot.last_submit.load(std::memory_order_relaxed);
            s.first_seq = slot.first_seq.load(std::memory_order_relaxed);
            s.last_seq = slot.last_seq.load(std::memory_order_relaxed);
            for (std::size_t i = 0; i < KindCount; ++i) {
                s.kinds[i] = slot.kinds[i].load(std::memory_order_relaxed);
                s.budget_dropped[i] = slot.budget_dropped[i].load(std::memory_order_relaxed);
            }
            for (std::size_t i = 0; i < s.findings.size(); ++i) s.findings[i] = slot.findings[i].load(std::memory_order_relaxed);
            s.clears = slot.clears.load(std::memory_order_relaxed);
            s.feedback = slot.feedback.load(std::memory_order_relaxed);
            s.general = slot.general.load(std::memory_order_relaxed);
            if (s.ended && f < SessionFrom()) {
                s.detail = FrameSummary::Detail::BeforeSession;
            } else if (!s.ended) {
                s.detail = FrameSummary::Detail::Incomplete;
            } else if (s.last_seq == 0 || s.last_seq < oldest) {
                s.detail = FrameSummary::Detail::SummaryOnly;
            } else if (s.first_seq < oldest || s.BudgetDropped() != 0) {
                s.detail = FrameSummary::Detail::Partial;
            } else {
                s.detail = FrameSummary::Detail::Full;
            }
            out.push_back(s);
        }
        return out;
    }

private:
    struct Storage {
        explicit Storage(std::size_t n) : capacity(n), slots(new Slot[n]) {}
        std::size_t capacity;
        std::unique_ptr<Slot[]> slots;
        std::atomic<int> users{0};
    };

    struct FrameSlot {
        std::atomic<std::uint64_t> frame{0}, first_submit{0}, last_submit{0}, submits{0}, first_seq{0}, last_seq{0};
        std::atomic<std::uint64_t> detailed{0}, clears{0}, feedback{0}, general{0};
        std::array<std::atomic<std::uint64_t>, KindCount> kinds{}, budget_dropped{};
        std::array<std::atomic<std::uint64_t>, std::size_t(Discrepancy::Count)> findings{};
        std::atomic<bool> ended{false}, blank{false};
    };

    static void Begin(FrameSlot& slot, std::uint64_t frame) noexcept {
        slot.ended.store(false, std::memory_order_relaxed);
        slot.blank.store(false, std::memory_order_relaxed);
        for (auto* v : {&slot.first_submit, &slot.last_submit, &slot.submits, &slot.first_seq, &slot.last_seq,
                        &slot.detailed, &slot.clears, &slot.feedback, &slot.general}) {
            v->store(0, std::memory_order_relaxed);
        }
        for (auto& v : slot.kinds) v.store(0, std::memory_order_relaxed);
        for (auto& v : slot.budget_dropped) v.store(0, std::memory_order_relaxed);
        for (auto& v : slot.findings) v.store(0, std::memory_order_relaxed);
        slot.frame.store(frame, std::memory_order_release);
    }

    static void Count(FrameSlot& slot, Kind kind, std::uint8_t detail, std::uint64_t seq) noexcept {
        slot.kinds[std::size_t(kind)].fetch_add(1, std::memory_order_relaxed);
        std::uint64_t first = 0;
        slot.first_seq.compare_exchange_strong(first, seq, std::memory_order_relaxed);
        std::uint64_t last = slot.last_seq.load(std::memory_order_relaxed);
        while (last < seq && !slot.last_seq.compare_exchange_weak(last, seq, std::memory_order_relaxed)) {
        }
        if (kind == Kind::Pass) {
            if (detail & PassClear) slot.clears.fetch_add(1, std::memory_order_relaxed);
            if (detail & PassFeedbackLoop) slot.feedback.fetch_add(1, std::memory_order_relaxed);
            if (detail & PassGeneralLayout) slot.general.fetch_add(1, std::memory_order_relaxed);
        } else if (kind == Kind::TextureCheck) {
            slot.findings[std::size_t(detail & 0x0F) % slot.findings.size()].fetch_add(1, std::memory_order_relaxed);
        }
    }

    Storage* Acquire(const std::atomic<Storage*>& which) const noexcept {
        std::lock_guard lock{acquire_mutex_};
        Storage* s = which.load(std::memory_order_acquire);
        if (s) {
            s->users.fetch_add(1, std::memory_order_acq_rel);
        }
        return s;
    }
    static void Release(Storage* s) noexcept {
        s->users.fetch_sub(1, std::memory_order_release);
    }

    void Publish(const std::atomic<Storage*>& which, std::uint64_t seq, std::uint64_t frame, std::uint64_t submit, Kind kind,
                 std::uint8_t detail, std::uint64_t a, std::uint64_t b, std::uint64_t c) noexcept {
        if (Storage* s = Acquire(which)) {
            Write(*s, seq, frame, submit, kind, detail, a, b, c);
            Release(s);
        }
    }

    void Write(Storage& storage, std::uint64_t seq, std::uint64_t frame, std::uint64_t submit, Kind kind,
               std::uint8_t detail, std::uint64_t a, std::uint64_t b, std::uint64_t c) noexcept {
        Slot& slot = storage.slots[seq % storage.capacity];
        std::uint64_t held = slot.seq.load(std::memory_order_acquire);
        if ((held & Busy) || held >= seq || !slot.seq.compare_exchange_strong(held, seq | Busy, std::memory_order_acq_rel)) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        slot.frame_submit.store((frame & 0xFFFFFFFFull) << 32 | (submit & 0xFFFFFFFFull), std::memory_order_relaxed);
        slot.a.store(a, std::memory_order_relaxed);
        slot.b.store(b, std::memory_order_relaxed);
        slot.c.store(c, std::memory_order_relaxed);
        slot.kind_detail.store(std::uint32_t(kind) | std::uint32_t(detail) << 8, std::memory_order_relaxed);
        slot.seq.store(seq, std::memory_order_release);
    }

    std::vector<Event> ReadStorage(const Storage& storage, std::uint64_t first_frame) const {
        const std::uint64_t head = Head();
        const std::uint64_t first = head > storage.capacity ? head - storage.capacity + 1 : 1;
        const std::uint32_t frame_high = std::uint32_t(Frame() >> 32);
        std::vector<Event> out;
        for (std::uint64_t seq = first; seq <= head; ++seq) {
            const Slot& slot = storage.slots[seq % storage.capacity];
            if (slot.seq.load(std::memory_order_acquire) != seq) continue;
            Event e;
            e.seq = seq;
            const std::uint64_t fs = slot.frame_submit.load(std::memory_order_relaxed);
            e.frame = std::uint64_t(frame_high) << 32 | (fs >> 32);
            e.submit = fs & 0xFFFFFFFFull;
            e.a = slot.a.load(std::memory_order_relaxed);
            e.b = slot.b.load(std::memory_order_relaxed);
            e.c = slot.c.load(std::memory_order_relaxed);
            const std::uint32_t kd = slot.kind_detail.load(std::memory_order_relaxed);
            e.kind = Kind(kd & 0xFF);
            e.detail = std::uint8_t(kd >> 8);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (slot.seq.load(std::memory_order_relaxed) == seq && e.frame >= first_frame) out.push_back(e);
        }
        return out;
    }

    Storage base_;
    std::atomic<Storage*> current_{&base_};
    std::atomic<Storage*> important_{nullptr};
    std::unique_ptr<Storage> large_, important_store_;
    mutable std::mutex acquire_mutex_;
    mutable std::mutex grow_mutex_;
    std::array<FrameSlot, SummaryFrames> frames_{};
    std::array<std::atomic<std::uint64_t>, KindCount> budget_dropped_{};
    std::atomic<std::uint64_t> session_from_{0};
    std::atomic<std::uint64_t> head_{0};
    std::atomic<std::uint64_t> submit_{0};
    std::atomic<std::uint64_t> frame_{0};
    std::atomic<std::uint64_t> dropped_{0};
};

inline History history;

// ---------------------------------------------------------------------------------------------------------------
// The session timeline (aln_visual_timeline.h) in the run's log: session begin and end, a checkpoint every 10 s and
// anomalies as they are found. Threads that find anomalies only fill a bounded queue; the present thread writes the
// lines once a frame, as it writes the minute lines.

namespace Timeline = AlnVisualTimeline;

enum class AnomalyKind : std::uint8_t {
    StaleNoUpload,
    StaleAfterUpload,
    MissedInvalidation,
    FeedbackGeneral,
    HistoryDropped,
    QueueFull,
    CaptureIncomplete,
    GpuError,
};

inline const char* AnomalyName(AnomalyKind k) {
    switch (k) {
    case AnomalyKind::StaleNoUpload: return "stale-texture";
    case AnomalyKind::StaleAfterUpload: return "texture-changed-after-upload";
    case AnomalyKind::MissedInvalidation: return "missed-invalidation";
    case AnomalyKind::FeedbackGeneral: return "feedback-loop-general";
    case AnomalyKind::HistoryDropped: return "history-dropped";
    case AnomalyKind::QueueFull: return "timeline-queue-full";
    case AnomalyKind::CaptureIncomplete: return "capture-incomplete";
    case AnomalyKind::GpuError: return "gpu-error";
    }
    return "?";
}

inline Timeline::Confidence AnomalyConfidence(AnomalyKind k) {
    switch (k) {
    case AnomalyKind::StaleNoUpload:
    case AnomalyKind::StaleAfterUpload: return Timeline::Confidence::Confirmed;
    case AnomalyKind::MissedInvalidation: return Timeline::Confidence::Recovered;
    case AnomalyKind::HistoryDropped:
    case AnomalyKind::QueueFull: return Timeline::Confidence::Omission;
    case AnomalyKind::GpuError: return Timeline::Confidence::Error;
    default: return Timeline::Confidence::Unusual;
    }
}

// Cumulative wait counters of the caller; Timeline::Unknown where it has none.
struct Waits {
    std::uint64_t readback = Timeline::Unknown, readback_ns = 0, present = Timeline::Unknown, present_ns = 0;
};

class Recorder {
public:
    using Clock = std::chrono::steady_clock;
    using LogFn = void (*)(const char* line);
    static constexpr std::size_t QueueItems = 1024;
    // A recovered finding (a missed invalidation caught before use) is a line of its own from its third time.
    static constexpr std::uint64_t RecoveredRepeats = 3;
    static constexpr std::size_t UpdatesPerCheckpoint = 32;

    struct Options {
        std::chrono::milliseconds checkpoint{Timeline::CheckpointSeconds * 1000};
    };

    Recorder() = default;
    explicit Recorder(Options options) : options_(options) {}
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    void SetLog(LogFn log) { log_ = log; }
    bool Active() const noexcept { return on_.load(std::memory_order_acquire); }
    // A session runs, or its end record is still to be written.
    bool Busy() const noexcept { return busy_.load(std::memory_order_acquire); }

    void Start(std::uint64_t session, std::uint64_t frame, std::uint64_t submit, Clock::time_point now,
               const Snapshot& snapshot, std::uint64_t shaders_seen, std::uint64_t textures_seen,
               std::uint64_t history_dropped, std::uint64_t over_share) {
        {
            std::lock_guard state{state_mutex_};
            session_ = session;
            session_id_.store(session, std::memory_order_relaxed);
            start_ns_.store(Ns(now), std::memory_order_relaxed);
            seen_ns_.store(Ns(now), std::memory_order_relaxed);
            next_due_ns_.store(Ns(now) + options_.checkpoint.count() * 1000000ll, std::memory_order_relaxed);
            last_ns_ = Ns(now);
            last_ = snapshot;
            last_frame_ = frame;
            last_shaders_ = shaders_seen;
            last_textures_ = textures_seen;
            last_dropped_ = history_dropped;
            last_over_ = over_share;
            last_waits_ = {};
        }
        Item item{};
        item.type = Item::Start;
        item.session = session;
        item.frame = frame;
        item.submit = submit;
        item.a = std::uint64_t(std::chrono::duration_cast<std::chrono::seconds>(
                                   std::chrono::system_clock::now().time_since_epoch())
                                   .count());
        std::lock_guard lock{queue_mutex_};
        if (queue_.capacity() < QueueItems) queue_.reserve(QueueItems);
        queue_.push_back(item);
        queued_.store(queue_.size(), std::memory_order_release);
        busy_.store(true, std::memory_order_release);
        on_.store(true, std::memory_order_release);
    }

    // Present thread, once a frame: a checkpoint is queued when one is due; nothing is formatted or written here.
    void Tick(Clock::time_point now, const Counters& c, std::uint64_t frame, std::uint64_t shaders_seen,
              std::uint64_t textures_seen, std::uint64_t history_dropped, std::uint64_t over_share,
              const Waits& waits = {}) {
        if (!busy_.load(std::memory_order_acquire)) return;
        const long long ns = Ns(now);
        if (on_.load(std::memory_order_acquire)) {
            seen_ns_.store(ns, std::memory_order_relaxed);
            if (ns >= next_due_ns_.load(std::memory_order_relaxed)) {
                std::unique_lock state{state_mutex_, std::try_to_lock};
                const long long due = next_due_ns_.load(std::memory_order_relaxed);
                if (state && on_.load(std::memory_order_acquire) && ns >= due) {
                    const long long step = options_.checkpoint.count() * 1000000ll;
                    next_due_ns_.store(ns - due > step ? ns + step : due + step, std::memory_order_relaxed);
                    PushCheckpoint(ns, c, frame, shaders_seen, textures_seen, history_dropped, over_share, waits);
                }
            }
        }
    }

    // The monitor's thread, every 50 ms: the lines are written there, never on the present thread.
    void DrainIfQueued() {
        if (queued_.load(std::memory_order_acquire) != 0 || (busy_.load(std::memory_order_acquire) && !Active())) Drain();
    }

    // The last, shorter interval and the end record, written at the next Drain.
    void Stop(Clock::time_point now, bool game_closed, std::uint64_t captures, const Counters& c, std::uint64_t frame,
              std::uint64_t shaders_seen, std::uint64_t textures_seen, std::uint64_t history_dropped,
              std::uint64_t over_share, const Waits& waits = {}) {
        std::lock_guard state{state_mutex_};
        if (!on_.load(std::memory_order_acquire)) return;
        const long long ns = Ns(now);
        if (ns > last_ns_) PushCheckpoint(ns, c, frame, shaders_seen, textures_seen, history_dropped, over_share, waits);
        Item item{};
        item.type = Item::End;
        item.session = session_;
        item.ms = Elapsed(ns);
        item.frame = frame;
        item.a = game_closed;
        item.b = captures;
        std::lock_guard lock{queue_mutex_};
        on_.store(false, std::memory_order_release);
        PushLocked(item, true);
    }

    void Texture(Discrepancy d, Check check, std::uint64_t address, std::uint64_t bytes, std::uint64_t uid,
                 std::uint64_t image, std::uint64_t frame, std::uint64_t submit,
                 const std::array<std::uint64_t, 3>& shaders) {
        if (!on_.load(std::memory_order_acquire)) return;
        AnomalyKind kind;
        switch (d) {
        case Discrepancy::StaleNoUpload: kind = AnomalyKind::StaleNoUpload; break;
        case Discrepancy::ChangedAfterUpload: kind = AnomalyKind::StaleAfterUpload; break;
        case Discrepancy::MissedInvalidation: kind = AnomalyKind::MissedInvalidation; break;
        default: return;
        }
        Item item{};
        item.type = Item::Anomaly;
        item.kind = kind;
        item.check = std::uint8_t(check);
        item.a = address;
        item.b = uid;
        item.c = image;
        item.d = bytes;
        item.frame = frame;
        item.submit = submit;
        item.shaders = shaders;
        Push(item);
    }

    void Feedback(std::uint64_t color, std::uint64_t image, std::uint64_t frame, std::uint64_t submit) {
        if (!on_.load(std::memory_order_acquire)) return;
        Item item{};
        item.type = Item::Anomaly;
        item.kind = AnomalyKind::FeedbackGeneral;
        item.a = color;
        item.c = image;
        item.frame = frame;
        item.submit = submit;
        Push(item);
    }

    void Note(AnomalyKind kind, std::string_view what, std::uint64_t frame, std::uint64_t submit) {
        if (!on_.load(std::memory_order_acquire)) return;
        Item item{};
        item.type = Item::Anomaly;
        item.kind = kind;
        item.frame = frame;
        item.submit = submit;
        const std::size_t n = std::min(what.size(), sizeof(item.text) - 1);
        std::copy_n(what.data(), n, item.text);
        Push(item);
    }

    // Writes what is queued from the caller's thread: the monitor's thread, game close, device loss.
    void Drain() {
        std::lock_guard writing{write_mutex_};
        std::vector<Item> batch;
        {
            std::lock_guard lock{queue_mutex_};
            batch.swap(queue_);
            queued_.store(0, std::memory_order_release);
            if (on_.load(std::memory_order_acquire)) queue_.reserve(QueueItems);
        }
        for (const Item& item : batch) Apply(item);
        std::lock_guard lock{queue_mutex_};
        stats_.items += batch.size();
        if (!on_.load(std::memory_order_acquire) && queue_.empty()) {
            std::vector<Item>().swap(queue_);
            anomalies_ = {};
            written_counts_ = {};
            busy_.store(false, std::memory_order_release);
        }
    }

    struct Stats {
        std::uint64_t items = 0, lost = 0, lines = 0;
    };
    Stats GetStats() const {
        std::lock_guard lock{queue_mutex_};
        Stats s = stats_;
        s.lines = lines_.load(std::memory_order_relaxed);
        return s;
    }
    std::size_t QueueCapacity() const {
        std::lock_guard lock{queue_mutex_};
        return queue_.capacity();
    }
    static constexpr std::size_t ItemBytes();

private:
    struct Item {
        enum Type : std::uint8_t { Start, Checkpoint, Anomaly, End } type;
        AnomalyKind kind;
        std::uint8_t check;
        std::uint64_t session, ms, frame, submit, a, b, c, d, count;
        std::array<std::uint64_t, 3> shaders;
        Timeline::Checkpoint cp;
        char text[96];
    };

    static long long Ns(Clock::time_point t) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
    }
    std::uint64_t Elapsed(long long ns) const {
        const long long start = start_ns_.load(std::memory_order_relaxed);
        return ns > start ? std::uint64_t((ns - start) / 1000000) : 0;
    }

    void Push(Item item) {
        std::lock_guard lock{queue_mutex_};
        PushLocked(item, false);
    }

    // The end record always goes in; anything else past the bound is counted and reported with the next checkpoint.
    void PushLocked(Item& item, bool always) {
        if (item.type == Item::Anomaly) {
            item.session = session_id_.load(std::memory_order_relaxed);
            // The present thread's last frame time: no clock read on the threads that find anomalies.
            item.ms = Elapsed(seen_ns_.load(std::memory_order_relaxed));
            item.count = item.count ? item.count : 1;
        }
        if (!always && queue_.size() >= QueueItems) {
            ++lost_;
            ++stats_.lost;
            return;
        }
        queue_.push_back(item);
        queued_.store(queue_.size(), std::memory_order_release);
    }

    static std::uint64_t Delta(std::uint64_t now, std::uint64_t before) { return now - std::min(now, before); }

    void PushCheckpoint(long long ns, const Counters& counters, std::uint64_t frame, std::uint64_t shaders_seen,
                        std::uint64_t textures_seen, std::uint64_t history_dropped, std::uint64_t over_share,
                        const Waits& waits) {
        const Snapshot now = Take(counters);
        const Snapshot d = Since(now, last_);
        Item item{};
        item.type = Item::Checkpoint;
        item.session = session_;
        Timeline::Checkpoint& cp = item.cp;
        cp[Timeline::T0] = Elapsed(last_ns_);
        cp[Timeline::T1] = Elapsed(ns);
        cp[Timeline::F0] = last_frame_;
        cp[Timeline::F1] = frame > last_frame_ ? frame - 1 : last_frame_;
        cp[Timeline::Done] = Get(d, Count::GuestFrames);
        cp[Timeline::Submissions] = Get(d, Count::Submissions);
        cp[Timeline::Passes] = Get(d, Count::SessionPasses);
        cp[Timeline::Clears] = Get(d, Count::SessionClearPasses);
        cp[Timeline::Feedback] = Get(d, Count::FeedbackLoopPasses);
        cp[Timeline::FeedbackGeneral] = Get(d, Count::FeedbackLoopGeneral);
        cp[Timeline::GdsDispatches] = Get(d, Count::GdsDispatches);
        cp[Timeline::GdsIndirect] = Get(d, Count::GdsIndirectDispatches);
        cp[Timeline::Fills] = Get(d, Count::GdsFills);
        cp[Timeline::CopiesIn] = Get(d, Count::GdsCopiesIn);
        cp[Timeline::CopiesOut] = Get(d, Count::GdsCopiesOut);
        cp[Timeline::IndirectDraws] = Get(d, Count::IndirectDraws);
        cp[Timeline::GpuArgs] = Get(d, Count::IndirectDrawsGpuArgs);
        cp[Timeline::IndirectDispatches] = Get(d, Count::IndirectDispatches);
        cp[Timeline::Checks] = Get(d, Count::PartialPageChecks) + Get(d, Count::OnePageChecks) + Get(d, Count::RewrittenChecks);
        cp[Timeline::Missed] = Get(d, Count::MissedInvalidations);
        cp[Timeline::Stale] = Get(d, Count::StaleNoUpload);
        cp[Timeline::ChangedAfterUpload] = Get(d, Count::ChangedAfterUpload);
        cp[Timeline::Uploaded] = Get(d, Count::ChangeAlreadyUploaded);
        cp[Timeline::NotCompared] = Get(d, Count::ChangeAmbiguous);
        cp[Timeline::Pending] = Get(d, Count::PendingGpuUpdates);
        cp[Timeline::Reuploads] = Get(d, Count::UnchangedReuploads);
        cp[Timeline::NewShaders] = Delta(shaders_seen, last_shaders_);
        cp[Timeline::NewTextures] = Delta(textures_seen, last_textures_);
        const auto wait_pair = [&](std::uint64_t n, std::uint64_t ns_now, std::uint64_t last_n, std::uint64_t last_ns,
                                   Timeline::Field count, Timeline::Field ms) {
            const bool known = n != Timeline::Unknown && last_n != Timeline::Unknown;
            cp[count] = known ? Delta(n, last_n) : Timeline::Unknown;
            cp[ms] = known ? Delta(ns_now, last_ns) / 1000000 : Timeline::Unknown;
        };
        wait_pair(waits.readback, waits.readback_ns, last_waits_.readback, last_waits_.readback_ns,
                  Timeline::ReadbackWaits, Timeline::ReadbackWaitMs);
        wait_pair(waits.present, waits.present_ns, last_waits_.present, last_waits_.present_ns, Timeline::PresentWaits,
                  Timeline::PresentWaitMs);
        cp[Timeline::OverShare] = Delta(over_share, last_over_);
        cp[Timeline::Dropped] = Delta(history_dropped, last_dropped_);
        cp[Timeline::Merged] = 1;
        last_ = now;
        last_ns_ = ns;
        last_frame_ = std::max(frame, last_frame_);
        last_shaders_ = shaders_seen;
        last_textures_ = textures_seen;
        last_dropped_ = history_dropped;
        last_over_ = over_share;
        last_waits_ = waits;
        std::lock_guard lock{queue_mutex_};
        PushLocked(item, true);
        if (cp[Timeline::Dropped] != 0) {
            Item dropped{};
            dropped.type = Item::Anomaly;
            dropped.kind = AnomalyKind::HistoryDropped;
            dropped.frame = frame;
            dropped.count = cp[Timeline::Dropped];
            PushLocked(dropped, true);
        }
        if (lost_ != 0) {
            Item lost{};
            lost.type = Item::Anomaly;
            lost.kind = AnomalyKind::QueueFull;
            lost.frame = frame;
            lost.count = lost_;
            lost_ = 0;
            PushLocked(lost, true);
        }
    }

    void Write(const std::string& line) {
        lines_.fetch_add(1, std::memory_order_relaxed);
        if (log_) {
            log_(line.c_str());
            return;
        }
        const std::string text = line + "\n";
        std::fwrite(text.data(), 1, text.size(), stdout);
        std::fflush(stdout);
    }

    void Apply(const Item& item) {
        const std::string id = "S" + std::to_string(item.session);
        switch (item.type) {
        case Item::Start: {
            anomalies_ = {};
            written_counts_ = {};
            char wall[40] = "unknown";
            const std::time_t t = std::time_t(item.a);
            if (const std::tm* utc = std::gmtime(&t)) std::strftime(wall, sizeof(wall), "%Y-%m-%dT%H:%M:%SZ", utc);
            Write(std::string(Timeline::SessionBeginPrefix) + id + " t=0.0 wall=" + wall + " f=" + std::to_string(item.frame) +
                  " sub=" + std::to_string(item.submit) + " every=" + std::to_string(options_.checkpoint.count() / 1000) +
                  "s v=" + std::to_string(Timeline::Version));
            break;
        }
        case Item::Checkpoint:
            Write(Timeline::CheckpointLine(item.session, item.cp));
            WriteUpdates(item.session, UpdatesPerCheckpoint);
            break;
        case Item::Anomaly: AddAnomaly(item); break;
        case Item::End:
            WriteUpdates(item.session, ~std::size_t(0));
            Write(std::string(Timeline::SessionEndPrefix) + id + " t=" + Timeline::Seconds(item.ms) +
                  " f=" + std::to_string(item.frame) + " reason=" + (item.a ? "closed" : "off") +
                  " captures=" + std::to_string(item.b));
            break;
        }
    }

    static std::string HexText(std::uint64_t v) {
        char text[24];
        std::snprintf(text, sizeof(text), "%#llx", static_cast<unsigned long long>(v));
        return text;
    }

    std::string Detail(const Item& item) const {
        char text[Timeline::MostDetailBytes];
        switch (item.kind) {
        case AnomalyKind::StaleNoUpload:
        case AnomalyKind::StaleAfterUpload:
        case AnomalyKind::MissedInvalidation: {
            static constexpr const char* checks[] = {"partial-page", "one-page", "rewritten-table"};
            const int n = std::snprintf(text, sizeof(text), "uid=%llu fmt=%u size=%ux%u bytes=%llu check=%s",
                                        static_cast<unsigned long long>(item.b), unsigned(item.c & 0xFFFF),
                                        unsigned((item.c >> 16) & 0xFFFF), unsigned((item.c >> 32) & 0xFFFF),
                                        static_cast<unsigned long long>(item.d & 0xFFFFFFFFull), checks[item.check % 3]);
            std::string out(text, std::size_t(std::clamp(n, 0, int(sizeof(text)) - 1)));
            std::string shaders;
            for (std::uint64_t sh : item.shaders)
                if (sh) shaders += (shaders.empty() ? "" : ",") + HexText(sh);
            if (!shaders.empty()) out += " shaders=" + shaders + " (bound when found)";
            // The same address under another image identity: the guest recreated or reused the memory.
            const std::string prefix = HexText(item.a) + "/";
            for (const auto& other : anomalies_) {
                if (other.key.starts_with(prefix) && other.key != prefix + std::to_string(item.b)) {
                    out += " address-also-uid=" + other.key.substr(prefix.size());
                    break;
                }
            }
            return out;
        }
        case AnomalyKind::FeedbackGeneral:
            std::snprintf(text, sizeof(text), "fmt=%u size=%ux%u", unsigned(item.c & 0xFFFF),
                          unsigned((item.c >> 16) & 0xFFFF), unsigned((item.c >> 32) & 0xFFFF));
            return text;
        case AnomalyKind::HistoryDropped: return "events dropped while their history slot was written";
        case AnomalyKind::QueueFull: return "timeline records dropped: more anomalies than the queue holds a frame";
        default: return std::string(item.text);
        }
    }

    static std::string Key(std::uint64_t session, const Timeline::Anomaly& a) {
        return std::to_string(session) + " " + a.kind + " " + a.key;
    }

    void AddAnomaly(const Item& item) {
        std::string kind = AnomalyName(item.kind), key;
        switch (item.kind) {
        case AnomalyKind::StaleNoUpload:
        case AnomalyKind::StaleAfterUpload:
        case AnomalyKind::MissedInvalidation: key = HexText(item.a) + "/" + std::to_string(item.b); break;
        case AnomalyKind::FeedbackGeneral: key = HexText(item.a); break;
        case AnomalyKind::GpuError:
        case AnomalyKind::CaptureIncomplete:
            key = item.text[0] ? std::string(item.text, std::strcspn(item.text, " ")) : "-";
            break;
        default: key = "-"; break;
        }
        const auto find = [&](const std::string& k) -> Timeline::Anomaly* {
            for (auto& a : anomalies_)
                if (a.kind == kind && a.key == k) return &a;
            return nullptr;
        };
        Timeline::Anomaly* a = find(key);
        if (!a && anomalies_.size() >= Timeline::MostAnomalyKeys) {
            key = "other";
            a = find(key);
        }
        if (!a) {
            Timeline::Anomaly fresh;
            fresh.kind = kind;
            fresh.key = key;
            fresh.confidence = AnomalyConfidence(item.kind);
            fresh.first_ms = fresh.last_ms = item.ms;
            fresh.f0 = fresh.f1 = item.frame;
            fresh.submit = item.submit;
            fresh.detail = key == "other" ? "more keys than the timeline keeps" : Detail(item);
            if (fresh.detail.size() > Timeline::MostDetailBytes) fresh.detail.resize(Timeline::MostDetailBytes);
            anomalies_.push_back(std::move(fresh));
            a = &anomalies_.back();
        }
        a->count += item.count;
        a->last_ms = std::max(a->last_ms, item.ms);
        a->f0 = std::min(a->f0, item.frame);
        a->f1 = std::max(a->f1, item.frame);
        const std::string k = Key(item.session, *a);
        const bool recovered = a->confidence == Timeline::Confidence::Recovered;
        // First occurrence at once; repeats wait for the next checkpoint, so an anomaly of every frame is one line
        // every 10 s.
        if (!written_counts_.contains(k) && (!recovered || a->count >= RecoveredRepeats)) {
            Write(Timeline::AnomalyLine(item.session, *a));
            written_counts_[k] = a->count;
        }
    }

    void WriteUpdates(std::uint64_t session, std::size_t most) {
        std::size_t n = 0;
        for (const Timeline::Anomaly& a : anomalies_) {
            if (n >= most) break;
            const std::string k = Key(session, a);
            const auto written = written_counts_.find(k);
            if (written == written_counts_.end()) {
                if (a.confidence == Timeline::Confidence::Recovered && a.count < RecoveredRepeats) continue;
            } else if (written->second == a.count) {
                continue;
            }
            Write(Timeline::AnomalyLine(session, a));
            written_counts_[k] = a.count;
            ++n;
        }
    }

    Options options_;
    LogFn log_ = nullptr;

    // Producer side.
    std::mutex state_mutex_;
    std::uint64_t session_ = 0, last_frame_ = 0, last_shaders_ = 0, last_textures_ = 0, last_dropped_ = 0, last_over_ = 0;
    Waits last_waits_;
    long long last_ns_ = 0;
    std::atomic<long long> start_ns_{0}, seen_ns_{0}, next_due_ns_{0};
    Snapshot last_{};
    std::atomic<bool> on_{false}, busy_{false};
    std::atomic<std::uint64_t> session_id_{0};
    std::atomic<std::size_t> queued_{0};
    std::atomic<std::uint64_t> lines_{0};

    mutable std::mutex queue_mutex_;
    std::vector<Item> queue_;
    std::uint64_t lost_ = 0;
    Stats stats_;

    // Writer side (whoever drains).
    std::mutex write_mutex_;
    std::vector<Timeline::Anomaly> anomalies_;
    std::map<std::string, std::uint64_t> written_counts_;
};

constexpr std::size_t Recorder::ItemBytes() {
    return sizeof(Item);
}

inline Recorder recorder;

inline std::uint64_t HistoryOverShare(const History& h) {
    std::uint64_t n = 0;
    for (std::uint64_t v : h.BudgetDropped()) n += v;
    return n;
}

inline void Record(Kind kind, std::uint8_t detail, std::uint64_t a, std::uint64_t b = 0, std::uint64_t c = 0) noexcept {
    history.Record(kind, detail, a, b, c);
    if (kind == Kind::Pass && (detail & PassGeneralLayout)) {
        recorder.Feedback(a, b, history.Frame(), history.Submit());
        capture_stale_hint.fetch_add(1, std::memory_order_relaxed);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Recurring texture discrepancies: a bounded table, filled only while a session runs.

enum Access : std::uint8_t { AccessSampled = 1, AccessStorage = 2, AccessAttachment = 4 };
enum ShaderStage : std::uint8_t { ShaderVs = 1, ShaderGs = 2, ShaderPs = 4, ShaderCs = 8 };

class TextureTracker {
public:
    static constexpr std::size_t Slots = 64;
    static constexpr std::size_t ShadersPerEntry = 4;

    struct Entry {
        std::uint64_t address = 0, uid = 0, image = 0, bytes = 0;
        std::array<std::uint32_t, std::size_t(Discrepancy::Count)> counts{};
        std::uint32_t checks = 0, uploads = 0, recovered = 0;
        std::uint64_t first_frame = 0, last_frame = 0, frames = 0, run = 0, longest_run = 0;
        std::uint8_t reasons = 0;          ///< bit per Check
        std::uint8_t access = 0;           ///< Access bits seen in bindings
        std::uint32_t cpu_writes = 0;      ///< write faults that invalidated it
        std::array<std::uint64_t, ShadersPerEntry> readers{}, writers{};
        std::array<std::uint8_t, ShadersPerEntry> reader_stages{}, writer_stages{};
        bool used = false;

        std::uint32_t Discrepancies() const {
            std::uint32_t n = 0;
            for (std::size_t i = 1; i < counts.size(); ++i) n += counts[i];
            return n;
        }
        std::uint32_t Stale() const {
            return counts[std::size_t(Discrepancy::StaleNoUpload)] + counts[std::size_t(Discrepancy::ChangedAfterUpload)];
        }
    };

    void Reset() {
        std::lock_guard lock{mutex_};
        entries_ = {};
        size_.store(0, std::memory_order_relaxed);
        evicted_ = 0;
    }

    void NoteCheck(std::uint64_t address, std::uint64_t uid, std::uint64_t image, std::uint64_t bytes, Check check,
                   Discrepancy d, std::uint64_t frame) {
        if (d == Discrepancy::Unchanged) return;
        std::lock_guard lock{mutex_};
        Entry* e = FindOrAdd(address, uid);
        if (!e) return;
        e->image = image;
        e->bytes = bytes;
        ++e->counts[std::size_t(d)];
        ++e->checks;
        e->reasons |= std::uint8_t(1u << std::uint8_t(check));
        if (IsStale(d)) ++e->recovered;  // every stale finding forces an upload from guest memory
        if (e->frames == 0 || frame != e->last_frame) {
            e->run = e->frames != 0 && frame == e->last_frame + 1 ? e->run + 1 : 1;
            e->longest_run = std::max(e->longest_run, e->run);
            if (e->frames == 0) e->first_frame = frame;
            ++e->frames;
            e->last_frame = frame;
        }
    }

    void NoteUpload(std::uint64_t address, std::uint64_t uid, bool unchanged) {
        if (size_.load(std::memory_order_relaxed) == 0) return;
        std::lock_guard lock{mutex_};
        if (Entry* e = Find(address, uid)) {
            ++e->uploads;
            if (unchanged) ++e->counts[std::size_t(Discrepancy::UnchangedReupload)];
        }
    }

    void NoteCpuWrite(std::uint64_t address, std::uint64_t uid) {
        if (size_.load(std::memory_order_relaxed) == 0) return;
        std::lock_guard lock{mutex_};
        if (Entry* e = Find(address, uid)) ++e->cpu_writes;
    }

    // A binding seen at the end of a draw or dispatch: evidence of who read or wrote the texture.
    void NoteUse(std::uint64_t address, std::uint64_t uid, std::uint8_t access, const std::uint64_t* shaders,
                 const std::uint8_t* stages, std::size_t count) {
        if (size_.load(std::memory_order_relaxed) == 0) return;
        std::lock_guard lock{mutex_};
        Entry* e = Find(address, uid);
        if (!e) return;
        e->access |= access;
        const bool written = access & (AccessStorage | AccessAttachment);
        auto& list = written ? e->writers : e->readers;
        auto& slot_stages = written ? e->writer_stages : e->reader_stages;
        for (std::size_t i = 0; i < count; ++i) {
            if (!shaders[i]) continue;
            auto it = std::find(list.begin(), list.end(), shaders[i]);
            if (it != list.end()) {
                slot_stages[std::size_t(it - list.begin())] |= stages ? stages[i] : 0;
                continue;
            }
            auto free = std::find(list.begin(), list.end(), 0ull);
            if (free != list.end()) {
                *free = shaders[i];
                slot_stages[std::size_t(free - list.begin())] = stages ? stages[i] : 0;
            }
        }
    }

    // Most recurring first: stale findings, then affected frames, then all discrepancies.
    std::vector<Entry> Ranked(std::size_t most) const {
        std::vector<Entry> out;
        {
            std::lock_guard lock{mutex_};
            for (const Entry& e : entries_) {
                if (e.used && e.Discrepancies() > 0) out.push_back(e);
            }
        }
        std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
            if (a.Stale() != b.Stale()) return a.Stale() > b.Stale();
            if (a.frames != b.frames) return a.frames > b.frames;
            return a.Discrepancies() > b.Discrepancies();
        });
        if (out.size() > most) out.resize(most);
        return out;
    }

    std::uint64_t Evicted() const {
        std::lock_guard lock{mutex_};
        return evicted_;
    }

    // Distinct textures noted since the last Reset, evicted ones included.
    std::uint64_t Seen() const { return size_.load(std::memory_order_relaxed) + Evicted(); }

private:
    Entry* Find(std::uint64_t address, std::uint64_t uid) {
        for (Entry& e : entries_) {
            if (e.used && e.address == address && e.uid == uid) return &e;
        }
        return nullptr;
    }

    // A recreated image (new uid at a reused address) is a new entry; a full table gives way to its least recurring.
    Entry* FindOrAdd(std::uint64_t address, std::uint64_t uid) {
        if (Entry* e = Find(address, uid)) return e;
        Entry* slot = nullptr;
        for (Entry& e : entries_) {
            if (!e.used) {
                slot = &e;
                break;
            }
        }
        if (!slot) {
            slot = &*std::min_element(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
                return a.Stale() + a.frames < b.Stale() + b.frames;
            });
            ++evicted_;
        } else {
            size_.fetch_add(1, std::memory_order_relaxed);
        }
        *slot = {};
        slot->used = true;
        slot->address = address;
        slot->uid = uid;
        return slot;
    }

    mutable std::mutex mutex_;
    std::array<Entry, Slots> entries_{};
    std::atomic<std::size_t> size_{0};
    std::uint64_t evicted_ = 0;
};

inline TextureTracker textures;

// ---------------------------------------------------------------------------------------------------------------
// The session (the configured shortcut). Declared before the hooks that consult it.

enum class Phase : int { Idle, Requested, Capturing, Done };

inline constexpr std::uint64_t CapturedFrames = 4;
inline constexpr std::uint64_t HistoryFrames = 30;
inline constexpr std::uint64_t SummaryEventFrames = 300; ///< about five seconds at 60 FPS
inline constexpr std::chrono::seconds CaptureTimeLimit{10};
inline constexpr std::chrono::seconds PeriodicInterval{10};
inline constexpr std::chrono::seconds ProblemInterval{5};
inline constexpr std::chrono::seconds DetailedInterval{60};
inline constexpr std::chrono::seconds ProblemLinkWindow{30};
inline constexpr std::chrono::seconds ProblemWindow{30};
inline constexpr std::chrono::seconds ProblemCaptureSpacing{2};
inline constexpr std::uint64_t MaxScheduledDetailed = 6;
inline constexpr std::uint64_t MaxAnomalyDetailed = 4;
inline constexpr std::size_t MaxRecentSamples = 8;

class Capture {
public:
    /// UI thread: false while one is already pending or running.
    bool Request(bool detailed = true) noexcept {
        const int state = phase_.load(std::memory_order_relaxed);
        if (state == int(Phase::Requested) || state == int(Phase::Capturing)) {
            return false;
        }
        pending_detailed_.store(detailed, std::memory_order_relaxed);
        int expected = int(Phase::Idle);
        if (phase_.compare_exchange_strong(expected, int(Phase::Requested)) ||
            (expected == int(Phase::Done) && phase_.compare_exchange_strong(expected, int(Phase::Requested)))) {
            requests_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        return false;
    }

    Phase State() const noexcept {
        return Phase(phase_.load(std::memory_order_acquire));
    }
    bool Detailed() const noexcept {
        const bool pending = State() != Phase::Capturing;
        return (pending ? pending_detailed_ : current_detailed_).load(std::memory_order_relaxed) != 0;
    }
    std::uint64_t Frames() const noexcept {
        return Detailed() ? CapturedFrames : 1;
    }
    std::uint64_t Requests() const noexcept {
        return requests_.load(std::memory_order_relaxed);
    }
    bool Recording() const noexcept {
        return phase_.load(std::memory_order_relaxed) == int(Phase::Capturing);
    }

    enum class Step { None, Began, Sample, Finish, Expired };

    // GPU thread, at the end of each guest submission. `frame` is the guest frame in progress (History::Frame).
    // Frames [first, first + Frames()) are captured; one GDS sample at the first submission after each ends.
    Step OnSubmit(std::uint64_t frame, std::chrono::steady_clock::time_point now) noexcept {
        const Phase phase = State();
        if (phase == Phase::Requested) {
            first_frame_ = frame + 1;
            sampled_frame_ = first_frame_;
            began_ = now;
            current_detailed_.store(pending_detailed_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            phase_.store(int(Phase::Capturing), std::memory_order_release);
            return Step::Began;
        }
        if (phase != Phase::Capturing) return Step::None;
        if (frame > sampled_frame_) {
            sampled_frame_ = frame;
            return frame >= first_frame_ + Frames() ? Step::Finish : Step::Sample;
        }
        return now - began_ > CaptureTimeLimit ? Step::Expired : Step::None;
    }

    std::uint64_t FirstFrame() const noexcept {
        return first_frame_;
    }
    void Finished(std::chrono::steady_clock::time_point now) noexcept {
        finished_at_ = now;
        phase_.store(int(Phase::Done), std::memory_order_release);
    }

private:
    std::atomic<int> phase_{int(Phase::Idle)};
    std::atomic<int> pending_detailed_{1}, current_detailed_{1};
    std::atomic<std::uint64_t> requests_{0};
    std::uint64_t first_frame_ = 0, sampled_frame_ = 0;
    std::chrono::steady_clock::time_point began_{}, finished_at_{};
};

inline Capture capture;

struct SessionStart {
    std::uint64_t id = 0, frame = 0, submit = 0, dropped = 0;
    Snapshot counters{};
    long long ns = 0;
    std::array<std::uint64_t, KindCount> over_share{};
};

// Since `start`: the history's over-share counts are process totals.
inline std::array<std::uint64_t, KindCount> OverShareSince(const std::array<std::uint64_t, KindCount>& now,
                                                           const std::array<std::uint64_t, KindCount>& start) {
    std::array<std::uint64_t, KindCount> out{};
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = now[i] - std::min(now[i], start[i]);
    return out;
}

// Snapshot of what a session needs at its end, kept apart from the process-wide counters.
inline std::atomic<bool> session_active{false};

inline bool SessionActive() noexcept {
    return session_active.load(std::memory_order_acquire);
}

/// Render passes and written buffer bindings go to the history while a session or a capture runs.
inline bool RecordingPasses() noexcept {
    return SessionActive() || capture.Recording();
}

// The shaders of the draw or dispatch being recorded on this thread, for the texture uses noted at its end.
inline thread_local std::array<std::uint64_t, 3> current_shaders{};
inline thread_local std::array<std::uint8_t, 3> current_shader_stages{};

inline void SetCurrentShaders(std::uint64_t a, std::uint64_t b = 0, std::uint64_t c = 0) noexcept {
    current_shaders = {a, b, c};
    current_shader_stages = {std::uint8_t(a ? ShaderVs : 0), std::uint8_t(b ? ShaderGs : 0),
                             std::uint8_t(c ? ShaderPs : 0)};
}

inline void SetCurrentComputeShader(std::uint64_t cs) noexcept {
    current_shaders = {cs, 0, 0};
    current_shader_stages = {ShaderCs, 0, 0};
}

inline void NoteTextureCheck(Check check, Discrepancy d, std::uint64_t address, std::uint64_t bytes, std::uint64_t uid,
                             std::uint64_t image) noexcept {
    static constexpr Count checks[] = {Count::PartialPageChecks, Count::OnePageChecks, Count::RewrittenChecks};
    Add(checks[std::size_t(check)]);
    if (const Count c = DiscrepancyCount(d); c != Count::Num) Add(c);
    // Unchanged rewritten tables are verified every GC tick: counted, not kept.
    if (d != Discrepancy::Unchanged || check != Check::Rewritten) {
        Record(Kind::TextureCheck, CheckDetail(check, d), address, (bytes & 0xFFFFFFFFull) | uid << 32, image);
    }
    if (SessionActive()) {
        textures.NoteCheck(address, uid, image, bytes, check, d, history.Frame());
        recorder.Texture(d, check, address, bytes, uid, image, history.Frame(), history.Submit(), current_shaders);
        if (IsStale(d)) {
            capture_stale_hint.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The minute line.

inline constexpr int ReportSeconds = 60;
inline constexpr std::size_t TopShaders = 6;

inline std::string Format(const char* format, auto... args) {
    char text[1024];
    const int n = std::snprintf(text, sizeof(text), format, args...);
    return std::string(text, std::size_t(std::clamp(n, 0, int(sizeof(text)) - 1)));
}

inline std::string DiscrepancyText(const Snapshot& s) {
    return Format("texture rechecks %llu partial-page, %llu one-page, %llu rewritten-table checks: %llu missed "
                  "invalidations caught before use, %llu stale (no upload since the last check), %llu stale (changed "
                  "after upload), %llu normal changes already uploaded, %llu changes not compared, %llu pending GPU "
                  "updates, %llu unchanged re-uploads",
                  U(Get(s, Count::PartialPageChecks)), U(Get(s, Count::OnePageChecks)),
                  U(Get(s, Count::RewrittenChecks)), U(Get(s, Count::MissedInvalidations)),
                  U(Get(s, Count::StaleNoUpload)), U(Get(s, Count::ChangedAfterUpload)),
                  U(Get(s, Count::ChangeAlreadyUploaded)), U(Get(s, Count::ChangeAmbiguous)),
                  U(Get(s, Count::PendingGpuUpdates)), U(Get(s, Count::UnchangedReuploads)));
}

/// Empty while no particle list came back and the renderer replaced no dispatch.
inline std::string EffectListsText(const Snapshot& w, std::uint64_t slowest_frames, std::uint64_t most_lists) {
    std::string text;
    if (Get(w, Count::DispatchArgsCopies) != 0) {
        text += Format("particle lists: up to %llu at once, %llu came back empty, %llu copies dropped for newer game data, "
                       "slowest copy %llu frames, %llu later than %llu frames; ",
                       U(most_lists), U(Get(w, Count::DispatchArgsEmpty)), U(Get(w, Count::DispatchArgsReplaced)),
                       U(slowest_frames), U(Get(w, Count::DispatchArgsLate)), U(ArgsFramesInTime));
    }
    const std::uint64_t clears = Get(w, Count::ReplacedMetadataClears), copies = Get(w, Count::ReplacedImageCopies),
                        image_clears = Get(w, Count::ReplacedImageClears), reused = Get(w, Count::MetadataReused);
    if ((clears | copies | image_clears | reused) != 0) {
        text += Format("dispatches replaced: %llu metadata clears, %llu image copies, %llu image clears, %llu run over old "
                       "metadata; ",
                       U(clears), U(copies), U(image_clears), U(reused));
    }
    return text;
}

inline std::string MinuteLine(bool window_closed, int seconds, const Snapshot& w, const Snapshot& s,
                              const std::vector<ShaderTally::Entry>& top, std::uint64_t slowest_frames,
                              std::uint64_t most_lists) {
    std::string line = Format(
        "Visual effects, %slast %d s: %llu GDS dispatches (%llu indirect), GDS writes %llu fills, %llu copies in; "
        "GDS reads %llu copies out, %llu end-of-shader stores; %llu indirect draws (%llu with GPU-written arguments), "
        "%llu indirect dispatches (%llu GPU-written arguments copied back for the game); %llu feedback-loop passes (%llu in "
        "the general layout); ",
        window_closed ? "window closed, " : "", seconds, U(Get(w, Count::GdsDispatches)),
        U(Get(w, Count::GdsIndirectDispatches)), U(Get(w, Count::GdsFills)), U(Get(w, Count::GdsCopiesIn)),
        U(Get(w, Count::GdsCopiesOut)), U(Get(w, Count::GdsStoreReads)), U(Get(w, Count::IndirectDraws)),
        U(Get(w, Count::IndirectDrawsGpuArgs)), U(Get(w, Count::IndirectDispatches)),
        U(Get(w, Count::DispatchArgsCopies)), U(Get(w, Count::FeedbackLoopPasses)), U(Get(w, Count::FeedbackLoopGeneral)));
    line += EffectListsText(w, slowest_frames, most_lists);
    line += DiscrepancyText(w);
    if (!top.empty()) {
        line += "; top GDS shaders";
        for (const auto& entry : top) line += Format(" %#010llx %llu", U(entry.hash), U(entry.uses));
    }
    line += Format("; game session: %llu GDS dispatches, %llu stale texture findings, %llu guest frames",
                   U(Get(s, Count::GdsDispatches)), U(Get(s, Count::StaleNoUpload) + Get(s, Count::ChangedAfterUpload)),
                   U(Get(s, Count::GuestFrames)));
    return line;
}

inline std::string SessionLine(bool window_closed, int seconds, const Snapshot& w) {
    return Format("Visual diagnostics session, %slast %d s: %llu render passes recorded (%llu with a clear, %llu "
                  "feedback loops, %llu in the general layout), %llu captures requested",
                  window_closed ? "window closed, " : "", seconds, U(Get(w, Count::SessionPasses)),
                  U(Get(w, Count::SessionClearPasses)), U(Get(w, Count::SessionFeedbackPasses)),
                  U(Get(w, Count::SessionGeneralPasses)), U(Get(w, Count::CapturesRequested)));
}

/// One line per ReportSeconds while something was counted; Final reports what the last minute left.
class Reporter {
public:
    using Clock = std::chrono::steady_clock;

    std::vector<std::string> Poll(Clock::time_point now, const Counters& source = counters,
                                  const ShaderTally& tally = gds_shaders, Peaks& highest = peaks) {
        if (!started_) {
            started_ = true;
            window_start_ = now;
            last_ = Take(source);
            std::array<std::uint64_t, ShaderTally::Slots> discard{};
            tally.TopSince(discard, 0);
            previous_uses_ = discard;
            return {};
        }
        if (now - window_start_ < std::chrono::seconds(ReportSeconds)) {
            return {};
        }
        return Report(now, false, source, tally, highest);
    }

    std::vector<std::string> Final(Clock::time_point now, const Counters& source = counters,
                                   const ShaderTally& tally = gds_shaders, Peaks& highest = peaks) {
        if (!started_) {
            return {};
        }
        return Report(now, true, source, tally, highest);
    }

private:
    std::vector<std::string> Report(Clock::time_point now, bool window_closed, const Counters& source,
                                    const ShaderTally& tally, Peaks& highest) {
        const int seconds = int(std::chrono::duration_cast<std::chrono::seconds>(now - window_start_).count());
        const Snapshot session = Take(source);
        Snapshot window = Since(session, last_);
        const auto top = tally.TopSince(previous_uses_, TopShaders);
        const std::uint64_t slowest_frames = highest.args_frames.exchange(0, std::memory_order_relaxed);
        const std::uint64_t most_lists = highest.args_known.exchange(0, std::memory_order_relaxed);
        window_start_ = now;
        last_ = session;
        // Frames and submissions alone are not activity worth a line.
        Snapshot activity = window;
        activity[std::size_t(Count::GuestFrames)] = activity[std::size_t(Count::Submissions)] = 0;
        if (std::all_of(activity.begin(), activity.end(), [](std::uint64_t v) { return v == 0; })) {
            return {};
        }
        std::vector<std::string> lines{
            MinuteLine(window_closed, seconds, window, session, top, slowest_frames, most_lists)};
        if (Get(window, Count::SessionPasses) != 0 || Get(window, Count::CapturesRequested) != 0) {
            lines.push_back(SessionLine(window_closed, seconds, window));
        }
        return lines;
    }

    bool started_ = false;
    Clock::time_point window_start_{};
    Snapshot last_{};
    std::array<std::uint64_t, ShaderTally::Slots> previous_uses_{};
};

// ---------------------------------------------------------------------------------------------------------------
// Blocks: a capture (4 complete guest frames) and a session's final summary, each under MaxBlockBytes, written in
// priority order with a budget per section and what was left out counted by category.

inline constexpr char BlockBegin[] = "VISUAL DIAGNOSTICS BEGIN";
inline constexpr char BlockEnd[] = "VISUAL DIAGNOSTICS END";
inline constexpr char SummaryBegin[] = "VISUAL DIAGNOSTICS SUMMARY BEGIN";
inline constexpr char SummaryEnd[] = "VISUAL DIAGNOSTICS SUMMARY END";
inline constexpr std::size_t MaxBlockBytes = 24 * 1024;
inline constexpr std::size_t MaxLineBytes = 1000;
inline constexpr std::size_t MaxGdsValues = 64;
inline constexpr std::size_t GdsDwordsRead = 1024;
inline constexpr std::size_t RankedTextures = 12;
inline constexpr char LinePrefix[] = "Visual diagnostics: ";

class BlockWriter {
public:
    enum Section { Meta, Frames, Textures, Gds, Dependencies, Sync, Unusual, Ordinary, SectionCount };

    explicit BlockWriter(std::size_t limit = MaxBlockBytes) : limit_(limit) {}

    // Budgets are shares of what the block holds after the reserved end; a section may use what an earlier one left.
    bool Add(Section section, std::string line) {
        if (line.size() > MaxLineBytes) line.resize(MaxLineBytes);
        const std::size_t size = sizeof(LinePrefix) + line.size();
        if (used_[section] + size > Budget(section) || bytes_ + size > limit_ - Reserved) {
            ++omitted_[section];
            return false;
        }
        used_[section] += size;
        bytes_ += size;
        lines_.push_back(LinePrefix + std::move(line));
        return true;
    }

    std::size_t Omitted(Section section) const {
        return omitted_[section];
    }

    std::vector<std::string> Finish(const char* begin, const char* end) {
        static constexpr const char* names[] = {"metadata",     "frame summaries", "texture summaries", "GDS samples",
                                                "dependencies", "synchronization", "unusual events",    "ordinary events"};
        std::string omitted;
        for (int i = 0; i < SectionCount; ++i) {
            if (omitted_[i]) omitted += Format("%s%llu %s", omitted.empty() ? "" : ", ", U(omitted_[i]), names[i]);
        }
        std::vector<std::string> out;
        out.reserve(lines_.size() + 3);
        out.emplace_back(begin);
        for (auto& line : lines_) out.push_back(std::move(line));
        out.push_back(LinePrefix + (omitted.empty() ? std::string("nothing omitted") : "omitted lines: " + omitted));
        out.emplace_back(end);
        return out;
    }

    std::size_t Bytes() const {
        return bytes_;
    }

    // What the section can still take, and events it leaves out without trying each one.
    std::size_t Remaining(Section section) const {
        const std::size_t budget = Budget(section), total = limit_ - Reserved;
        return std::min(budget > used_[section] ? budget - used_[section] : 0, total > bytes_ ? total - bytes_ : 0);
    }
    void Skip(Section section, std::size_t n) {
        omitted_[section] += n;
    }

private:
    static constexpr std::size_t Reserved = 1024;
    std::size_t Budget(Section section) const {
        static constexpr std::size_t share[] = {11, 23, 16, 12, 16, 3, 6, 13};
        std::size_t sum = 0;
        for (int i = 0; i <= section; ++i) sum += share[i];
        std::size_t before = 0;
        for (int i = 0; i < section; ++i) before += used_[i];
        // A section may also use what earlier sections left unused.
        return (limit_ - Reserved) * sum / 100 - before;
    }

    std::size_t limit_;
    std::size_t bytes_ = 0;
    std::array<std::size_t, SectionCount> used_{}, omitted_{};
    std::vector<std::string> lines_;
};

inline std::string Hex(std::uint64_t value) {
    return Format("%#llx", U(value));
}

inline const char* FormatName(std::uint32_t format) {
    // VkFormat values, named for the textures and pass targets this game uses.
    switch (format) {
    case 37: return "R8G8B8A8Unorm";
    case 43: return "R8G8B8A8Srgb";
    case 44: return "B8G8R8A8Unorm";
    case 50: return "B8G8R8A8Srgb";
    case 77: return "R16G16Unorm";
    case 97: return "R16G16B16A16Sfloat";
    case 109: return "R32G32B32A32Sfloat";
    default: return nullptr;
    }
}

inline std::string ImageText(std::uint64_t packed) {
    const unsigned format = unsigned(packed & 0xFFFF);
    const unsigned width = unsigned((packed >> 16) & 0xFFFF);
    const unsigned height = unsigned((packed >> 32) & 0xFFFF);
    if (const char* name = FormatName(format)) {
        return Format("fmt %u %s %ux%u", format, name, width, height);
    }
    return Format("fmt %u %ux%u", format, width, height);
}

inline const char* CheckName(Check check) {
    switch (check) {
    case Check::PartialPage: return "partial-page";
    case Check::OnePage: return "one-page";
    case Check::Rewritten: return "rewritten table";
    }
    return "?";
}

inline const char* ShaderStageName(std::uint8_t stages) {
    if (stages & ShaderCs) return ":cs";
    if (stages & ShaderPs) return ":ps";
    if (stages & ShaderGs) return ":gs";
    if (stages & ShaderVs) return ":vs";
    return "";
}

inline std::string ShaderList(const std::array<std::uint64_t, TextureTracker::ShadersPerEntry>& list,
                              const std::array<std::uint8_t, TextureTracker::ShadersPerEntry>& stages) {
    std::string out;
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::uint64_t h = list[i];
        if (h) out += Format("%s%#010llx%s", out.empty() ? "" : " ", U(h), ShaderStageName(stages[i]));
    }
    return out.empty() ? std::string("none seen") : out;
}

inline void AddTextureSummaries(BlockWriter& w, const std::vector<TextureTracker::Entry>& ranked,
                                std::uint64_t evicted) {
    if (ranked.empty()) {
        w.Add(BlockWriter::Textures, "recurring textures: none with discrepancies this session");
        return;
    }
    w.Add(BlockWriter::Textures,
          Format("recurring textures (most stale first, %zu shown, %llu table entries replaced); readers and writers "
                 "are shaders seen with the texture bound at a draw or dispatch, not inferred:",
                 ranked.size(), U(evicted)));
    for (const auto& e : ranked) {
        std::string reasons;
        for (int c = 0; c < 3; ++c) {
            if (e.reasons & (1u << c)) reasons += Format("%s%s", reasons.empty() ? "" : "+", CheckName(Check(c)));
        }
        std::string kinds;
        for (std::size_t d = 1; d < e.counts.size(); ++d) {
            if (e.counts[d]) {
                kinds += Format("%s%u %s", kinds.empty() ? "" : ", ", e.counts[d], DiscrepancyName(Discrepancy(d)));
            }
        }
        std::string access;
        if (e.access & AccessSampled) access += "sampled ";
        if (e.access & AccessStorage) access += "storage ";
        if (e.access & AccessAttachment) access += "attachment ";
        w.Add(BlockWriter::Textures,
              Format("texture %s uid %llu %s %llu bytes (%s): %s; frames %llu-%llu, %llu affected, %llu in a row; %u "
                     "uploads, %u forced from guest memory, %u CPU write faults; %sreaders %s; writers %s",
                     Hex(e.address).c_str(), U(e.uid), ImageText(e.image).c_str(), U(e.bytes), reasons.c_str(),
                     kinds.c_str(), U(e.first_frame), U(e.last_frame), U(e.frames), U(e.longest_run), e.uploads,
                     e.recovered, e.cpu_writes, access.c_str(), ShaderList(e.readers, e.reader_stages).c_str(),
                     ShaderList(e.writers, e.writer_stages).c_str()));
    }
}

// Producer of GPU-written indirect arguments: a GDS copy-out to that address is a verified write; a compute buffer
// bound for writing over it is a verified binding, which may or may not write those bytes; nothing else is claimed.
struct Dependency {
    std::uint64_t consumer_vs = 0, consumer_ps = 0, args = 0, producer = 0;
    std::uint64_t first_frame = 0, last_frame = 0, times = 0;
    enum Relation : std::uint8_t { GdsCopy, WriterBinding, Unknown } relation = Unknown;
    bool dispatch = false, indexed = false;
};

inline std::vector<Dependency> FindDependencies(const std::vector<Event>& events, std::uint64_t first_frame,
                                               std::uint64_t end_frame) {
    std::vector<Dependency> out;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const Event& e = events[i];
        const bool draw = e.kind == Kind::IndirectDraw, dispatch = e.kind == Kind::IndirectDispatch;
        if ((!draw && !dispatch) || !(e.detail & 1) || e.frame < first_frame || e.frame >= end_frame) continue;
        Dependency d;
        d.consumer_vs = e.a;
        d.consumer_ps = draw ? e.b : 0;
        d.args = e.c;
        d.dispatch = dispatch;
        d.indexed = draw && (e.detail & 4);
        for (std::size_t j = i; j-- > 0 && events[j].frame + 1 >= e.frame;) {
            const Event& p = events[j];
            if (p.kind == Kind::GdsCopyOut && p.c == e.c) {
                d.relation = Dependency::GdsCopy;
                d.producer = p.a;
                break;
            }
            if (p.kind == Kind::BufferWrite && p.b <= e.c && e.c < p.b + p.c) {
                d.relation = Dependency::WriterBinding;
                d.producer = p.a;
                break;
            }
        }
        auto it = std::find_if(out.begin(), out.end(), [&](const Dependency& o) {
            return o.consumer_vs == d.consumer_vs && o.consumer_ps == d.consumer_ps && o.args == d.args &&
                   o.producer == d.producer && o.relation == d.relation && o.dispatch == d.dispatch;
        });
        if (it != out.end()) {
            ++it->times;
            it->last_frame = e.frame;
        } else {
            d.first_frame = d.last_frame = e.frame;
            d.times = 1;
            out.push_back(d);
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const Dependency& a, const Dependency& b) {
        return a.relation != b.relation ? a.relation < b.relation : a.times > b.times;
    });
    return out;
}

inline std::string FrameRange(std::uint64_t first, std::uint64_t last) {
    return first == last ? Format("f%llu", U(first)) : Format("f%llu-%llu", U(first), U(last));
}

struct DependencySummary {
    std::size_t relations = 0, verified = 0, binding = 0, unknown = 0;
};

// `scope` is the whole session: it lets an empty retained window be told apart from a session without indirect work.
inline DependencySummary AddDependencies(BlockWriter& w, const std::vector<Event>& events, std::uint64_t first_frame,
                                         std::uint64_t end_frame, const Snapshot* scope = nullptr,
                                         bool history_available = true) {
    const auto deps = FindDependencies(events, first_frame, end_frame);
    DependencySummary out;
    out.relations = deps.size();
    for (const auto& d : deps) {
        out.verified += d.relation == Dependency::GdsCopy;
        out.binding += d.relation == Dependency::WriterBinding;
        out.unknown += d.relation == Dependency::Unknown;
    }
    std::string header =
        Format("indirect arguments written on the GPU in the frames shown: %zu distinct relations: %zu GDS copy-out "
               "(verified write), %zu compute buffer bound for writing (binding verified, write not proven), %zu "
               "producer unknown; columns: frames, consumer, args, producer, uses",
               out.relations, out.verified, out.binding, out.unknown);
    if (deps.empty()) {
        if (!history_available) {
            header += "; no retained events cover these frames";
        } else if (scope && Get(*scope, Count::IndirectDraws) + Get(*scope, Count::IndirectDispatches) != 0) {
            header += Format("; the retained frames contained none; this session's counters: %llu indirect draws and %llu "
                             "indirect dispatches",
                             U(Get(*scope, Count::IndirectDraws)), U(Get(*scope, Count::IndirectDispatches)));
        }
    }
    w.Add(BlockWriter::Dependencies, std::move(header));
    for (const auto& d : deps) {
        const std::string consumer = d.dispatch ? Format("dispatch cs %#010llx", U(d.consumer_vs))
                                                : Format("draw vs %#010llx ps %#010llx", U(d.consumer_vs), U(d.consumer_ps));
        const std::string producer = d.relation == Dependency::GdsCopy        ? Format("GDS copy-out offset %llu", U(d.producer))
                                     : d.relation == Dependency::WriterBinding ? Format("writer binding cs %#010llx", U(d.producer))
                                                                               : std::string("unknown");
        w.Add(BlockWriter::Dependencies, Format("%s %s args %s <- %s x%llu", FrameRange(d.first_frame, d.last_frame).c_str(),
                                                consumer.c_str(), Hex(d.args).c_str(), producer.c_str(), U(d.times)));
    }
    return out;
}

inline constexpr char FrameLegend[] =
    "frames: id status/detail, submissions first-last (count) | passes, clears, feedback loops/general layout | GDS "
    "dispatches d, fills f, copies in i, out o | indirect draws/dispatches | written buffer bindings | texture checks, "
    "missed invalidations, stale | ordinary events over the frame's share of the history";

inline std::string FrameRow(const FrameSummary& s) {
    using D = Discrepancy;
    if (s.detail == FrameSummary::Detail::Unavailable) return Format("f%llu unavailable (summary slot reused)", U(s.frame));
    const auto k = [&](Kind kind) { return U(s.kinds[std::size_t(kind)]); };
    const char* status = !s.ended ? "open" : s.blank ? "blank" : "done";
    const std::string submits = s.submits ? Format("s%llu-%llu (%llu)", U(s.first_submit), U(s.last_submit), U(s.submits))
                                          : std::string("no submissions");
    return Format("f%llu %s/%s %s | pass %llu clr %llu fb %llu/%llu | gds d%llu f%llu i%llu o%llu | ind %llu/%llu | bw %llu "
                  "| tex %llu miss %llu stale %llu | over %llu",
                  U(s.frame), status, DetailName(s.detail), submits.c_str(), k(Kind::Pass), U(s.clears), U(s.feedback),
                  U(s.general), k(Kind::GdsDispatch), k(Kind::GdsFill), k(Kind::GdsCopyIn), k(Kind::GdsCopyOut),
                  k(Kind::IndirectDraw), k(Kind::IndirectDispatch), k(Kind::BufferWrite), k(Kind::TextureCheck),
                  U(s.findings[std::size_t(D::MissedInvalidation)]),
                  U(s.findings[std::size_t(D::StaleNoUpload)] + s.findings[std::size_t(D::ChangedAfterUpload)]),
                  U(s.BudgetDropped()));
}

inline const char* KindName(Kind kind) {
    switch (kind) {
    case Kind::GdsDispatch: return "GDS dispatches";
    case Kind::GdsFill: return "GDS fills";
    case Kind::GdsCopyIn: return "GDS copies in";
    case Kind::GdsCopyOut: return "GDS copies out";
    case Kind::GdsStoreRead: return "GDS stores";
    case Kind::IndirectDraw: return "indirect draws";
    case Kind::IndirectDispatch: return "indirect dispatches";
    case Kind::TextureCheck: return "texture checks";
    case Kind::Pass: return "passes";
    case Kind::BufferWrite: return "written buffer bindings";
    case Kind::FrameEnd: return "frame ends";
    case Kind::PassShaders: return "pass shaders";
    }
    return "?";
}

// Which frames still have their events, and what was left out of the history.
inline std::string RetentionLine(const std::vector<FrameSummary>& frames, std::size_t capacity, std::uint64_t dropped,
                                 const std::array<std::uint64_t, KindCount>& over_share) {
    std::size_t full = 0, partial = 0, summary = 0, other = 0, before = 0;
    std::uint64_t oldest_detailed = ~0ull, newest_detailed = 0, not_collected = 0, first_before = 0, last_before = 0;
    for (const auto& s : frames) {
        switch (s.detail) {
        case FrameSummary::Detail::Full: ++full; break;
        case FrameSummary::Detail::Partial: ++partial; break;
        case FrameSummary::Detail::SummaryOnly: ++summary; break;
        case FrameSummary::Detail::BeforeSession:
            if (!before++) first_before = s.frame;
            last_before = s.frame;
            not_collected += s.BudgetDropped();
            break;
        default: ++other; break;
        }
        if (s.detail == FrameSummary::Detail::Full || s.detail == FrameSummary::Detail::Partial) {
            oldest_detailed = std::min(oldest_detailed, s.frame);
            newest_detailed = std::max(newest_detailed, s.frame);
        }
    }
    std::string kinds;
    for (int i = 0; i < KindCount; ++i) {
        if (over_share[i]) kinds += Format("%s%llu %s", kinds.empty() ? "" : ", ", U(over_share[i]), KindName(Kind(i)));
    }
    const std::string range = oldest_detailed == ~0ull ? std::string("none")
                                                        : Format("%llu-%llu", U(oldest_detailed), U(newest_detailed));
    std::string line = Format("detailed history (%zu events): frames with events %s: %zu full, %zu partial, %zu summary "
                              "only, %zu open or unavailable; this session, events left out over a frame's share: %s; "
                              "dropped while their slot was written: %llu",
                              capacity, range.c_str(), full, partial, summary, other, kinds.empty() ? "none" : kinds.c_str(),
                              U(dropped));
    if (before) {
        line += Format("; frames %llu-%llu came before diagnostics was turned on: only the small idle history ran, so "
                       "%llu of their events were never collected (not lost)",
                       U(first_before), U(last_before), U(not_collected));
    }
    return line;
}

inline void AddFrames(BlockWriter& w, const std::vector<FrameSummary>& frames) {
    w.Add(BlockWriter::Frames, FrameLegend);
    for (const auto& s : frames) w.Add(BlockWriter::Frames, FrameRow(s));
}

// Stale findings and feedback loops in the general layout: rare and decisive, aggregated per texture or target.
inline void AddUnusual(BlockWriter& w, const std::vector<Event>& events, std::uint64_t from, std::uint64_t to) {
    struct Seen {
        const Event* e;
        std::uint64_t first, last, times;
    };
    std::vector<Seen> seen;
    for (const Event& e : events) {
        if (e.frame < from || e.frame >= to) continue;
        const bool texture = e.kind == Kind::TextureCheck &&
                             (IsStale(Discrepancy(e.detail & 0x0F)) || Discrepancy(e.detail & 0x0F) == Discrepancy::ChangeAmbiguous);
        const bool general = e.kind == Kind::Pass && (e.detail & PassGeneralLayout);
        if (!texture && !general) continue;
        auto it = std::find_if(seen.begin(), seen.end(), [&](const Seen& s) {
            return s.e->kind == e.kind && s.e->a == e.a && s.e->detail == e.detail;
        });
        if (it != seen.end()) {
            ++it->times;
            it->last = e.frame;
        } else {
            seen.push_back({&e, e.frame, e.frame, 1});
        }
    }
    for (const Seen& s : seen) {
        const Event& e = *s.e;
        if (e.kind == Kind::TextureCheck) {
            w.Add(BlockWriter::Unusual, Format("%s texture %s uid %llu %s: %s (%s) x%llu", FrameRange(s.first, s.last).c_str(),
                                               Hex(e.a).c_str(), U(e.b >> 32), ImageText(e.c).c_str(),
                                               DiscrepancyName(Discrepancy(e.detail & 0x0F)), CheckName(Check(e.detail >> 4)),
                                               U(s.times)));
        } else {
            w.Add(BlockWriter::Sync, Format("%s feedback loop in the general layout: color %s %s x%llu",
                                            FrameRange(s.first, s.last).c_str(), Hex(e.a).c_str(), ImageText(e.b).c_str(),
                                            U(s.times)));
        }
    }
}

// Ordinary events of the captured frames, identical ones counted once with their frames; indirect work with GPU-written
// arguments and written buffer bindings are already in the dependencies.
inline void AddOrdinary(BlockWriter& w, const std::vector<Event>& events, std::uint64_t from, std::uint64_t to) {
    struct Distinct {
        Event e;
        std::uint64_t first, last, times;
    };
    std::vector<Distinct> distinct;
    for (const Event& e : events) {
        if (e.frame < from || e.frame >= to || e.kind == Kind::TextureCheck || e.kind == Kind::FrameEnd ||
            e.kind == Kind::BufferWrite) {
            continue;
        }
        if ((e.kind == Kind::IndirectDraw || e.kind == Kind::IndirectDispatch) && (e.detail & 1)) continue;
        auto it = std::find_if(distinct.begin(), distinct.end(), [&](const Distinct& d) {
            return d.e.kind == e.kind && d.e.a == e.a && d.e.b == e.b && d.e.c == e.c && d.e.detail == e.detail;
        });
        if (it != distinct.end()) {
            ++it->times;
            it->last = e.frame;
        } else {
            distinct.push_back({e, e.frame, e.frame, 1});
        }
    }
    // GDS fills and copies repeat with the same arguments every frame: least interesting first to go.
    std::stable_sort(distinct.begin(), distinct.end(), [](const Distinct& a, const Distinct& b) {
        const auto rank = [](Kind k) {
            return k == Kind::IndirectDraw || k == Kind::IndirectDispatch ? 0 : k == Kind::GdsDispatch ? 1 : k == Kind::Pass || k == Kind::PassShaders ? 2 : 3;
        };
        return rank(a.e.kind) < rank(b.e.kind);
    });
    std::size_t skipped = 0;
    for (const Distinct& d : distinct) {
        const Event& e = d.e;
        const std::string frames = FrameRange(d.first, d.last);
        std::string line;
        switch (e.kind) {
        case Kind::GdsDispatch:
            line = e.b ? Format("%s dispatch cs %#010llx groups %llux%llux%llu", frames.c_str(), U(e.a), U(e.b & 0x1FFFFF),
                                U((e.b >> 21) & 0x1FFFFF), U((e.b >> 42) & 0x1FFFFF))
                       : Format("%s dispatch cs %#010llx indirect args %s", frames.c_str(), U(e.a), Hex(e.c).c_str());
            break;
        case Kind::GdsFill: line = Format("%s GDS fill offset %llu, %llu bytes, value %#llx", frames.c_str(), U(e.a), U(e.b), U(e.c)); break;
        case Kind::GdsCopyIn: line = Format("%s GDS copy in offset %llu, %llu bytes, from %s", frames.c_str(), U(e.a), U(e.b), Hex(e.c).c_str()); break;
        case Kind::GdsCopyOut: line = Format("%s GDS copy out offset %llu, %llu bytes, to %s", frames.c_str(), U(e.a), U(e.b), Hex(e.c).c_str()); break;
        case Kind::GdsStoreRead: line = Format("%s GDS end-of-shader store dword %llu to %s", frames.c_str(), U(e.a), Hex(e.c).c_str()); break;
        case Kind::IndirectDraw:
            line = Format("%s indirect draw vs %#010llx ps %#010llx args %s (CPU-written%s)", frames.c_str(), U(e.a), U(e.b),
                          Hex(e.c).c_str(), (e.detail & 2) ? ", count buffer" : "");
            break;
        case Kind::IndirectDispatch:
            line = Format("%s indirect dispatch cs %#010llx args %s (CPU-written)", frames.c_str(), U(e.a), Hex(e.c).c_str());
            break;
        case Kind::Pass:
            line = Format("%s pass color %s %s (+%u more), depth %s%s%s", frames.c_str(), Hex(e.a).c_str(), ImageText(e.b).c_str(),
                          unsigned((e.detail & PassColors) >> 4), Hex(e.c).c_str(), (e.detail & PassClear) ? ", clear" : "",
                          (e.detail & PassFeedbackLoop) ? ", feedback loop" : "");
            break;
        case Kind::PassShaders:
            line = Format("%s pass shaders vs %#010llx ps %#010llx, color %s", frames.c_str(), U(e.a), U(e.b), Hex(e.c).c_str());
            break;
        default: continue;
        }
        if (d.times > 1) line += " x" + std::to_string(d.times);
        if (!w.Add(BlockWriter::Ordinary, line)) ++skipped;
    }
    (void)skipped;
}

struct GdsSample {
    std::uint64_t frame = 0;  ///< the guest frame that ended before the sample
    std::uint64_t submit = 0;
    double wait_ms = 0.0;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> values; ///< (dword index, value), nonzero only
};

// A capture's final, GPU-read check of the recurring float4 tables: the guest bytes, the upload generation and the
// image bytes as Vulkan holds them. A tiled image is not comparable byte for byte with guest memory.
struct ResourceSample {
    bool found = false, tiled = false, gpu_sampled = false, gpu_comparable = false, gpu_modified = false, gpu_dirty = false;
    bool size_limited = false, guest_stable = true;
    std::uint64_t uid = 0, address = 0, guest_bytes = 0, download_bytes = 0, uploads = 0;
    std::uint64_t guest_hash = 0, uploaded_hash = 0, gpu_hash = 0;
    bool uploaded_known = false;
    std::uint32_t format = 0, width = 0, height = 0;
    std::array<std::uint32_t, 8> gpu_words{};
};

// A GPU-written indirect argument buffer, read back once when the capture ends.
struct IndirectValueSample {
    std::uint64_t consumer_vs = 0, consumer_ps = 0, args = 0, producer = 0;
    enum Relation : std::uint8_t { GdsCopy, WriterBinding, Unknown } relation = Unknown;
    enum Status : std::uint8_t { Sampled, NotGpuWritten, InvalidMapping, Unavailable } status = Unavailable;
    bool dispatch = false, indexed = false, sampled = false;
    std::array<std::uint32_t, 5> words{};
};

// The nonzero dwords of the first GdsDwordsRead, at most MaxGdsValues.
inline std::vector<std::pair<std::uint32_t, std::uint32_t>> NonzeroDwords(const std::uint32_t* dwords,
                                                                          std::size_t count) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    for (std::size_t i = 0; i < std::min(count, GdsDwordsRead) && out.size() < MaxGdsValues; ++i) {
        if (dwords[i] != 0) {
            out.emplace_back(std::uint32_t(i), dwords[i]);
        }
    }
    return out;
}

struct Retention {
    std::size_t capacity = 0;
    std::uint64_t dropped = 0;
    std::array<std::uint64_t, KindCount> over_share{};
};

struct CaptureReport {
    std::vector<std::string> header;
    std::uint64_t session_id = 0, capture_index = 0;
    std::uint64_t first_frame = 0, last_frame = 0; ///< captured [first, last]
    bool complete = true;
    std::string incomplete_reason;
    std::vector<Event> events; ///< from first_frame - HistoryFrames on
    std::vector<FrameSummary> frames; ///< history and captured frames
    std::vector<GdsSample> gds;
    std::vector<TextureTracker::Entry> textures;
    std::uint64_t textures_evicted = 0;
    Retention retention;
    Snapshot game{}, session{};
    double capture_wait_ms = 0.0;
};

inline std::string StatsLine(const char* what, const Snapshot& s) {
    return Format("%s: %llu guest frames, %llu submissions, %llu GDS dispatches (%llu indirect), %llu GDS fills, "
                  "%llu copies in, %llu copies out, %llu indirect draws (%llu GPU-written args), %llu indirect "
                  "dispatches (%llu arguments copied back), %llu passes recorded, %llu feedback-loop passes (%llu general "
                  "layout), %llu captures",
                  what, U(Get(s, Count::GuestFrames)), U(Get(s, Count::Submissions)), U(Get(s, Count::GdsDispatches)),
                  U(Get(s, Count::GdsIndirectDispatches)), U(Get(s, Count::GdsFills)), U(Get(s, Count::GdsCopiesIn)),
                  U(Get(s, Count::GdsCopiesOut)), U(Get(s, Count::IndirectDraws)), U(Get(s, Count::IndirectDrawsGpuArgs)),
                  U(Get(s, Count::IndirectDispatches)), U(Get(s, Count::DispatchArgsCopies)), U(Get(s, Count::SessionPasses)),
                  U(Get(s, Count::FeedbackLoopPasses)), U(Get(s, Count::FeedbackLoopGeneral)),
                  U(Get(s, Count::CapturesRequested)));
}

inline std::string ResourceSampleLine(std::uint64_t session_id, const ResourceSample& s) {
    std::string line = Format("VISUAL DIAGNOSTICS RESOURCE SAMPLE S%llu uid %llu %s", U(session_id), U(s.uid),
                              Hex(s.address).c_str());
    if (!s.found) {
        line += ": image not live at capture end";
        return line;
    }
    line += Format(" %ux%u %s %llu bytes: uploads %llu, guest hash %s, uploaded hash %s (%s)", s.width, s.height,
                   FormatName(s.format) ? FormatName(s.format) : "unknown format", U(s.guest_bytes), U(s.uploads),
                   Hex(s.guest_hash).c_str(), Hex(s.uploaded_hash).c_str(),
                   s.uploaded_known ? "known" : "not kept");
    if (!s.gpu_sampled) {
        line += s.size_limited ? "; GPU bytes not sampled (image larger than the 64 KiB capture bound)"
                               : "; GPU bytes not sampled";
    } else {
        line += Format(", GPU hash %s at capture end (not proof of earlier draw inputs)", Hex(s.gpu_hash).c_str());
        if (!s.guest_stable) {
            line += " (guest memory changed during sampling: comparison inconclusive)";
        } else if (s.tiled || !s.gpu_comparable) {
            line += " (tiled image: not comparable byte for byte with guest memory)";
        } else if (s.gpu_hash == s.guest_hash) {
            line += " (GPU matches guest bytes)";
        } else if (s.gpu_modified || s.gpu_dirty) {
            line += " (GPU-written image: divergence expected, not a cache discrepancy)";
        } else if (s.uploaded_known && s.guest_bytes == s.download_bytes && s.uploaded_hash == s.guest_hash) {
            line += " (GPU DIFFERS from guest bytes; the last upload held the guest bytes: verified stale)";
        } else {
            line += " (GPU DIFFERS from guest bytes: verified divergence; guest changed after the last upload, shader "
                    "consumption not established)";
        }
        std::string words;
        for (std::size_t i = 0; i < s.gpu_words.size(); ++i) {
            if (s.gpu_words[i] || i < 4) words += Format("%s%08x", words.empty() ? "" : " ", s.gpu_words[i]);
        }
        if (!words.empty()) line += "; GPU words " + words;
        if (!s.tiled && s.format == 109 && s.gpu_sampled) {
            std::array<float, 4> texel{};
            std::memcpy(texel.data(), s.gpu_words.data(), sizeof(texel));
            line += Format("; first GPU texel %.6g %.6g %.6g %.6g", texel[0], texel[1], texel[2], texel[3]);
        }
    }
    return line;
}

inline std::string IndirectValueLine(std::uint64_t session_id, std::uint64_t first_frame, std::uint64_t last_frame,
                                     const IndirectValueSample& s) {
    std::string line = Format("VISUAL DIAGNOSTICS INDIRECT SAMPLE S%llu %s ", U(session_id),
                              FrameRange(first_frame, last_frame).c_str());
    if (s.dispatch) {
        line += Format("dispatch cs %#010llx args %s", U(s.consumer_vs), Hex(s.args).c_str());
    } else {
        line += Format("draw vs %#010llx ps %#010llx args %s", U(s.consumer_vs), U(s.consumer_ps), Hex(s.args).c_str());
    }
    line += s.relation == IndirectValueSample::GdsCopy        ? Format(" <- GDS copy-out offset %llu: ", U(s.producer))
            : s.relation == IndirectValueSample::WriterBinding ? Format(" <- writer binding cs %#010llx: ", U(s.producer))
                                                               : std::string(" <- producer unknown: ");
    if (!s.sampled) {
        switch (s.status) {
        case IndirectValueSample::NotGpuWritten: line += "not marked GPU-written at capture end"; break;
        case IndirectValueSample::InvalidMapping: line += "guest range is no longer mapped or resident"; break;
        case IndirectValueSample::Unavailable: line += "no readable buffer for the range"; break;
        case IndirectValueSample::Sampled: line += "copy did not complete"; break;
        }
        return line;
    }
    if (s.dispatch) {
        line += Format("groups %ux%ux%u (read after the capture finish; not proof of earlier draw inputs)", s.words[0],
                       s.words[1], s.words[2]);
    } else if (s.indexed) {
        line += Format("indexCount %u, instanceCount %u, firstIndex %u, vertexOffset %d, firstInstance %u "
                       "(read after the capture finish; not proof of earlier draw inputs)",
                       s.words[0], s.words[1], s.words[2], std::int32_t(s.words[3]), s.words[4]);
    } else {
        line += Format("vertexCount %u, instanceCount %u, firstVertex %u, firstInstance %u "
                       "(read after the capture finish; not proof of earlier draw inputs)",
                       s.words[0], s.words[1], s.words[2], s.words[3]);
    }
    return line;
}

inline std::string VerifiedDiscrepancyLine(std::uint64_t session_id, const ResourceSample& s) {
    return Format("VISUAL DIAGNOSTICS VERIFIED DISCREPANCY S%llu texture %s uid %llu %ux%u %s: GPU hash %s differs "
                  "from guest hash %s; uploads %llu, last upload %s",
                  U(session_id), Hex(s.address).c_str(), U(s.uid), s.width, s.height,
                  FormatName(s.format) ? FormatName(s.format) : "unknown format", Hex(s.gpu_hash).c_str(),
                  Hex(s.guest_hash).c_str(), U(s.uploads),
                  s.uploaded_known ? (s.guest_bytes == s.download_bytes && s.uploaded_hash == s.guest_hash
                                          ? "held the guest bytes (stale)"
                                          : "held other bytes (diverged)")
                                   : "hash not kept");
}

inline bool HasDetailedHistory(const std::vector<FrameSummary>& frames) {
    return std::any_of(frames.begin(), frames.end(), [](const FrameSummary& s) {
        return s.detail == FrameSummary::Detail::Full || s.detail == FrameSummary::Detail::Partial;
    });
}

inline std::vector<std::string> CaptureLines(const CaptureReport& r) {
    BlockWriter w;
    const std::uint64_t history_from = r.first_frame > HistoryFrames ? r.first_frame - HistoryFrames : 0;
    w.Add(BlockWriter::Meta,
          Format("capture %llu of session %llu: guest frames %llu-%llu (%llu complete frames requested), %s; history "
                 "frames %llu-%llu; capture GPU waits %.2f ms (one wait per captured frame, including its GDS and "
                 "GPU-read samples); rendering unchanged",
                 U(r.capture_index), U(r.session_id), U(r.first_frame), U(r.last_frame), U(CapturedFrames),
                 r.complete ? "complete" : ("INCOMPLETE: " + r.incomplete_reason).c_str(), U(history_from),
                 U(r.first_frame ? r.first_frame - 1 : 0), r.capture_wait_ms));
    for (const auto& line : r.header) w.Add(BlockWriter::Meta, line);
    w.Add(BlockWriter::Meta, StatsLine("this session", r.session));
    w.Add(BlockWriter::Meta, StatsLine("whole game", r.game));
    w.Add(BlockWriter::Meta, "this session: " + DiscrepancyText(r.session));
    w.Add(BlockWriter::Meta,
          RetentionLine(r.frames, r.retention.capacity, r.retention.dropped, r.retention.over_share));
    AddFrames(w, r.frames);
    AddTextureSummaries(w, r.textures, r.textures_evicted);
    for (const GdsSample& s : r.gds) {
        std::string line = Format("GDS after frame %llu (submission %llu, waited %.2f ms):", U(s.frame), U(s.submit), s.wait_ms);
        if (s.values.empty()) line += " all zero";
        for (const auto& [index, value] : s.values) line += Format(" [%u]=%u", index, value);
        w.Add(BlockWriter::Gds, line);
    }
    AddDependencies(w, r.events, r.first_frame, r.last_frame + 1, &r.session, HasDetailedHistory(r.frames));
    AddUnusual(w, r.events, r.first_frame, r.last_frame + 1);
    AddOrdinary(w, r.events, r.first_frame, r.last_frame + 1);
    return w.Finish(BlockBegin, BlockEnd);
}

struct SummaryReport {
    std::uint64_t session_id = 0, first_frame = 0, last_frame = 0, event_from = 0;
    long long seconds = 0;
    bool game_closed = false, capture_cut = false;
    std::vector<Event> events; ///< up to the last five seconds (SummaryEventFrames), clipped by the ring
    std::vector<FrameSummary> frames;
    std::vector<TextureTracker::Entry> textures;
    std::uint64_t textures_evicted = 0;
    Retention retention;
    Snapshot session{};
    std::string capture_note;
    std::vector<std::string> recent_samples;
};

inline std::vector<std::string> SummaryLines(const SummaryReport& r) {
    BlockWriter w;
    const std::uint64_t from = r.last_frame + 1 > HistoryFrames ? r.last_frame + 1 - HistoryFrames : 0;
    const std::uint64_t detail_first = std::max(from, r.first_frame);
    const std::uint64_t event_first = std::max(r.event_from, r.first_frame);
    w.Add(BlockWriter::Meta,
          Format("session %llu summary: %lld s, guest frames %llu-%llu; last %llu frames: %llu-%llu%s%s; no GPU wait",
                 U(r.session_id), r.seconds, U(r.first_frame), U(r.last_frame), U(r.last_frame + 1 - detail_first),
                 U(detail_first), U(r.last_frame), r.game_closed ? "; the game closed" : "",
                 r.capture_cut ? "; a capture was still running and did not complete" : ""));
    w.Add(BlockWriter::Meta, Format("event window: up to %llu frames (about five seconds at 60 FPS), clipped by the "
                                    "detailed history",
                                    U(SummaryEventFrames)));
    w.Add(BlockWriter::Meta, StatsLine("this session", r.session));
    if (!r.capture_note.empty()) w.Add(BlockWriter::Meta, r.capture_note);
    w.Add(BlockWriter::Meta, "this session: " + DiscrepancyText(r.session));
    w.Add(BlockWriter::Meta,
          RetentionLine(r.frames, r.retention.capacity, r.retention.dropped, r.retention.over_share));
    AddFrames(w, r.frames);
    AddTextureSummaries(w, r.textures, r.textures_evicted);
    if (!r.recent_samples.empty()) {
        w.Add(BlockWriter::Gds, "recent automatic samples (newest last):");
        for (const auto& line : r.recent_samples) w.Add(BlockWriter::Gds, line);
    }
    AddDependencies(w, r.events, event_first, r.last_frame + 1, &r.session, HasDetailedHistory(r.frames));
    AddUnusual(w, r.events, event_first, r.last_frame + 1);
    return w.Finish(SummaryBegin, SummaryEnd);
}

// ---------------------------------------------------------------------------------------------------------------
// GPU thread, once per guest submission. `sample_gds(GdsSample&)` waits for the GPU and fills the values; `header()`
// gives the header lines. Returns the capture block's lines when it finishes, otherwise nothing.

// The Visual Diagnostics session: session only, never saved. Each call returns the log lines it owes.
class Session {
public:
    using Clock = std::chrono::steady_clock;

    bool Active() const noexcept {
        return active_->load(std::memory_order_acquire);
    }

    explicit Session(std::atomic<bool>* active = &session_active, Recorder* timeline = nullptr)
        : active_(active), timeline_(timeline) {}

    std::vector<std::string> Start(Clock::time_point now, Capture& cap = capture, Counters& c = counters,
                                   History& h = history, TextureTracker& tracker = textures) {
        if (active_->load(std::memory_order_acquire)) return {};
        const Phase starting_phase = cap.State();
        const bool capture_running = starting_phase == Phase::Requested || starting_phase == Phase::Capturing;
        if (!capture_running) {
            tracker.Reset();
        }
        h.Grow();
        long long previous_stop = 0;
        std::uint64_t previous_id = 0;
        {
            std::lock_guard lock{mutex_};
            previous_stop = previous_stop_ns_;
            previous_id = previous_id_;
            start_ = {next_id_++, h.Frame(), h.Submit(), h.Dropped(), Take(c), Ns(now), h.BudgetDropped()};
            captures_ = 0;
            last_capture_ = {};
            recent_samples_.clear();
            problem_ = previous_stop != 0 && Ns(now) - previous_stop <= ProblemLinkWindow.count() * 1000000000ll;
            problem_until_ns_ = problem_ ? Ns(now) + ProblemWindow.count() * 1000000000ll : 0;
            scheduled_detailed_ = 0;
            anomaly_detailed_ = 0;
            capture_stale_hint.store(0, std::memory_order_relaxed);
            next_periodic_ns_ = Ns(now) + PeriodicInterval.count() * 1000000000ll;
            next_detailed_ns_ = Ns(now) + DetailedInterval.count() * 1000000000ll;
            next_problem_capture_ns_ = 0;
        }
        active_->store(true, std::memory_order_release);
        if (timeline_) {
            timeline_->Start(start_.id, start_.frame, start_.submit, now, start_.counters, gds_shaders.Keys(),
                             tracker.Seen(), h.Dropped(), HistoryOverShare(h));
        }
        std::vector<std::string> lines{Format(
            "Visual diagnostics: session %llu started at guest frame %llu; captures repeat automatically while it is on",
            U(Id()), U(start_.frame))};
        lines.push_back(Format("VISUAL DIAGNOSTICS MARKER S%llu start f=%llu sub=%llu", U(start_.id), U(start_.frame),
                               U(start_.submit)));
        if (problem_) {
            const double gap = double(Ns(now) - previous_stop) / 1e9;
            lines.push_back(Format("VISUAL DIAGNOSTICS PROBLEM MARKER S%llu linked=S%llu gap=%.1f s", U(start_.id),
                                   U(previous_id), gap));
        }
        const Phase phase = cap.State();
        initial_pending_ = phase == Phase::Requested || phase == Phase::Capturing;
        if (initial_pending_) {
            lines.push_back("Visual diagnostics: the initial detailed capture is queued after the running one");
        }
        auto request = RequestCapture(cap, c, true);
        if (!request.empty() && request.front() != "Visual diagnostics: a capture is already running") {
            initial_pending_ = false;
        } else {
            initial_pending_ = true;
        }
        for (auto& line : request) lines.push_back(std::move(line));
        return lines;
    }

    std::vector<std::string> RequestCapture(Capture& cap = capture, Counters& c = counters, bool detailed = true) {
        if (!Active()) return {};
        if (!cap.Request(detailed)) return {"Visual diagnostics: a capture is already running"};
        Add(Count::CapturesRequested, 1, c);
        std::lock_guard lock{mutex_};
        ++captures_;
        return {Format("Visual diagnostics: capture %llu of session %llu requested (%s)", U(captures_), U(start_.id),
                       detailed ? "detailed" : "periodic"),
                Format("VISUAL DIAGNOSTICS MARKER S%llu capture %llu request detailed=%u", U(start_.id), U(captures_),
                       unsigned(detailed))};
    }

    // GPU thread, once per submission: starts a periodic sample or a detailed capture when due. No GPU wait.
    std::vector<std::string> AutoCapture(Clock::time_point now, Capture& cap = capture, Counters& c = counters) {
        if (!Active()) return {};
        const Phase phase = cap.State();
        if (phase == Phase::Requested || phase == Phase::Capturing) return {};
        if (initial_pending_) {
            initial_pending_ = false;
            auto lines = RequestCapture(cap, c, true);
            if (lines.empty() || lines.front() == "Visual diagnostics: a capture is already running") {
                initial_pending_ = true;
            }
            return lines;
        }
        const long long at = Ns(now);
        const auto requested = [](const std::vector<std::string>& lines) {
            return !lines.empty() && lines.front() != "Visual diagnostics: a capture is already running";
        };
        const bool stale = capture_stale_hint.load(std::memory_order_relaxed) != 0;
        if (stale && anomaly_detailed_.load(std::memory_order_relaxed) < MaxAnomalyDetailed &&
            at >= next_problem_capture_ns_.load(std::memory_order_relaxed)) {
            auto lines = RequestCapture(cap, c, true);
            if (requested(lines)) {
                capture_stale_hint.store(0, std::memory_order_relaxed);
                ++anomaly_detailed_;
                next_problem_capture_ns_.store(at + ProblemCaptureSpacing.count() * 1000000000ll,
                                               std::memory_order_relaxed);
                next_periodic_ns_.store(at + PeriodicInterval.count() * 1000000000ll, std::memory_order_relaxed);
            }
            return lines;
        }
        if (at >= next_detailed_ns_.load(std::memory_order_relaxed) &&
            scheduled_detailed_.load(std::memory_order_relaxed) < MaxScheduledDetailed) {
            auto lines = RequestCapture(cap, c, true);
            if (requested(lines)) {
                ++scheduled_detailed_;
                next_detailed_ns_.store(at + DetailedInterval.count() * 1000000000ll, std::memory_order_relaxed);
            }
            return lines;
        }
        if (at >= next_periodic_ns_.load(std::memory_order_relaxed)) {
            auto lines = RequestCapture(cap, c, false);
            if (requested(lines)) {
                next_periodic_ns_.store(
                    at + (ProblemActive(now) ? ProblemInterval : PeriodicInterval).count() * 1000000000ll,
                    std::memory_order_relaxed);
            }
            return lines;
        }
        return {};
    }

    // Called after a capture finishes: space the next periodic sample and detailed capture. No GPU wait.
    void NoteCaptureFinished(Clock::time_point now, bool detailed) const {
        const long long at = Ns(now);
        next_periodic_ns_.store(at + (ProblemActive(now) ? ProblemInterval : PeriodicInterval).count() * 1000000000ll,
                                std::memory_order_relaxed);
        if (detailed) {
            next_detailed_ns_.store(at + DetailedInterval.count() * 1000000000ll, std::memory_order_relaxed);
        }
    }

    void NoteSample(const std::string& line) const {
        std::lock_guard lock{mutex_};
        if (recent_samples_.size() >= MaxRecentSamples) {
            recent_samples_.erase(recent_samples_.begin());
        }
        recent_samples_.push_back(line);
    }

    std::vector<std::string> RecentSamples() const {
        std::lock_guard lock{mutex_};
        return recent_samples_;
    }

    bool ProblemActive(Clock::time_point now) const {
        return problem_ && Ns(now) < problem_until_ns_;
    }

    // Ends the session and writes its summary from the history: no GPU wait, safe from any thread.
    std::vector<std::string> Stop(Clock::time_point now, bool game_closed, const Capture& cap = capture,
                                  Counters& c = counters, History& h = history, TextureTracker& tracker = textures) {
        if (!active_->exchange(false, std::memory_order_acq_rel)) return {};
        SessionStart start;
        std::uint64_t captures = 0;
        {
            std::lock_guard lock{mutex_};
            start = start_;
            captures = captures_;
        }
        if (timeline_) {
            timeline_->Stop(now, game_closed, captures, c, h.Frame(), gds_shaders.Keys(), tracker.Seen(), h.Dropped(),
                            HistoryOverShare(h));
        }
        const long long seconds = std::max((Ns(now) - start.ns) / 1000000000ll, 0ll);
        const Phase phase = cap.State();
        const bool running = phase == Phase::Requested || phase == Phase::Capturing;
        std::string line = Format("Visual diagnostics: session %llu stopped after %lld s, %llu captures", U(start.id),
                                  seconds, U(captures));
        if (running) {
            line += game_closed ? "; the game closed during a capture, the last complete one stays in the log"
                                : "; the running capture finishes on its own";
        } else if (game_closed) {
            line += "; the game closed";
        }
        SummaryReport r;
        r.session_id = start.id;
        r.first_frame = start.frame;
        const std::uint64_t frame = h.Frame();
        r.last_frame = frame > start.frame ? frame - 1 : start.frame;
        r.seconds = seconds;
        r.game_closed = game_closed;
        r.capture_cut = running && game_closed;
        const std::uint64_t detail_from = std::max(
            r.last_frame + 1 > HistoryFrames ? r.last_frame + 1 - HistoryFrames : 0, start.frame);
        r.event_from = std::max(
            r.last_frame + 1 > SummaryEventFrames ? r.last_frame + 1 - SummaryEventFrames : 0, start.frame);
        r.events = h.Read(r.event_from);
        r.frames = h.Summaries(detail_from, r.last_frame + 1);
        r.textures = tracker.Ranked(RankedTextures);
        r.textures_evicted = tracker.Evicted();
        r.retention = {h.DetailCapacity(), h.Dropped() - start.dropped, OverShareSince(h.BudgetDropped(), start.over_share)};
        r.session = Since(Take(c), start.counters);
        r.recent_samples = RecentSamples();
        {
            std::lock_guard lock{mutex_};
            previous_stop_ns_ = Ns(now);
            previous_id_ = start.id;
        }
        if (const auto last = CapturedDependencies(); last.relations) {
            r.capture_note = Format("last capture %llu: %llu distinct indirect relations (%llu GDS copy-out, %llu writer "
                                    "binding, %llu unknown), kept apart from the last %llu frames",
                                    U(last.index), U(last.relations), U(last.verified), U(last.binding), U(last.unknown),
                                    U(HistoryFrames));
        }
        std::vector<std::string> lines{line,
                                       Format("VISUAL DIAGNOSTICS MARKER S%llu stop f=%llu captures=%llu%s", U(start.id),
                                              U(r.last_frame), U(captures), game_closed ? " game-closed" : "")};
        for (auto& l : SummaryLines(r)) lines.push_back(std::move(l));
        if (!running) h.Shrink();
        return lines;
    }

    std::uint64_t Id() const {
        std::lock_guard lock{mutex_};
        return start_.id;
    }
    std::uint64_t Captures() const {
        std::lock_guard lock{mutex_};
        return captures_;
    }
    Recorder* Timeline() const { return timeline_; }
    std::array<std::uint64_t, KindCount> StartOverShare() const {
        std::lock_guard lock{mutex_};
        return start_.over_share;
    }
    Snapshot StartCounters() const {
        std::lock_guard lock{mutex_};
        return start_.counters;
    }
    std::uint64_t StartDropped() const {
        std::lock_guard lock{mutex_};
        return start_.dropped;
    }

    struct LastCapture {
        std::uint64_t index = 0, relations = 0, verified = 0, binding = 0, unknown = 0;
    };
    // Keeps the capture's dependency totals for the session summary even when the last 30 frames contain no indirect
    // work (the capture block itself is bounded and may omit individual relation lines).
    void NoteCaptureDependencies(std::uint64_t index, const DependencySummary& summary, bool detailed = true) const {
        std::lock_guard lock{mutex_};
        if (!detailed && last_capture_.relations != 0) {
            return;
        }
        last_capture_ = {index, summary.relations, summary.verified, summary.binding, summary.unknown};
    }
    LastCapture CapturedDependencies() const {
        std::lock_guard lock{mutex_};
        return last_capture_;
    }

private:
    static long long Ns(Clock::time_point t) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
    }

    std::atomic<bool>* active_;
    Recorder* timeline_;
    mutable std::mutex mutex_;
    SessionStart start_;
    mutable LastCapture last_capture_{};
    std::uint64_t next_id_ = 1, captures_ = 0;
    mutable std::atomic<long long> next_periodic_ns_{0}, next_detailed_ns_{0}, next_problem_capture_ns_{0};
    mutable std::atomic<std::uint64_t> scheduled_detailed_{0}, anomaly_detailed_{0};
    std::atomic<bool> problem_{false};
    std::atomic<long long> problem_until_ns_{0};
    std::atomic<bool> initial_pending_{false};
    long long previous_stop_ns_ = 0;
    std::uint64_t previous_id_ = 0;
    mutable std::vector<std::string> recent_samples_;
};

inline Session session{&session_active, &recorder};

// Present thread, once a frame: the timeline's checkpoint when one is due.
inline void TickTimeline(std::chrono::steady_clock::time_point now, const Waits& waits) {
    if (!recorder.Busy()) return;
    recorder.Tick(now, counters, history.Frame(), gds_shaders.Keys(), textures.Seen(), history.Dropped(),
                  HistoryOverShare(history), waits);
}

class Collector {
public:
    template <typename SampleGds, typename Header>
    std::vector<std::string> OnSubmit(SampleGds&& sample_gds, Header&& header, const Session& owner = session,
                                      Capture& cap = capture, History& events = history, Counters& source = counters,
                                      TextureTracker& tracker = textures,
                                      std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
        const std::uint64_t submit = events.NextSubmit();
        Add(Count::Submissions, 1, source);
        const std::uint64_t frame = events.Frame();
        const Capture::Step step = cap.OnSubmit(frame, now);
        if (step == Capture::Step::None) return {};
        const bool final = step == Capture::Step::Finish;
        const bool detailed = cap.Detailed();
        const std::uint64_t frames = cap.Frames();
        if (step == Capture::Step::Began) {
            report_ = {};
            report_.first_frame = cap.FirstFrame();
            return {Format("VISUAL DIAGNOSTICS MARKER S%llu capture %llu begin f=%llu frames=%llu detailed=%u",
                           U(owner.Id()), U(owner.Captures()), U(report_.first_frame), U(frames), unsigned(detailed))};
        }
        if (final) {
            report_.complete = true;
            report_.last_frame = report_.first_frame + frames - 1;
            const std::uint64_t history_from =
                report_.first_frame > HistoryFrames ? report_.first_frame - HistoryFrames : 0;
            report_.events = events.Read(history_from);
            report_.frames = events.Summaries(history_from, report_.last_frame + 1);
        }
        if (step != Capture::Step::Expired) {
            GdsSample sample;
            sample.frame = frame - 1;
            sample.submit = submit;
            if constexpr (std::is_invocable_v<SampleGds&, GdsSample&, bool, bool, const std::vector<Event>&,
                                              std::uint64_t, std::uint64_t>) {
                sample_gds(sample, final, detailed, report_.events, report_.first_frame, report_.last_frame);
            } else if constexpr (std::is_invocable_v<SampleGds&, GdsSample&, bool>) {
                sample_gds(sample, final);
            } else {
                sample_gds(sample);
            }
            report_.capture_wait_ms += sample.wait_ms;
            report_.gds.push_back(std::move(sample));
            if (step == Capture::Step::Sample) return {};
        }
        if (!final) {
            report_.complete = false;
            report_.incomplete_reason = "no complete guest frame within 10 s (loading or paused?)";
            if (owner.Timeline()) {
                owner.Timeline()->Note(AnomalyKind::CaptureIncomplete, "capture no complete guest frame within 10 s",
                                       frame, submit);
            }
            report_.last_frame = std::max(frame, report_.first_frame);
        }
        report_.session_id = owner.Id();
        report_.capture_index = owner.Captures();
        report_.retention = {events.DetailCapacity(), events.Dropped() - owner.StartDropped(),
                             OverShareSince(events.BudgetDropped(), owner.StartOverShare())};
        report_.game = Take(source);
        report_.session = Since(report_.game, owner.StartCounters());
        report_.textures = tracker.Ranked(RankedTextures);
        report_.textures_evicted = tracker.Evicted();
        std::vector<std::string> lines{Format(
            "VISUAL DIAGNOSTICS MARKER S%llu capture %llu end f=%llu %s detailed=%u", U(report_.session_id),
            U(report_.capture_index), U(report_.last_frame), report_.complete ? "complete" : "incomplete",
            unsigned(detailed))};
        if (final) {
            const auto deps = FindDependencies(report_.events, report_.first_frame, report_.last_frame + 1);
            DependencySummary summary;
            summary.relations = deps.size();
            for (const auto& dep : deps) {
                summary.verified += dep.relation == Dependency::GdsCopy;
                summary.binding += dep.relation == Dependency::WriterBinding;
                summary.unknown += dep.relation == Dependency::Unknown;
            }
            owner.NoteCaptureDependencies(report_.capture_index, summary, detailed);
            if (detailed) {
                report_.header = header();
                for (auto& line : CaptureLines(report_)) lines.push_back(std::move(line));
            } else {
                const std::string sample =
                    Format("VISUAL DIAGNOSTICS PERIODIC SAMPLE S%llu f=%llu relations=%zu textures=%zu complete",
                           U(report_.session_id), U(report_.last_frame), summary.relations, report_.textures.size());
                lines.push_back(sample);
                owner.NoteSample(sample);
            }
        } else {
            if (detailed) {
                report_.header = header();
                for (auto& line : CaptureLines(report_)) lines.push_back(std::move(line));
            } else {
                const std::string sample = Format("VISUAL DIAGNOSTICS PERIODIC SAMPLE S%llu f=%llu unavailable (no "
                                                  "complete frame within 10 s)",
                                                  U(report_.session_id), U(report_.last_frame));
                lines.push_back(sample);
                owner.NoteSample(sample);
            }
        }
        owner.NoteCaptureFinished(now, detailed);
        report_ = {};
        cap.Finished(now);
        if (!owner.Active()) events.Shrink();
        return lines;
    }

private:
    CaptureReport report_;
};

inline std::string StartupLine(std::string_view subgroups, bool wave64_lowered, bool feedback_loop_extension,
                               bool clip_distance_emulation, unsigned spawn_loop_revision,
                               std::string_view shortcut = "F3", bool shortcut_blocked = false) {
    std::string line = "Visual effects: compute subgroups ";
    line += subgroups;
    line += wave64_lowered ? ", 64-lane ballots emulated" : ", native";
    line += feedback_loop_extension ? "; feedback loops use VK_EXT_attachment_feedback_loop_layout"
                                    : "; feedback loops use the general layout "
                                      "(VK_EXT_attachment_feedback_loop_layout and _dynamic_state not both available)";
    line += clip_distance_emulation ? "; clip distances emulated" : "";
    line += "; GDS compute shader cache revision r" + std::to_string(spawn_loop_revision);
    line += "; Visual Diagnostics: ";
    line += shortcut.empty()   ? std::string("no keyboard shortcut")
            : shortcut_blocked ? std::string(shortcut) + " is pad recording's while ALN_PAD_RECORD is set, not a toggle"
                               : std::string(shortcut) + " starts and stops recording; captures repeat automatically";
    return line;
}

} // namespace AlnVisualDiag
