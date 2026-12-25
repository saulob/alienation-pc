// CP DMA fills and copies done in guest memory against uploads still to read it (issue26_dma.h). The guest reuses an
// effect's memory for the next one once the console is past its last reader; the upload's copy may not be yet.
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>

#include <fmt/format.h>

#include "issue26_check.h"
#include "issue26_dma.h"

namespace {

using Kind = DmaStep::Kind;

constexpr auto Production = &RunDma<VideoCore::PendingGuestReads>;

// Records uploaded for a dispatch, then cleared or replaced for the next effect.
const std::vector<DmaStep> Overlapping[] = {
    {{Kind::Upload, 8, 8}, {Kind::Fill, 8, 8, 0}},
    {{Kind::Upload, 8, 8}, {Kind::Fill, 15, 1, 0}},
    {{Kind::Upload, 8, 8}, {Kind::Fill, 0, 9, 0}},
    {{Kind::Upload, 0, 64}, {Kind::Fill, 30, 2, 7}},
    {{Kind::Upload, 8, 8}, {Kind::Copy, 8, 8, 40}},
    {{Kind::Upload, 8, 8}, {Kind::Upload, 40, 4}, {Kind::Fill, 8, 8, 0}, {Kind::Upload, 8, 8}},
    {{Kind::Submit}, {Kind::Upload, 8, 8}, {Kind::Fill, 8, 8, 0}, {Kind::Upload, 8, 8}, {Kind::Fill, 8, 8, 5}},
};

const std::vector<DmaStep> Apart[] = {
    {{Kind::Fill, 8, 8, 0}, {Kind::Upload, 8, 8}},
    {{Kind::Upload, 8, 8}, {Kind::Fill, 16, 8, 0}},
    {{Kind::Upload, 8, 8}, {Kind::Fill, 0, 8, 0}},
    {{Kind::Upload, 8, 8}, {Kind::Copy, 32, 8, 8}},
    {{Kind::Upload, 8, 8}, {Kind::Submit}, {Kind::Fill, 8, 8, 0}},
};

std::string UploadsReadWhatTheyWereIssuedOn(DmaRun (*run)(const std::vector<DmaStep>&, bool)) {
    for (size_t i = 0; i < std::size(Overlapping); ++i) {
        const DmaRun now = run(Overlapping[i], false);
        const DmaRun console = Production(Overlapping[i], true);
        if (now.uploads != console.uploads || now.memory != console.memory) {
            return fmt::format("case {}: an upload reads memory a later DMA wrote, {} wait(s)", i, now.waits);
        }
    }
    return {};
}

std::string OnlyOverlapsWait(DmaRun (*run)(const std::vector<DmaStep>&, bool)) {
    for (size_t i = 0; i < std::size(Apart); ++i) {
        const DmaRun now = run(Apart[i], false);
        const DmaRun console = Production(Apart[i], true);
        if (now.uploads != console.uploads || now.memory != console.memory) {
            return fmt::format("case {}: an upload or the memory differs", i);
        }
        if (now.waits != 0) {
            return fmt::format("case {}: {} wait(s) for a range no pending upload reads", i, now.waits);
        }
    }
    return {};
}

struct Proof : CounterProof {
    std::string (*check)(DmaRun (*)(const std::vector<DmaStep>&, bool));
};

constexpr const char* IssuedMemory = "an upload reads the memory it was issued on";
constexpr const char* OwnRange = "a DMA write waits only for uploads of its range";

constexpr Proof Proofs[] = {
    {{"dma-overtakes-uploads", IssuedMemory, "case 0: an upload reads memory a later DMA wrote"},
     UploadsReadWhatTheyWereIssuedOn},
    {{"only-the-last-upload-counts", IssuedMemory, "case 5: an upload reads memory a later DMA wrote"},
     UploadsReadWhatTheyWereIssuedOn},
    {{"dma-waits-for-neighbours", OwnRange, "case 1: 1 wait(s) for a range no pending upload reads"}, OnlyOverlapsWait},
    {{"dma-waits-for-finished-uploads", OwnRange, "case 4: 1 wait(s) for a range no pending upload reads"},
     OnlyOverlapsWait},
};

// Rasterizer needs a Vulkan device: only its text tells that both host writes go through the wait.
void CheckRasterizerWaits() {
    std::ifstream file(ALN_SOURCE_DIR "/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp", std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>{file}, {}};
    const auto waits_first = [&](std::string_view function, std::string_view wait, std::string_view write) {
        const size_t begin = text.find(function);
        const size_t written = text.find(write, begin);
        return begin != std::string::npos && written != std::string::npos && text.find(wait, begin) < written;
    };
    CHECK(waits_first("void Rasterizer::FillBuffer(", "WaitPendingReads(address, num_bytes);", "std::fill("));
    CHECK(waits_first("void Rasterizer::CopyBuffer(", "WaitPendingReads(dst, num_bytes);", "std::memcpy("));
}

} // namespace

void TestGuestDma() {
    CheckRasterizerWaits();
    std::map<std::string_view, std::string> baselines;
    for (const Proof& proof : Proofs) {
        if (!baselines.contains(proof.property)) {
            baselines[proof.property] = CheckProperty(proof.property, [&] { return proof.check(Production); });
        }
    }
    CHECK(DmaMutantCount == std::size(Proofs));
    for (const Proof& proof : Proofs) {
        const DmaVariant* variant = nullptr;
        for (u32 i = 0; i < DmaMutantCount; ++i) {
            variant = std::string_view{DmaMutants[i].id} == proof.mutant ? &DmaMutants[i] : variant;
        }
        CHECK_SEEN(variant != nullptr, proof.mutant);
        if (variant) {
            CheckMutant(proof, baselines[proof.property], [&] { return proof.check(variant->run); });
        }
    }
}
