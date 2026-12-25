// The two classes the effect fixes share, driven on their own: copies of dispatch arguments against writes of the guest
// CPU, and reads of guest memory against writes whose packets another thread has not run yet.
#pragma once

#include <algorithm>
#include <array>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "common/types.h"
#include "effect_scenes.h"

namespace EffectsCommon {

using Effects::Dice;

enum class ArgsEvent : u8 { GpuWrite, CpuWrite, CpuWriteOfLastWord, Submit, Land };
constexpr u32 ArgsEvents = 5;

/// Runs the events on one block of arguments, every word of which holds the number of the write that made it. Returns what
/// the guest saw wrong: a value older than one it had, or not the last one once everything has landed.
template <typename Mirror>
std::string RunArgs(const std::vector<ArgsEvent>& events) {
    constexpr VAddr Args = 0x1FF8; // across a page boundary
    constexpr u32 Words = Mirror::ArgsBytes / sizeof(u32);
    using Values = std::array<u32, Words>;
    Mirror mirror;
    Values guest{};
    Values gpu{};
    u32 writes = 0;
    bool gpu_owned = false;
    std::deque<std::pair<typename Mirror::Batch, Values>> flying;
    std::string wrong;

    const auto submit = [&] {
        const Values values = gpu;
        if (const auto batch = mirror.EndSubmission([&](VAddr) { return gpu_owned; })) {
            flying.emplace_back(batch, values);
        }
    };
    const auto land = [&] {
        if (flying.empty()) {
            return;
        }
        const auto [batch, values] = flying.front();
        flying.pop_front();
        mirror.Complete(batch, [&](size_t, VAddr) {
            for (u32 i = 0; i < Words; ++i) {
                if (values[i] < guest[i] && wrong.empty()) {
                    wrong = "write " + std::to_string(values[i]) + " lands over write " + std::to_string(guest[i]);
                }
            }
            guest = values;
        });
    };

    mirror.NoteDispatch(Args);
    for (const ArgsEvent event : events) {
        switch (event) {
        case ArgsEvent::GpuWrite:
            gpu.fill(++writes);
            gpu_owned = true;
            mirror.NoteWrite(Args - 256, 512);
            break;
        case ArgsEvent::CpuWrite:
        case ArgsEvent::CpuWriteOfLastWord: {
            if (gpu_owned) {
                guest = gpu;
                gpu_owned = false;
            }
            const u32 first = event == ArgsEvent::CpuWrite ? 0 : Words - 1;
            mirror.Cancel(Args + first * sizeof(u32), (Words - first) * sizeof(u32));
            std::fill(guest.begin() + first, guest.end(), ++writes);
            gpu = guest;
            break;
        }
        case ArgsEvent::Submit:
            submit();
            break;
        case ArgsEvent::Land:
            land();
            break;
        }
    }
    submit();
    while (!flying.empty()) {
        land();
    }
    if (wrong.empty() && guest != gpu) {
        wrong = "the guest ends with write " + std::to_string(guest[0]) + " instead of " + std::to_string(gpu[0]);
    }
    return wrong;
}

struct Housekeeping {
    u32 copies_of_unused{};    // arguments copied long after their last dispatch
    u32 copies_after_reuse{};  // and once a dispatch reads them again
    long batches_held{};       // finished batches something still holds
};

template <typename Mirror>
Housekeeping RunHousekeeping() {
    constexpr VAddr Args = 0x4000;
    Housekeeping seen;
    Mirror mirror;
    const auto written_and_submitted = [&] {
        u32 copied = 0;
        mirror.NoteWrite(Args, 48);
        const auto batch = mirror.EndSubmission([&](VAddr) { return ++copied != 0; });
        if (batch) {
            mirror.Complete(batch, [](size_t, VAddr) {});
            seen.batches_held += batch.use_count() - 1;
        }
        return copied;
    };
    mirror.NoteDispatch(Args);
    for (u64 i = 0; i <= Mirror::UnusedSubmissions; ++i) {
        written_and_submitted();
    }
    for (u32 i = 0; i < 1000; ++i) {
        seen.copies_of_unused += written_and_submitted();
    }
    mirror.NoteDispatch(Args);
    seen.copies_after_reuse = written_and_submitted();
    return seen;
}

enum class Step : u8 { WriteA, WriteNeighbour, WriteFar, ReadA, ReadAndWriteA, Download };
constexpr u32 Steps = 6;

/// Issues the steps as packets while the recording thread catches up at random moments, also between the looks of one
/// check, and then reads A. Returns the first read that would copy stale guest memory, or that is kept from memory
/// nothing is about to write.
template <typename Writes>
std::string RunPackets(const std::vector<Step>& steps, u32 seed) {
    constexpr VAddr A = 0x10000;
    constexpr VAddr Neighbour = A + 0x100;
    constexpr VAddr Far = 0x90000;
    constexpr u64 Size = 0x100;
    struct Packet {
        bool writes_a;
    };
    Dice dice{seed};
    Writes writes;
    std::deque<Packet> queue;
    u64 reached = 0;
    bool running = false;
    bool a_owned = false;
    u32 guest_version = 0;
    u32 gpu_version = 0;
    u32 issued_version = 0;
    std::string wrong;

    // A packet marks what it writes before it counts as run.
    const auto half_step = [&] {
        if (queue.empty()) {
            return false;
        }
        if (!running) {
            running = true;
            if (queue.front().writes_a) {
                a_owned = true;
                ++gpu_version;
            }
        } else {
            running = false;
            queue.pop_front();
            ++reached;
        }
        return true;
    };
    const auto advance = [&] {
        for (u32 left = dice(3) == 0 ? dice(6) : 0; left > 0 && half_step(); --left) {
        }
    };
    const auto has_run = [&](u64 position) {
        advance();
        return reached >= position;
    };
    const auto gpu_modified = [&](VAddr, u64) {
        advance();
        return a_owned;
    };

    writes.Note(A - 0x1000, 16, 0);
    for (u32 left = 59 + dice(5); left > 0; --left) { // every 64th look lets go of finished writes
        static_cast<void>(writes.Overlaps(A - 0x1000, 16, [](u64) { return true; }));
    }
    const auto issue = [&](Step step) {
        advance();
        const bool reads = step == Step::ReadA || step == Step::ReadAndWriteA;
        const bool writes_a = step == Step::WriteA || step == Step::ReadAndWriteA;
        writes.BeginPacket();
        const u64 head = reached + queue.size();
        if (writes_a) {
            writes.Note(A, Size, head);
        } else if (step == Step::WriteNeighbour) {
            writes.Note(Neighbour, Size, head);
        } else if (step == Step::WriteFar) {
            writes.Note(Far, Size, head);
        }
        if (reads) {
            const bool idle = queue.empty();
            const bool copied = writes.GuestMemoryIsCurrent(A, Size, has_run, gpu_modified);
            if (wrong.empty() && copied && writes_a) {
                wrong = "a packet copies guest memory it writes itself";
            } else if (wrong.empty() && copied && guest_version != issued_version) {
                wrong = "a read copies version " + std::to_string(guest_version) + " instead of " +
                        std::to_string(issued_version);
            } else if (wrong.empty() && !copied && !writes_a && idle && !a_owned) {
                wrong = "a read is kept from memory nothing writes";
            }
        }
        issued_version += writes_a;
        queue.push_back({writes_a});
        writes.EndPacket(reached + queue.size());
    };
    for (const Step step : steps) {
        if (step == Step::Download) {
            while (half_step()) {
            }
            guest_version = gpu_version;
            a_owned = false;
        } else {
            issue(step);
        }
    }
    issue(Step::ReadA);
    return wrong;
}

/// How many finished writes one check still looks at after ten thousand.
template <typename Writes>
u32 LooksAfterManyWrites() {
    Writes writes;
    u64 position = 0;
    u32 looks = 0;
    for (u32 i = 0; i < 10000; ++i) {
        writes.BeginPacket();
        writes.Note(0x100000 + VAddr{i} * 0x1000, 64, position);
        writes.EndPacket(++position);
        looks = 0;
        static_cast<void>(writes.Overlaps(0x100000, 0x10000000, [&](u64) {
            ++looks;
            return true;
        }));
    }
    return looks;
}

struct Variant {
    std::string (*args)(const std::vector<ArgsEvent>&);
    Housekeeping (*housekeeping)();
    std::string (*packets)(const std::vector<Step>&, u32);
    u32 (*looks)();
};

template <typename Mirror, typename Writes>
constexpr Variant MakeVariant() {
    return {&RunArgs<Mirror>, &RunHousekeeping<Mirror>, &RunPackets<Writes>, &LooksAfterManyWrites<Writes>};
}

inline constexpr Variant Production = MakeVariant<VideoCore::DispatchArgsMirror, Vulkan::PendingGpuWrites>();

struct Mutant {
    const char* id;
    Variant variant;
};

} // namespace EffectsCommon

extern const EffectsCommon::Mutant CommonMutants[];
extern const u32 CommonMutantCount;
