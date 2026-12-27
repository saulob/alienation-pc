// GPU crash trace and geometry output tests: the OutputVertices bound of a translated geometry shader, and the
// bounded GPU operation trace printed on device loss. No Vulkan device, window or game files.
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <memory>
#include <string>
#include <thread>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "aln_vk_layers.h"
#include "common/assert.h"
#include "common/gpu_address_map.h"
#include "common/gpu_trace.h"
#include "common/lane_masks.h"
#include "common/thread.h"
#include "log_line.h"
#include "test_child_process.h"
#include "shader_recompiler/backend/spirv/geometry_output.h"
#include "video_core/pipeline_cache_policy.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_spirv_revision.h"
#include "video_core/texture_cache/image.h"

extern "C" void alngpu_set_fatal_stop(void (*stop)(const char* what, int status));

// Normally the loader's: this test links the video core without it.
extern "C" {
std::uint64_t runtime_disabled_optimizations = 0;
}

namespace {

using namespace Shader;
using Shader::Backend::SPIRV::GeometryOutputComponents;
using Shader::Backend::SPIRV::GeometryOutputVertices;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ++g_failures;                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
        }                                                                                                      \
    } while (0)

struct Geometry {
    Info info{};
    RuntimeInfo runtime{};
    Profile profile{};

    Geometry(u32 max_vert_out, u32 ring_vertices, u32 num_attrs) {
        runtime.Initialize(HwStage::Geometry, SwStage::Geometry);
        runtime.hw.gs.output_vertices = max_vert_out;
        info.gs_copy_data.output_vertices = ring_vertices;
        info.gs_copy_data.num_attrs = num_attrs;
    }
};

void RingBoundsMaxVertOut() {
    Geometry gs{48, 16, 2};
    CHECK(GeometryOutputVertices(gs.info, gs.runtime, gs.profile) == 16);
}

void MaxVertOutWhenRingIsLarger() {
    Geometry gs{4, 16, 2};
    CHECK(GeometryOutputVertices(gs.info, gs.runtime, gs.profile) == 4);
}

void MaxVertOutWithoutRingLayout() {
    Geometry gs{48, 0, 1};
    CHECK(GeometryOutputVertices(gs.info, gs.runtime, gs.profile) == 48);
}

void ComponentsCountBuiltIns() {
    Geometry gs{48, 16, 7};
    CHECK(GeometryOutputComponents(gs.info) == 32);
    gs.info.stores.Set(IR::Attribute::ClipDistance, 0);
    gs.info.stores.Set(IR::Attribute::PointSize, 0);
    CHECK(GeometryOutputComponents(gs.info) == 41);
}

void TotalComponentLimit() {
    // 48 vertices of 32 components exceed 1024; 16 do not.
    Geometry wide{48, 0, 7};
    wide.profile.max_geometry_total_output_components = 1024;
    wide.profile.max_geometry_output_vertices = 1024;
    CHECK(GeometryOutputVertices(wide.info, wide.runtime, wide.profile) == 32);

    Geometry ring{48, 16, 7};
    ring.profile = wide.profile;
    CHECK(GeometryOutputVertices(ring.info, ring.runtime, ring.profile) == 16);
}

void VertexLimit() {
    Geometry gs{300, 0, 0};
    gs.profile.max_geometry_output_vertices = 256;
    CHECK(GeometryOutputVertices(gs.info, gs.runtime, gs.profile) == 256);
}

std::string ReadFile(const char* path) {
    std::string text;
    if (FILE* file = std::fopen(path, "rb")) {
        char buffer[4096];
        size_t read = 0;
        while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
            text.append(buffer, read);
        }
        std::fclose(file);
    }
    std::erase(text, '\r');
    return text;
}

size_t Count(const std::string& text, const std::string& needle) {
    size_t count = 0;
    for (size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + 1)) {
        ++count;
    }
    return count;
}

std::string NameOfThread(u32 tid) {
    char name[64];
    std::memset(name, 'x', sizeof(name));
    Common::GpuTrace::ThreadName(tid, name, sizeof(name));
    return {name, strnlen(name, sizeof(name))};
}

// A thread that names itself and stays until it is told to end.
class NamedThread {
public:
    explicit NamedThread(const char* name)
        : thread{[this, name] {
              Common::SetCurrentThreadName(name);
              started.set_value(Common::GpuTrace::CurrentThreadId());
              ending.get_future().wait();
          }},
          tid{started.get_future().get()} {}
    ~NamedThread() {
        if (!ended) {
            End();
        }
        thread.join();
    }
    u32 Id() const {
        return tid;
    }
    void End() {
        ended = true;
        ending.set_value();
    }

private:
    std::promise<u32> started;
    std::promise<void> ending;
    std::thread thread;
    u32 tid;
    bool ended{};
};

void ThreadsAreNamed() {
    using namespace Common::GpuTrace;
    std::string own;
    std::thread{[&own] {
        Common::SetCurrentThreadName("aln:TraceOwn");
        own = NameOfThread(CurrentThreadId());
    }}.join();
    CHECK(own == "aln:TraceOwn");

    NamedThread other{"aln:TraceOther"};
    CHECK(other.Id() != CurrentThreadId());
    CHECK(NameOfThread(other.Id()) == "aln:TraceOther");
    char cut[8];
    std::memset(cut, 'x', sizeof(cut));
    ThreadName(other.Id(), cut, 4);
    CHECK(std::memchr(cut, '\0', 4) != nullptr && cut[4] == 'x');

    NamedThread nameless{""};
    CHECK(NameOfThread(nameless.Id()) == "unnamed");
    CHECK(NameOfThread(0) == "unnamed");
    CHECK(NameOfThread(0xFFFFFFF0u) == "unnamed");

    u32 ended = 0;
    for (int i = 0; i < 32; ++i) {
        NamedThread brief{"aln:TraceBrief"};
        ended = brief.Id();
        CHECK(NameOfThread(ended) == "aln:TraceBrief");
        brief.End();
        for (int lookup = 0; lookup < 16; ++lookup) {
            const std::string name = NameOfThread(ended);
            CHECK(!name.empty() && name.size() < 64);
        }
    }
    // A joined thread can stay listed for a moment.
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (NameOfThread(ended) == "aln:TraceBrief" && std::chrono::steady_clock::now() < limit) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    CHECK(NameOfThread(ended) != "aln:TraceBrief");
    CHECK(NameOfThread(other.Id()) == "aln:TraceOther");
}

void TraceIsBoundedAndPrintedOnce(const char* path) {
    using namespace Common::GpuTrace;
    Common::SetCurrentThreadName("aln:TraceTest");
    SetDeviceIdentity("Test GPU (driver 1.0, Vulkan 1.3)");
    SetLayerSummary("requested none; implicit VK_LAYER_TEST (test.dll, loaded)");
    Record(Event::ShaderCompile, 0x73f13959, Tag("gs"), 0);
    Record(Event::PipelineFirstUse, u64(PipelineKind::Graphics), 0x94ece6df, 0x73f13959, 0x1234);
    for (u64 tick = 1; tick <= 2000; ++tick) {
        Record(Event::Submit, tick, 1, tick - 1, 0);
    }
    Record(Event::RenderingMismatch, 1);
    Record(Event::NonUniformSubgroupOp, 0x1234, Tag("Ballot"), u64(Common::LaneMasks::Divergent), 64 | (32ull << 32));
    Record(Event::AllocationFallback, 1920, 1080, u64(Fallback::ImageInSystemMemory));
    Record(Event::AllocationFallback, 128ull << 20, Tag("Stream"), u64(Fallback::BufferOverBudget));
    Record(Event::AllocationFallback, 96ull << 20, 0, u64(Fallback::SparseBackingRecovered), 3 | (1ull << 32));
    Record(Event::ForeignRecording, CurrentThreadId(), 7, reinterpret_cast<u64>("vk_rasterizer.cpp"),
           99);
    // ALN-2RDFRU: Heap 2 (214 MiB) at 162 MiB used of a 51 MiB budget.
    constexpr u64 MiB = 1ull << 20;
    CHECK(NoteHeapBudget(2, 162 * MiB, 51 * MiB));
    CHECK(!NoteHeapBudget(2, 162 * MiB, 51 * MiB));
    CHECK(!NoteHeapBudget(2, 50 * MiB, 51 * MiB));
    CHECK(!NoteHeapBudget(2, 40 * MiB, 51 * MiB));
    CHECK(!NoteHeapBudget(2, 162 * MiB, 51 * MiB));
    CHECK(!NoteHeapBudget(0, 3524 * MiB, 0));
    CHECK(!NoteHeapBudget(64, 2 * MiB, 1 * MiB));

    // ALN-2RDFRU: one tick outstanding (34967 submitted, 34966 completed). The trace names every pipeline
    // recorded into it, not only the last recorded draw and dispatch; completed ticks are left out.
    // ALN-GLZYXD: the present and flip schedulers and the sparse binds count their own ticks. A present
    // submission between the draw thread's pipelines and its submit neither keeps nor drops them, and no
    // timeline's ticks stand for another's in the header.
    NoteShaders(PipelineKind::Compute, 0x8c0c9537);
    SetSubmittedTick(Timeline::Draw, 34966);
    const u64 generation = ShaderGeneration();
    NoteShaders(PipelineKind::Compute, 0x7d39f28a);
    NoteShaders(PipelineKind::Graphics, 0xba848b76, 0, 0xb1b00b34);
    Record(Event::Submit, 9091, 1, 34966, u64(Timeline::Present) << 32);
    SetSubmittedTick(Timeline::Present, 9091);
    SetSubmittedTick(Timeline::SparseBind, 213);
    NoteShaders(PipelineKind::Compute, 0x03813bb4);
    // Issue #10: every compute shader of an unfinished submission is named, graphics pipelines are capped
    // and the dispatches keep their order and group counts.
    for (u64 i = 0; i < 20; ++i) {
        NoteShaders(PipelineKind::Graphics, 0x2000 + i, 0, 0x5000);
    }
    for (u32 i = 0; i < 40; ++i) {
        SetLastDispatch(0x3000 + i, PackGroups(i + 1, 2, 1));
    }
    SetSubmittedTick(Timeline::Draw, 34967);
    CHECK(ShaderGeneration() == generation + 1);
    Record(Event::Submit, 9092, 1, 34967, u64(Timeline::Present) << 32);
    SetSubmittedTick(Timeline::Present, 9092);
    for (u64 i = 0; i < 300; ++i) {
        NoteShaders(PipelineKind::Compute, 0x11110000 + i);
    }
    SetCompletedTick(Timeline::Draw, 34966);
    SetCompletedTick(Timeline::SparseBind, 212);
    SetCompletedTick(Timeline::Present, 9090);
    Record(Event::BlockingWait, 34967, 34966, u64(Timeline::Draw));
    SetLastDispatch(0xabcd, PackGroups(8, 4, 1));
    SetPendingWork(3, 2);
    SetDispatchSummary("vkQueueSubmit test.dll, vkCmdDraw driver.dll");
    SetReplaySite("vk_rasterizer.cpp", 1234);

    std::fflush(stderr);
#ifdef _WIN32
    const int original_stderr = _dup(_fileno(stderr));
#else
    const int original_stderr = dup(fileno(stderr));
#endif
    if (original_stderr < 0) {
        CHECK(false);
        return;
    }
    FILE* capture = std::fopen(path, "w");
#ifdef _WIN32
    const int redirected = capture ? _dup2(_fileno(capture), _fileno(stderr)) : -1;
#else
    const int redirected = capture ? dup2(fileno(capture), fileno(stderr)) : -1;
#endif
    if (capture) std::fclose(capture);
    CHECK(redirected >= 0);
    if (redirected >= 0) {
        VulkanFailure("semwait", -4, 34967);
        Dump("second dump is ignored");
        std::fflush(stderr);
    }
#ifdef _WIN32
    CHECK(_dup2(original_stderr, _fileno(stderr)) == 0);
    _close(original_stderr);
#else
    CHECK(dup2(original_stderr, fileno(stderr)) >= 0);
    close(original_stderr);
#endif
    if (redirected < 0) return;

    const std::string text = ReadFile(path);
    CHECK(Count(text, "GPU trace: Vulkan device lost") == 1);
    CHECK(text.find("second dump") == std::string::npos);
    CHECK(text.find("Test GPU (driver 1.0, Vulkan 1.3)") != std::string::npos);
    CHECK(text.find("VK_LAYER_TEST") != std::string::npos);
    CHECK(text.find("draw timeline: last submitted tick 34967, last completed tick 34966") != std::string::npos);
    CHECK(text.find("present timeline: last submitted tick 9092, last completed tick 9090") != std::string::npos);
    CHECK(text.find("sparse bind timeline: last submitted tick 213, last completed tick 212") !=
          std::string::npos);
    CHECK(text.find("flip timeline") == std::string::npos);
    CHECK(text.find("present submit tick 9092, 1 waits (first 34967)") != std::string::npos);
    CHECK(text.find("blocking wait for draw tick 34967 (completed 34966)") != std::string::npos);
    CHECK(text.find("tick 9091 was not completed") == std::string::npos);
    CHECK(text.find("tick 9092 was not completed") == std::string::npos);
    CHECK(text.find("cs 0x0000abcd groups 8x4x1") != std::string::npos);
    CHECK(text.find("DEVICE LOST at semwait, result -4, draw tick 34967") != std::string::npos);
    // The ring keeps the newest 512 events: the early shader compile is gone, the last submits stay.
    CHECK(text.find("replay was inside a command recorded at vk_rasterizer.cpp:1234") != std::string::npos);
    CHECK(text.find("Vulkan dispatch vkQueueSubmit test.dll, vkCmdDraw driver.dll") != std::string::npos);
    CHECK(text.find("3 operations waited for GPU ticks, 2 recorded chunks were queued") != std::string::npos);
    CHECK(text.find("unpaired dynamic rendering (kind 1), corrected") != std::string::npos);
    CHECK(text.find("shader 0x0000000000001234: Ballot INCOMPLETE in non-uniform control flow, 64 threads on 32-lane "
                    "subgroups") != std::string::npos);
    CHECK(text.find("image 1920x1080 allocated in system memory") != std::string::npos);
    CHECK(text.find("Stream buffer of 128 MiB allocated over the memory budget") != std::string::npos);
    CHECK(text.find("buffer arena backing of 98304 KiB placed after device memory was full: 3 piece(s), memory type 0, after waiting for the GPU") != std::string::npos);
    CHECK(text.find("image 134217728x") == std::string::npos);
    CHECK(Count(text, "heap 2 went over its budget: 162 MiB used of 51 MiB budget") == 2);
    CHECK(Count(text, "heap 2 is back within its budget: 40 MiB used of 51 MiB budget") == 1);
    CHECK(Count(text, "heap 2 ") == 3);
    CHECK(text.find("tick 34967 was not completed; it recorded 23 pipelines (2 compute, 21 graphics), "
                    "40 dispatches\n"
                    "GPU trace:   cs 0x7d39f28a 0x03813bb4\n"
                    "GPU trace:   vs 0xba848b76 gs 0000000000 ps 0xb1b00b34\n") != std::string::npos);
    CHECK(text.find("vs 0x0000200e gs 0000000000 ps 0x00005000\n") != std::string::npos);
    CHECK(text.find("vs 0x0000200f") == std::string::npos);
    CHECK(text.find("and 5 more graphics pipelines\n") != std::string::npos);
    CHECK(text.find("dispatches 1..40 of 40 (oldest first):\n"
                    "GPU trace:     cs 0x00003000 1x2x1 cs 0x00003001 2x2x1 cs 0x00003002 3x2x1 cs 0x00003003 "
                    "4x2x1\n") != std::string::npos);
    CHECK(text.find("cs 0x00003027 40x2x1\n") != std::string::npos);
    CHECK(text.find("GPU trace:   of these ") == std::string::npos);
    CHECK(text.find("tick 34966 was not completed") == std::string::npos);
    CHECK(text.find("0x8c0c9537") == std::string::npos);
    CHECK(text.find("300 pipelines recorded since the last submission\n"
                    "GPU trace:   cs 0x11110000 0x11110001 0x11110002 0x11110003 0x11110004 0x11110005 0x11110006 "
                    "0x11110007\n") != std::string::npos);
    for (u64 i = 0; i < 256; ++i) {
        char hash[16];
        std::snprintf(hash, sizeof(hash), " %#010llx", static_cast<unsigned long long>(0x11110000 + i));
        CHECK(Count(text, hash) == 1);
    }
    CHECK(text.find("0x11110100") == std::string::npos);
    CHECK(text.find("and 44 more compute pipelines\n") != std::string::npos);
    CHECK(text.find("dispatches 1..1 of 1 (oldest first):\nGPU trace:     cs 0x0000abcd 8x4x1\n") !=
          std::string::npos);
    CHECK(Count(text, "GPU trace:   vs ") <= 16 * 5);
    CHECK(Count(text, "GPU trace:   cs ") <= 32 * 5);
    CHECK(text.find("recorded while thread 7 owns recording, at vk_rasterizer.cpp:99") !=
          std::string::npos);
    CHECK(text.find("GPU trace: thread " + std::to_string(CurrentThreadId()) + " is aln:TraceTest\n") !=
          std::string::npos);
    CHECK(text.find("detected on thread " + std::to_string(CurrentThreadId()) + " (aln:TraceTest)") !=
          std::string::npos);
    // ALN-PJ28VW: of the 500 draw submits in the ring, the newest 48 events are printed in full (11 are not submits).
    CHECK(Count(text, " submit tick ") == 37);
    CHECK(text.find("464 older submits and waits summarized") != std::string::npos);
    CHECK(text.find("GPU trace:   tid " + std::to_string(CurrentThreadId()) + " submit x464, draw ticks 1502..1965\n") !=
          std::string::npos);
    CHECK(text.find("submit tick 1965,") == std::string::npos);
    CHECK(text.find("submit tick 1966,") != std::string::npos);
    CHECK(text.find("submit tick 2000,") != std::string::npos);
    CHECK(text.find("compile gs") == std::string::npos);
}

// ALN-2RDFRU: the RTX 3090 heaps of the report; heap 2 is the host-visible video memory window.
void MemoryHeapKinds() {
    using Heap = vk::MemoryHeapFlagBits;
    using Property = vk::MemoryPropertyFlagBits;
    vk::PhysicalDeviceMemoryProperties props{};
    props.memoryHeapCount = 3;
    props.memoryHeaps[0] = vk::MemoryHeap{24326ull << 20, Heap::eDeviceLocal};
    props.memoryHeaps[1] = vk::MemoryHeap{16339ull << 20, {}};
    props.memoryHeaps[2] = vk::MemoryHeap{214ull << 20, Heap::eDeviceLocal};
    props.memoryTypeCount = 4;
    props.memoryTypes[0] = vk::MemoryType{Property::eDeviceLocal, 0};
    props.memoryTypes[1] = vk::MemoryType{Property::eHostVisible | Property::eHostCoherent, 1};
    props.memoryTypes[2] =
        vk::MemoryType{Property::eHostVisible | Property::eHostCoherent | Property::eHostCached, 1};
    props.memoryTypes[3] =
        vk::MemoryType{Property::eDeviceLocal | Property::eHostVisible | Property::eHostCoherent, 2};
    CHECK(Vulkan::MemoryHeapKind(props, 0) == "device-local");
    CHECK(Vulkan::MemoryHeapKind(props, 1) == "system");
    CHECK(Vulkan::MemoryHeapKind(props, 2) == "device-local, host-visible");
}

void ImageBarrierStages() {
    using VideoCore::Image;
    using Stage = vk::PipelineStageFlagBits2;
    const auto read = vk::AccessFlagBits2::eShaderRead;
    const auto layout = vk::ImageLayout::eShaderReadOnlyOptimal;
    const Image::State fragment_read{Stage::eFragmentShader, read, layout};
    CHECK(!Image::NeedsBarrier(fragment_read, layout, read, Stage::eFragmentShader));
    CHECK(Image::NeedsBarrier(fragment_read, layout, read, Stage::eComputeShader));
    CHECK(Image::NeedsBarrier(fragment_read, layout, read,
                              Stage::eFragmentShader | Stage::eComputeShader));
    const Image::State all_read{Stage::eAllCommands, read, layout};
    CHECK(!Image::NeedsBarrier(all_read, layout, read, Stage::eComputeShader));
    const Image::State compute_write{Stage::eComputeShader, vk::AccessFlagBits2::eShaderWrite,
                                     vk::ImageLayout::eGeneral};
    CHECK(Image::NeedsBarrier(compute_write, vk::ImageLayout::eGeneral,
                              vk::AccessFlagBits2::eShaderWrite, Stage::eComputeShader));
    CHECK(Image::NeedsBarrier(fragment_read, vk::ImageLayout::eGeneral, read, Stage::eFragmentShader));
}

constexpr int StopMarkStatus = 40;

void RecordFatalStop(const char* what, int status) {
    std::fprintf(stderr, "fatal stop: %s, status %d\n", what, status);
    std::fflush(stderr);
    std::_Exit(status + StopMarkStatus);
}

int AssertChild(const std::string& path) {
    if (!std::freopen(path.c_str(), "w", stderr)) {
        return 2;
    }
    alngpu_set_fatal_stop(RecordFatalStop);
    ASSERT_MSG(false, "ALN-XXJJ7R child assertion");
    return 3;
}

// ALN-XXJJ7R: a GPU assertion (device lost, a failed Vulkan call) ends through the runtime's fatal stop, which writes
// the crash report and minidump, after the GPU trace; it used to end the process with no dump.
void AssertionReachesFatalStop(const char* self, const std::string& path) {
    const int status = RunTestChild(self, "--assert-child", path);
    CHECK(status == 23 + StopMarkStatus);
    const std::string text = ReadFile(path.c_str());
    const size_t trace = text.find("GPU trace: GPU assertion failed");
    const size_t stop_line = text.find("STOP: GPU library assertion failed");
    const size_t stop = text.find("fatal stop: GPU library assertion failed, status 23");
    CHECK(trace != std::string::npos);
    CHECK(stop_line != std::string::npos && stop_line > trace);
    CHECK(stop != std::string::npos && stop > stop_line);
}

using VideoCore::CoversResources;
using VideoCore::Image;
using VideoCore::RangeWithin;
using VideoCore::SubresourceExtent;
using VideoCore::SubresourceRange;

struct BarrierImage {
    std::unique_ptr<Image> image;

    BarrierImage(u32 levels, u32 layers, vk::ImageAspectFlags aspect) {
        VideoCore::ImageInfo info{};
        info.type = AmdGpu::ImageType::Color2D;
        info.resources = {levels, layers};
        image = std::make_unique<Image>(info);
        image->aspect_mask = aspect;
    }
};

constexpr auto kColor = vk::ImageAspectFlagBits::eColor;
constexpr auto kDepthStencil = vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
constexpr auto kStorage = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
// The transition of the report's minidump: a storage binding of levels 0+1, layers 0+16.
constexpr SubresourceRange kReportRange{.base = {0, 0}, .extent = {1, 16}};

void SubresourceRangeBounds() {
    const SubresourceExtent image{3, 4};
    CHECK(RangeWithin({{0, 0}, {1, 1}}, {1, 1}));
    CHECK(RangeWithin({{0, 0}, {3, 4}}, image));
    CHECK(RangeWithin({{2, 3}, {1, 1}}, image));
    CHECK(RangeWithin({{1, 2}, {2, 2}}, image));
    CHECK(!RangeWithin({{3, 0}, {1, 1}}, image));
    CHECK(!RangeWithin({{0, 4}, {1, 1}}, image));
    CHECK(!RangeWithin({{1, 0}, {3, 1}}, image));
    CHECK(!RangeWithin({{0, 1}, {1, 4}}, image));
    CHECK(RangeWithin({{0, 0}, {0, 0}}, image));
    CHECK(RangeWithin({{2, 3}, {0, 0}}, image));
    CHECK(!RangeWithin({{3, 0}, {0, 1}}, image));
    CHECK(!RangeWithin({{0, 4}, {1, 0}}, image));
    CHECK(!RangeWithin({{4, 0}, {0, 1}}, image));
    // u32 sums would wrap to 0 and pass.
    CHECK(!RangeWithin({{0xFFFFFFFFu, 0}, {1, 1}}, image));
    CHECK(!RangeWithin({{0, 0xFFFFFFFFu}, {1, 1}}, image));
    CHECK(!RangeWithin({{1, 1}, {0xFFFFFFFFu, 0xFFFFFFFFu}}, image));
    CHECK(!RangeWithin(kReportRange, {1, 1}));
    CHECK(RangeWithin(kReportRange, {1, 16}));
}

// ALN-X3L4LH: FindImage freed a resolved image "clearly picked up wrong" only when its resources
// compared less, levels first: 5 levels x 1 layer passed for a 1 x 16 request.
void ResolvedImageCoversEachCount() {
    const SubresourceExtent resolved{5, 1}, request{1, 16};
    CHECK(!(resolved < request));
    CHECK(!CoversResources(resolved, request));
    CHECK(!CoversResources({1, 6}, {2, 1}));
    CHECK(CoversResources({1, 16}, {1, 16}));
    CHECK(CoversResources({2, 6}, {1, 6}));
    CHECK(CoversResources({1, 1}, {1, 1}));
}

bool BarrierIs(const vk::ImageMemoryBarrier2& barrier, u32 mip, u32 layer) {
    const auto& range = barrier.subresourceRange;
    return range.baseMipLevel == mip && range.levelCount == 1 && range.baseArrayLayer == layer &&
           range.layerCount == 1;
}

// Partial, full and repeated transitions through Image::GetBarriers, with the indexes they use.
void ImageBarrierSubresources() {
    using Stage = vk::PipelineStageFlagBits2;
    constexpr auto read = vk::AccessFlagBits2::eShaderRead;
    BarrierImage target{3, 4, kColor};
    Image& image = *target.image;
    auto& states = image.backing->subresource_states;

    Image::Barriers barriers;
    image.GetBarriers(barriers, vk::ImageLayout::eShaderReadOnlyOptimal, read, Stage::eAllCommands,
                      SubresourceRange{{1, 2}, {2, 2}});
    CHECK(barriers.size() == 4 && states.size() == 12);
    CHECK(BarrierIs(barriers[0], 1, 2) && BarrierIs(barriers[1], 1, 3) &&
          BarrierIs(barriers[2], 2, 2) && BarrierIs(barriers[3], 2, 3));
    CHECK(barriers[0].oldLayout == vk::ImageLayout::eUndefined &&
          barriers[0].newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
    CHECK(states[1 * 4 + 2].layout == vk::ImageLayout::eShaderReadOnlyOptimal);
    CHECK(states[0].layout == vk::ImageLayout::eUndefined);

    barriers.clear();
    image.GetBarriers(barriers, vk::ImageLayout::eShaderReadOnlyOptimal, read, Stage::eAllCommands,
                      SubresourceRange{{1, 2}, {2, 2}});
    CHECK(barriers.empty());

    image.GetBarriers(barriers, vk::ImageLayout::eShaderReadOnlyOptimal, read, Stage::eAllCommands,
                      SubresourceRange{{2, 3}, {1, 1}});
    CHECK(barriers.empty() && states[11].layout == vk::ImageLayout::eShaderReadOnlyOptimal);
    image.GetBarriers(barriers, vk::ImageLayout::eGeneral, kStorage, Stage::eAllCommands,
                      SubresourceRange{{2, 3}, {1, 1}});
    CHECK(barriers.size() == 1 && BarrierIs(barriers[0], 2, 3));

    // Full after partial: every subresource on its own, then whole-image tracking again.
    barriers.clear();
    image.GetBarriers(barriers, vk::ImageLayout::eTransferDstOptimal,
                      vk::AccessFlagBits2::eTransferWrite, Stage::eCopy);
    CHECK(barriers.size() == 12 && states.empty());
    barriers.clear();
    image.GetBarriers(barriers, vk::ImageLayout::eShaderReadOnlyOptimal, read, Stage::eAllCommands);
    CHECK(barriers.size() == 1 &&
          barriers[0].subresourceRange.levelCount == VK_REMAINING_MIP_LEVELS &&
          barriers[0].subresourceRange.layerCount == VK_REMAINING_ARRAY_LAYERS &&
          barriers[0].oldLayout == vk::ImageLayout::eTransferDstOptimal);

    // Partial after full starts from the whole-image state.
    barriers.clear();
    image.GetBarriers(barriers, vk::ImageLayout::eGeneral, kStorage, Stage::eAllCommands,
                      SubresourceRange{{0, 0}, {1, 1}});
    CHECK(barriers.size() == 1 && states.size() == 12 &&
          barriers[0].oldLayout == vk::ImageLayout::eShaderReadOnlyOptimal &&
          states[5].layout == vk::ImageLayout::eShaderReadOnlyOptimal);

    barriers.clear();
    image.GetBarriers(barriers, vk::ImageLayout::eGeneral, kStorage, Stage::eAllCommands,
                      SubresourceRange{{0, 0}, {0, 0}});
    CHECK(barriers.empty());
}

// ALN-X3L4LH: the storage binding of the report reaches its own 16-layer image once the depth
// redirect refuses it, and a stencil view in range still reaches the depth-stencil image.
void ReportBindingStaysInBounds() {
    using Stage = vk::PipelineStageFlagBits2;
    BarrierImage storage{1, 16, kColor};
    Image::Barriers barriers;
    storage.image->GetBarriers(barriers, vk::ImageLayout::eGeneral, kStorage, Stage::eAllCommands,
                               kReportRange);
    CHECK(barriers.size() == 1 &&
          barriers[0].subresourceRange.layerCount == VK_REMAINING_ARRAY_LAYERS);
    CHECK(storage.image->backing->subresource_states.empty());

    BarrierImage depth{1, 1, kDepthStencil};
    barriers.clear();
    depth.image->GetBarriers(barriers, vk::ImageLayout::eDepthStencilReadOnlyOptimal,
                             vk::AccessFlagBits2::eShaderRead, Stage::eAllCommands,
                             SubresourceRange{{0, 0}, {1, 1}});
    CHECK(barriers.size() == 1 && barriers[0].subresourceRange.aspectMask == kDepthStencil);
    CHECK(RangeWithin({{0, 0}, {1, 1}}, depth.image->info.resources));
    CHECK(!RangeWithin(kReportRange, depth.image->info.resources));
}

// The report's transition on the image it reached: the 1 x 1 depth-stencil image, last a copy
// destination. Index 1 has no state: the assertion, after a log line with the image metadata.
int ReportTransitionChild(const std::string& path) {
    if (!std::freopen(path.c_str(), "w", stderr)) {
        return 2;
    }
    alngpu_set_fatal_stop(RecordFatalStop);
    BarrierImage depth{1, 1, kDepthStencil};
    depth.image->backing->state = {vk::PipelineStageFlagBits2::eCopy,
                                   vk::AccessFlagBits2::eTransferWrite,
                                   vk::ImageLayout::eTransferDstOptimal};
    Image::Barriers barriers;
    depth.image->GetBarriers(barriers, vk::ImageLayout::eGeneral, kStorage,
                             vk::PipelineStageFlagBits2::eAllCommands, kReportRange);
    return 3;
}

void ReportTransitionAsserts(const char* self, const std::string& path) {
    const int status = RunTestChild(self, "--report-transition-child", path);
    CHECK(status == 23 + StopMarkStatus);
    const std::string text = ReadFile(path.c_str());
    const size_t line = text.find("Image barrier outside the image: uid 0 ");
    const size_t assertion = text.find("GetBarriers: Assertion Failed!");
    const size_t stop = text.find("fatal stop: GPU library assertion failed, status 23");
    CHECK(line != std::string::npos && assertion != std::string::npos && line < assertion);
    CHECK(stop != std::string::npos && stop > assertion);
    CHECK(text.find("1 levels x 1 layers, aspect { Depth | Stencil }; range levels 0+1 layers 0+16 "
                    "(last index 15, 1 states); TransferDstOptimal -> General") != std::string::npos);
    CHECK(text.find("Image barrier outside the image", line + 1) == std::string::npos);
}

std::string ReadSource(const char* relative) {
    return ReadFile((std::string{ALN_SOURCE_DIR} + "/" + relative).c_str());
}

using VideoCore::DepthLink;
using VideoCore::ResolveDepthLink;

// A depth-stencil image and the image found at its stencil address, linked as FindDepthTarget
// links them.
struct LinkedDepthPair {
    static constexpr u64 kDepthUid = 7;
    BarrierImage depth;
    BarrierImage found;

    LinkedDepthPair(SubresourceExtent depth_resources, SubresourceExtent found_resources)
        : depth{depth_resources.levels, depth_resources.layers, kDepthStencil},
          found{found_resources.levels, found_resources.layers, kColor} {
        depth.image->image_uid = kDepthUid;
        depth.image->flags |= VideoCore::ImageFlagBits::Registered;
        found.image->AssociateDepth(VideoCore::ImageId{3}, kDepthUid);
    }

    DepthLink Resolve(const SubresourceRange& range,
                      AmdGpu::ImageType view_type = AmdGpu::ImageType::Color2D) const {
        return ResolveDepthLink(*found.image, depth.image.get(), range, view_type);
    }
};

// ALN-X3L4LH: the redirect is taken only when the depth-stencil image holds the view.
void DepthRedirectNeedsTheViewRange() {
    LinkedDepthPair report{{1, 1}, {1, 16}};
    CHECK(report.Resolve(kReportRange) == DepthLink::OwnImage);
    CHECK(report.Resolve({{0, 0}, {1, 1}}) == DepthLink::Redirect);
    CHECK(report.found.image->depth_uid == LinkedDepthPair::kDepthUid);

    LinkedDepthPair array{{2, 6}, {1, 6}};
    CHECK(array.Resolve({{0, 0}, {1, 6}}) == DepthLink::Redirect);
    CHECK(array.Resolve({{1, 5}, {1, 1}}) == DepthLink::Redirect);
    CHECK(array.Resolve({{0, 2}, {2, 4}}) == DepthLink::Redirect);
    CHECK(array.Resolve({{2, 0}, {1, 1}}) == DepthLink::OwnImage);
    CHECK(array.Resolve({{1, 0}, {2, 1}}) == DepthLink::OwnImage);
    CHECK(array.Resolve({{0, 6}, {1, 1}}) == DepthLink::OwnImage);
    CHECK(array.Resolve({{0, 3}, {1, 4}}) == DepthLink::OwnImage);
    // Counts checked on their own: more levels never make up for missing layers, nor the reverse.
    CHECK(array.Resolve({{0, 0}, {1, 7}}) == DepthLink::OwnImage);
    CHECK(array.Resolve({{0, 0}, {3, 1}}) == DepthLink::OwnImage);
    CHECK(array.Resolve({{0, 0}, {0, 0}}) == DepthLink::Redirect);
    CHECK(array.Resolve({{2, 0}, {0, 1}}) == DepthLink::OwnImage);
    CHECK(array.Resolve({{0xFFFFFFFFu, 0}, {2, 1}}) == DepthLink::OwnImage);
    CHECK(array.Resolve({{0, 0xFFFFFFFFu}, {1, 7}}) == DepthLink::OwnImage);
    CHECK(array.Resolve({{1, 1}, {0xFFFFFFFFu, 0xFFFFFFFFu}}) == DepthLink::OwnImage);
}

// A stencil binding is redirected only to a depth-stencil image that Vulkan allows the binding's view
// type on: a 2D image takes the 2D and 2D-array views of a stencil T#, never a 3D or 1D one.
void DepthRedirectNeedsACompatibleViewType() {
    LinkedDepthPair pair{{1, 6}, {1, 6}};
    const SubresourceRange all{{0, 0}, {1, 6}};
    CHECK(pair.Resolve(all, AmdGpu::ImageType::Color2D) == DepthLink::Redirect);
    CHECK(pair.Resolve(all, AmdGpu::ImageType::Color2DArray) == DepthLink::Redirect);
    CHECK(pair.Resolve(all, AmdGpu::ImageType::Color3D) == DepthLink::OwnImage);
    CHECK(pair.Resolve(all, AmdGpu::ImageType::Color1D) == DepthLink::OwnImage);
    CHECK(pair.Resolve(all, AmdGpu::ImageType::Color1DArray) == DepthLink::OwnImage);
    CHECK(pair.Resolve(all, AmdGpu::ImageType::Invalid) == DepthLink::OwnImage);
    CHECK(pair.Resolve({{0, 0}, {1, 7}}, AmdGpu::ImageType::Color2DArray) == DepthLink::OwnImage);
    pair.depth.image->info.type = AmdGpu::ImageType::Color3D;
    CHECK(pair.Resolve(all, AmdGpu::ImageType::Color2D) == DepthLink::Redirect);
    pair.depth.image->info.type = AmdGpu::ImageType::Color1D;
    CHECK(pair.Resolve(all, AmdGpu::ImageType::Color2D) == DepthLink::OwnImage);
}

void DepthLinkLifetime() {
    BarrierImage plain{1, 16, kColor};
    CHECK(ResolveDepthLink(*plain.image, nullptr, kReportRange) == DepthLink::None);
    CHECK(ResolveDepthLink(*plain.image, plain.image.get(), {{0, 0}, {1, 1}}) == DepthLink::None);

    LinkedDepthPair freed{{1, 1}, {1, 1}};
    CHECK(ResolveDepthLink(*freed.found.image, nullptr, {{0, 0}, {1, 1}}) == DepthLink::Stale);
    LinkedDepthPair replaced{{1, 1}, {1, 1}};
    replaced.depth.image->image_uid = LinkedDepthPair::kDepthUid + 1;
    CHECK(replaced.Resolve({{0, 0}, {1, 1}}) == DepthLink::Stale);
    LinkedDepthPair unregistered{{1, 1}, {1, 1}};
    unregistered.depth.image->flags &= ~VideoCore::ImageFlagBits::Registered;
    CHECK(unregistered.Resolve({{0, 0}, {1, 1}}) == DepthLink::Stale);
}

// Every depth redirect of a texture binding passes the binding's view range to the decision.
void DepthRedirectChecksTheViewRange() {
    const std::string cache = ReadSource("gpu/shadps4/video_core/texture_cache/texture_cache.h");
    const std::string find = ReadSource("gpu/shadps4/video_core/texture_cache/texture_cache.cpp");
    const std::string rasterizer = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp");
    CHECK(!cache.empty() && !find.empty() && !rasterizer.empty());
    CHECK(cache.find("ImageId GetAssociatedDepth(Image& image, const SubresourceRange& view_range,\n"
                     "                               AmdGpu::ImageType view_type) {") != std::string::npos);
    CHECK(Count(cache, "switch (ResolveDepthLink(image, depth, view_range, view_type)) {") == 1);
    CHECK(Count(rasterizer, "LinkedDepth(*image") == 3);
    CHECK(Count(rasterizer, "LinkedDepth(*image, entry.found_desc.view_info)") == 1);
    CHECK(Count(rasterizer, "LinkedDepth(*image, desc_entry.found_desc.view_info)") == 1);
    CHECK(Count(rasterizer, "LinkedDepth(*image, desc.view_info)") == 1);
    CHECK(Count(rasterizer, "GetAssociatedDepth(image, view.range, view.type)") == 1);
    CHECK(find.find("} else if (!CoversResources(image_resolved.info.resources, info.resources)) {") !=
          std::string::npos);
}

using AmdGpu::ImageType;
using Vulkan::MakeImageCopyRegions;

VideoCore::ImageInfo CopyInfo(ImageType type, u32 width, u32 height, u32 depth, u32 levels, u32 layers,
                              bool is_depth = false) {
    VideoCore::ImageInfo info{};
    info.type = type;
    info.size = {width, height, depth};
    info.resources = {levels, layers};
    info.pixel_format = is_depth ? vk::Format::eD32Sfloat : vk::Format::eR8G8B8A8Unorm;
    info.props.is_depth = is_depth;
    return info;
}

bool Is3D(const VideoCore::ImageInfo& info) {
    return info.type == ImageType::Color3D;
}

// One side of a vkCmdCopyImage region against the image it names; between 2D and 3D, the extent's depth
// stands for the 2D side's layers.
bool SideInside(const vk::ImageSubresourceLayers& sub, const vk::Extent3D& extent,
                const VideoCore::ImageInfo& info) {
    if (sub.mipLevel >= info.resources.levels) {
        return false;
    }
    const u32 mip = sub.mipLevel;
    if (extent.width > std::max(info.size.width >> mip, 1u) ||
        extent.height > std::max(info.size.height >> mip, 1u)) {
        return false;
    }
    if (Is3D(info)) {
        return sub.baseArrayLayer == 0 && sub.layerCount == 1 &&
               extent.depth <= std::max(info.size.depth >> mip, 1u);
    }
    return sub.layerCount > 0 && u64{sub.baseArrayLayer} + sub.layerCount <= info.resources.layers;
}

bool RegionsInside(const Vulkan::ImageCopyRegions& regions, const VideoCore::ImageInfo& src,
                   const VideoCore::ImageInfo& dst) {
    for (const auto& r : regions) {
        if (!SideInside(r.srcSubresource, r.extent, src) || !SideInside(r.dstSubresource, r.extent, dst)) {
            return false;
        }
        if (Is3D(src) != Is3D(dst)) {
            const auto& array = Is3D(src) ? r.dstSubresource : r.srcSubresource;
            if (r.extent.depth != array.layerCount) {
                return false;
            }
        } else if (!Is3D(src) && r.extent.depth != 1) {
            return false;
        }
    }
    return true;
}

Vulkan::ImageCopyRegions CopyRegions(const VideoCore::ImageInfo& src, const VideoCore::ImageInfo& dst) {
    return MakeImageCopyRegions(src, dst, vk::ImageAspectFlagBits::eColor, vk::ImageAspectFlagBits::eColor);
}

// ALN-SWYMQ3: the report's copy into an image grown from 4 to 5 layers copies layers 0..3 only; the fifth
// is left to the guest upload that ExpandImage runs before the copy. The reverse drops one source layer.
void ReportCopyStaysInsideBothImages() {
    const auto four = CopyInfo(ImageType::Color2DArray, 256, 128, 1, 1, 4);
    const auto five = CopyInfo(ImageType::Color2DArray, 256, 128, 1, 1, 5);
    auto regions = CopyRegions(four, five);
    CHECK(regions.size() == 1 && RegionsInside(regions, four, five));
    CHECK(regions[0].srcSubresource.layerCount == 4 && regions[0].dstSubresource.layerCount == 4);
    CHECK(regions[0].srcSubresource.baseArrayLayer == 0 && regions[0].dstSubresource.baseArrayLayer == 0);
    CHECK(regions[0].extent == vk::Extent3D(256, 128, 1));

    regions = CopyRegions(five, four);
    CHECK(regions.size() == 1 && RegionsInside(regions, five, four) &&
          regions[0].dstSubresource.layerCount == 4);

    const auto six = CopyInfo(ImageType::Color2DArray, 64, 64, 1, 3, 6);
    regions = CopyRegions(six, six);
    CHECK(regions.size() == 3 && RegionsInside(regions, six, six));
    CHECK(regions[2].extent == vk::Extent3D(16, 16, 1) && regions[2].dstSubresource.layerCount == 6 &&
          regions[2].srcSubresource.mipLevel == 2 && regions[2].dstSubresource.mipLevel == 2);

    // Mips and sizes: only levels both images have, each the smaller extent.
    const auto wide = CopyInfo(ImageType::Color2D, 128, 64, 1, 3, 1);
    const auto tall = CopyInfo(ImageType::Color2D, 64, 128, 1, 2, 1);
    regions = CopyRegions(wide, tall);
    CHECK(regions.size() == 2 && RegionsInside(regions, wide, tall));
    CHECK(regions[0].extent == vk::Extent3D(64, 64, 1) && regions[1].extent == vk::Extent3D(32, 32, 1));

    const auto tiny = CopyInfo(ImageType::Color2D, 4, 2, 1, 4, 1);
    regions = CopyRegions(tiny, tiny);
    CHECK(regions.size() == 4 && RegionsInside(regions, tiny, tiny) &&
          regions[3].extent == vk::Extent3D(1, 1, 1));
}

// ALN-SWYMQ3: 3D and 2D <-> 3D copies stay inside both images. Before, a 3D copy took its depth from the
// destination alone and a 2D <-> 3D copy as many layers as the 3D image had slices.
void VolumeCopiesStayInsideBothImages() {
    const auto shallow = CopyInfo(ImageType::Color3D, 64, 64, 4, 3, 1);
    const auto deep = CopyInfo(ImageType::Color3D, 64, 64, 8, 3, 1);
    auto regions = CopyRegions(shallow, deep);
    CHECK(regions.size() == 3 && RegionsInside(regions, shallow, deep));
    CHECK(regions[0].extent.depth == 4 && regions[1].extent.depth == 2 && regions[2].extent.depth == 1);
    regions = CopyRegions(deep, shallow);
    CHECK(regions.size() == 3 && RegionsInside(regions, deep, shallow) && regions[0].extent.depth == 4);
    regions = CopyRegions(deep, deep);
    CHECK(regions.size() == 3 && RegionsInside(regions, deep, deep));
    CHECK(regions[0].extent == vk::Extent3D(64, 64, 8) && regions[2].extent == vk::Extent3D(16, 16, 2));

    const auto four_layers = CopyInfo(ImageType::Color2DArray, 64, 64, 1, 1, 4);
    const auto eight_slices = CopyInfo(ImageType::Color3D, 64, 64, 8, 1, 1);
    regions = CopyRegions(four_layers, eight_slices);
    CHECK(regions.size() == 1 && RegionsInside(regions, four_layers, eight_slices));
    CHECK(regions[0].srcSubresource.layerCount == 4 && regions[0].extent.depth == 4);
    regions = CopyRegions(eight_slices, four_layers);
    CHECK(regions.size() == 1 && RegionsInside(regions, eight_slices, four_layers));
    CHECK(regions[0].dstSubresource.layerCount == 4 && regions[0].extent.depth == 4);

    // Matching layers and slices copy everything, mip by mip.
    const auto eight_layers = CopyInfo(ImageType::Color2DArray, 64, 64, 1, 2, 8);
    const auto volume = CopyInfo(ImageType::Color3D, 64, 64, 8, 2, 1);
    regions = CopyRegions(eight_layers, volume);
    CHECK(regions.size() == 2 && RegionsInside(regions, eight_layers, volume));
    CHECK(regions[0].srcSubresource.layerCount == 8 && regions[0].extent == vk::Extent3D(64, 64, 8));
    CHECK(regions[1].srcSubresource.layerCount == 4 && regions[1].extent == vk::Extent3D(32, 32, 4));
    regions = CopyRegions(volume, eight_layers);
    CHECK(regions.size() == 2 && RegionsInside(regions, volume, eight_layers));
    CHECK(regions[0].dstSubresource.layerCount == 8 && regions[1].dstSubresource.layerCount == 4);
}

// The aspects given are the regions' aspects on each side (CopyImage strips stencil before).
void CopyRegionAspects() {
    const auto depth = CopyInfo(ImageType::Color2D, 32, 32, 1, 1, 2, true);
    const auto color = CopyInfo(ImageType::Color2D, 32, 32, 1, 1, 3);
    const auto regions = MakeImageCopyRegions(depth, color, vk::ImageAspectFlagBits::eDepth,
                                              vk::ImageAspectFlagBits::eColor);
    CHECK(regions.size() == 1 && RegionsInside(regions, depth, color));
    CHECK(regions[0].srcSubresource.aspectMask == vk::ImageAspectFlagBits::eDepth &&
          regions[0].dstSubresource.aspectMask == vk::ImageAspectFlagBits::eColor &&
          regions[0].dstSubresource.layerCount == 2);
}

// ALN-SWYMQ3: the report's last events. DrawRec copies 4 layers into a 5-layer image just before submitting
// draw tick 1100001; the GPU command thread submits 1100002 and 1100003 and its wait on 1100003 meets the loss.
int CopyEventChild(const std::string& path) {
    using namespace Common::GpuTrace;
    if (!std::freopen(path.c_str(), "w", stderr)) {
        return 2;
    }
    for (u64 tick = 1099990; tick <= 1100000; ++tick) {
        Record(Event::Submit, tick, 0, 0, u64(Timeline::Draw) << 32);
        SetSubmittedTick(Timeline::Draw, tick);
        Record(Event::BlockingWait, tick, tick - 1, u64(Timeline::Draw));
        SetCompletedTick(Timeline::Draw, tick);
    }
    const auto four = CopyInfo(ImageType::Color2DArray, 256, 128, 1, 1, 4);
    const auto five = CopyInfo(ImageType::Color2DArray, 256, 128, 1, 1, 5);
    const auto matching = CopyInfo(ImageType::Color2DArray, 256, 128, 1, 1, 5);
    CopyRegions(five, matching);
    MakeImageCopyRegions(four, five, vk::ImageAspectFlagBits::eColor, vk::ImageAspectFlagBits::eColor,
                         vk::ImageLayout::eTransferDstOptimal);
    const auto depth_four = CopyInfo(ImageType::Color2DArray, 64, 32, 1, 2, 4, true);
    const auto depth_five = CopyInfo(ImageType::Color2DArray, 64, 32, 1, 2, 5, true);
    CopyRegions(depth_four, depth_five);
    for (u64 tick = 1100001; tick <= 1100003; ++tick) {
        Record(Event::Submit, tick, 0, 0, u64(Timeline::Draw) << 32);
        SetSubmittedTick(Timeline::Draw, tick);
    }
    Record(Event::BlockingWait, 1100003, 1100000, u64(Timeline::Draw));
    VulkanFailure("semwait", -4, 1100003);
    std::fflush(stderr);
    return 0;
}

void CopyEventNamesBothImages(const char* self, const std::string& path) {
    const int status = RunTestChild(self, "--copy-event-child", path);
    CHECK(status == 0);
    const std::string text = ReadFile(path.c_str());
    const std::string report_copy =
        "image copy layers coerced (image copy): source 2D color 4 layers from 0, 1 levels, 256x128x1, "
        "format 37; destination 2D color 5 layers from 0, 1 levels, 256x128x1, format 37, was TransferDst; "
        "4 layers copied\n";
    const size_t copy = text.find(report_copy);
    CHECK(copy != std::string::npos);
    CHECK(copy > text.find("blocking wait for draw tick 1100000 (completed 1099999)"));
    CHECK(copy < text.find("draw submit tick 1100001, 0 waits"));
    CHECK(text.find("DEVICE LOST at semwait, result -4, draw tick 1100003") != std::string::npos);
    // A depth destination from ResolveDepthOverlap is new: its fifth layer has no data, which the line shows.
    CHECK(Count(text, "source 2D depth 4 layers from 0, 2 levels, 64x32x1, format 126; destination 2D depth 5 "
                      "layers from 0, 2 levels, 64x32x1, format 126, was Undefined; 4 layers copied\n") == 2);
    // Matching layer counts never print.
    CHECK(Count(text, "image copy layers coerced") == 3);
    size_t longest = 0;
    for (size_t at = text.find("image copy layers coerced"); at != std::string::npos;
         at = text.find("image copy layers coerced", at + 1)) {
        longest = std::max(longest, text.find('\n', at) - text.rfind('\n', at));
    }
    CHECK(longest < 320);
}

int fault_reports = 0;

void CountFaultReport() {
    ++fault_reports;
    std::fprintf(stderr, "fault report %d\n", fault_reports);
}

// Each timeline keeps its own ticks; a failure on the present timeline is printed as one, the fault reporter runs
// once however many failures follow, and the first failure's trace is the one kept.
int TimelineChild(const std::string& path) {
    using namespace Common::GpuTrace;
    if (!std::freopen(path.c_str(), "w", stderr)) {
        return 2;
    }
    SetFaultReporter(CountFaultReport);
    Record(Event::Submit, 700, 0, 0, u64(Timeline::Draw) << 32);
    SetSubmittedTick(Timeline::Draw, 700);
    SetCompletedTick(Timeline::Draw, 700);
    Record(Event::Submit, 41, 1, 700, u64(Timeline::Flip) << 32);
    SetSubmittedTick(Timeline::Flip, 41);
    SetCompletedTick(Timeline::Flip, 40);
    Record(Event::SparseBind, 88, 3, 0);
    SetSubmittedTick(Timeline::SparseBind, 88);
    SetCompletedTick(Timeline::SparseBind, 87);
    Record(Event::BlockingWait, 88, 87, u64(Timeline::SparseBind));
    Record(Event::Submit, 12, 1, 41, u64(u32(-4)) | u64(Timeline::Present) << 32);
    SetSubmittedTick(Timeline::Present, 12);
    SetCompletedTick(Timeline::Present, 11);
    VulkanFailure("present", -4, 12, Timeline::Present);
    VulkanFailure("semwait", -3, 701, Timeline::Draw);
    Dump("later dump");
    std::fflush(stderr);
    return fault_reports == 1 ? 0 : 1;
}

void TimelinesStaySeparate(const char* self, const std::string& path) {
    const int status = RunTestChild(self, "--timeline-child", path);
    CHECK(status == 0);
    const std::string text = ReadFile(path.c_str());
    CHECK(Count(text, "GPU trace: Vulkan device lost") == 1);
    CHECK(text.find("later dump") == std::string::npos);
    CHECK(text.find("draw timeline: last submitted tick 700, last completed tick 700") != std::string::npos);
    CHECK(text.find("present timeline: last submitted tick 12, last completed tick 11") != std::string::npos);
    CHECK(text.find("flip timeline: last submitted tick 41, last completed tick 40") != std::string::npos);
    CHECK(text.find("sparse bind timeline: last submitted tick 88, last completed tick 87") != std::string::npos);
    CHECK(text.find("flip submit tick 41, 1 waits (first 700), result 0") != std::string::npos);
    CHECK(text.find("present submit tick 12, 1 waits (first 41), result -4") != std::string::npos);
    CHECK(text.find("sparse bind memory tick 88, 3 buffers, result 0") != std::string::npos);
    CHECK(text.find("blocking wait for sparse bind tick 88 (completed 87)") != std::string::npos);
    CHECK(text.find("DEVICE LOST at present, result -4, present tick 12") != std::string::npos);
    CHECK(text.find("at semwait") == std::string::npos);
    CHECK(text.find("was not completed") == std::string::npos);
    CHECK(Count(text, "fault report ") == 1);
    CHECK(text.find("fault report 1") > text.find("DEVICE LOST at present"));
}

// ALN-PJ28VW (Intel Arc B390): the GPU command thread submits and waits on every draw tick, DrawRec and the
// presenter submit between them; tick 1019599 never completes and the wait on 1019601 ends in a semread loss.
int ReportShapeChild(const std::string& path) {
    using namespace Common::GpuTrace;
    if (!std::freopen(path.c_str(), "w", stderr)) {
        return 2;
    }
    SetSubgroups(32, 8, 32, false);
    SetCacheState("warm (store reused)");
    SetCacheSummary("pipeline binaries at startup: 176 hits, 0 compiled, 0 rejected, 0 cache errors");
    NoteShaderRestored();
    NoteShaderRestored();
    enum Job : int { Idle, DrawSubmit, PresentSubmit, PresentWait, Exit };
    std::atomic<int> job{Idle};
    std::atomic<u64> job_tick{};
    std::thread other([&] {
        for (;;) {
            const int next = job.load(std::memory_order_acquire);
            if (next == Exit) {
                return;
            }
            const u64 tick = job_tick.load(std::memory_order_relaxed);
            if (next == DrawSubmit) {
                Record(Event::Submit, tick, 0, 0, u64(Timeline::Draw) << 32);
                SetSubmittedTick(Timeline::Draw, tick);
            } else if (next == PresentSubmit) {
                Record(Event::Submit, tick, 2, 1, u64(Timeline::Present) << 32);
                SetSubmittedTick(Timeline::Present, tick);
                SetCompletedTick(Timeline::Present, tick - 2);
            } else if (next == PresentWait) {
                Record(Event::BlockingWait, tick, tick - 2, u64(Timeline::Present));
            }
            if (next != Idle) {
                job.store(Idle, std::memory_order_release);
            }
            std::this_thread::yield();
        }
    });
    const auto run = [&](int what, u64 tick) {
        job_tick.store(tick, std::memory_order_relaxed);
        job.store(what, std::memory_order_release);
        while (job.load(std::memory_order_acquire) != Idle) {
            std::this_thread::yield();
        }
    };
    u64 present = 82112;
    for (u64 tick = 1019341; tick <= 1019598; ++tick) {
        if (tick % 20 == 19) {
            run(DrawSubmit, tick);
            run(PresentSubmit, present++);
            continue;
        }
        if (tick == 1019400) {
            Record(Event::ShaderCompile, 0x8cdf3073, Tag("cs"), 0);
        }
        Record(Event::Submit, tick, 0, 0, u64(Timeline::Draw) << 32);
        SetSubmittedTick(Timeline::Draw, tick);
        Record(Event::BlockingWait, tick, tick - 1, u64(Timeline::Draw));
        SetCompletedTick(Timeline::Draw, tick);
    }
    NoteShaders(PipelineKind::Compute, 0x4e7a822e);
    NoteDmaShader(0x4e7a822e);
    NoteShaders(PipelineKind::Compute, 0xdf38e2c4);
    run(DrawSubmit, 1019599);
    Record(Event::Submit, 1019600, 0, 0, u64(Timeline::Draw) << 32);
    SetSubmittedTick(Timeline::Draw, 1019600);
    run(PresentSubmit, 82124);
    Record(Event::Submit, 1019601, 0, 0, u64(Timeline::Draw) << 32);
    SetSubmittedTick(Timeline::Draw, 1019601);
    Record(Event::BlockingWait, 1019601, 1019598, u64(Timeline::Draw));
    run(PresentSubmit, 82125);
    run(PresentWait, 82125);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    VulkanFailure("semread", -4, 1019598);
    job.store(Exit, std::memory_order_release);
    other.join();
    std::fflush(stderr);
    return 0;
}

double MsAfter(const std::string& text, const std::string& prefix) {
    const size_t at = text.find(prefix);
    return at == std::string::npos ? -1.0 : std::atof(text.c_str() + at + prefix.size());
}

void ReportShapeIsTimedAndBounded(const char* self, const std::string& path) {
    const int status = RunTestChild(self, "--report-shape-child", path);
    CHECK(status == 0);
    const std::string text = ReadFile(path.c_str());
    CHECK(Count(text, "GPU trace: Vulkan device lost") == 1);
    CHECK(text.find("GPU trace: compute subgroups width chosen by the driver, 8 to 32 lanes (default 32, shaders "
                    "lowered for 32)\n") != std::string::npos);
    // ALN-JBAVZY: the store state of the run and where its shaders came from; the unfinished tick names its
    // raw device-address readers apart from the other shaders.
    CHECK(text.find("GPU trace: shader cache warm (store reused); 0 shaders translated this session, 2 restored "
                    "from disk; pipeline binaries at startup: 176 hits, 0 compiled, 0 rejected, 0 cache errors\n") !=
          std::string::npos);
    CHECK(text.find("tick 1019599 was not completed; it recorded 2 pipelines (2 compute, 0 graphics), 0 dispatches\n"
                    "GPU trace:   cs 0x4e7a822e 0xdf38e2c4\n"
                    "GPU trace:   raw device-address reads in 0x4e7a822e\n") != std::string::npos);
    CHECK(Count(text, "raw device-address reads in") == 1);
    // No draw tick completed for the whole failed wait: the hang shape, as opposed to an immediate fault.
    const double stalled = MsAfter(text, "draw timeline: last submitted tick 1019601, last completed tick 1019598, "
                                         "reached ");
    CHECK(stalled >= 55.0 && stalled < 5000.0);
    CHECK(MsAfter(text, "present timeline: last submitted tick 82125, last completed tick 82123, reached ") >= 55.0);
    const double failed = MsAfter(text, "; draw tick 1019601 waited until the Vulkan failure, ");
    CHECK(failed >= 55.0 && failed <= stalled);
    CHECK(text.find("was the longest that returned, ") != std::string::npos);
    CHECK(MsAfter(text, "; present tick 82125 was still waiting when the trace started, for ") >= 55.0);
    // Older successful submits and waits are one line per thread and timeline; failures and other events stay whole.
    CHECK(text.find(" submit x") != std::string::npos);
    CHECK(text.find(" blocking wait x") != std::string::npos);
    CHECK(text.find(", present ticks 82112..") != std::string::npos);
    CHECK(text.find("compile cs shader 0x000000008cdf3073") != std::string::npos);
    const size_t events = text.find("GPU trace: events ");
    CHECK(events != std::string::npos);
    size_t full = 0;
    for (size_t at = text.find("\n  #", events); at != std::string::npos; at = text.find("\n  #", at + 1)) {
        ++full;
    }
    CHECK(full == Common::GpuTrace::FullEvents + 1);
    CHECK(text.find("blocking wait for draw tick 1019601 (completed 1019598)") != std::string::npos);
    const size_t lost = text.find("DEVICE LOST at semread, result -4, draw tick 1019598");
    CHECK(lost != std::string::npos && text.find("\n  #", lost) == std::string::npos);
    const size_t lost_line = text.rfind("\n  #", lost);
    CHECK(lost_line != std::string::npos && text.find(" -0.", lost_line) < lost);
    // The report's trace took 512 event lines; the 64 KiB report tail must keep the startup lines.
    CHECK(text.size() < 9 * 1024);
}

bool Has(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

// ALN-P4LV6G: 80 draw submissions are outstanding and the first one is the one that stopped the
// GPU. Four shader sets used to overwrite it long before the trace; the earliest kept set now carries
// its shaders, its first and last bound resources and its submission wait.
int EarliestSubmissionChild(const std::string& path) {
    using namespace Common::GpuTrace;
    if (!std::freopen(path.c_str(), "w", stderr)) {
        return 2;
    }
    SetDeviceIdentity("Test GPU (driver 1.0, Vulkan 1.3)");
    SetSubgroups(32, 32, 32, false);
    for (u64 tick = 100000; tick <= 100079; ++tick) {
        NoteShaders(PipelineKind::Compute, 0xA0000000ull + tick);
        if (tick == 100000) {
            for (u32 i = 0; i < 20; ++i) {
                NoteShaders(PipelineKind::Graphics, 0xB0000000ull + i, 0, 0xC0000000ull + i);
            }
            std::array<ResourceUse, 2> uses{};
            uses[0].kind = u64(ResourceKind::Buffer);
            uses[0].id = 0x1111;
            uses[0].guest = 0x200000000;
            uses[0].address = 0x7f000000;
            uses[0].allocation = 0x200000;
            uses[0].offset = 0x100;
            uses[0].range = 0x1000;
            uses[0].info = PackResourceInfo(0, 0, 0, 0, 1);
            uses[1].kind = u64(ResourceKind::Image);
            uses[1].id = 0x2222;
            uses[1].guest = 0x300000000;
            uses[1].extent = PackResourceExtent(1920, 1080, 1);
            uses[1].info = PackResourceInfo(44, 2, 1, 1, 2);
            NoteResources(PipelineKind::Compute, uses.data(), u32(uses.size()), true, 7);
            NoteSubmission(4321, 2, 99999, 0);
        }
        SetSubmittedTick(Timeline::Draw, tick);
    }
    SetCompletedTick(Timeline::Draw, 99999);
    VulkanFailure("semwait", -4, 100079);
    std::fflush(stderr);
    return 0;
}

// The old ring kept four sets: a tick older than the newest four was gone whatever the GPU had done.
bool LegacyRingKeeps(u64 tick, u64 completed, u64 submitted) {
    constexpr u64 LegacyKeptSets = 4;
    const u64 first = submitted >= LegacyKeptSets ? submitted - LegacyKeptSets + 1 : 1;
    return tick >= first && tick > completed && tick <= submitted;
}

void EarliestUnfinishedSubmissionIsPreserved(const char* self, const std::string& path) {
    CHECK(!LegacyRingKeeps(100000, 99999, 100079));
    const int status = RunTestChild(self, "--earliest-submission-child", path);
    CHECK(status == 0);
    const std::string text = ReadFile(path.c_str());
    CHECK(Count(text, "GPU trace: Vulkan device lost") == 1);
    CHECK(Has(text, "GPU trace: 80 draw tick(s) beyond the last observed completion 99999, 33 kept; "
                    "the earliest is kept in full"));
    CHECK(Has(text, "GPU trace: tick 100000 was not completed; it recorded 21 pipelines (1 compute, 20 "
                    "graphics), 0 dispatches"));
    CHECK(Has(text, "GPU trace:   cs 0xa00186a0"));
    CHECK(Has(text, "and 4 more graphics pipelines"));
    CHECK(Has(text, "vs 0xb0000010/0xc0000010"));
    CHECK(Has(text, "tick first: 2 resource(s), barrier 1, arena generation 7"));
    CHECK(Has(text, "buf vk 0x1111 bda 0x7f000000 alloc 0x200000 guest 0x200000000 range "
                    "0x100+0x1000 write"));
    CHECK(Has(text, "img 0x2222 guest 0x300000000 1920x1080x1 fmt 44 type 2 levels 1 layers 1 storage"));
    CHECK(Has(text, "submitted by thread 4321 with 2 waits (first 99999), result 0"));
    CHECK(Has(text, "GPU trace: tick 100079 was not completed"));
    CHECK(text.size() < 12 * 1024);
}

std::string Where(u64 address, u64 precision = 0x1000) {
    char text[400];
    Common::GpuAddressMap::Describe(address, precision, text, sizeof(text));
    return text;
}

// ALN-JBAVZY: the AMD driver reported an invalid read at 0x100003000 (precision 0x1000). The buffers' device
// address ranges, recorded at creation and destruction, place such an address; nothing is guessed when none fits.
void FaultAddressesArePlaced() {
    using namespace Common::GpuAddressMap;
    using Common::GpuTrace::SetSubmittedTick;
    using Common::GpuTrace::Timeline;
    CHECK(Where(0x100003000) == "no buffer device addresses recorded");
    CHECK(IsDataAddressType(1) && IsDataAddressType(2) && IsDataAddressType(3));
    CHECK(!IsDataAddressType(0) && !IsDataAddressType(4) && !IsDataAddressType(5) && !IsDataAddressType(6));

    SetSubmittedTick(Timeline::Draw, 500);
    Register(0x100000000, 0x10000, 0x10f6000000, "Sparse");
    CHECK(Where(0x100003000) == "inside Sparse #1 [0x100000000, +0x10000) at +0x3000 (guest 0x10f6003000), alive "
                                "since draw tick 500");
    CHECK(Has(Where(0x100003456), "at +0x3000 (guest 0x10f6003000)"));
    CHECK(Has(Where(0x100000000, 1), "at +0 (guest 0x10f6000000)"));
    CHECK(Where(0x100010000) == "0 bytes past the end of Sparse #1 [0x100000000, +0x10000)");
    CHECK(Has(Where(0x100014000), "0x4000 bytes past the end of Sparse #1"));
    const std::string outside = Where(0x700000000);
    CHECK(Has(outside, "outside every recorded buffer (images and driver memory have no recorded address)"));
    CHECK(Has(outside, "nearest below Sparse #1 [0x100000000, +0x10000) ends 0x5ffff0000 before"));
    CHECK(Has(Where(0x80000000), "nearest above Sparse #1 [0x100000000, +0x10000) starts 0x80000000 after"));

    Register(0x200000000, 0x2000, 0, "Staging");
    SetSubmittedTick(Timeline::Draw, 600);
    Retire(0x200000000);
    CHECK(Where(0x200001000) == "inside destroyed Staging #2 [0x200000000, +0x2000) at +0x1000, created at draw "
                                "tick 500, destroyed at draw tick 600");
    Retire(0x200000000);
    Retire(0x123456000);
    Register(0x200000000, 0x4000, 0, "DeviceLocal");
    const std::string reused = Where(0x200001000);
    CHECK(Has(reused, "inside DeviceLocal #3 [0x200000000, +0x4000) at +0x1000, alive since draw tick 600; "
                      "earlier inside destroyed Staging #2"));

    Register(0x300000000, 0x10000, 0, "One");
    Register(0x300008000, 0x10000, 0, "Two");
    const std::string both = Where(0x300009000);
    CHECK(Has(both, "inside One #4") && Has(both, "; also inside Two #5"));

    char tiny[16];
    Describe(0x100003000, 0x1000, tiny, sizeof(tiny));
    CHECK(std::strlen(tiny) == sizeof(tiny) - 1);
    const auto counts = Snapshot();
    CHECK(counts.alive == 4 && counts.retired == 1 && counts.overwritten_alive == 0);
}

// Registration only happens when a buffer is created or destroyed; a fault report reads without a lock while
// other threads keep creating buffers, and the map never grows past its capacity.
void AddressMapStaysBoundedUnderConcurrency() {
    using namespace Common::GpuAddressMap;
    std::atomic<bool> done{false};
    std::thread churn([&] {
        u64 i = 0;
        while (!done.load(std::memory_order_relaxed)) {
            const u64 address = 0x9000000000 + (i % 64) * 0x10000;
            Register(address, 0x10000, 0, "Churn");
            Retire(address);
            ++i;
        }
    });
    bool terminated = true;
    for (int i = 0; i < 2000; ++i) {
        char text[400];
        text[sizeof(text) - 1] = 'x';
        Describe(0x9000000000 + u64(i % 64) * 0x10000 + 0x100, 0x1000, text, sizeof(text));
        terminated &= std::strlen(text) < sizeof(text);
    }
    done.store(true, std::memory_order_relaxed);
    churn.join();
    CHECK(terminated);
    for (u64 i = 0; i < Capacity + 100; ++i) {
        Register(0xA000000000 + i * 0x10000, 0x10000, 0, "Fill");
    }
    const auto counts = Snapshot();
    CHECK(counts.alive + counts.retired <= Capacity);
    CHECK(counts.overwritten_alive >= 100);
    CHECK(Has(Where(0xA000000000 + (Capacity + 99) * 0x10000), "inside Fill"));
    CHECK(Where(0x100003000).size() < 400);
}

// The trace's per-pipeline notes run once per pipeline and submission; registration once per buffer.
void InstrumentationCost() {
    using namespace Common::GpuTrace;
    using Clock = std::chrono::steady_clock;
    constexpr int Rounds = 200000;
    const auto ns = [](Clock::duration d, int n) {
        return double(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count()) / n;
    };
    auto start = Clock::now();
    for (int i = 0; i < Rounds; ++i) {
        NoteShaders(PipelineKind::Compute, u64(i));
    }
    const double note = ns(Clock::now() - start, Rounds);
    start = Clock::now();
    for (int i = 0; i < Rounds; ++i) {
        NoteShaders(PipelineKind::Compute, u64(i));
        NoteDmaShader(u64(i));
    }
    const double note_dma = ns(Clock::now() - start, Rounds);
    start = Clock::now();
    for (int i = 0; i < 20000; ++i) {
        Common::GpuAddressMap::Register(0xB000000000 + u64(i % 32) * 0x10000, 0x10000, 0, "Bench");
        Common::GpuAddressMap::Retire(0xB000000000 + u64(i % 32) * 0x10000);
    }
    const double lifetime = ns(Clock::now() - start, 20000);
    start = Clock::now();
    for (int i = 0; i < 1000; ++i) {
        (void)Where(0x100003000);
    }
    const double describe = ns(Clock::now() - start, 1000);
    std::array<ResourceUse, MaxTickResources> resources{};
    for (u32 i = 0; i < resources.size(); ++i) {
        resources[i].kind = u64(ResourceKind::Image);
        resources[i].id = 0x1000 + i;
        resources[i].guest = 0x200000000 + u64(i) * 0x10000;
        resources[i].extent = PackResourceExtent(1920, 1080, 1);
        resources[i].info = PackResourceInfo(44, 2, 1, 1, 2);
    }
    start = Clock::now();
    for (int i = 0; i < 20000; ++i) {
        NoteResources(PipelineKind::Graphics, resources.data(), u32(resources.size()), false, u64(i));
    }
    const double resource_note = ns(Clock::now() - start, 20000);
    SetSubmittedTick(Timeline::Draw, 700);
    std::printf("cost: pipeline note %.1f ns, with a DMA note %.1f ns; buffer create+destroy record %.0f ns; "
                "fault placement %.0f ns; 16-resource note %.0f ns\n",
                note, note_dma, lifetime, describe, resource_note);
    CHECK(lifetime < 100000.0);
    CHECK(describe < 5000000.0);
    CHECK(resource_note < 5000.0);
}

void SubgroupSummaries() {
    using namespace Common::GpuTrace;
    char text[160];
    SetSubgroups(64, 32, 64, true);
    SubgroupSummary(text, sizeof(text));
    CHECK(std::string{text} == "64 lanes required (device 32 to 64, default 64)");
    SetSubgroups(32, 32, 32, false);
    SubgroupSummary(text, sizeof(text));
    CHECK(std::string{text} == "32 lanes, fixed by the device");
    SetSubgroups(32, 16, 32, false);
    SubgroupSummary(text, sizeof(text));
    CHECK(std::string{text} == "width chosen by the driver, 16 to 32 lanes (default 32, shaders lowered for 32)");
    SetSubgroups(0, 0, 0, false);
    SubgroupSummary(text, sizeof(text));
    CHECK(std::string{text} == "unknown");
}

constexpr const char* NoiseLine = "Audio stats port 0: a whole line from another thread";

// stdout and stderr on one file, unbuffered, as runtime_log.c redirects them for the run log.
bool RedirectLikeTheRunLog(const std::string& path) {
    if (!std::freopen(path.c_str(), "w", stdout) || !std::freopen(path.c_str(), "a", stderr)) {
        return false;
    }
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    _dup2(_fileno(stdout), _fileno(stderr));
#else
    dup2(fileno(stdout), fileno(stderr));
#endif
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    return true;
}

// ALN-S396F4: the trace is printed while other threads keep logging; an indirect dispatch's groups are unknown.
int LinesChild(const std::string& path) {
    using namespace Common::GpuTrace;
    if (!RedirectLikeTheRunLog(path)) {
        return 2;
    }
    std::atomic<bool> done{false};
    std::atomic<u32> written{0};
    std::thread other([&] {
        while (!done.load(std::memory_order_relaxed)) {
            aln_log_line(stdout, NoiseLine);
            written.fetch_add(1, std::memory_order_relaxed);
        }
    });
    for (u64 tick = 1; tick <= 600; ++tick) {
        Record(Event::Submit, tick, 1, tick - 1, 0);
    }
    Record(Event::PipelineFirstUse, u64(PipelineKind::Compute), 0x31f41dfe, IndirectGroups);
    SetSubmittedTick(Timeline::Draw, 6285055);
    SetLastDispatch(0x00000002, PackGroups(0, 0, 0));
    SetLastDispatch(0xf05de2d5, PackGroups(64, 1, 1));
    SetLastDispatch(0x31f41dfe, IndirectGroups);
    SetSubmittedTick(Timeline::Draw, 6285056);
    SetCompletedTick(Timeline::Draw, 6285055);
    while (written.load(std::memory_order_relaxed) < 200) {
        std::this_thread::yield();
    }
    Dump("Vulkan device lost");
    done.store(true, std::memory_order_relaxed);
    other.join();
    return 0;
}

void TraceLinesStayWhole(const char* self, const std::string& path) {
    const int status = RunTestChild(self, "--lines-child", path);
    CHECK(status == 0);
    const std::string text = ReadFile(path.c_str());
    size_t torn = 0, noise = 0, start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        end = end == std::string::npos ? text.size() : end;
        const std::string line = text.substr(start, end - start);
        if (line == NoiseLine) {
            ++noise;
        } else if (line.find("whole line from another") != std::string::npos ||
                   line.find("Audio stats") != std::string::npos) {
            ++torn;
        }
        start = end + 1;
    }
    CHECK(torn == 0);
    CHECK(noise >= 200);
    CHECK(Count(text, "GPU trace: Vulkan device lost") == 1);
    CHECK(Count(text, " submit tick ") == 47);
    CHECK(text.find(" submit x464, draw ticks 90..553\n") != std::string::npos);
    CHECK(text.find("\n  #600 -") != std::string::npos);
    CHECK(text.find("tick 6285056 was not completed; it recorded 0 pipelines (0 compute, 0 graphics), 3 dispatches\n") !=
          std::string::npos);
    CHECK(text.find("\nGPU trace:     cs 0x00000002 0x0x0 cs 0xf05de2d5 64x1x1 cs 0x31f41dfe indirect\n") !=
          std::string::npos);
    CHECK(text.find("GPU trace:   of these 3: 1 indirect (group counts unknown to the CPU), 0 after a barrier (*); "
                    "0 older omitted\n") != std::string::npos);
    CHECK(text.find("dispatch cs 0x31f41dfe groups indirect\n") != std::string::npos);
    CHECK(text.find("first use of compute pipeline cs 0x31f41dfe, groups indirect\n") != std::string::npos);
}

// The line writer appends one newline, cuts what does not fit and formats like printf.
void LogLineFormatting(const std::string& path) {
    std::FILE* file = std::fopen(path.c_str(), "wb");
    CHECK(file != nullptr);
    if (!file) {
        return;
    }
    aln_log_line(file, "plain");
    aln_log_linef(file, "cs %#010llx groups %s", 0x31f41dfeull, "indirect");
    aln_log_line(file, "");
    const std::string longest(ALN_LOG_LINE_MAX + 100, 'x');
    aln_log_line(file, longest.c_str());
    aln_log_linef(file, "%s", longest.c_str());
    std::fclose(file);
    const std::string text = ReadFile(path.c_str());
    const std::string cut(ALN_LOG_LINE_MAX - 2, 'x');
    CHECK(text == "plain\ncs 0x31f41dfe groups indirect\n\n" + cut + "\n" + cut + "\n");
}

const char* FakeEnvironment(const char* name) {
    const std::string key = name;
    if (key == "VK_INSTANCE_LAYERS" || key == "VK_LOADER_LAYERS_ENABLE") {
        return "VK_LAYER_recomplauncher_reshade";
    }
    if (key == "VK_LAYER_PATH") {
        return "C:\\Users\\Someone\\AppData\\Roaming\\launcher\\looks\\alienation-pc\\vk";
    }
    if (key == "VK_LOADER_DRIVERS_SELECT") {
        return "*nvidia*";
    }
    if (key == "VK_LOADER_LAYERS_DISABLE") {
        return "";
    }
    return nullptr;
}

// ALN-S396F4: a launcher enabled a ReShade build as an explicit layer through the environment; the log listed only
// registered implicit layers and named the proxy dxgi.dll in the game folder like the system library.
void LayersFromTheEnvironment() {
    using AlnVkLayers::DescribeEnvironmentLayers;
    CHECK(DescribeEnvironmentLayers(FakeEnvironment) ==
          "VK_INSTANCE_LAYERS=VK_LAYER_recomplauncher_reshade, VK_LOADER_LAYERS_ENABLE=VK_LAYER_recomplauncher_reshade, "
          "VK_LAYER_PATH=(set), VK_LOADER_DRIVERS_SELECT=*nvidia*");
    CHECK(DescribeEnvironmentLayers([](const char*) -> const char* { return nullptr; }) == "none");
    const std::string many(200, 'L');
    CHECK(DescribeEnvironmentLayers([&](const char* name) -> const char* {
              return std::string{name} == "VK_INSTANCE_LAYERS" ? many.c_str() : nullptr;
          }) == "VK_INSTANCE_LAYERS=(set)");
}

void ModuleLabels() {
    using AlnVkLayers::ModuleLabel;
    const std::filesystem::path game = "E:/Games/AlienationPC/alienation.exe";
    CHECK(ModuleLabel("E:/Games/AlienationPC/dxgi.dll", game) == "dxgi.dll (game folder)");
    CHECK(ModuleLabel("e:/games/alienationpc/DXGI.DLL", game) == "DXGI.DLL (game folder)");
    CHECK(ModuleLabel("C:/Windows/System32/dxgi.dll", game) == "dxgi.dll");
    CHECK(ModuleLabel("E:/Games/AlienationPC/sub/dxgi.dll", game) == "dxgi.dll");
    CHECK(ModuleLabel("E:/Games/AlienationPC/alienation.exe", game) == "alienation.exe");
    CHECK(ModuleLabel("E:/Games/AlienationPC/dxgi.dll", {}) == "dxgi.dll");
    CHECK(AlnVkLayers::ModuleOf(nullptr) == "unknown");
#ifdef _WIN32
    const std::string self = AlnVkLayers::ModuleOf(reinterpret_cast<const void*>(&ModuleLabels));
    CHECK(self.find("aln-gpu-crash-trace-tests") == 0 && self.find("(game folder)") == std::string::npos);
#endif
}

// The report names, and the store looks up, SPIR-V by the revision of the passes that may have changed it.
void SpirvRevisionsTellTranslationsApart() {
    using PipelineCachePolicy::ShaderBinaryName;
    using Vulkan::SpirvRevision;
    const auto shader = [](HwStage stage, bool gds, bool wave64) {
        Info info{};
        info.hw_stage = stage;
        info.buffers.push_back(BufferResource{.buffer_type = gds ? BufferType::GdsBuffer : BufferType::Guest});
        info.wave64_fallback_ballot = wave64;
        return info;
    };
    CHECK(SpirvRevision(shader(HwStage::Compute, false, false)) == 0);
    CHECK(SpirvRevision(shader(HwStage::Compute, true, false)) == 7);
    CHECK(SpirvRevision(shader(HwStage::Compute, false, true)) == 107);
    CHECK(SpirvRevision(shader(HwStage::Compute, true, true)) == 114);
    for (const HwStage graphics : {HwStage::Vertex, HwStage::Geometry, HwStage::Fragment}) {
        CHECK(SpirvRevision(shader(graphics, true, false)) == 0);
        CHECK(SpirvRevision(shader(graphics, true, true)) == 0);
    }

    // A stored entry keeps the wave64 revision it was saved with.
    Info stored = shader(HwStage::Compute, true, true);
    stored.cached_wave64_revision = 0;
    CHECK(SpirvRevision(stored) == 7);
    stored.cached_wave64_revision = 107;
    CHECK(SpirvRevision(stored) == 114);

    // Of a translated shader the store keeps InfoPersistent and the wave64 revision, not the wave64 flags.
    for (const bool gds : {false, true}) {
        for (const bool wave64 : {false, true}) {
            const Info fresh = shader(HwStage::Compute, gds, wave64);
            Info restored{};
            static_cast<InfoPersistent&>(restored) = fresh;
            restored.cached_wave64_revision = Optimization::Wave64BinaryRevision(fresh);
            CHECK(SpirvRevision(restored) == SpirvRevision(fresh));
            restored.cached_wave64_revision.reset();
            CHECK((SpirvRevision(restored) == SpirvRevision(fresh)) == !wave64);
            for (const u32 lowering : {100u, 104u, 105u, 106u}) {
                restored.cached_wave64_revision = lowering;
                CHECK(SpirvRevision(restored) != SpirvRevision(fresh));
            }
        }
    }

    // What 0.1.0 to 0.3.0 and the builds after it stored for a shader with GDS appends, with and without the wave64
    // lowering: issue #26's shader, the seven whose loops revision 5 changed, the one of revision 6 and
    // the four of revision 7 with their hashes in the European 1.00.
    for (const u32 hash : {0x2d04be9fu, 0x75b5dfe2u, 0x00ef4d71u, 0x5c7533eeu, 0x878fd566u, 0x262174e9u, 0x71a55369u,
                           0xde5cc361u, 0x8c0c9537u, 0x898d5278u, 0xe8ebd68fu, 0xc6ca9ba2u, 0x1d92192bu, 0x5a5761c1u,
                           0xb1331f67u, 0x6bd822e2u, 0x4b2a26eeu}) {
        for (const size_t permutation : {size_t{0}, size_t{1}}) {
            for (const u32 earlier : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 104u, 106u, 109u, 110u, 111u, 112u, 113u}) {
                for (const bool wave64 : {false, true}) {
                    CHECK(ShaderBinaryName(hash, permutation, SpirvRevision(shader(HwStage::Compute, true, wave64))) !=
                          ShaderBinaryName(hash, permutation, earlier));
                }
            }
        }
    }

    // Shaders the passes leave alone keep the names 0.3.0 gave them.
    CHECK(ShaderBinaryName(0xe89ed7bb, 0, SpirvRevision(shader(HwStage::Compute, false, false))) ==
          "0x00000000e89ed7bb_0");
    CHECK(ShaderBinaryName(0xe89ed7bb, 0, SpirvRevision(shader(HwStage::Compute, false, true))) ==
          "0x00000000e89ed7bb_0_r107");
    CHECK(ShaderBinaryName(0xe89ed7bb, 0, SpirvRevision(shader(HwStage::Fragment, false, false))) ==
          "0x00000000e89ed7bb_0");
}

// A shader some lanes of which read an incomplete mask is named with every submission it is pending in, however long ago
// it was translated or restored from the cache; one with whole or unread masks is not.
int LaneMasksChild(const std::string& path) {
    using namespace Common::GpuTrace;
    if (!std::freopen(path.c_str(), "w", stderr)) {
        return 2;
    }
    SetDeviceIdentity("Test GPU (driver 1.0, Vulkan 1.3)");
    for (u32 i = 0; i < 7; ++i) {
        NoteShaders(PipelineKind::Compute, 0xA0000000ull + i, 112, i);
    }
    SetSubmittedTick(Timeline::Draw, 41);
    NoteShaders(PipelineKind::Compute, 0xB0000000ull, 112, u64(Common::LaneMasks::Divergent));
    SetSubmittedTick(Timeline::Draw, 42);
    SetCompletedTick(Timeline::Draw, 40);
    VulkanFailure("semwait", -4, 42);
    std::fflush(stderr);
    return 0;
}

void IncompleteMasksAreNamed(const char* self, const std::string& path) {
    CHECK(RunTestChild(self, "--lane-masks-child", path) == 0);
    const std::string text = ReadFile(path.c_str());
    CHECK(Count(text, ": 64-lane masks ") == 4);
    CHECK(text.find("cs 0xa0000004: 64-lane masks INCOMPLETE in non-uniform control flow") != std::string::npos);
    CHECK(text.find("cs 0xa0000005: 64-lane masks INCOMPLETE without shared memory left") != std::string::npos);
    CHECK(text.find("cs 0xa0000006: 64-lane masks INCOMPLETE on this subgroup width") != std::string::npos);
    CHECK(text.find("cs 0xb0000000: 64-lane masks INCOMPLETE in non-uniform control flow") != std::string::npos);
}

int LaneMaskTests(const char* self) {
    const TestTempDir fixture("aln-gpu-crash-trace");
    SpirvRevisionsTellTranslationsApart();
    IncompleteMasksAreNamed(self, (fixture.path / "lane_masks.txt").string());
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

// The part tools/test.ps1 -Issue 26 runs: what a device lost report says about unfinished submissions.
int UnfinishedSubmissionTests(const char* self) {
    SpirvRevisionsTellTranslationsApart();
    ThreadsAreNamed();
    const TestTempDir fixture("aln-gpu-crash-trace");
    const auto output = [&](const char* leaf) { return (fixture.path / leaf).string(); };
    TimelinesStaySeparate(self, output("timeline.txt"));
    TraceLinesStayWhole(self, output("lines.txt"));
    ReportShapeIsTimedAndBounded(self, output("report_shape.txt"));
    EarliestUnfinishedSubmissionIsPreserved(self, output("earliest.txt"));
    TraceIsBoundedAndPrintedOnce(output("trace.txt").c_str());
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    constexpr auto prefix = "aln-gpu-crash-trace-";
    if (argc == 2 && std::string{argv[1]} == "--issue26") return UnfinishedSubmissionTests(argv[0]);
    if (argc == 2 && std::string{argv[1]} == "--wave64-ballot") return LaneMaskTests(argv[0]);
    if (argc > 1) {
        if (argc != 3 || !ValidTestChildOutput(argv[2], prefix)) return 2;
        const std::string mode = argv[1], path = argv[2];
        if (mode == "--assert-child") return AssertChild(path);
        if (mode == "--timeline-child") return TimelineChild(path);
        if (mode == "--lines-child") return LinesChild(path);
        if (mode == "--report-shape-child") return ReportShapeChild(path);
        if (mode == "--earliest-submission-child") return EarliestSubmissionChild(path);
        if (mode == "--report-transition-child") return ReportTransitionChild(path);
        if (mode == "--copy-event-child") return CopyEventChild(path);
        if (mode == "--lane-masks-child") return LaneMasksChild(path);
        return 2;
    }
    const TestTempDir fixture("aln-gpu-crash-trace");
    const auto output = [&](const char* leaf) { return (fixture.path / leaf).string(); };
    SpirvRevisionsTellTranslationsApart();
    ThreadsAreNamed();
    FaultAddressesArePlaced();
    AddressMapStaysBoundedUnderConcurrency();
    InstrumentationCost();
    RingBoundsMaxVertOut();
    MaxVertOutWhenRingIsLarger();
    MaxVertOutWithoutRingLayout();
    ComponentsCountBuiltIns();
    TotalComponentLimit();
    VertexLimit();
    ImageBarrierStages();
    MemoryHeapKinds();
    AssertionReachesFatalStop(argv[0], output("assert.txt"));
    SubresourceRangeBounds();
    ResolvedImageCoversEachCount();
    ImageBarrierSubresources();
    ReportBindingStaysInBounds();
    ReportTransitionAsserts(argv[0], output("transition.txt"));
    DepthRedirectNeedsTheViewRange();
    DepthRedirectNeedsACompatibleViewType();
    DepthLinkLifetime();
    DepthRedirectChecksTheViewRange();
    ReportCopyStaysInsideBothImages();
    VolumeCopiesStayInsideBothImages();
    CopyRegionAspects();
    CopyEventNamesBothImages(argv[0], output("copy_event.txt"));
    TimelinesStaySeparate(argv[0], output("timeline.txt"));
    TraceLinesStayWhole(argv[0], output("lines.txt"));
    ReportShapeIsTimedAndBounded(argv[0], output("report_shape.txt"));
    EarliestUnfinishedSubmissionIsPreserved(argv[0], output("earliest.txt"));
    IncompleteMasksAreNamed(argv[0], output("lane_masks.txt"));
    SubgroupSummaries();
    LogLineFormatting(output("format.txt"));
    LayersFromTheEnvironment();
    ModuleLabels();
    TraceIsBoundedAndPrintedOnce(output("trace.txt").c_str());
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
