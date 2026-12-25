// A CP DMA write to guest memory among uploads whose copies run later: the order Rasterizer::FillBuffer and CopyBuffer,
// BufferCache and Scheduler::WaitHostCopies give them, stepped one operation at a time.
#pragma once

#include <algorithm>
#include <functional>
#include <vector>

#include "common/types.h"
#include "video_core/buffer_cache/pending_guest_reads.h"

struct DmaStep {
    enum class Kind { Upload, Fill, Copy, Submit };
    Kind kind{};
    u32 at{};
    u32 count{};
    u32 value{};  // of a fill; the source of a copy
};

struct DmaRun {
    std::vector<std::vector<u32>> uploads;  // what each upload hands the GPU
    std::vector<u32> memory;
    u32 waits{};
};

constexpr u32 DmaMemoryWords = 64;

// `at_once` runs every upload's copy as it is issued: what the console's memory would show.
template <typename Reads>
DmaRun RunDma(const std::vector<DmaStep>& steps, bool at_once) {
    DmaRun run;
    run.uploads.resize(steps.size());
    for (u32 i = 0; i < DmaMemoryWords; ++i) {
        run.memory.push_back(1000 + i);
    }
    Reads reads;
    u64 epoch = 0;
    std::vector<std::function<void()>> deferred;
    const auto address = [](u32 word) { return VAddr{0x10000} + word * sizeof(u32); };
    const auto finish_copies = [&] {
        for (const auto& copy : deferred) {
            copy();
        }
        deferred.clear();
        ++epoch;
    };
    const auto before_write = [&](const DmaStep& step) {
        if (reads.Overlap(epoch, address(step.at), step.count * sizeof(u32))) {
            ++run.waits;
            finish_copies();
        }
    };
    for (size_t i = 0; i < steps.size(); ++i) {
        const DmaStep& step = steps[i];
        const auto target = run.memory.begin() + step.at;
        switch (step.kind) {
        case DmaStep::Kind::Upload: {
            const auto copy = [&run, i, step] {
                const auto from = run.memory.begin() + step.at;
                run.uploads[i].assign(from, from + step.count);
            };
            if (at_once) {
                copy();
                break;
            }
            reads.Add(epoch, address(step.at), step.count * sizeof(u32));
            deferred.push_back(copy);
            break;
        }
        case DmaStep::Kind::Fill:
            before_write(step);
            std::fill_n(target, step.count, step.value);
            break;
        case DmaStep::Kind::Copy: {
            before_write(step);
            const auto from = run.memory.begin() + step.value;
            const std::vector<u32> data(from, from + step.count);
            std::ranges::copy(data, target);
            break;
        }
        case DmaStep::Kind::Submit:
            finish_copies();
            break;
        }
    }
    finish_copies();
    return run;
}

struct DmaVariant {
    const char* id;
    DmaRun (*run)(const std::vector<DmaStep>&, bool);
};

extern const DmaVariant DmaMutants[];
extern const u32 DmaMutantCount;

void TestGuestDma();
