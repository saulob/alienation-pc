// ALN-GNXP8B: visual-effects diagnostics (counters, history, minute line, F1 capture block) and the texture cache's
// uploaded-content check. Production headers and sources; no Vulkan device, no game data.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "aln_overlay_box.h"
#include "aln_visual_diag.h"
#include "aln_diag_copy.h"
#include "video_core/texture_cache/recheck_range.h"
#include "video_core/texture_cache/uploaded_content.h"

namespace {

namespace Diag = AlnVisualDiag;
using Clock = std::chrono::steady_clock;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                      \
        }                                                                                          \
    } while (0)

bool Has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

size_t Count(const std::string& text, const std::string& part) {
    size_t n = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) {
        ++n;
    }
    return n;
}

std::string ReadSource(const char* relative) {
    std::ifstream in(std::string(ALN_SOURCE_DIR) + "/" + relative, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string Function(const std::string& source, const std::string& signature) {
    const size_t start = source.find(signature);
    if (start == std::string::npos) {
        return {};
    }
    const size_t end = source.find("\n}\n", start);
    return source.substr(start, end == std::string::npos ? std::string::npos : end - start + 3);
}

// --- Texture cache: the uploaded-content check -------------------------------------------------------------------

struct Texture {
    std::vector<u8> bytes;
    VideoCore::UploadedContent uploaded;
    std::vector<u8> on_gpu;
    // RefreshImage: skip when the bytes still equal the last upload, else upload and remember them.
    void Refresh() {
        if (!uploaded.Unchanged(bytes.data(), bytes.size())) {
            on_gpu = bytes;
            uploaded.Uploaded(VideoCore::UploadedContent::Hash(bytes.data(), bytes.size()));
        }
    }
    void NeighbourFault() {}
};

Texture MakeTexture(size_t size, u8 fill) {
    Texture t;
    t.bytes.assign(size, fill);
    t.on_gpu = t.bytes;
    t.Refresh();
    return t;
}

void TestChangePastFirstTexelsUploads() {
    // An 8x96 RGBA32F table (12 KiB): the old check hashed only the first 8x8 texels (1 KiB).
    Texture t = MakeTexture(8 * 96 * 16, 0x11);
    t.NeighbourFault();
    t.bytes[8 * 8 * 16 + 5] = 0x77;
    t.Refresh();
    CHECK(t.on_gpu == t.bytes);
}

void TestContentBackToAnOlderGenerationUploads() {
    Texture t = MakeTexture(4096, 0xA0);
    const std::vector<u8> a = t.bytes;
    std::vector<u8> b = a;
    b[100] = 0xB0;
    // A: a neighbour's fault snapshots A, nothing changed.
    t.NeighbourFault();
    t.Refresh();
    CHECK(t.on_gpu == a);
    // B arrives and is uploaded (as the CPU-dirty path does).
    t.NeighbourFault();
    t.bytes = b;
    t.Refresh();
    CHECK(t.on_gpu == b);
    // Back to A: a hash kept from the first round would match and leave B on the GPU.
    t.NeighbourFault();
    t.bytes = a;
    t.Refresh();
    CHECK(t.on_gpu == a);
}

void TestUnchangedBytesSkipUpload() {
    Texture t = MakeTexture(2048, 0x33);
    t.on_gpu.assign(2048, 0x00); // marks that no upload happened
    t.NeighbourFault();
    t.Refresh();
    // A check with the same bytes as the last upload does not upload.
    CHECK(t.on_gpu == std::vector<u8>(2048, 0x00));
    // A later neighbour fault keeps the uploaded baseline, not bytes written since.
    t.NeighbourFault();
    t.bytes[7] = 0x44;
    t.NeighbourFault();
    t.Refresh();
    CHECK(t.on_gpu == t.bytes);
}

void TestRecheckRanges() {
    using VideoCore::HeadRecheckRange;
    using VideoCore::TailRecheckRange;
    // A 2 KiB table inside one 4 KiB page: both checks cover the whole image, the page's neighbours are the risk.
    CHECK((HeadRecheckRange(0x1600, 0x1E00, 0x2000) == VideoCore::RecheckRange{0x1600, 0x1E00}));
    CHECK((TailRecheckRange(0x1600, 0x1E00, 0x1000) == VideoCore::RecheckRange{0x1600, 0x1E00}));
    // The same table starting 0x200 before the page end spans two pages: the head and tail are split there.
    CHECK((HeadRecheckRange(0x1E00, 0x2600, 0x2000) == VideoCore::RecheckRange{0x1E00, 0x2000}));
    CHECK((TailRecheckRange(0x1E00, 0x2600, 0x2000) == VideoCore::RecheckRange{0x2000, 0x2600}));
    // A page-aligned end has no tail bytes.
    CHECK(TailRecheckRange(0x1E00, 0x2000, 0x2000).Empty());
    CHECK(!HeadRecheckRange(0x1E00, 0x2000, 0x2000).Empty());
}

void TestFingerprintFollowsUploadedSnapshot() {
    // Guest memory is at A when the upload starts, changes to B before the snapshot, and returns
    // to A later. The fingerprint is B: A must be uploaded, not skipped as the earlier bytes.
    std::vector<u8> a(2048, 0x51), b = a;
    b[1000] = 0x52;
    VideoCore::UploadedContent content;
    content.Uploaded(VideoCore::UploadedContent::Hash(b.data(), b.size()));
    CHECK(!content.Unchanged(a.data(), a.size()));
    CHECK(content.Unchanged(b.data(), b.size()));
}

void TestUploadedContentIdentity() {
    VideoCore::UploadedContent content;
    std::vector<u8> a(64, 0x10), b = a;
    b[9] = 0x20;
    CHECK(!content.Unchanged(a.data(), a.size()));
    content.Uploaded(VideoCore::UploadedContent::Hash(a.data(), a.size()));
    CHECK(content.Valid() && content.Unchanged(a.data(), a.size()));
    CHECK(!content.Unchanged(b.data(), b.size()));
    // A -> B -> A: the bytes are what the image already holds, so no upload is needed.
    content.Uploaded(VideoCore::UploadedContent::Hash(b.data(), b.size()));
    CHECK(!content.Unchanged(a.data(), a.size()));
    content.Uploaded(VideoCore::UploadedContent::Hash(a.data(), a.size()));
    CHECK(content.Unchanged(a.data(), a.size()));
    content.Invalidate();
    CHECK(!content.Valid() && !content.Unchanged(a.data(), a.size()));
}

// --- Counters, tally and history ---------------------------------------------------------------------------------

void TestSnapshotCarriesOneGeneration() {
    using VideoCore::UploadedContent;
    // The draw uploads one captured copy. A later guest write must not change what an earlier
    // draw already captured, and the fingerprint is of the captured bytes only.
    std::vector<u8> generation_a(2048, 0x11);
    std::vector<u8> generation_b = generation_a;
    generation_b[1024] = 0x22;
    const std::vector<u8> snapshot_a = generation_a;
    UploadedContent content;
    content.Uploaded(UploadedContent::Hash(snapshot_a.data(), snapshot_a.size()));
    CHECK(content.Valid());
    CHECK(content.Unchanged(snapshot_a.data(), snapshot_a.size()));
    content.Uploaded(UploadedContent::Hash(generation_b.data(), generation_b.size()));
    CHECK(!content.Unchanged(snapshot_a.data(), snapshot_a.size()));
    CHECK(content.Unchanged(generation_b.data(), generation_b.size()));
    CHECK(UploadedContent::Hash(snapshot_a.data(), snapshot_a.size()) !=
          UploadedContent::Hash(generation_b.data(), generation_b.size()));
}

void TestShaderTally() {
    Diag::ShaderTally tally;
    for (int i = 0; i < 5; ++i) tally.Note(0xfca3a4be);
    for (int i = 0; i < 3; ++i) tally.Note(0xc7ba9905);
    tally.Note(0x3f9777e3);
    std::array<std::uint64_t, Diag::ShaderTally::Slots> previous{};
    auto top = tally.TopSince(previous, 2);
    CHECK(top.size() == 2 && top[0].hash == 0xfca3a4be && top[0].uses == 5 && top[1].hash == 0xc7ba9905);
    Diag::ShaderTally full;
    for (std::uint64_t i = 0; i < 2 * Diag::ShaderTally::Slots; ++i) full.Note(1 + i * Diag::ShaderTally::Slots);
    CHECK(full.Untracked() > 0);
}

// --- History -----------------------------------------------------------------------------------------------------

void TestHistoryFramesAndWrap() {
    static Diag::History h;
    h.Record(Diag::Kind::GdsFill, 0, 1);
    CHECK(h.NextSubmit() == 0);
    h.Record(Diag::Kind::GdsFill, 0, 2);
    CHECK(h.EndFrame(false) == 0);
    h.Record(Diag::Kind::GdsFill, 0, 3);
    auto events = h.Read(0);
    CHECK(events.size() == 4);
    CHECK(events[0].frame == 0 && events[0].submit == 0 && events[1].submit == 1 && events[1].frame == 0);
    CHECK(events[2].kind == Diag::Kind::FrameEnd && events[2].a == 0);
    CHECK(events[3].frame == 1 && h.Read(1).size() == 1);
    const auto first = h.Summaries(0, 1);
    CHECK(first.size() == 1 && first[0].ended && first[0].kinds[std::size_t(Diag::Kind::GdsFill)] == 2 &&
          first[0].submits == 1 && first[0].detail == Diag::FrameSummary::Detail::Full);
    // Many frames of 100 events wrap the ring; the order stays, and old frames keep their summaries.
    for (int f = 0; f < 200; ++f) {
        for (int i = 0; i < 100; ++i) h.Record(Diag::Kind::IndirectDraw, 1, std::uint64_t(f) * 1000 + i);
        h.EndFrame(false);
    }
    events = h.Read(0);
    CHECK(events.size() <= Diag::History::Capacity && events.size() > Diag::History::Capacity - 200);
    bool ordered = true;
    for (size_t i = 1; i < events.size(); ++i) ordered &= events[i].seq > events[i - 1].seq;
    CHECK(ordered && events.back().kind == Diag::Kind::FrameEnd);
    const auto summaries = h.Summaries(h.Frame() - 120, h.Frame());
    CHECK(summaries.size() == 120);
    bool all_ended = true;
    for (const auto& s : summaries) all_ended &= s.ended && s.kinds[std::size_t(Diag::Kind::IndirectDraw)] == 100;
    CHECK(all_ended);
    CHECK(summaries.front().detail == Diag::FrameSummary::Detail::SummaryOnly);
    CHECK(summaries.back().detail == Diag::FrameSummary::Detail::Full);
    // Older than the summary table: unavailable, never "did not end".
    const auto gone = h.Summaries(0, 2);
    CHECK(gone.size() == 2 && gone[0].detail == Diag::FrameSummary::Detail::Unavailable);
}

// A frame takes at most a fortieth of the detailed history for ordinary events; important ones always go in.
void TestFrameShare() {
    static Diag::History h;
    for (int f = 0; f < 3; ++f) {
        for (int i = 0; i < 300; ++i) h.Record(Diag::Kind::GdsCopyOut, 0, 12, 16, 0x1129000000 + i);
        h.EndFrame(false);
    }
    // One very busy frame, with texture findings at its end.
    for (int i = 0; i < 100000; ++i) h.Record(Diag::Kind::GdsFill, 0, 0, 4, 0);
    h.Record(Diag::Kind::TextureCheck, Diag::CheckDetail(Diag::Check::Rewritten, Diag::Discrepancy::StaleNoUpload),
             0x110a5e1400, 2048 | (41ull << 32), Diag::PackImage(109, 8, 16));
    h.EndFrame(false);
    const auto frames = h.Summaries(0, 4);
    const std::size_t share = Diag::History::Capacity / Diag::History::FrameShareDivisor;
    CHECK(frames[3].kinds[std::size_t(Diag::Kind::GdsFill)] == 100000);
    CHECK(frames[3].budget_dropped[std::size_t(Diag::Kind::GdsFill)] == 100000 - share);
    CHECK(frames[3].detail == Diag::FrameSummary::Detail::Partial);
    CHECK(frames[3].findings[std::size_t(Diag::Discrepancy::StaleNoUpload)] == 1);
    // The frames before it keep their events (as far as their own share went).
    const auto events = h.Read(0);
    std::size_t copies = 0, findings = 0;
    for (const auto& e : events) {
        copies += e.kind == Diag::Kind::GdsCopyOut;
        findings += e.kind == Diag::Kind::TextureCheck;
    }
    if (copies != 3 * share || findings != 1) std::printf("frame share: copies %zu findings %zu share %zu\n", copies, findings, share);
    CHECK(copies == 3 * share && findings == 1);
    CHECK(h.BudgetDropped()[std::size_t(Diag::Kind::GdsCopyOut)] == 3 * (300 - share));
}

// Growing and shrinking while writers record: nothing torn, nothing freed under a writer, events carried over.
void TestGrowShrinkWithWriters() {
    static Diag::History h;
    for (int i = 0; i < 1000; ++i) {
        h.Record(Diag::Kind::Pass, 0, std::uint64_t(i), std::uint64_t(i) * 3, std::uint64_t(i) ^ 0x5555);
        if (i % 100 == 99) h.EndFrame(false);
    }
    const std::size_t base_bytes = h.Bytes();
    h.Grow();
    CHECK(h.DetailCapacity() == Diag::History::SessionCapacity && h.Read(0).size() == 1010);
    const std::size_t session_bytes = h.Bytes();
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> torn{0};
    std::vector<std::thread> writers;
    for (int t = 0; t < 4; ++t) {
        writers.emplace_back([&, t] {
            for (std::uint64_t i = 0; !stop.load(); ++i) {
                const std::uint64_t a = std::uint64_t(t) << 40 | i;
                h.Record(Diag::Kind::Pass, 0, a, a * 3, a ^ 0x5555);
                if (i % 997 == 0 && t == 0) h.EndFrame(false);
            }
        });
    }
    for (int round = 0; round < 20; ++round) {
        for (const auto& e : h.Read(0)) torn += (e.kind == Diag::Kind::Pass && (e.b != e.a * 3 || e.c != (e.a ^ 0x5555)));
        if (round % 2) h.Grow(); else h.Shrink();
    }
    stop = true;
    for (auto& w : writers) w.join();
    CHECK(torn.load() == 0);
    h.Shrink();
    CHECK(h.DetailCapacity() == Diag::History::Capacity && h.Bytes() == base_bytes);
    std::printf("history: event slot %zu bytes; permanent rings %zu bytes; during a session %zu bytes (%zu detailed + %zu "
                "important events); frame summaries %zu frames\n",
                sizeof(Diag::History::Slot), base_bytes, session_bytes, Diag::History::SessionCapacity,
                Diag::History::ImportantCapacity, Diag::History::SummaryFrames);
}

// alienation_264's session: 8836 frames in 147 s, per frame about 203 passes, 132 GDS dispatches, 163 fills, 136 copies
// in, 238 copies out, 98 indirect draws, 53 indirect dispatches, written buffer bindings and texture checks.
struct Workload264 {
    std::uint64_t seed = 264;
    std::uint64_t Next() {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return seed >> 33;
    }
    // Events of one frame, the busy ones up to eight times as many; returns how many were recorded.
    std::size_t Frame(Diag::History& h, int index, Diag::TextureTracker* tracker = nullptr) {
        const int scale = index % 37 == 0 ? 8 : 1;
        const int submissions = 1 + int(Next() % 4);
        std::size_t n = 0;
        const auto rec = [&](Diag::Kind kind, std::uint8_t detail, std::uint64_t a, std::uint64_t b = 0, std::uint64_t c = 0) {
            h.Record(kind, detail, a, b, c);
            ++n;
        };
        for (int s = 0; s < submissions; ++s) {
            for (int r = 0; r < scale; ++r) {
                for (int i = 0; i < 203 / submissions; ++i) rec(Diag::Kind::Pass, i == 0 ? Diag::PassClear : 0, 0x1077660000 + i * 0x100000, Diag::PackImage(44, 2560, 1440));
                for (int i = 0; i < 163 / submissions; ++i) rec(Diag::Kind::GdsFill, 0, std::uint64_t(i % 40) * 4, 4, 0);
                for (int i = 0; i < 136 / submissions; ++i) rec(Diag::Kind::GdsCopyIn, 0, std::uint64_t(i % 40) * 4, 4, 0x1128000000 + (i % 40) * 64);
                for (int i = 0; i < 132 / submissions; ++i) rec(Diag::Kind::GdsDispatch, 0, 0x10000 + i % 60, 0);
                for (int i = 0; i < 100 / submissions; ++i) rec(Diag::Kind::BufferWrite, 0, 0x9b475fb2, 0x112a000000 + (i % 20) * 0x1000, 4096);
                for (int i = 0; i < 238 / submissions; ++i) rec(Diag::Kind::GdsCopyOut, 0, 12 + (i % 30) * 4, 16, 0x1129000000 + (i % 30) * 0x100);
                for (int i = 0; i < 98 / submissions; ++i) rec(Diag::Kind::IndirectDraw, 1, 0xa24eeb20 + i % 10, 0xeac28fcc, 0x1129000000 + (i % 30) * 0x100);
                for (int i = 0; i < 53 / submissions; ++i) rec(Diag::Kind::IndirectDispatch, 1, 0x4047a33c, 0, 0x112a000100 + (i % 20) * 0x1000);
            }
            h.NextSubmit();
        }
        // About one missed invalidation every five frames, as in the log.
        if (index % 5 == 0) {
            rec(Diag::Kind::TextureCheck, Diag::CheckDetail(Diag::Check::PartialPage, Diag::Discrepancy::MissedInvalidation),
                0x110a460c00, 6144 | (42ull << 32), Diag::PackImage(109, 8, 48));
            if (tracker) tracker->NoteCheck(0x110a460c00, 42, Diag::PackImage(109, 8, 48), 6144, Diag::Check::PartialPage,
                                            Diag::Discrepancy::MissedInvalidation, h.Frame());
        }
        h.EndFrame(false);
        return n + 1;
    }
};

// How many of the newest frames the previous ring (8192 events, frames rebuilt from events, frame end markers in the
// same ring) still described: walking back from the newest, until the events no longer fit.
std::size_t FramesTheOldRingHeld(const std::vector<std::size_t>& per_frame) {
    std::size_t total = 0, frames = 0;
    for (auto it = per_frame.rbegin(); it != per_frame.rend(); ++it) {
        total += *it;
        if (total > Diag::History::Capacity) break;
        ++frames;
    }
    return frames;
}

void TestHeavyWorkload264() {
    static Diag::History h;
    Diag::TextureTracker tracker;
    Workload264 work;
    std::vector<std::size_t> per_frame;
    // Without a session: the permanent ring; every frame still has its summary.
    for (int f = 0; f < 60; ++f) per_frame.push_back(work.Frame(h, f));
    auto summaries = h.Summaries(h.Frame() - 30, h.Frame());
    std::size_t ended = 0;
    for (const auto& s : summaries) ended += s.ended && s.detail != Diag::FrameSummary::Detail::Unavailable;
    CHECK(summaries.size() == 30 && ended == 30);
    const std::size_t old_without = FramesTheOldRingHeld(per_frame);

    // With a session: the larger ring, 160 frames, heavy ones every 37th.
    h.Grow();
    per_frame.clear();
    const auto start = std::chrono::steady_clock::now();
    std::size_t recorded = 0;
    for (int f = 0; f < 160; ++f) {
        per_frame.push_back(work.Frame(h, f, &tracker));
        recorded += per_frame.back();
    }
    const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / double(recorded);
    summaries = h.Summaries(h.Frame() - 30, h.Frame());
    std::size_t detailed = 0, full = 0, ok = 0;
    for (const auto& s : summaries) {
        ok += s.ended && s.detail != Diag::FrameSummary::Detail::Incomplete;
        detailed += s.detail == Diag::FrameSummary::Detail::Full || s.detail == Diag::FrameSummary::Detail::Partial;
        full += s.detail == Diag::FrameSummary::Detail::Full;
    }
    CHECK(ok == 30 && detailed == 30);
    const auto all = h.Summaries(h.Frame() - 120, h.Frame());
    std::size_t with_detail = 0;
    for (const auto& s : all) with_detail += s.detail == Diag::FrameSummary::Detail::Full || s.detail == Diag::FrameSummary::Detail::Partial;
    CHECK(all.size() == 120 && with_detail >= 30);
    // Every frame of the last 30 still has its texture findings and indirect relations in the events.
    const auto events = h.Read(h.Frame() - 30);
    std::size_t findings = 0, relations = 0;
    for (const auto& e : events) {
        findings += e.kind == Diag::Kind::TextureCheck;
        relations += e.kind == Diag::Kind::IndirectDraw;
    }
    CHECK(findings == 6 && relations > 30 * 90);
    const std::size_t old_with = FramesTheOldRingHeld(per_frame);
    CHECK(old_with < 10 && old_without < 10);
    std::printf("workload 264: %.0f events a frame (busy frames x8); frames with detail among the last 120: before %zu "
                "(session or not), after %zu (%zu of the last 30 in full); frames with a complete summary: before %zu, "
                "after 120 (last 30 always); recording %.1f ns an event; %llu events over a frame's share\n",
                double(recorded) / 160.0, old_with, with_detail, full, old_with, ns,
                static_cast<unsigned long long>([&] {
                    std::uint64_t n = 0;
                    for (auto v : h.BudgetDropped()) n += v;
                    return n;
                }()));
    h.Shrink();
}

void TestHistoryConcurrentPublication() {
    static Diag::History h;
    std::atomic<bool> done{false};
    std::atomic<std::uint64_t> torn{0}, seen{0};
    std::thread reader([&] {
        while (!done.load()) {
            for (const auto& e : h.Read(0)) {
                if (e.kind != Diag::Kind::GdsDispatch) continue;
                ++seen;
                torn += (e.b != e.a * 3 || e.c != (e.a ^ 0x5555) || e.detail != std::uint8_t(e.a >> 32)) ? 1 : 0;
            }
        }
    });
    std::vector<std::thread> writers;
    for (int t = 0; t < 4; ++t) {
        writers.emplace_back([t] {
            for (std::uint64_t i = 0; i < 40000; ++i) {
                const std::uint64_t a = std::uint64_t(t) << 32 | i;
                h.Record(Diag::Kind::GdsDispatch, std::uint8_t(t), a, a * 3, a ^ 0x5555);
                if (t == 0 && i % 50 == 49) h.EndFrame(false);
            }
        });
    }
    for (auto& w : writers) w.join();
    done = true;
    reader.join();
    CHECK(torn.load() == 0);
    CHECK(seen.load() > 0);
    std::uint64_t over_share = 0;
    for (auto v : h.BudgetDropped()) over_share += v;
    CHECK(h.Head() - 800 + over_share == 160000);
    for (const auto& e : h.Read(0)) CHECK(e.kind != Diag::Kind::GdsDispatch || (e.b == e.a * 3 && e.c == (e.a ^ 0x5555)));
    std::printf("ring: 160000 events from 4 lapping writers, %llu dropped while their slot was being written\n",
                static_cast<unsigned long long>(h.Dropped()));
}

// --- Texture findings --------------------------------------------------------------------------------------------

void TestClassification() {
    using D = Diag::Discrepancy;
    CHECK(Diag::ClassifyRewrite(false, false, true, true, true) == D::Unchanged);
    CHECK(Diag::ClassifyRewrite(true, false, false, false, false) == D::StaleNoUpload);
    CHECK(Diag::ClassifyRewrite(true, false, true, false, false) == D::ChangeAmbiguous);
    CHECK(Diag::ClassifyRewrite(true, false, true, true, true) == D::ChangeAlreadyUploaded);
    CHECK(Diag::ClassifyRewrite(true, false, true, true, false) == D::ChangedAfterUpload);
    CHECK(Diag::ClassifyRewrite(true, true, false, false, false) == D::PendingGpuUpdate);
    CHECK(Diag::IsStale(D::StaleNoUpload) && Diag::IsStale(D::ChangedAfterUpload) && !Diag::IsStale(D::ChangeAmbiguous) &&
          !Diag::IsStale(D::ChangeAlreadyUploaded) && !Diag::IsStale(D::MissedInvalidation));
    // Counted by category; unchanged rewritten tables are counted, not kept in the history.
    const auto before = Diag::Take();
    const std::uint64_t head = Diag::history.Head();
    Diag::NoteTextureCheck(Diag::Check::Rewritten, D::Unchanged, 0x1000, 2048, 7, Diag::PackImage(109, 8, 16));
    CHECK(Diag::history.Head() == head);
    Diag::NoteTextureCheck(Diag::Check::Rewritten, D::ChangeAlreadyUploaded, 0x1000, 2048, 7, Diag::PackImage(109, 8, 16));
    Diag::NoteTextureCheck(Diag::Check::Rewritten, D::StaleNoUpload, 0x1000, 2048, 7, Diag::PackImage(109, 8, 16));
    Diag::NoteTextureCheck(Diag::Check::PartialPage, D::MissedInvalidation, 0x2000, 6144, 8, Diag::PackImage(109, 8, 48));
    CHECK(Diag::history.Head() == head + 3);
    const auto delta = Diag::Since(Diag::Take(), before);
    CHECK(Diag::Get(delta, Diag::Count::RewrittenChecks) == 3 && Diag::Get(delta, Diag::Count::StaleNoUpload) == 1 &&
          Diag::Get(delta, Diag::Count::ChangeAlreadyUploaded) == 1 && Diag::Get(delta, Diag::Count::MissedInvalidations) == 1);
    const auto events = Diag::history.Read(0);
    CHECK(Diag::Discrepancy(events.back().detail & 0x0F) == D::MissedInvalidation && (events.back().b >> 32) == 8);
    // Visual Diagnostics Off: the recurring table is not filled.
    CHECK(Diag::textures.Ranked(64).empty());
}

void TestCurrentShaderStages() {
    Diag::SetCurrentShaders(0x11, 0x22, 0x33);
    CHECK(Diag::current_shaders[0] == 0x11 && Diag::current_shaders[1] == 0x22 && Diag::current_shaders[2] == 0x33);
    CHECK(Diag::current_shader_stages[0] == Diag::ShaderVs && Diag::current_shader_stages[1] == Diag::ShaderGs &&
          Diag::current_shader_stages[2] == Diag::ShaderPs);
    Diag::SetCurrentComputeShader(0x44);
    CHECK(Diag::current_shaders[0] == 0x44 && Diag::current_shader_stages[0] == Diag::ShaderCs);
}

void TestTextureTracker() {
    using D = Diag::Discrepancy;
    Diag::TextureTracker t;
    const auto table = Diag::PackImage(109, 8, 16);
    // Stale in frames 10-15 in a row, then again at 20; a second texture only normal changes.
    for (std::uint64_t f = 10; f <= 15; ++f) t.NoteCheck(0x110a5e1400, 41, table, 2048, Diag::Check::Rewritten, D::StaleNoUpload, f);
    t.NoteCheck(0x110a5e1400, 41, table, 2048, Diag::Check::Rewritten, D::StaleNoUpload, 15);
    t.NoteCheck(0x110a5e1400, 41, table, 2048, Diag::Check::Rewritten, D::StaleNoUpload, 20);
    for (std::uint64_t f = 10; f <= 30; ++f) t.NoteCheck(0x110a45f400, 42, table, 6144, Diag::Check::Rewritten, D::ChangeAlreadyUploaded, f);
    t.NoteCheck(0x110a753600, 43, Diag::PackImage(37, 4, 4), 256, Diag::Check::PartialPage, D::Unchanged, 12);
    // The same address with a new image (recreated) is its own entry.
    t.NoteCheck(0x110a5e1400, 99, table, 2048, Diag::Check::OnePage, D::MissedInvalidation, 31);
    // Evidence of use: only shaders seen with the texture bound, with the stage that bound them.
    const std::uint64_t ps[] = {0xeac28fcc, 0, 0};
    const std::uint8_t ps_stages[] = {Diag::ShaderPs, 0, 0};
    t.NoteUse(0x110a5e1400, 41, Diag::AccessSampled, ps, ps_stages, 3);
    const std::uint64_t cs[] = {0x9b475fb2};
    const std::uint8_t cs_stages[] = {Diag::ShaderCs};
    t.NoteUse(0x110a5e1400, 41, Diag::AccessStorage, cs, cs_stages, 1);
    t.NoteUse(0x999, 1, Diag::AccessSampled, ps, ps_stages, 3); // not tracked: nothing recorded
    t.NoteUpload(0x110a5e1400, 41, true);
    t.NoteUpload(0x110a5e1400, 41, false);
    t.NoteCpuWrite(0x110a5e1400, 41);
    const auto ranked = t.Ranked(12);
    CHECK(ranked.size() == 3);
    const auto& top = ranked[0];
    CHECK(top.address == 0x110a5e1400 && top.uid == 41);
    CHECK(top.Stale() == 8 && top.first_frame == 10 && top.last_frame == 20 && top.frames == 7 && top.longest_run == 6);
    CHECK(top.uploads == 2 && top.counts[std::size_t(D::UnchangedReupload)] == 1 && top.cpu_writes == 1 && top.recovered == 8);
    CHECK(top.readers[0] == 0xeac28fcc && top.readers[1] == 0 && top.writers[0] == 0x9b475fb2);
    CHECK(top.reader_stages[0] == Diag::ShaderPs && top.writer_stages[0] == Diag::ShaderCs);
    CHECK(top.access == (Diag::AccessSampled | Diag::AccessStorage));
    CHECK(ranked[1].uid == 42 && ranked[1].frames == 21 && ranked[1].Stale() == 0);
    CHECK(ranked[2].uid == 99 && ranked[2].counts[std::size_t(D::MissedInvalidation)] == 1);
    // Bounded: more textures than slots replace the least recurring, and say so.
    for (std::uint64_t i = 0; i < 100; ++i) t.NoteCheck(0x200000 + i * 0x1000, 1000 + i, table, 64, Diag::Check::OnePage, D::MissedInvalidation, 40);
    CHECK(t.Ranked(1000).size() == Diag::TextureTracker::Slots && t.Evicted() > 0);
    CHECK(t.Ranked(1)[0].uid == 41);
    t.Reset();
    CHECK(t.Ranked(64).empty() && t.Evicted() == 0);
}

// --- Minute line -------------------------------------------------------------------------------------------------

void TestMinuteLine() {
    Diag::Counters c{};
    Diag::ShaderTally tally;
    Diag::Reporter reporter;
    const auto t0 = Clock::time_point{} + std::chrono::hours(1);
    CHECK(reporter.Poll(t0, c, tally).empty());
    Diag::Add(Diag::Count::GuestFrames, 3600, c);
    Diag::Add(Diag::Count::Submissions, 3600, c);
    CHECK(reporter.Poll(t0 + std::chrono::seconds(61), c, tally).empty()); // frames alone are not a line
    Diag::Add(Diag::Count::GdsDispatches, 120, c);
    Diag::Add(Diag::Count::StaleNoUpload, 3, c);
    Diag::Add(Diag::Count::ChangeAlreadyUploaded, 40, c);
    Diag::Add(Diag::Count::RewrittenChecks, 50, c);
    tally.Note(0xfca3a4be);
    auto lines = reporter.Poll(t0 + std::chrono::seconds(122), c, tally);
    CHECK(lines.size() == 1);
    const std::string line = lines.empty() ? std::string() : lines[0];
    CHECK(line.starts_with("Visual effects, last 61 s: 120 GDS dispatches"));
    CHECK(Has(line, "50 rewritten-table checks: 0 missed invalidations caught before use, 3 stale (no upload since the last "
                    "check), 0 stale (changed after upload), 40 normal changes already uploaded"));
    CHECK(Has(line, "top GDS shaders 0xfca3a4be 1"));
    CHECK(Has(line, "game session: 120 GDS dispatches, 3 stale texture findings, 3600 guest frames"));
    CHECK(!Has(line, "lost update"));
    CHECK(reporter.Final(t0 + std::chrono::seconds(130), c, tally).empty());
}

// --- Synthetic game: guest frames of many submissions --------------------------------------------------------------

struct Game {
    std::atomic<bool> active{false};
    Diag::History h;
    Diag::Capture cap;
    Diag::Counters c{};
    Diag::TextureTracker tracker;
    Diag::Session session{&active};
    Diag::Collector collector;
    Clock::time_point now = Clock::time_point{} + std::chrono::hours(5);
    int samples = 0;
    std::vector<std::string> log;

    // One guest submission of the item and air-strike effect workload; the GDS bookkeeping repeats identically.
    void Submit(std::uint64_t frame, int index) {
        for (int i = 0; i < 40; ++i) h.Record(Diag::Kind::GdsFill, 0, std::uint64_t(i) * 4, 4, 0);
        for (int i = 0; i < 20; ++i) h.Record(Diag::Kind::GdsCopyIn, 0, std::uint64_t(i) * 4, 4, 0x1128000000 + i * 64);
        for (int i = 0; i < 30; ++i) h.Record(Diag::Kind::GdsDispatch, 0, 0x10000 + i + std::uint64_t(index) * 7, Diag::PackImage(4, 1, 1));
        // Particle arguments: a GDS copy-out writes them, then an indirect draw reads them.
        h.Record(Diag::Kind::GdsCopyOut, 0, 12, 16, 0x1129000000);
        h.Record(Diag::Kind::IndirectDraw, 1, 0xa24eeb20, 0xeac28fcc, 0x1129000000);
        // A compute pass binds a buffer for writing; the dispatch reads arguments inside it.
        h.Record(Diag::Kind::BufferWrite, 0, 0x9b475fb2, 0x112a000000, 4096);
        h.Record(Diag::Kind::IndirectDispatch, 1, 0x4047a33c, 0, 0x112a000100);
        // GPU-written arguments with no producer in the history.
        h.Record(Diag::Kind::IndirectDraw, 1, 0x11111111, 0x22222222, 0x112b000000);
        for (int i = 0; i < 25; ++i) h.Record(Diag::Kind::Pass, 0, 0x1077660000 + i * 0x100000, Diag::PackImage(44, 2560, 1440), 0);
        if (index == 0) {
            h.Record(Diag::Kind::Pass, Diag::PassFeedbackLoop | Diag::PassGeneralLayout, 0x1080000000,
                     Diag::PackImage(44, 1280, 720), 0);
            h.Record(Diag::Kind::TextureCheck, Diag::CheckDetail(Diag::Check::Rewritten, Diag::Discrepancy::StaleNoUpload),
                     0x110a5e1400, 2048 | (41ull << 32), Diag::PackImage(109, 8, 16));
            tracker.NoteCheck(0x110a5e1400, 41, Diag::PackImage(109, 8, 16), 2048, Diag::Check::Rewritten,
                              Diag::Discrepancy::StaleNoUpload, frame);
        }
        Diag::Add(Diag::Count::GdsFills, 40, c);
        Diag::Add(Diag::Count::IndirectDraws, 2, c);
        auto lines = collector.OnSubmit(
            [this](Diag::GdsSample& s) {
                ++samples;
                s.wait_ms = 0.3;
                const std::uint32_t dwords[4] = {0, 1, 1, 5};
                s.values = Diag::NonzeroDwords(dwords, 4);
            },
            [] { return std::vector<std::string>{"game CUSA00062 1.06; GPU test"}; }, session, cap, h, c, tracker, now);
        for (auto& line : lines) log.push_back(std::move(line));
    }

    // A guest frame: several submissions (Early Submission does not change their count), then the flip.
    void Frame(int submissions = 7, bool blank = false) {
        const std::uint64_t frame = h.Frame();
        for (int i = 0; i < submissions; ++i) Submit(frame, i);
        h.EndFrame(blank);
        Diag::Add(Diag::Count::GuestFrames, 1, c);
        now += std::chrono::milliseconds(16);
    }

    void Start() {
        for (auto& l : session.Start(now, cap, c, h, tracker)) log.push_back(std::move(l));
    }
    void Stop(bool closed) {
        for (auto& l : session.Stop(now, closed, cap, c, h, tracker)) log.push_back(std::move(l));
    }
    std::string Block(const char* begin, const char* end) const {
        std::string out;
        bool in = false;
        for (const auto& l : log) {
            if (l == begin) in = true;
            if (in) out += l + "\n";
            if (l == end) in = false;
        }
        return out;
    }
};

// What the previous formatter would have listed: every distinct event of every captured submission, one line each.
std::size_t SubmissionListingBytes(const std::vector<Diag::Event>& events, std::uint64_t first_frame) {
    std::vector<Diag::Event> distinct;
    std::size_t bytes = 0;
    for (const auto& e : events) {
        if (e.frame < first_frame) continue;
        const bool seen = std::any_of(distinct.begin(), distinct.end(), [&](const Diag::Event& o) {
            return o.submit == e.submit && o.kind == e.kind && o.a == e.a && o.b == e.b && o.c == e.c;
        });
        if (!seen) {
            distinct.push_back(e);
            bytes += 80;
        }
    }
    return bytes;
}

void TestCaptureFourCompleteFrames() {
    static Game g;
    for (int f = 0; f < 40; ++f) g.Frame();
    g.Start();
    CHECK(g.cap.State() == Diag::Phase::Requested);
    for (int f = 0; f < 6 && g.cap.State() != Diag::Phase::Done; ++f) g.Frame();
    CHECK(g.cap.State() == Diag::Phase::Done);
    // One GDS sample per captured frame, though each frame had 7 submissions.
    CHECK(g.samples == int(Diag::CapturedFrames));
    const std::string block = g.Block(Diag::BlockBegin, Diag::BlockEnd);
    CHECK(!block.empty() && block.size() <= Diag::MaxBlockBytes);
    CHECK(Has(block, "capture 1 of session 1: guest frames 41-44 (4 complete frames requested), complete; history frames 11-40"));
    for (int f = 41; f <= 44; ++f) {
        CHECK(Has(block, "Visual diagnostics: f" + std::to_string(f) + " done/"));
        CHECK(Has(block, "GDS after frame " + std::to_string(f) + " "));
    }
    CHECK(Has(block, "s287-293 (7)"));
    CHECK(Has(block, "recurring textures (most stale first"));
    CHECK(Has(block, "texture 0x110a5e1400 uid 41 fmt 109 R32G32B32A32Sfloat 8x16 2048 bytes (rewritten table): 6 stale: "
                     "changed with no upload since the last check; frames 40-45, 6 affected, 6 in a row"));
    CHECK(Has(block, "GDS copy-out (verified write)"));
    CHECK(Has(block, "f41-44 draw vs 0xa24eeb20 ps 0xeac28fcc args 0x1129000000 <- GDS copy-out offset 12 x28"));
    CHECK(Has(block, "f41-44 dispatch cs 0x4047a33c args 0x112a000100 <- writer binding cs 0x9b475fb2 x28"));
    CHECK(Has(block, "args 0x112b000000 <- unknown x28"));
    CHECK(Has(block, "feedback loop in the general layout: color 0x1080000000"));
    CHECK(Has(block, "this session: 5 guest frames, 36 submissions"));
    CHECK(Has(block, "whole game: 45 guest frames"));
    CHECK(Has(block, "omitted lines: ") || Has(block, "nothing omitted"));
    // GDS fills and copies, identical in every submission, take little of the block.
    std::size_t gds_lines = 0;
    for (size_t at = block.find(" GDS fill "); at != std::string::npos; at = block.find(" GDS fill ", at + 1)) ++gds_lines;
    CHECK(gds_lines <= 40);
    const auto events = g.h.Read(0);
    const std::size_t old_listing = SubmissionListingBytes(events, 41);
    CHECK(old_listing > 4 * Diag::MaxBlockBytes);
    std::printf("capture: new block %zu bytes (limit %zu); one line per distinct event and submission, as before, needs "
                "about %zu bytes\n",
                block.size(), Diag::MaxBlockBytes, old_listing);
}

void TestCaptureLimits() {
    {
        // No flips for more than 10 s (a paused or loading game): the capture ends, marked incomplete.
        static Game g;
        g.Frame();
        g.Start();
        g.Submit(g.h.Frame(), 0);
        g.now += std::chrono::seconds(11);
        g.Submit(g.h.Frame(), 1);
        CHECK(g.cap.State() == Diag::Phase::Done);
        const std::string block = g.Block(Diag::BlockBegin, Diag::BlockEnd);
        CHECK(Has(block, "INCOMPLETE: no complete guest frame within 10 s") && g.samples == 0);
    }
    {
        // Flips without submissions between them, and blank flips: frames end, fewer samples, still complete.
        static Game g;
        g.Frame();
        g.Start();
        g.Frame(1);
        g.Frame(0, true);
        g.Frame(0);
        for (int f = 0; f < 4 && g.cap.State() != Diag::Phase::Done; ++f) g.Frame(1);
        CHECK(g.cap.State() == Diag::Phase::Done && g.samples < int(Diag::CapturedFrames));
        const std::string block = g.Block(Diag::BlockBegin, Diag::BlockEnd);
        CHECK(Has(block, ", complete;") && Has(block, " blank/") && Has(block, "no submissions"));
        CHECK(!Has(block, " open/"));
    }
}

void TestSessionsAndSummaries() {
    static Game g;
    for (int f = 0; f < 10; ++f) g.Frame();
    g.Start();
    CHECK(std::any_of(g.log.begin(), g.log.end(), [](const std::string& line) {
        return line == "Visual diagnostics: capture 1 of session 1 requested (detailed)";
    }));
    for (int f = 0; f < 40; ++f) g.Frame(2);
    g.session.NoteSample("VISUAL DIAGNOSTICS PERIODIC SAMPLE S1 f=40 relations=2 textures=1 complete");
    g.Stop(false);
    const std::string summary = g.Block(Diag::SummaryBegin, Diag::SummaryEnd);
    CHECK(!summary.empty() && summary.size() <= Diag::MaxBlockBytes);
    CHECK(Has(summary, "session 1 summary: 0 s, guest frames 10-49; last 30 frames: 20-49; no GPU wait"));
    CHECK(Has(summary, "recent automatic samples (newest last):"));
    CHECK(Has(summary, "VISUAL DIAGNOSTICS PERIODIC SAMPLE S1 f=40 relations=2 textures=1 complete"));
    CHECK(Has(summary, "this session: 40 guest frames, 80 submissions"));
    CHECK(Has(summary, "last capture 1: 3 distinct indirect relations (1 GDS copy-out, 1 writer binding, 1 unknown)"));
    CHECK(Has(summary, "texture 0x110a5e1400 uid 41"));
    CHECK(Has(summary, "Visual diagnostics: f49 done/"));
    CHECK(!Has(summary, "Visual diagnostics: f19 "));
    // Counters before the session are not part of it; a new session starts over.
    const std::uint64_t samples = std::uint64_t(g.samples);
    for (int f = 0; f < 5; ++f) g.Frame(1);
    g.log.clear();
    g.Start();
    CHECK(Has(g.log.front(), "session 2 started at guest frame 55"));
    CHECK(std::any_of(g.log.begin(), g.log.end(), [](const std::string& line) {
        return line.starts_with("VISUAL DIAGNOSTICS PROBLEM MARKER S2 linked=S1");
    }));
    CHECK(g.tracker.Ranked(64).empty());
    g.Frame(1);
    g.Stop(true);
    const std::string second = g.Block(Diag::SummaryBegin, Diag::SummaryEnd);
    CHECK(Has(second, "session 2 summary") && Has(second, "the game closed") &&
          Has(second, "a capture was still running and did not complete"));
    CHECK(Has(second, "this session: 1 guest frames, 1 submissions"));
    CHECK(std::uint64_t(g.samples) <= samples + 1);
    CHECK(g.session.Stop(g.now, false, g.cap, g.c, g.h, g.tracker).empty());
    // While Off the global session records nothing extra.
    CHECK(!Diag::SessionActive() && !Diag::RecordingPasses());
}

void TestBlockWriterBudget() {
    Diag::BlockWriter w;
    for (int i = 0; i < 2000; ++i) w.Add(Diag::BlockWriter::Ordinary, std::string(200, 'o'));
    CHECK(w.Add(Diag::BlockWriter::Meta, "late metadata still fits"));
    for (int i = 0; i < 2000; ++i) w.Add(Diag::BlockWriter::Textures, std::string(200, 't'));
    const auto lines = w.Finish(Diag::BlockBegin, Diag::BlockEnd);
    std::size_t bytes = 0;
    for (const auto& l : lines) bytes += l.size() + 1;
    CHECK(bytes <= Diag::MaxBlockBytes);
    CHECK(lines.front() == Diag::BlockBegin && lines.back() == Diag::BlockEnd);
    CHECK(Has(lines[lines.size() - 2], "texture summaries") && Has(lines[lines.size() - 2], "ordinary events"));
    CHECK(w.Omitted(Diag::BlockWriter::Meta) == 0);
}

void TestSessionMarkers() {
    std::atomic<bool> active{false};
    Diag::History h;
    Diag::Capture cap;
    Diag::Counters c{};
    Diag::TextureTracker tracker;
    Diag::Session s{&active};
    const auto t0 = Clock::time_point{} + std::chrono::hours(2);
    CHECK(s.RequestCapture(cap, c).empty() && s.Stop(t0, false, cap, c, h, tracker).empty());
    auto lines = s.Start(t0, cap, c, h, tracker);
    CHECK(lines.size() == 4 && lines[0].starts_with("Visual diagnostics: session 1 started at guest frame 0"));
    CHECK(lines[1].starts_with("VISUAL DIAGNOSTICS MARKER S1 start f=0"));
    CHECK(lines[2] == "Visual diagnostics: capture 1 of session 1 requested (detailed)");
    CHECK(lines[3].starts_with("VISUAL DIAGNOSTICS MARKER S1 capture 1 request detailed=1"));
    CHECK(s.RequestCapture(cap, c) == std::vector<std::string>{"Visual diagnostics: a capture is already running"});
    lines = s.Stop(t0 + std::chrono::seconds(95), false, cap, c, h, tracker);
    CHECK(lines[0] == "Visual diagnostics: session 1 stopped after 95 s, 1 captures; the running capture finishes on its own");
    CHECK(lines[1].starts_with("VISUAL DIAGNOSTICS MARKER S1 stop f=0 captures=1"));
    CHECK(lines[2] == Diag::SummaryBegin && lines.back() == Diag::SummaryEnd);
}

void TestIndirectValueSamples() {
    Diag::IndirectValueSample dispatch;
    dispatch.consumer_vs = 0x3631c25b;
    dispatch.producer = 0xfdde2b6e;
    dispatch.args = 0x10943e7730;
    dispatch.dispatch = true;
    dispatch.relation = Diag::IndirectValueSample::WriterBinding;
    dispatch.sampled = true;
    dispatch.words = {4, 1, 1, 0, 0};
    const std::string groups = Diag::IndirectValueLine(3, 21005, 21008, dispatch);
    CHECK(Has(groups, "VISUAL DIAGNOSTICS INDIRECT SAMPLE S3 f21005-21008 dispatch cs 0x3631c25b"));
    CHECK(Has(groups, "args 0x10943e7730 <- writer binding cs 0xfdde2b6e: groups 4x1x1"));

    Diag::IndirectValueSample draw;
    draw.consumer_vs = 0x8ea00669;
    draw.consumer_ps = 0xe0298386;
    draw.producer = 0x52dca996;
    draw.relation = Diag::IndirectValueSample::GdsCopy;
    draw.args = 0x1070442c40;
    draw.indexed = true;
    draw.sampled = true;
    draw.words = {12, 1, 0, 0, 0};
    const std::string indexed = Diag::IndirectValueLine(3, 21005, 21008, draw);
    CHECK(Has(indexed, "draw vs 0x8ea00669 ps 0xe0298386 args 0x1070442c40"));
    CHECK(Has(indexed, "<- GDS copy-out offset 1390193046"));
    CHECK(Has(indexed, "indexCount 12, instanceCount 1, firstIndex 0, vertexOffset 0, firstInstance 0"));

    draw.indexed = false;
    draw.words = {6, 1, 0, 0, 0};
    draw.sampled = false;
    draw.relation = Diag::IndirectValueSample::Unknown;
    draw.status = Diag::IndirectValueSample::Unavailable;
    CHECK(Has(Diag::IndirectValueLine(3, 21005, 21008, draw), "no readable buffer for the range"));
    draw.status = Diag::IndirectValueSample::NotGpuWritten;
    CHECK(Has(Diag::IndirectValueLine(3, 21005, 21008, draw), "not marked GPU-written at capture end"));
    draw.status = Diag::IndirectValueSample::InvalidMapping;
    CHECK(Has(Diag::IndirectValueLine(3, 21005, 21008, draw), "guest range is no longer mapped"));
    CHECK(Has(Diag::IndirectValueLine(3, 21005, 21008, draw), "producer unknown"));

    std::vector<Diag::Event> events(1);
    events[0].kind = Diag::Kind::IndirectDraw;
    events[0].frame = 21005;
    events[0].detail = 5; // GPU-written arguments and indexed
    events[0].c = 0x1070442c40;
    const auto deps = Diag::FindDependencies(events, 21005, 21009);
    CHECK(deps.size() == 1 && deps[0].indexed);
}

void TestResourceSamples() {
    Diag::ResourceSample sample;
    sample.found = true;
    sample.gpu_sampled = true;
    sample.gpu_comparable = true;
    sample.uid = 2108;
    sample.address = 0x110a2c3200;
    sample.guest_bytes = sample.download_bytes = 2048;
    sample.uploads = 4223;
    sample.format = 109;
    sample.width = 8;
    sample.height = 16;
    sample.guest_hash = 0x1234;
    sample.gpu_hash = 0x1234;
    std::string line = Diag::ResourceSampleLine(3, sample);
    CHECK(Has(line, "VISUAL DIAGNOSTICS RESOURCE SAMPLE S3 uid 2108 0x110a2c3200"));
    CHECK(Has(line, "8x16 R32G32B32A32Sfloat 2048 bytes: uploads 4223"));
    CHECK(Has(line, "GPU matches guest bytes"));
    CHECK(Has(line, "first GPU texel"));

    sample.uploaded_known = true;
    sample.uploaded_hash = sample.guest_hash;
    sample.gpu_hash = 0x5678;
    line = Diag::ResourceSampleLine(3, sample);
    CHECK(Has(line, "last upload held the guest bytes: verified stale"));
    CHECK(Has(Diag::VerifiedDiscrepancyLine(3, sample), "VISUAL DIAGNOSTICS VERIFIED DISCREPANCY S3 texture"));
    CHECK(Has(Diag::VerifiedDiscrepancyLine(3, sample), "held the guest bytes (stale)"));

    sample.uploaded_hash = 0x9999;
    line = Diag::ResourceSampleLine(3, sample);
    CHECK(Has(line, "guest changed after the last upload, shader consumption not established"));

    sample.tiled = true;
    sample.gpu_comparable = false;
    line = Diag::ResourceSampleLine(3, sample);
    CHECK(Has(line, "tiled image: not comparable byte for byte with guest memory"));

    sample.tiled = false;
    sample.gpu_comparable = true;
    sample.gpu_modified = true;
    sample.gpu_hash = 0x9abc;
    line = Diag::ResourceSampleLine(3, sample);
    CHECK(Has(line, "GPU-written image: divergence expected, not a cache discrepancy"));

    sample.gpu_modified = false;
    sample.guest_stable = false;
    line = Diag::ResourceSampleLine(3, sample);
    CHECK(Has(line, "guest memory changed during sampling: comparison inconclusive"));
}

void TestDependencyWindowFallback() {
    std::vector<Diag::Event> events(1);
    events[0].kind = Diag::Kind::IndirectDraw;
    events[0].frame = 1;
    events[0].detail = 1;
    events[0].a = 0x8ea00669;
    events[0].b = 0xe0298386;
    events[0].c = 0x1070442c40;
    Diag::Snapshot scope{};
    scope[std::size_t(Diag::Count::IndirectDraws)] = 5;
    scope[std::size_t(Diag::Count::IndirectDispatches)] = 2;

    Diag::BlockWriter w;
    const auto summary = Diag::AddDependencies(w, events, 10, 20, &scope, true);
    CHECK(summary.relations == 0);
    std::string block;
    for (const auto& l : w.Finish(Diag::BlockBegin, Diag::BlockEnd)) block += l + "\n";
    // The retained window genuinely held none: the session's indirect work is named, not reported as zero.
    CHECK(Has(block, "indirect arguments written on the GPU in the frames shown: 0 distinct relations"));
    CHECK(Has(block, "the retained frames contained none; this session's counters: 5 indirect draws and 2 indirect dispatches"));

    Diag::BlockWriter unavailable;
    Diag::AddDependencies(unavailable, {}, 10, 20, &scope, false);
    block.clear();
    for (const auto& l : unavailable.Finish(Diag::BlockBegin, Diag::BlockEnd)) block += l + "\n";
    CHECK(Has(block, "no retained events cover these frames"));
}

void TestAutomaticCaptureCadence() {
    std::atomic<bool> active{false};
    Diag::History h;
    Diag::Capture cap;
    Diag::Counters c{};
    Diag::TextureTracker tracker;
    Diag::Session s{&active};
    const auto t0 = Clock::time_point{} + std::chrono::hours(3);

    const auto start = s.Start(t0, cap, c, h, tracker);
    CHECK(cap.State() == Diag::Phase::Requested && cap.Detailed());
    CHECK(std::any_of(start.begin(), start.end(), [](const std::string& line) {
        return line == "Visual diagnostics: capture 1 of session 1 requested (detailed)";
    }));
    CHECK(s.AutoCapture(t0 + std::chrono::seconds(11), cap, c).empty());

    cap.Finished(t0 + std::chrono::seconds(11));
    s.NoteCaptureFinished(t0 + std::chrono::seconds(11), true);
    CHECK(s.AutoCapture(t0 + std::chrono::seconds(12), cap, c).empty());

    const auto periodic = s.AutoCapture(t0 + std::chrono::seconds(21), cap, c);
    CHECK(!periodic.empty() && cap.State() == Diag::Phase::Requested && !cap.Detailed());
    CHECK(std::any_of(periodic.begin(), periodic.end(), [](const std::string& line) {
        return line == "Visual diagnostics: capture 2 of session 1 requested (periodic)";
    }));
    cap.Finished(t0 + std::chrono::seconds(21));
    s.NoteCaptureFinished(t0 + std::chrono::seconds(21), false);

    const auto detailed = s.AutoCapture(t0 + std::chrono::seconds(71), cap, c);
    CHECK(!detailed.empty() && cap.State() == Diag::Phase::Requested && cap.Detailed());
}

void TestRapidToggleIsProblemMarker() {
    std::atomic<bool> active{false};
    Diag::History h;
    Diag::Capture cap;
    Diag::Counters c{};
    Diag::TextureTracker tracker;
    Diag::Session s{&active};
    const auto t0 = Clock::time_point{} + std::chrono::hours(4);

    s.Start(t0, cap, c, h, tracker);
    cap.Finished(t0 + std::chrono::seconds(5));
    s.Stop(t0 + std::chrono::seconds(5), false, cap, c, h, tracker);

    const auto again = s.Start(t0 + std::chrono::seconds(6), cap, c, h, tracker);
    CHECK(std::any_of(again.begin(), again.end(), [](const std::string& line) {
        return line.starts_with("VISUAL DIAGNOSTICS PROBLEM MARKER S2 linked=S1 gap=1.0 s");
    }));
    CHECK(cap.State() == Diag::Phase::Requested && cap.Detailed());
}

void TestCaptureScopes() {
    Diag::Capture cap;
    const auto now = Clock::time_point{} + std::chrono::hours(5);
    CHECK(cap.Request(false));
    CHECK(cap.State() == Diag::Phase::Requested);
    cap.OnSubmit(0, now);
    CHECK(!cap.Detailed() && cap.Frames() == 1);
    cap.Finished(now);
    CHECK(cap.Request(true));
    cap.OnSubmit(1, now);
    CHECK(cap.Detailed() && cap.Frames() == Diag::CapturedFrames);
}

void TestPeriodicCollector() {
    std::atomic<bool> active{false};
    Diag::History h;
    Diag::Capture cap;
    Diag::Counters c{};
    Diag::TextureTracker tracker;
    Diag::Session s{&active};
    Diag::Collector collector;
    const auto now = Clock::time_point{} + std::chrono::hours(6);
    s.Start(now, cap, c, h, tracker);
    cap.Finished(now);
    CHECK(cap.Request(false));
    const auto header = [] { return std::vector<std::string>{}; };
    int samples = 0;
    auto lines = collector.OnSubmit([&](Diag::GdsSample&) { ++samples; }, header, s, cap, h, c, tracker, now);
    CHECK(samples == 0 && std::any_of(lines.begin(), lines.end(), [](const std::string& line) {
        return line.starts_with("VISUAL DIAGNOSTICS MARKER S1 capture 1 begin f=1 frames=1 detailed=0");
    }));
    h.EndFrame(false);
    h.EndFrame(false);
    lines = collector.OnSubmit([&](Diag::GdsSample&) { ++samples; }, header, s, cap, h, c, tracker,
                               now + std::chrono::milliseconds(33));
    CHECK(samples == 1 && cap.State() == Diag::Phase::Done);
    CHECK(std::any_of(lines.begin(), lines.end(), [](const std::string& line) {
        return line.starts_with("VISUAL DIAGNOSTICS PERIODIC SAMPLE S1 f=1");
    }));
    CHECK(!std::any_of(lines.begin(), lines.end(), [](const std::string& line) {
        return line == Diag::BlockBegin;
    }));
    CHECK(!s.RecentSamples().empty());
}

void TestAnomalyCaptureHint() {
    std::atomic<bool> active{false};
    Diag::History h;
    Diag::Capture cap;
    Diag::Counters c{};
    Diag::TextureTracker tracker;
    Diag::Session s{&active};
    const auto t0 = Clock::time_point{} + std::chrono::hours(7);
    s.Start(t0, cap, c, h, tracker);
    cap.Finished(t0);
    s.NoteCaptureFinished(t0, true);
    Diag::capture_stale_hint.store(1);
    const auto lines = s.AutoCapture(t0 + std::chrono::seconds(2), cap, c);
    CHECK(!lines.empty() && cap.State() == Diag::Phase::Requested && cap.Detailed());
    CHECK(Diag::capture_stale_hint.load() == 0);
}

void TestDiagnosticStringOwnership() {
    std::atomic<bool> active{false};
    Diag::History h;
    Diag::Capture cap;
    Diag::Counters c{};
    Diag::TextureTracker tracker;
    Diag::Session s{&active};
    const auto now = Clock::time_point{} + std::chrono::hours(8);
    s.Start(now, cap, c, h, tracker);
    {
        std::string line = "VISUAL DIAGNOSTICS RESOURCE SAMPLE S1 uid 1646 0x110ae63d00: image not live at capture end";
        s.NoteSample(line);
        line.assign(200, 'x');
    }
    auto lines = s.Stop(now + std::chrono::seconds(1), false, cap, c, h, tracker);
    std::string block;
    for (const auto& line : lines) block += line + "\n";
    CHECK(Has(block, "recent automatic samples (newest last):"));
    CHECK(Has(block, "VISUAL DIAGNOSTICS RESOURCE SAMPLE S1 uid 1646 0x110ae63d00: image not live at capture end"));
    CHECK(!Has(block, std::string(200, 'x')));
}

void TestManyPeriodicCaptures() {
    std::atomic<bool> active{false};
    Diag::History h;
    Diag::Capture cap;
    Diag::Counters c{};
    Diag::TextureTracker tracker;
    Diag::Session s{&active};
    auto now = Clock::time_point{} + std::chrono::hours(9);
    s.Start(now, cap, c, h, tracker);
    cap.Finished(now);
    s.NoteCaptureFinished(now, true);
    int requested = 0;
    for (int i = 0; i < 120; ++i) {
        now += std::chrono::seconds(11);
        const auto lines = s.AutoCapture(now, cap, c);
        if (!lines.empty()) {
            ++requested;
            cap.Finished(now);
            s.NoteCaptureFinished(now, cap.Detailed());
        }
    }
    CHECK(requested >= 100);
}

void TestDiagnosticCopyBounds() {
    std::array<unsigned char, 20> destination{};
    const std::array<unsigned char, 4> source{1, 2, 3, 4};
    CHECK(AlnDiag::CopyBytes(source.data(), source.size(), destination));
    CHECK(destination[0] == 1 && destination[3] == 4 && destination[4] == 0);
    destination.fill(0);
    CHECK(!AlnDiag::CopyBytes(source.data(), 21, destination));
    CHECK(destination[0] == 0);
    CHECK(!AlnDiag::CopyBytes(nullptr, 4, destination));
    CHECK(AlnDiag::CopyBytes(nullptr, 0, destination));
}

// ALN-GPU-A8F429: a capture names the shaders that start each pass, so the post-processing and composite passes can be
// told apart from the scene without a corrupted frame's pixels.
void TestPassShadersInCapture() {
    for (int i = 0; i < Diag::KindCount; ++i) CHECK(std::string(Diag::KindName(Diag::Kind(i))) != "?");

    Diag::History h;
    h.Record(Diag::Kind::Pass, 0, 0x1077660000, Diag::PackImage(97, 1600, 900), 0x1080000000);
    h.Record(Diag::Kind::PassShaders, 0, 0xa24eeb20, 0xeac28fcc, 0x1077660000);
    h.Record(Diag::Kind::Pass, 0, 0x1077660000, Diag::PackImage(97, 1600, 900), 0x1080000000);
    h.Record(Diag::Kind::PassShaders, 0, 0xa24eeb20, 0xeac28fcc, 0x1077660000);
    h.Record(Diag::Kind::Pass, 0, 0x10a0000000, Diag::PackImage(44, 1600, 900), 0);
    h.Record(Diag::Kind::PassShaders, 0, 0x11111111, 0xbeef0001, 0x10a0000000);
    const std::vector<Diag::Event> events = h.Read(0);
    std::size_t shaders = 0;
    for (const auto& e : events) shaders += e.kind == Diag::Kind::PassShaders;
    CHECK(shaders == 3);

    Diag::BlockWriter w;
    Diag::AddOrdinary(w, events, 0, ~0ull);
    const auto lines = w.Finish(Diag::BlockBegin, Diag::BlockEnd);
    std::string text;
    for (const auto& line : lines) text += line + "\n";
    CHECK(text.find("pass shaders vs 0xa24eeb20 ps 0xeac28fcc, color 0x1077660000 x2") != std::string::npos);
    CHECK(text.find("pass shaders vs 0x11111111 ps 0xbeef0001, color 0x10a0000000") != std::string::npos);
    CHECK(text.find("pass color 0x1077660000 fmt 97 R16G16B16A16Sfloat 1600x900") != std::string::npos);
}

void TestNonzeroDwordsBounded() {
    std::vector<std::uint32_t> dwords(4096, 1);
    const auto values = Diag::NonzeroDwords(dwords.data(), dwords.size());
    CHECK(values.size() == Diag::MaxGdsValues);
    CHECK(values.back().first == Diag::MaxGdsValues - 1);
    std::vector<std::uint32_t> zero(2000, 0);
    zero[1500] = 9; // past the dwords read
    CHECK(Diag::NonzeroDwords(zero.data(), zero.size()).empty());
}

void TestStartupLine() {
    const std::string amd = Diag::StartupLine("64 lanes required (device 32 to 64, default 64)", false, false, false, 2);
    CHECK(Has(amd, "compute subgroups 64 lanes required (device 32 to 64, default 64), native"));
    CHECK(Has(amd, "feedback loops use the general layout"));
    CHECK(Has(amd, "GDS compute shader cache revision r2"));
    const std::string nvidia = Diag::StartupLine("32 lanes, fixed by the device", true, true, true, 2);
    CHECK(Has(nvidia, "64-lane ballots emulated") && Has(nvidia, "VK_EXT_attachment_feedback_loop_layout") &&
          Has(nvidia, "clip distances emulated"));
    CHECK(Has(amd, "Visual Diagnostics: F3 starts and stops recording; captures repeat automatically"));
    CHECK(Has(Diag::StartupLine("x", false, false, false, 2, "Home"), "Visual Diagnostics: Home starts and stops recording"));
    CHECK(Has(Diag::StartupLine("x", false, false, false, 2, ""), "Visual Diagnostics: no keyboard shortcut"));
    CHECK(Has(Diag::StartupLine("x", false, false, false, 2, "F9", true),
              "Visual Diagnostics: F9 is pad recording's while ALN_PAD_RECORD is set, not a toggle"));
}

void TestIndicatorPlacement() {
    namespace Box = AlnOverlayBox;
    for (const auto& [w, h] : {std::pair{1280.0f, 720.0f}, {1920.0f, 1080.0f}, {2560.0f, 1440.0f}, {3440.0f, 1440.0f},
                               {5120.0f, 1440.0f}, {3840.0f, 2160.0f}, {1280.0f, 1024.0f}}) {
        const Box::Rect work{0.0f, 0.0f, w, h};
        const float size = 18.0f * std::max(h / 1080.0f, 0.75f);
        const Box::Box alone = Box::IndicatorBox(size * 12.0f, size * 1.8f, size, work, nullptr);
        // Top right, one text size in, inside the screen.
        CHECK(std::abs(alone.rect.x1 - (w - size)) < 0.01f && std::abs(alone.rect.y0 - size) < 0.01f);
        CHECK(alone.rect.x0 > 0.0f && alone.rect.y1 < h);
        // Under a frame counter in the same corner, never over it.
        const Box::Box counter = Box::Place(1, size * 4.0f, size, size, work);
        const Box::Box below = Box::IndicatorBox(size * 12.0f, size * 1.8f, size, work, &counter);
        CHECK(!Box::Overlap(below.rect, counter.rect) && below.rect.y0 > counter.rect.y1);
        CHECK(std::abs(below.rect.x1 - (w - size)) < 0.01f);
    }
}

void TestSources() {
    const std::string raster = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp");
    const std::string texture = ReadSource("gpu/shadps4/video_core/texture_cache/texture_cache.cpp");
    const std::string image = ReadSource("gpu/shadps4/video_core/texture_cache/image.h");
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    const std::string menu = ReadSource("gpu/shim/aln_options_menu.cpp");
    const std::string spawn = ReadSource("gpu/shadps4/shader_recompiler/ir/passes/spawn_loop_bound.cpp");

    // RefreshImage: no first-texels shortcut; whole-image check; the last uploaded bytes stay known for small images.
    const std::string refresh = Function(texture, "void TextureCache::RefreshImage(Image& image)");
    CHECK(!refresh.empty());
    CHECK(!Has(refresh, "std::min(image.info.size.width, u32(8))"));
    CHECK(Has(refresh, "image.uploaded_content.Unchanged(guest_bytes"));
    CHECK(Has(refresh, "UploadedContent::Hash(in_buffer->mapped_data.data() + in_offset"));
    CHECK(Has(refresh, "NoteUpload(image, upload_hash, have_upload_hash);"));
    // One snapshot per draw: no second read that would move the draw to another generation.
    CHECK(Count(refresh, "ObtainBufferForImage(") == 1);
    CHECK(refresh.find("ObtainBufferForImage(") <
          refresh.find("UploadedContent::Hash(in_buffer->mapped_data"));
    CHECK(refresh.find("UploadedContent::Hash(in_buffer->mapped_data") <
          refresh.find("runtime.UploadImage("));
    CHECK(Has(refresh, "image.uploaded_content.Uploaded(upload_hash);"));
    CHECK(refresh.find("image.uploaded_content.Uploaded(upload_hash);") > refresh.find("runtime.UploadImage("));
    CHECK(Has(refresh, "unchanged && False(image.flags & ImageFlagBits::GpuDirty)"));
    CHECK(!Has(Function(texture, "void TextureCache::MarkAsMaybeDirty("), "BeforeFirstWrite"));
    CHECK(Has(Function(texture, "void TextureCache::SnapshotUnprotected("), "HeadRecheckRange("));
    CHECK(Has(Function(texture, "bool TextureCache::UnprotectedPartsUnchanged("), "TailRecheckRange("));
    CHECK(Has(refresh, "!AlnToggle::Disabled(AlnToggle::SmallImageSnapshot)"));
    const std::string runtime = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp");
    for (const char* fn : {"void Runtime::CopyImage(", "void Runtime::CopyAliasImage(",
                           "void Runtime::CopyImageWithBuffer(", "void Runtime::CopyMip(",
                           "void Runtime::ResolveImage(", "void Runtime::ClearImage("}) {
        CHECK(Has(Function(runtime, fn), "uploaded_content.Invalidate();"));
    }
    CHECK(Has(Function(runtime, "void Runtime::CopyColorAndDepth("), "uploaded_content.Invalidate();"));
    CHECK(Has(image, "UploadedContent uploaded_content{};") && !Has(image, "    u64 hash{};"));
    // UpdateImage tracks the image before RefreshImage forgets the uploaded content.
    const std::string header = ReadSource("gpu/shadps4/video_core/texture_cache/texture_cache.h");
    CHECK(header.find("TrackImage(image_id);\n        TouchImage(image);\n        RefreshImage(image);") !=
          std::string::npos);

    // Counted where the work happens; the capture never changes what is rendered.
    CHECK(Has(Function(raster, "void Rasterizer::FillBuffer("), "Count::GdsFills"));
    CHECK(Has(Function(raster, "void Rasterizer::CopyBuffer("), "Count::GdsCopiesIn"));
    CHECK(Has(Function(raster, "u32 Rasterizer::ReadDataFromGds("), "Count::GdsStoreReads"));
    CHECK(Has(Function(raster, "void Rasterizer::DispatchRecord("), "Count::GdsDispatches"));
    CHECK(Has(Function(raster, "void Rasterizer::DispatchIndirectRecord("), "Count::GdsIndirectDispatches"));
    CHECK(Has(Function(raster, "void Rasterizer::DrawIndirectRecord("), "Count::IndirectDrawsGpuArgs"));
    CHECK(Has(Function(raster, "RenderState Rasterizer::BeginRenderingFull("), "Count::FeedbackLoopGeneral"));
    const std::string begin = Function(raster, "RenderState Rasterizer::BeginRendering(const GraphicsPipeline");
    CHECK(!begin.empty() && !Has(begin, "AlnVisualDiag"));
    CHECK(Has(Function(raster, "void Rasterizer::OnSubmit("), "visual_diag.OnSubmit("));
    CHECK(Has(Function(raster, "void Rasterizer::OnSubmit("), "AlnVisualDiag::session.AutoCapture("));
    const std::string sample = Function(raster, "void Rasterizer::SampleGds(");
    CHECK(Has(sample, "scheduler.Finish();") && Has(sample, "GetGdsBuffer()"));
    CHECK(!Has(sample, "memory->") && !Has(sample, "TryWriteBacking"));
    std::size_t finish_calls = 0;
    for (std::size_t at = sample.find("scheduler.Finish();"); at != std::string::npos;
         at = sample.find("scheduler.Finish();", at + 1)) {
        ++finish_calls;
    }
    CHECK(finish_calls == 1);
    CHECK(Has(sample, "VISUAL DIAGNOSTICS PARTICLE SAMPLE") && Has(sample, "VISUAL DIAGNOSTICS COUNTER SAMPLE"));
    CHECK(Has(sample, "DiagnosticReadback(") && Has(sample, "texture_cache.SampleImage("));
    CHECK(Has(sample, "ResourceSampleLine(") && Has(sample, "VerifiedDiscrepancyLine("));
    const std::string gpu_cache = ReadSource("gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp");
    const std::string readback = Function(gpu_cache, "BufferCache::DiagnosticReadbackCompletion BufferCache::DiagnosticReadback(");
    CHECK(Has(readback, "IsRegionGpuModified(") && !Has(readback, "TryWriteBacking") &&
          !Has(readback, "scheduler.Finish"));
    CHECK(!Has(readback, "&requests") && Has(readback, "item.size") &&
          Has(readback, "AlnDiag::CopyBytes(") && Has(readback, "gpu_written"));
    CHECK(readback.find("item.staging.Invalidate();") != std::string::npos &&
          readback.find("item.staging.Invalidate();") < readback.find("AlnDiag::CopyBytes("));
    CHECK(Has(readback, "NotGpuWritten") && Has(readback, "InvalidMapping"));
    CHECK(Has(readback, "ObtainBufferForDiagnostics(") && !Has(readback, "ObtainBuffer("));
    const std::string diagnostic_buffer =
        Function(gpu_cache, "std::pair<const Buffer*, u64> BufferCache::ObtainBufferForDiagnostics(");
    CHECK(Has(diagnostic_buffer, "FindArena(") && Has(diagnostic_buffer, "RangeResident(") &&
          !Has(diagnostic_buffer, "EnsureResident(") && Has(diagnostic_buffer, "Offset") &&
          Has(diagnostic_buffer, "Handle()") && Has(diagnostic_buffer, "SizeBytes") &&
          Has(diagnostic_buffer, "IsRegionCpuModified"));
    CHECK(Has(sample, "gpu_written = true"));
    const std::string texture_source = ReadSource("gpu/shadps4/video_core/texture_cache/texture_cache.cpp");
    const std::string image_sample =
        Function(texture_source, "std::optional<TextureCache::PendingImageSample> TextureCache::SampleImage(");
    CHECK(Has(image_sample, "runtime.DownloadImage(") && !Has(image_sample, "scheduler.Finish") &&
          Has(image_sample, "HashGuestMemory(") && Has(image_sample, "FreeDeferred("));
    const std::string guest_hash = Function(texture_source, "static u64 HashGuestMemory(");
    CHECK(Has(guest_hash, "CopySparseMemory(") && Has(guest_hash, "XXH3_64bits(bytes.data(), size)") &&
          !Has(image_sample, "std::bit_cast<const u8*>"));
    CHECK(image_sample.find("std::scoped_lock lock{mutex};") < image_sample.find("for (Image& image : slot_images)"));
    const std::string diag_source = ReadSource("gpu/shim/aln_visual_diag.h");
    CHECK(Has(diag_source, "VISUAL DIAGNOSTICS MARKER S%llu start"));
    CHECK(Has(diag_source, "VISUAL DIAGNOSTICS MARKER S%llu capture %llu begin"));
    CHECK(Has(diag_source, "VISUAL DIAGNOSTICS MARKER S%llu capture %llu end"));
    CHECK(Has(diag_source, "VISUAL DIAGNOSTICS MARKER S%llu stop"));
    CHECK(Has(diag_source, "the retained frames contained none; this session's counters:"));
    CHECK(!Has(diag_source, "capture_missed_hint") && Has(diag_source, "MaxAnomalyDetailed") &&
          Has(diag_source, "MaxScheduledDetailed"));
    const std::string auto_capture = Function(diag_source, "std::vector<std::string> AutoCapture(");
    CHECK(!auto_capture.empty() && !Has(auto_capture, "MissedInvalidation"));
    CHECK(Has(driver, "visual_report_.Poll(now)") && Has(driver, "visual_report_.Final(now)"));
    // F3 is the only control: no Visual Diagnostics or capture rows remain in the F1 menu.
    CHECK(!Has(menu, "Kind::VisualDiagnostics") && !Has(menu, "Kind::VisualCapture"));
    CHECK(!Has(menu, "Capture now") && !Has(menu, "kVisualCaptureHelp"));
    CHECK(!Has(menu, "AlnVisualDiag::session.Active()"));
    // Passes are recorded while a session or a capture runs; the game's close ends a session.
    CHECK(Has(Function(raster, "RenderState Rasterizer::BeginRenderingFull("), "if (AlnVisualDiag::RecordingPasses()) {"));
    CHECK(Has(Function(raster, "void Rasterizer::RecordPass("), "Count::SessionPasses"));
    CHECK(Has(Function(raster, "void Rasterizer::RecordPass("), "AlnVisualDiag::Kind::PassShaders"));
    CHECK(Has(Function(raster, "RenderState Rasterizer::BeginRenderingFull("), "RecordPass(pipeline, state,"));
    CHECK(Has(driver, "AlnVisualDiag::session.Stop(now, true)"));
    // The indicator: drawn with the frame counter on the foreground list, on both renderers' shared frame.
    const std::string overlay = ReadSource("gpu/shim/aln_overlay.cpp");
    CHECK(Has(overlay, "choice_retiring || s.show_fps || NoticeShown() || AlnVisualDiag::session.Active());"));
    const std::string build = Function(overlay, "void BuildFrame(");
    CHECK(Has(build, "DrawVisualDiagnosticsIndicator(*indicator);"));
    const std::string draw = Function(overlay, "void DrawVisualDiagnosticsIndicator(");
    CHECK(Has(draw, "ImGui::GetForegroundDrawList()") && !Has(draw, "ImGui::Begin("));
    CHECK(Has(overlay, "BuildFrame(extent.width, extent.height, ImGui_ImplVulkan_NewFrame);"));
    CHECK(Has(spawn, "? SpawnLoopShaderRevision : 0u"));

    // Bug Report finds the block by the markers the game writes.
    const std::string report = ReadSource("launcher/incident_report.h");
    CHECK(Has(report, std::string("kVisualDiagnosticsBegin[] = \"") + Diag::BlockBegin + "\""));
    CHECK(Has(report, std::string("kVisualDiagnosticsEnd[] = \"") + Diag::BlockEnd + "\""));
    CHECK(Has(report, "kMostVisualDiagnosticsBytes = 32 * 1024") && Diag::MaxBlockBytes < 32 * 1024);
    CHECK(Has(report, std::string("kVisualSummaryBegin[] = \"") + Diag::SummaryBegin + "\""));
    CHECK(Has(report, std::string("kVisualSummaryEnd[] = \"") + Diag::SummaryEnd + "\""));

    // Guest frames end on the GPU command thread at the flip; texture uses come from the final bindings.
    CHECK(Has(Function(driver, "void VideoOutDriver::SubmitFlipInternal("), "AlnVisualDiag::history.EndFrame(index == -1);"));
    const std::string reset = Function(raster, "void Rasterizer::ResetBindings(");
    CHECK(reset.find("NoteImageUses();") < reset.find("texture_cache.GetImage(image_id).binding = {};"));
    const std::string common = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_common.cpp");
    CHECK(Has(common, "AlnVisualDiag::SetCurrentComputeShader(cs);") && Has(common, "AlnVisualDiag::SetCurrentShaders(vs, gs, ps);"));
    CHECK(Has(raster, "if (AlnVisualDiag::RecordingPasses()) {\n                        "
                      "AlnVisualDiag::Record(AlnVisualDiag::Kind::BufferWrite"));
    CHECK(refresh.find("NoteUpload(image, upload_hash, have_upload_hash);") <
          refresh.find("runtime.UploadImage("));
    // The rewritten-table check classifies and still forces the upload exactly as before.
    const std::string verify = Function(texture, "void TextureCache::VerifyCpuRewritten(");
    CHECK(Has(verify, "AlnVisualDiag::ClassifyRewrite(lost,") &&
          Has(verify, "if (lost) {\n        image.flags |= ImageFlagBits::CpuDirty;"));
}

} // namespace

// --- Session timeline in the log (ALN-E6B429, ALN-4D9E72) --------------------------------------------------------

namespace TL = AlnVisualTimeline;
namespace fs = std::filesystem;

std::size_t CountOccurrences(const std::string& text, const std::string& part) {
    std::size_t n = 0;
    for (std::size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++n;
    return n;
}

// The run's log, as the recorder writes it (one call a line, like aln_log_line).
std::string logged;
std::mutex logged_mutex;
std::uint64_t logged_lines = 0;
void CollectLog(const char* line) {
    std::lock_guard lock{logged_mutex};
    logged += line;
    logged += '\n';
    ++logged_lines;
}
std::string TakeLog() {
    std::lock_guard lock{logged_mutex};
    std::string out;
    out.swap(logged);
    return out;
}

// One guest frame of alienation_264's gameplay, counted as the renderer counts it.
void CountFrame264(Diag::Counters& c, int frame) {
    using Diag::Count;
    Diag::Add(Count::GuestFrames, 1, c);
    Diag::Add(Count::Submissions, 3, c);
    Diag::Add(Count::SessionPasses, 203, c);
    Diag::Add(Count::SessionClearPasses, 20, c);
    Diag::Add(Count::GdsDispatches, 132, c);
    Diag::Add(Count::GdsFills, 163, c);
    Diag::Add(Count::GdsCopiesIn, 136, c);
    Diag::Add(Count::GdsCopiesOut, 238, c);
    Diag::Add(Count::IndirectDraws, 98, c);
    Diag::Add(Count::IndirectDrawsGpuArgs, 60, c);
    Diag::Add(Count::IndirectDispatches, 53, c);
    Diag::Add(Count::PartialPageChecks, 2, c);
    if (frame % 5 == 0) Diag::Add(Count::MissedInvalidations, 1, c);
    if (frame % 7 == 0) Diag::Add(Count::ChangeAlreadyUploaded, 1, c);
}

struct TimelineRun {
    Diag::Recorder rec;
    Diag::Counters c{};
    std::chrono::steady_clock::time_point now{std::chrono::hours(1)};
    std::uint64_t frame = 100, session = 0;
    // As log 265 measured them in a minute: 9401 readback waits for 1587 ms, presentation waits about one a frame.
    std::uint64_t readbacks = 0, readback_ns = 0, presents = 0, present_ns = 0;

    TimelineRun() { rec.SetLog(CollectLog); }
    void Start() { rec.Start(++session, frame, frame * 3, now, Diag::Take(c), 0, 0, 0, 0); }
    Diag::Waits Waits() const { return {readbacks, readback_ns, presents, present_ns}; }
    template <typename Fn>
    void Play(int seconds, Fn&& anomalies) {
        for (int s = 0; s < seconds; ++s) {
            for (int f = 0; f < 60; ++f) {
                CountFrame264(c, int(frame));
                anomalies(frame);
                ++frame;
                now += std::chrono::microseconds(16667);
                if (f == 59) {
                    readbacks += 157;
                    readback_ns += 26450000;
                }
                presents += 1;
                present_ns += 9000;
                rec.Tick(now, c, frame, 12, 30, 0, 0, Waits());
                rec.DrainIfQueued();
            }
        }
    }
    void Play(int seconds) {
        Play(seconds, [](std::uint64_t) {});
    }
    void Stop(bool closed = false) {
        rec.Stop(now, closed, 1, c, frame, 12, 30, 0, 0, Waits());
        rec.Tick(now, c, frame, 12, 30, 0, 0, Waits());
        rec.Drain();
    }
};

void TestTimelineFormat() {
    TL::Checkpoint cp;
    cp[TL::T0] = 10000;
    cp[TL::T1] = 20000;
    cp[TL::F0] = 700;
    cp[TL::F1] = 1299;
    cp[TL::Done] = 600;
    cp[TL::Submissions] = 1800;
    cp[TL::Missed] = 120;
    cp[TL::ReadbackWaits] = 1567;
    cp[TL::ReadbackWaitMs] = 264;
    cp[TL::PresentWaits] = 600;
    cp[TL::PresentWaitMs] = 2;
    cp[TL::Merged] = 1;
    const std::string line = TL::CheckpointLine(3, cp);
    CHECK(line == "VISUAL DIAGNOSTICS CHECKPOINT S3 t=10.0-20.0 f=700-1299 done=600 fps=60.0 sub=1800 pass=0 miss=120 "
                  "rbwaits=1567 rbwaitms=264 pwaits=600 pwaitms=2 n=1");
    TL::Anomaly a;
    a.kind = "stale-texture";
    a.key = "0x110a5e1400/41";
    a.confidence = TL::Confidence::Confirmed;
    a.first_ms = 61200;
    a.last_ms = 95000;
    a.f0 = 3772;
    a.f1 = 5800;
    a.submit = 11300;
    a.count = 34;
    a.detail = "uid=41 fmt=109 size=8x16 bytes=2048 check=partial-page";
    const std::string an = TL::AnomalyLine(3, a);
    CHECK(an == "VISUAL DIAGNOSTICS ANOMALY S3 t=61.2 kind=stale-texture key=0x110a5e1400/41 conf=confirmed n=34 "
                "last=95.0 f=3772-5800 sub=11300 | uid=41 fmt=109 size=8x16 bytes=2048 check=partial-page");
    // Records among ordinary log lines; appended copies fold into one; a record cut off by a crash is counted.
    TL::Anomaly first = a;
    first.count = 1;
    first.last_ms = 61200;
    first.f1 = 3772;
    const std::string text = "Frame rate: game 59.9 FPS\nVISUAL DIAGNOSTICS SESSION BEGIN S3 t=0.0 f=100\n" + line +
                             "\nTexture cache: pressure\n" + TL::AnomalyLine(3, first) + "\n" + an +
                             "\nVisual effects, last 60 s: 1 GDS dispatches\nVISUAL DIAGNOSTICS CHECKPOINT S3 t=20.0-3";
    const TL::Model m = TL::Parse(text);
    CHECK(m.sessions.size() == 1 && m.partial_lines == 1 && m.unknown_lines == 0);
    if (m.sessions.size() != 1) return;
    const TL::SessionModel& s = m.sessions[0];
    CHECK(s.checkpoints.size() == 1 && s.checkpoints[0].v == cp.v);
    CHECK(s.anomalies.size() == 1 && s.anomalies[0].count == 34 && s.anomalies[0].first_ms == 61200 &&
          s.anomalies[0].last_ms == 95000 && s.anomalies[0].f0 == 3772 && s.anomalies[0].f1 == 5800);
    CHECK(TL::Status(s, true).starts_with("interrupted"));
    const TL::Model again = TL::Parse(TL::Render(m));
    CHECK(again.sessions.size() == 1 && TL::Render(again) == TL::Render(m));
    CHECK(TL::Parse("VISUAL DIAGNOSTICS CHECKPOINT S1 t=x f=1-2\nVISUAL DIAGNOSTICS CHECKPOINT S0 t=1.0-2.0 f=1-2\n"
                    "VISUAL DIAGNOSTICS BEGIN\nordinary\n")
              .unknown_lines == 2);
    // A partial ordinary line at the end of a log is no partial record.
    CHECK(TL::Parse("VISUAL DIAGNOSTICS SESSION BEGIN S1 t=0.0\nFrame rate: ga").partial_lines == 0);
}

void TestTimelineCompaction() {
    TL::Model m;
    for (std::uint64_t id = 1; id <= 2; ++id) {
        TL::SessionModel& s = m.Session(id);
        s.has_start = true;
        s.start = "t=0.0 f=100";
        for (std::uint64_t i = 0; i < 1500; ++i) {
            TL::Checkpoint cp;
            cp[TL::T0] = i * 10000;
            cp[TL::T1] = (i + 1) * 10000;
            cp[TL::F0] = 100 + i * 600;
            cp[TL::F1] = 100 + i * 600 + 599;
            cp[TL::Done] = 600;
            cp[TL::Submissions] = 1800;
            cp[TL::Passes] = 121800;
            cp[TL::Missed] = 120;
            cp[TL::Merged] = 1;
            s.checkpoints.push_back(cp);
        }
        for (int i = 0; i < 40; ++i) {
            TL::Anomaly a;
            a.kind = i % 2 ? "missed-invalidation" : "stale-texture";
            a.confidence = i % 2 ? TL::Confidence::Recovered : TL::Confidence::Confirmed;
            a.key = "0x11" + std::to_string(i);
            a.first_ms = std::uint64_t(i) * 300000;
            a.last_ms = a.first_ms + 5000;
            a.count = 3 + std::uint64_t(i);
            a.detail = std::string(120, 'd');
            s.anomalies.push_back(a);
        }
        s.end = id == 1 ? "t=15000.0 f=900100 reason=off captures=1" : "";
    }
    const std::size_t before = TL::Render(m).size();
    TL::Compact(m, 64 * 1024);
    const std::string after = TL::Render(m);
    CHECK(before > 4 * 64 * 1024 && after.size() <= 64 * 1024);
    for (const TL::SessionModel& s : m.sessions) {
        std::uint64_t done = 0, last_t1 = 0;
        bool ordered = true;
        for (const TL::Checkpoint& cp : s.checkpoints) {
            ordered &= cp[TL::T0] == last_t1;
            last_t1 = cp[TL::T1];
            done += cp[TL::Done];
        }
        CHECK(ordered && done == 1500 * 600 && last_t1 == 15000000 && s.has_start && s.compacted_checkpoints > 0);
        std::size_t confirmed = 0;
        for (const TL::Anomaly& a : s.anomalies) confirmed += a.confidence == TL::Confidence::Confirmed;
        CHECK(confirmed == 20);
    }
    CHECK(m.sessions.back().checkpoints.back()[TL::Merged] == 1);
    CHECK(Has(after, "VISUAL DIAGNOSTICS COMPACTED S1 cp=") && Has(after, "VISUAL DIAGNOSTICS SESSION END S1 t=15000.0"));
    TL::Compact(m, 12 * 1024);
    std::size_t stale = 0, recovered = 0;
    for (const TL::SessionModel& s : m.sessions) {
        for (const TL::Anomaly& a : s.anomalies) {
            stale += a.kind == "stale-texture";
            recovered += a.kind == "missed-invalidation";
        }
    }
    CHECK(TL::Render(m).size() <= 12 * 1024 && stale >= recovered);
    CHECK(m.sessions[0].omitted_anomalies + m.sessions[1].omitted_anomalies > 0);
}

struct TimelineResult {
    std::size_t log_bytes = 0, report = 0, checkpoints = 0, lines = 0;
    std::uint64_t done = 0;
    bool halfway = false, covered = false, complete = false;
    double frame_ns = 0;
};

// One session of `seconds` (simulated) with the 264 workload: a missed invalidation every 5th frame on one texture, a
// 30 s burst of changed-after-upload findings from the middle, one stale texture exactly halfway.
TimelineResult SimulateSession(int seconds) {
    TakeLog();
    TimelineRun run;
    run.Start();
    const std::uint64_t first = run.frame, half = first + std::uint64_t(seconds) * 30;
    const auto t0 = std::chrono::steady_clock::now();
    run.Play(seconds, [&](std::uint64_t f) {
        if (f % 5 == 0)
            run.rec.Texture(Diag::Discrepancy::MissedInvalidation, Diag::Check::PartialPage, 0x110a460c00, 6144, 42,
                            Diag::PackImage(109, 8, 48), f, f * 3, {0xeac28fcc, 0, 0});
        if (f >= half && f < half + 1800)
            run.rec.Texture(Diag::Discrepancy::ChangedAfterUpload, Diag::Check::OnePage, 0x1077000000, 4096, 7,
                            Diag::PackImage(62, 64, 64), f, f * 3, {0x4047a33c, 0, 0});
        if (f == half)
            run.rec.Texture(Diag::Discrepancy::StaleNoUpload, Diag::Check::Rewritten, 0x110a5e1400, 2048, 41,
                            Diag::PackImage(109, 8, 16), f, f * 3, {0xeac28fcc, 0xa24eeb20, 0});
    });
    const double elapsed = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    run.Stop();
    const std::string log = TakeLog();
    TimelineResult r;
    r.frame_ns = elapsed / double(seconds * 60);
    r.log_bytes = log.size();
    r.lines = CountOccurrences(log, "\n");
    const TL::Model m = TL::Parse(log);
    if (m.sessions.size() != 1) return r;
    const TL::SessionModel& s = m.sessions[0];
    r.checkpoints = s.checkpoints.size();
    std::uint64_t last = 0;
    bool ordered = true;
    for (const TL::Checkpoint& cp : s.checkpoints) {
        ordered &= cp[TL::T0] == last;
        last = cp[TL::T1];
        r.done += cp[TL::Done];
    }
    r.covered = ordered && r.done == std::uint64_t(seconds) * 60 && last + 100 >= std::uint64_t(seconds) * 1000;
    const std::string report = TL::ReportBlock(log);
    r.report = report.size();
    r.halfway = Has(report, "kind=stale-texture key=0x110a5e1400/41 conf=confirmed n=1") &&
                Has(report, "kind=texture-changed-after-upload key=0x1077000000/7 conf=confirmed n=" +
                                std::to_string(std::min<std::uint64_t>(1800, first + std::uint64_t(seconds) * 60 - half))) &&
                Has(report, "shaders=0xeac28fcc,0xa24eeb20");
    r.complete = Has(report, "session 1 completed (turned off)") && Has(log, "VISUAL DIAGNOSTICS SESSION END S1 t=");
    // Readback waits and presentation waits are told apart, with the units of the log's own lines.
    if (seconds >= 20) r.complete &= Has(log, " rbwaits=1570 rbwaitms=264 pwaits=600 pwaitms=5");
    return r;
}

void TestTimelineSessions() {
    struct Case {
        const char* name;
        int seconds;
    } cases[] = {{"10 s", 10}, {"2 min", 120}, {"20 min", 1200}, {"2 h", 7200}};
    for (const Case& c : cases) {
        const TimelineResult r = SimulateSession(c.seconds);
        CHECK(r.covered && r.halfway && r.complete && r.report <= TL::ReportBudgetBytes);
        if (!(r.covered && r.halfway && r.complete))
            std::printf("timeline %s: covered %d (%llu frames) halfway %d complete %d\n", c.name, r.covered,
                        static_cast<unsigned long long>(r.done), r.halfway, r.complete);
        std::printf("timeline %s: %zu checkpoints, %zu log lines, %zu bytes in the log, report block %zu bytes, %.0f ns a "
                    "frame on the present thread (counting and anomalies included)\n",
                    c.name, r.checkpoints, r.lines, r.log_bytes, r.report, r.frame_ns);
    }
}

void TestTimelineMultipleSessionsAndStop() {
    TakeLog();
    TimelineRun run;
    CHECK(!run.rec.Active() && !run.rec.Busy() && run.rec.QueueCapacity() == 0);
    run.Start();
    run.Play(30);
    run.Stop();
    CHECK(!run.rec.Busy() && run.rec.QueueCapacity() == 0);
    const std::size_t after_first = TakeLog().size();
    // Off: nothing is recorded and nothing is written.
    run.Play(30, [&](std::uint64_t f) {
        run.rec.Texture(Diag::Discrepancy::StaleNoUpload, Diag::Check::OnePage, 0x1, 1, 1, 0, f, f, {});
    });
    CHECK(!run.rec.Busy() && TakeLog().empty() && after_first > 0);
    run.Start();
    run.Play(25);
    run.Stop(true);
    const std::string log = TakeLog();
    const TL::Model m = TL::Parse(log);
    CHECK(m.sessions.size() == 1 && m.sessions[0].id == 2 && m.sessions[0].checkpoints.size() == 3);
    CHECK(Has(TL::ReportBlock(log), "session 2 the game closed while diagnostics were on"));
}

void TestTimelineOverflowAndCrash() {
    {
        TakeLog();
        TimelineRun run;
        run.Start();
        for (int i = 0; i < 20000; ++i) {
            run.rec.Texture(Diag::Discrepancy::StaleNoUpload, Diag::Check::OnePage, 0x2000 + std::uint64_t(i % 300) * 0x100,
                            256, 9, 0, run.frame, 0, {});
        }
        run.Play(10);
        run.Stop();
        const std::string log = TakeLog();
        const Diag::Recorder::Stats stats = run.rec.GetStats();
        CHECK(stats.lost > 0 && Has(log, "kind=timeline-queue-full") && Has(log, "kind=stale-texture key=other"));
        std::printf("timeline queue: %llu of 20000 anomaly records past the queue's %zu in one frame, counted in the log\n",
                    static_cast<unsigned long long>(stats.lost), Diag::Recorder::QueueItems);
    }
    {
        // The game stops without an end record and in the middle of a record: the earlier records stay readable.
        TakeLog();
        TimelineRun run;
        run.Start();
        run.Play(35, [&](std::uint64_t f) {
            if (f == 1000)
                run.rec.Texture(Diag::Discrepancy::StaleNoUpload, Diag::Check::OnePage, 0x3000, 256, 9, 0, f, 0, {});
        });
        const std::string crashed = TakeLog() + "VISUAL DIAGNOSTICS CHECKPOINT S1 t=30.0-3";
        const std::string report = TL::ReportBlock(crashed);
        CHECK(Has(report, "session 1 interrupted") && Has(report, "cut off when the game stopped") &&
              Has(report, "kind=stale-texture key=0x3000/9") && CountOccurrences(report, "CHECKPOINT S1") == 3);
        run.Stop();
        TakeLog();
    }
}

void TestTimelineSessionHooks() {
    // Session and capture drive the timeline: begin, the expired capture as an anomaly, end; no GPU sample for it.
    TakeLog();
    Diag::Recorder rec;
    rec.SetLog(CollectLog);
    std::atomic<bool> active{false};
    Diag::Session session(&active, &rec);
    Diag::History h;
    Diag::Capture cap;
    Diag::Counters c{};
    Diag::TextureTracker tracker;
    auto now = std::chrono::steady_clock::time_point(std::chrono::hours(3));
    session.Start(now, cap, c, h, tracker);
    CHECK(rec.Active());
    Diag::Collector collector;
    int samples = 0;
    const auto header = [] { return std::vector<std::string>{}; };
    collector.OnSubmit([&](Diag::GdsSample&) { ++samples; }, header, session, cap, h, c, tracker, now);
    now += std::chrono::seconds(11);
    rec.Tick(now, c, h.Frame(), 0, 0, 0, 0);
    collector.OnSubmit([&](Diag::GdsSample&) { ++samples; }, header, session, cap, h, c, tracker, now);
    session.Stop(now, false, cap, c, h, tracker);
    rec.Drain();
    const std::string log = TakeLog();
    CHECK(samples == 0 && Has(log, "VISUAL DIAGNOSTICS SESSION BEGIN S1 t=0.0") && Has(log, "kind=capture-incomplete") &&
          Has(log, "VISUAL DIAGNOSTICS SESSION END S1 t=11.0"));
    CHECK(!rec.Busy() && rec.QueueCapacity() == 0);
}

// Frames before a session had only the small idle history: their missing events are not collected, not lost.
void TestPreSessionFrames() {
    static Diag::History h;
    for (int f = 0; f < 5; ++f) {
        for (int i = 0; i < 400; ++i) h.Record(Diag::Kind::GdsFill, 0, 0, 4, 0);
        h.EndFrame(false);
    }
    h.Grow();
    CHECK(h.SessionFrom() == 5);
    for (int f = 0; f < 3; ++f) {
        for (int i = 0; i < 400; ++i) h.Record(Diag::Kind::GdsFill, 0, 0, 4, 0);
        h.EndFrame(false);
    }
    const auto frames = h.Summaries(2, 8);
    CHECK(frames.size() == 6 && frames[0].detail == Diag::FrameSummary::Detail::BeforeSession &&
          frames[2].detail == Diag::FrameSummary::Detail::BeforeSession && frames[3].detail == Diag::FrameSummary::Detail::Full);
    std::array<std::uint64_t, Diag::KindCount> none{};
    const std::string line = Diag::RetentionLine(frames, h.DetailCapacity(), 0, none);
    CHECK(Has(line, "3 full, 0 partial") && Has(line, "this session, events left out over a frame's share: none") &&
          Has(line, "frames 2-4 came before diagnostics was turned on") && Has(line, "never collected (not lost)"));
    h.Shrink();
    CHECK(h.SessionFrom() == 0);
}

void TestNoSidecar() {
    // Everything goes to the run's log: no timeline file, no writer thread, no file handling in the recorder.
    const std::string diag = ReadSource("gpu/shim/aln_visual_diag.h");
    const std::string timeline = ReadSource("src/aln_visual_timeline.h");
    CHECK(!Has(diag, "_visual.txt") && !Has(diag, "fopen") && !Has(diag, "std::thread(") && !Has(diag, "class Disk"));
    CHECK(!Has(timeline, "_visual.txt") && !Has(timeline, "FileSuffix"));
    CHECK(!Has(ReadSource("src/loader.c"), "aln_visual_diag_set_log_path") &&
          !Has(ReadSource("src/runtime_session_log.c"), "_visual"));
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(Has(driver, "AlnVisualDiag::TickTimeline(now, TimelineWaits());") && Has(driver, "readbacks.download_waits") &&
          Has(driver, "AlnStats::present_frame_waits"));
}

// The present thread only queues: the log lines are written by the performance monitor's thread.
void TestPresentThreadWritesNothing() {
    TakeLog();
    TimelineRun run;
    run.Start();
    run.now += std::chrono::seconds(11);
    run.rec.Tick(run.now, run.c, run.frame, 0, 0, 0, 0);
    run.rec.Texture(Diag::Discrepancy::StaleNoUpload, Diag::Check::OnePage, 0x7000, 1, 1, 0, run.frame, 0, {});
    CHECK(TakeLog().empty());
    run.rec.DrainIfQueued();
    const std::string log = TakeLog();
    CHECK(Has(log, "SESSION BEGIN S1") && Has(log, "CHECKPOINT S1 t=0.0-11.0") && Has(log, "key=0x7000/1"));
    run.Stop();
    TakeLog();
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(Has(driver, "AlnPerf::runner.SetAlso([] { AlnVisualDiag::recorder.DrainIfQueued(); });"));
}

void TestTimelineOverhead() {
    Diag::Recorder off;
    Diag::Counters c{};
    auto now = std::chrono::steady_clock::now();
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000000; ++i) off.Tick(now, c, std::uint64_t(i), 0, 0, 0, 0);
    off.Texture(Diag::Discrepancy::StaleNoUpload, Diag::Check::OnePage, 1, 1, 1, 0, 0, 0, {});
    const double off_ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 1e6;
    CHECK(!off.Busy() && off.QueueCapacity() == 0);
    TakeLog();
    TimelineRun run;
    run.Start();
    run.rec.Tick(run.now, run.c, run.frame, 0, 0, 0, 0);
    const auto t1 = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000000; ++i) run.rec.Tick(run.now, run.c, run.frame, 0, 0, 0, 0);
    const double on_ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t1).count() / 1e6;
    const auto t2 = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i)
        run.rec.Texture(Diag::Discrepancy::MissedInvalidation, Diag::Check::OnePage, 0x5000, 1, 1, 0, run.frame, 0, {});
    const double anomaly_ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t2).count() / 1e3;
    run.Stop();
    TakeLog();
    std::printf("timeline overhead: %.1f ns a frame while Off, %.1f ns a frame while On between checkpoints, %.0f ns an "
                "anomaly record; queue %zu records of %zu bytes (%zu KiB) only while a session runs\n",
                off_ns, on_ns, anomaly_ns, Diag::Recorder::QueueItems, Diag::Recorder::ItemBytes(),
                Diag::Recorder::QueueItems * Diag::Recorder::ItemBytes() / 1024);
}

int main() {
    TestChangePastFirstTexelsUploads();
    TestContentBackToAnOlderGenerationUploads();
    TestUnchangedBytesSkipUpload();
    TestRecheckRanges();
    TestFingerprintFollowsUploadedSnapshot();
    TestUploadedContentIdentity();
    TestSnapshotCarriesOneGeneration();
    TestShaderTally();
    TestHistoryFramesAndWrap();
    TestHistoryConcurrentPublication();
    TestFrameShare();
    TestGrowShrinkWithWriters();
    TestHeavyWorkload264();
    TestClassification();
    TestCurrentShaderStages();
    TestTextureTracker();
    TestMinuteLine();
    TestCaptureFourCompleteFrames();
    TestCaptureLimits();
    TestSessionsAndSummaries();
    TestBlockWriterBudget();
    TestSessionMarkers();
    TestAutomaticCaptureCadence();
    TestRapidToggleIsProblemMarker();
    TestCaptureScopes();
    TestPeriodicCollector();
    TestAnomalyCaptureHint();
    TestDiagnosticStringOwnership();
    TestManyPeriodicCaptures();
    TestDiagnosticCopyBounds();
    TestIndirectValueSamples();
    TestResourceSamples();
    TestDependencyWindowFallback();
    TestNonzeroDwordsBounded();
    TestPassShadersInCapture();
    TestStartupLine();
    TestTimelineFormat();
    TestTimelineCompaction();
    TestTimelineSessions();
    TestTimelineMultipleSessionsAndStop();
    TestTimelineOverflowAndCrash();
    TestTimelineSessionHooks();
    TestPreSessionFrames();
    TestNoSidecar();
    TestPresentThreadWritesNothing();
    TestTimelineOverhead();
    TestIndicatorPlacement();
    TestSources();
    std::printf("visual diagnostics tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
