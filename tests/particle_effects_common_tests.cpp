// What the fixes of issues #25, #11 and #23 share: the class that copies dispatch arguments back to the guest, and the one
// that tells which guest memory a queued packet still writes.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "issue26_check.h"
#include "particle_effects_common.h"

namespace {

using namespace EffectsCommon;

constexpr u32 ArgsLength = 7;
constexpr u32 PacketsLength = 4;
constexpr u32 PacketSeeds = 32;
constexpr u32 MostLooks = 128;

/// Every sequence of `length` values below `values`, until `check` has something to say.
template <typename Value, typename Check>
std::string ForEverySequence(u32 values, u32 length, Check&& check) {
    std::vector<Value> sequence(length);
    u64 count = 1;
    for (u32 i = 0; i < length; ++i) {
        count *= values;
    }
    for (u64 n = 0; n < count; ++n) {
        u64 rest = n;
        for (Value& value : sequence) {
            value = Value(rest % values);
            rest /= values;
        }
        std::string seen = check(sequence);
        if (!seen.empty()) {
            seen += " after";
            for (const Value value : sequence) {
                seen += " " + std::to_string(u32(value));
            }
            return seen;
        }
    }
    return {};
}

std::string NewestArgumentsStay(const Variant& variant) {
    return ForEverySequence<ArgsEvent>(ArgsEvents, ArgsLength, variant.args);
}

std::string UnusedArgumentsAreDropped(const Variant& variant) {
    const Housekeeping seen = variant.housekeeping();
    if (seen.copies_of_unused != 0) {
        return std::to_string(seen.copies_of_unused) + " copies of arguments nothing reads";
    }
    if (seen.copies_after_reuse != 1) {
        return std::to_string(seen.copies_after_reuse) + " copies once a dispatch reads them again";
    }
    return seen.batches_held == 0 ? std::string{} : std::to_string(seen.batches_held) + " finished batches still held";
}

std::string ReadsSeeTheNewestMemory(const Variant& variant) {
    return ForEverySequence<Step>(Steps, PacketsLength, [&](const std::vector<Step>& steps) {
        for (u32 seed = 1; seed <= PacketSeeds; ++seed) {
            std::string seen = variant.packets(steps, seed);
            if (!seen.empty()) {
                return seen;
            }
        }
        return std::string{};
    });
}

std::string FinishedWritesAreLetGo(const Variant& variant) {
    const u32 looks = variant.looks();
    return looks <= MostLooks ? std::string{} : "one check looks at " + std::to_string(looks) + " finished writes";
}

struct SharedProof : CounterProof {
    std::string (*check)(const Variant&);
};

constexpr const char* Newest = "the guest keeps the newest arguments";
constexpr const char* Dropped = "arguments nothing dispatches cost nothing";
constexpr const char* Reads = "a packet copies guest memory exactly when it is current";
constexpr const char* LetGo = "finished writes are let go";

constexpr SharedProof Proofs[] = {
    {{"cancelled-copy-still-lands", Newest, "lands over write"}, NewestArgumentsStay},
    {{"partly-overwritten-copy-still-lands", Newest, "lands over write"}, NewestArgumentsStay},
    {{"arguments-never-forgotten", Dropped, "copies of arguments nothing reads"}, UnusedArgumentsAreDropped},
    {{"finished-batch-kept", Dropped, "finished batches still held"}, UnusedArgumentsAreDropped},
    {{"own-write-not-seen", Reads, "copies guest memory it writes itself"}, ReadsSeeTheNewestMemory},
    {{"bounds-lost-with-finished-writes", Reads, "a read copies version"}, ReadsSeeTheNewestMemory},
    {{"finished-write-still-blocks", Reads, "kept from memory nothing writes"}, ReadsSeeTheNewestMemory},
    {{"finished-writes-never-let-go", LetGo, "finished writes"}, FinishedWritesAreLetGo},
};

void TestPropertiesAndCounterProofs() {
    std::map<std::string_view, std::string> baselines;
    for (const SharedProof& proof : Proofs) {
        if (!baselines.contains(proof.property)) {
            baselines[proof.property] = CheckProperty(proof.property, [&] { return proof.check(Production); });
        }
    }
    const std::span mutants{CommonMutants, CommonMutantCount};
    CHECK(mutants.size() == std::size(Proofs));
    for (const SharedProof& proof : Proofs) {
        const auto mutant = std::ranges::find(mutants, std::string_view{proof.mutant}, &Mutant::id);
        CHECK_SEEN(mutant != mutants.end(), proof.mutant);
        if (mutant != mutants.end()) {
            CheckMutant(proof, baselines[proof.property], [&] { return proof.check(mutant->variant); });
        }
    }
}

/// The classes only help where the renderer calls them, in this order.
void TestCallsInOrder(const char* file, std::string_view function, std::initializer_list<std::string_view> calls) {
    const CheckedInput input(std::string{file} + ", " + std::string{function});
    std::ifstream in(std::filesystem::path{ALN_SOURCE_DIR} / "gpu/shadps4/video_core" / file, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    size_t at = text.find(function);
    CHECK(at != std::string::npos);
    const size_t end = at == std::string::npos ? at : text.find("\n}", at);
    for (const std::string_view call : calls) {
        at = at == std::string::npos ? at : text.find(call, at);
        CHECK_SEEN(at < end, std::string{call});
    }
}

void TestRendererCalls() {
    TestCallsInOrder("renderer_vulkan/vk_rasterizer.cpp", "void Rasterizer::PostDraw(",
                     {"pending_writes.BeginPacket();", "NoteStageWrites(", "CollectRingBindings(", "FlushBatch();",
                      "draw_pipe->Commit(", "pending_writes.EndPacket(draw_pipe->Head());"});
    TestCallsInOrder("renderer_vulkan/vk_rasterizer.cpp", "void Rasterizer::CollectRingBindings(",
                     {"pending_writes.GuestMemoryIsCurrent(", "copy(index, nullptr, address, size);"});
    TestCallsInOrder("renderer_vulkan/vk_rasterizer.cpp", "void Rasterizer::DispatchIndirectRecord(",
                     {"buffer_cache.NoteDispatchArgs(address);", "BindResources(pipeline)"});
    TestCallsInOrder("renderer_vulkan/vk_rasterizer.cpp", "void Rasterizer::OnSubmit(",
                     {"buffer_cache.MirrorDispatchArgs();", "runtime.TickFrame();"});
    TestCallsInOrder("buffer_cache/buffer_cache.cpp", "BufferCache::ObtainBuffer(VAddr",
                     {"gpu_modified_ranges.Add(device_addr, size);", "dispatch_args.NoteWrite(device_addr, size);"});
    TestCallsInOrder("buffer_cache/buffer_cache.cpp", "bool BufferCache::OverwriteGpuPages(",
                     {"dispatch_args.Cancel(device_addr, bytes.size());", "memory->TryWriteBacking("});
}

} // namespace

int main() {
    TestPropertiesAndCounterProofs();
    TestRendererCalls();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
