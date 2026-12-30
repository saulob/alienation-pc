// Issue #13: what guest writes to pages with GPU data cost, counted (downloads, waits, submissions, bytes) and not timed.
// "Before" is the same renderer with the two toggles off, the path the issue was reported with. The lines that begin with
// REPORT are the tables of the validation report.
#include <algorithm>
#include <string>

#include "issue13_machine.h"

using namespace Issue13;

namespace {

constexpr u64 Page = 0x1000;
constexpr u64 Window = 0x80000;

const Scenario Scenarios[] = {
    {"guest memcpys beside GPU data wait for nothing",
     [](World& w) {
         const Count before = w.count;
         for (u32 i = 0; i < 60; ++i) {
             w.GpuWrite(Page * (i % 9), Pattern(64, i));
             w.Bulk(Page * (i % 9) + 0x800, Pattern(48, i));
             if (i % 10 == 9) {
                 w.Submit();
             }
         }
         w.Expect(w.count.waits == before.waits, "guest memcpys wait for the GPU");
     }},
    {"a guest store waits only for the submission that wrote its page",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Submit();
         w.GpuWrite(0x5000, Pattern(64, 2));
         w.GpuWrite(Window + 0x3000, Pattern(64, 3));
         const Count before = w.count;
         w.Store(0x3800, Pattern(8, 4));
         w.Expect(w.count.submissions == before.submissions, "a wait submits work nobody needs");
     }},
    {"pages are the guest's again once their copies are back",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.GpuWrite(0x5000, Pattern(0x1800, 2));
         w.Submit();
         w.RunGpu();
         w.Poll();
         w.Expect(w.renderer->Holding().gpu_ranges == 0, "ranges that are back stay the GPU's");
         w.Expect(!w.renderer->IsGpuModified(w.At(0x3000), 4 * Page), "pages that are back stay the GPU's");
     }},
    {"one wait brings back every window",
     [](World& w) {
         for (u32 i = 0; i < 4; ++i) {
             w.GpuWrite(Window * i + 0x3000, Pattern(64, i));
         }
         w.Submit();
         const Count before = w.count;
         for (u32 i = 0; i < 4; ++i) {
             w.Store(Window * i + 0x3800, Pattern(8, i));
         }
         w.Expect(w.count.waits == before.waits + 1, "every window has a wait of its own");
     }},
    {"bytes are copied once",
     [](World& w) {
         const Count before = w.count;
         w.GpuWrite(0x3000, Pattern(Page, 1));
         w.Submit();
         for (u32 i = 0; i < 10; ++i) {
             w.GpuWrite(0x5000 + 64 * i, Pattern(64, i));
             w.Submit();
         }
         w.Expect(w.count.readback_bytes == before.readback_bytes + Page + 640, "bytes under way are copied again");
     }},
    {"copies stop when no guest write needs them",
     [](World& w) {
         for (u32 i = 0; i < 260; ++i) {
             w.GpuWrite(0x4000, Pattern(64, i));
             w.Submit();
             w.RunGpu();
         }
         const Count before = w.count;
         for (u32 i = 0; i < 20; ++i) {
             w.GpuWrite(0x4000, Pattern(64, i));
             w.Submit();
         }
         w.Expect(w.count.readbacks == before.readbacks, "copies nobody needs are still made");
     }},
    {"a big buffer is not copied with every submission",
     [](World& w) {
         const Count before = w.count;
         for (u32 i = 0; i < 10; ++i) {
             w.GpuWrite(0x4000, Pattern(0x30000, i));
             w.Submit();
         }
         w.Expect(w.count.readback_bytes == before.readback_bytes, "the whole buffer is copied over and over");
     }},
    {"staging memory is used again",
     [](World& w) {
         const u64 before = w.staging_pool.Bytes();
         for (u32 i = 0; i < 100; ++i) {
             w.GpuWrite(0x4000, Pattern(64, i));
             w.Submit();
             w.RunGpu();
             w.Poll();
         }
         w.Expect(w.staging_pool.Bytes() <= before + 0x4000, "staging memory grows");
     }},
    {"a guest store to a page that is back asks the GPU thread for nothing",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Submit();
         w.RunGpu();
         w.Poll();
         const Count before = w.count;
         w.Store(0x3800, Pattern(8, 2));
         w.Expect(w.count.round_trips == before.round_trips, "a guest store still asks the GPU thread");
     }},
    {"GPU data the guest replaced is not copied",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Bulk(0x3000, Pattern(64, 2));
         w.Submit();
     }},
};

const CounterProof Proofs[] = {
    {"guest-memcpy-waits-again", "guest memcpys beside GPU data wait for nothing", "guest memcpys wait for the GPU"},
    {"wait-for-everything-recorded", "a guest store waits only for the submission that wrote its page",
     "a wait submits work nobody needs"},
    {"landed-ranges-stay-tracked", "pages are the guest's again once their copies are back",
     "ranges that are back stay the GPU's"},
    {"one-copy-for-each-window", "one wait brings back every window", "every window has a wait of its own"},
    {"copies-made-twice", "bytes are copied once", "bytes under way are copied again"},
    {"windows-in-use-for-ever", "copies stop when no guest write needs them", "copies nobody needs are still made"},
    {"big-buffers-copied-every-time", "a big buffer is not copied with every submission",
     "the whole buffer is copied over and over"},
    {"staging-never-given-back", "staging memory is used again", "staging memory grows"},
    {"last-page-stays-tracked", "a guest store to a page that is back asks the GPU thread for nothing",
     "a guest store still asks the GPU thread"},
    {"empty-copies-recorded", "GPU data the guest replaced is not copied", "staging memory was requested for nothing"},
};

// ---- ten seconds of the game as the issue describes them

constexpr u32 WindowSubmissions = 250;

u64 Sequential(u32 n) {
    return n % 2048;
}
u64 Scattered(u32 n) {
    return n * 1223 % 2048;
}
u64 Reused(u32 n) {
    return n % 24 * 85;
}
u64 FarApart(u32 n) {
    return n % 16 * 128 + n / 16 % 4;
}
u64 Shared(u32 n) {
    return 5 + n % 3;
}
u64 Mixed(u32 n) {
    constexpr u64 (*Shapes[])(u32) = {Sequential, Scattered, Reused, FarApart, Shared};
    return Shapes[n % 5](n / 5);
}

struct Workload {
    const char* name;
    u64 (*page)(u32 n);
    bool counters = false;
    bool mixed = false;
};
const Workload Workloads[] = {
    {"pages one after the other", Sequential},
    {"pages in random order", Scattered},
    {"few buffers used again", Reused},
    {"one page in each window", FarApart},
    {"counters in shared pages", Shared, true},
    {"all of these mixed", Mixed, false, true},
};

struct Cost {
    u64 writes = 0, faults = 0, downloads = 0, waits = 0, submissions = 0, looked_at = 0, copied = 0, protections = 0,
        staging = 0;
    std::string wrong;
};

// The GPU writes small ranges, the guest writes other bytes of the pages the GPU wrote a submission ago: seven memcpys
// for each store, as in the reported profile. The GPU is one submission behind.
void Submission(World& w, const Workload& workload, u32 index, u32 writes) {
    for (u32 i = 0; i < writes; ++i) {
        const u32 n = index * writes + i;
        const u64 written = workload.page(n) * Page;
        if (workload.counters) {
            w.GpuAdd(written + n % 64 * 4, 1);
        } else {
            w.GpuWrite(written + n % 8 * 64, Pattern(32, n));
        }
        if (index == 0) {
            continue;
        }
        const u64 page = workload.page(n - writes) * Page;
        if (workload.mixed && n % 64 == 33) {
            w.Bulk(page, Pattern(Page, n));
        } else if (workload.mixed && n % 64 == 50) {
            w.SyncRead(page, 64);
        } else if (n % 8 == 7) {
            w.Store(page + 0x800 + n % 16 * 64, Pattern(8, n));
        } else {
            w.Bulk(page + 0x800 + n % 16 * 64, Pattern(16 + n % 4 * 16, n));
        }
    }
    w.Submit();
}

Cost Measure(const Workload& workload, u32 writes, bool ahead) {
    auto& counters = AlnWriteThroughStats::counters;
    const auto before = AlnWriteThroughStats::Take(counters);
    World w{Production, {.ahead = ahead, .bytes = 8_MB, .lag = 1}};
    for (u32 i = 0; i <= WindowSubmissions; ++i) {
        Submission(w, workload, i, writes);
    }
    const auto seen = AlnWriteThroughStats::Since(AlnWriteThroughStats::Take(counters), before);
    Cost cost{w.count.guest_writes, w.count.faults, seen.downloads,           w.count.blocked,     w.count.submissions,
              seen.window_bytes,    w.count.readback_bytes, w.count.protections, w.staging_pool.Bytes(), {}};
    w.Settle();
    cost.wrong = w.Seen();
    return cost;
}

std::string Change(u64 before, u64 after) {
    return std::to_string(before) + " -> " + std::to_string(after);
}

void TestReportedLoad() {
    std::printf("REPORT Ten simulated seconds, before -> after. Counted without a GPU: no frame rate follows from it.\n");
    std::printf("REPORT %-26s | %6s | %-12s | %-12s | %-12s | %-12s | %-16s | %-10s | %-10s | %s\n", "guest writes to", "writes",
                "write faults", "downloads", "GPU waits", "submissions", "KiB looked at", "KiB copied", "KiB staging",
                "wrong bytes");
    for (const u32 writes : {16u, 20u}) {
        u64 waits_before = 0;
        u64 waits_after = 0;
        for (const Workload& workload : Workloads) {
            const CheckedInput input{std::string{workload.name} + ", " + std::to_string(writes * WindowSubmissions) +
                                     " guest writes"};
            const Cost old = Measure(workload, writes, false);
            const Cost now = Measure(workload, writes, true);
            const std::string wrong = old.wrong.empty() ? now.wrong : old.wrong;
            std::printf("REPORT %-26s | %6llu | %-12s | %-12s | %-12s | %-12s | %-16s | %-10s | %-10s | %s\n", workload.name,
                        static_cast<unsigned long long>(now.writes), Change(old.faults, now.faults).c_str(),
                        Change(old.downloads, now.downloads).c_str(), Change(old.waits, now.waits).c_str(),
                        Change(old.submissions, now.submissions).c_str(),
                        Change(old.looked_at / 1024, now.looked_at / 1024).c_str(),
                        Change(old.copied / 1024, now.copied / 1024).c_str(),
                        Change(old.staging / 1024, now.staging / 1024).c_str(), wrong.empty() ? "none" : wrong.c_str());
            CHECK_SEEN(wrong.empty(), wrong);
            // The guest writes to every page the GPU wrote: nearly all of those bytes have to come back, however it is done.
            const u64 written = u64{writes} * WindowSubmissions * (workload.counters ? 4 : 32);
            CHECK_SEEN(std::min(old.copied, now.copied) >= written * 9 / 10, Change(old.copied, now.copied));
            // One guest write in eight is a store the renderer cannot take over; only those may still wait.
            CHECK_SEEN(now.waits <= now.writes / 8 + 8, std::to_string(now.waits));
            CHECK_SEEN(now.submissions <= old.submissions, std::to_string(now.submissions));
            CHECK_SEEN(now.copied <= old.copied + old.copied / 10 + 1024, std::to_string(now.copied));
            CHECK_SEEN(now.staging <= 1_MB, std::to_string(now.staging));
            waits_before += old.waits;
            waits_after += now.waits;
        }
        CHECK_SEEN(waits_before > 6 * 1000, std::to_string(waits_before)); // the loads do show the issue
        CHECK_SEEN(waits_after * 4 < waits_before, Change(waits_before, waits_after));
    }
}

// ---- hours of it

struct Minute {
    u64 waits = 0, faults = 0, copied = 0, staging = 0, ranges = 0, pieces = 0;
};

constexpr u32 SessionMinutes = 120;
constexpr u32 MinuteSubmissions = 60;

// Every submission the GPU writes each effect's page and the guest writes eight times to some of them. The effects either
// stay as many or, as in the reported sessions, become more; every quarter of an hour their memory gets another use.
std::vector<Minute> PlaySession(bool ahead, bool growing) {
    World w{Production, {.ahead = ahead, .bytes = 8_MB, .lag = 1}};
    std::vector<Minute> minutes;
    for (u32 minute = 0; minute < SessionMinutes; ++minute) {
        const Count before = w.count;
        const u32 effects = growing ? 1 + minute / 4 : 16;
        const u64 first = minute / 15 % 4 * 16;
        const auto page = [&](u32 effect) { return (first + effect * 129 % 2032) * Page; };
        for (u32 i = 0; i < MinuteSubmissions; ++i) {
            for (u32 effect = 0; effect < effects; ++effect) {
                w.GpuWrite(page(effect) + i % 8 * 64, Pattern(32, i + effect));
            }
            for (u32 k = 0; k < 8; ++k) {
                const u64 at = page((i * 8 + k) % effects) + 0x800 + k * 64;
                if (k == 7) {
                    w.Store(at, Pattern(8, i));
                } else {
                    w.Bulk(at, Pattern(48, i + k));
                }
            }
            w.Submit();
        }
        const auto held = w.renderer->Holding();
        minutes.push_back({w.count.blocked - before.blocked, w.count.faults - before.faults,
                           w.count.readback_bytes - before.readback_bytes, w.staging_pool.Bytes(), held.gpu_ranges,
                           held.pieces});
        if (minute % 15 == 14) {
            w.Remap(0, w.options.bytes, u8(minute));
        }
    }
    w.Settle();
    CHECK_SEEN(w.Seen().empty(), w.Seen());
    return minutes;
}

void TestSessions() {
    std::printf("REPORT Two simulated hours, before -> after, per minute.\n");
    for (const bool growing : {false, true}) {
        const CheckedInput input{growing ? "effects become more" : "effects stay as many"};
        const std::vector<Minute> old = PlaySession(false, growing);
        const std::vector<Minute> now = PlaySession(true, growing);
        std::printf("REPORT %-20s | %6s | %-12s | %-12s | %-12s | %-12s | %s\n", growing ? "effects become more" : "effects stay as many",
                    "minute", "GPU waits", "write faults", "KiB copied", "KiB staging", "GPU ranges held");
        for (const u32 minute : {1u, 5u, 15u, 30u, 60u, 120u}) {
            const Minute& a = old[minute - 1];
            const Minute& b = now[minute - 1];
            std::printf("REPORT %-20s | %6u | %-12s | %-12s | %-12s | %-12s | %s\n", "", minute, Change(a.waits, b.waits).c_str(),
                        Change(a.faults, b.faults).c_str(), Change(a.copied / 1024, b.copied / 1024).c_str(),
                        Change(a.staging / 1024, b.staging / 1024).c_str(), Change(a.ranges, b.ranges).c_str());
        }
        for (const Minute& minute : now) {
            // The one store of a submission may wait, and the first write to each window; nothing else the session did.
            CHECK_SEEN(minute.waits <= MinuteSubmissions + 8_MB / Window, std::to_string(minute.waits));
            CHECK_SEEN(minute.staging <= 1_MB, std::to_string(minute.staging));
            CHECK_SEEN(minute.ranges <= 256 && minute.pieces <= 256, std::to_string(minute.ranges));
        }
        if (growing) {
            CHECK_SEEN(old.back().waits >= 4 * old.front().waits, Change(old.front().waits, old.back().waits));
        } else {
            const Minute& settled = now[29];
            CHECK_SEEN(now.back().waits == settled.waits, Change(settled.waits, now.back().waits));
            CHECK_SEEN(now.back().faults == settled.faults, Change(settled.faults, now.back().faults));
            CHECK_SEEN(now.back().copied == settled.copied, Change(settled.copied, now.back().copied));
            CHECK_SEEN(now.back().staging == settled.staging, Change(settled.staging, now.back().staging));
            CHECK_SEEN(old.back().ranges == old[29].ranges && now.back().ranges == settled.ranges,
                       Change(old.back().ranges, now.back().ranges));
        }
    }
}

} // namespace

int main() {
    for (const bool sparse : {true, false}) {
        for (const Scenario& scenario : Scenarios) {
            const CheckedInput input{std::string{scenario.text} + (sparse ? ", sparse arenas" : ", fully resident arenas")};
            const std::string wrong = Play(Production, scenario, {.sparse = sparse, .hot = true});
            CHECK_SEEN(wrong.empty(), wrong);
        }
    }
    TestReportedLoad();
    TestSessions();
    CheckMutants(Scenarios, Proofs);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
