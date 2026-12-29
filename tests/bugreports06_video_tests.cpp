// ALN-M6M8EG: the port's video player on the videos of each prepared build while the frames that show them run one to three
// steps. The sound is taken as its device would take it and thrown away; nothing is shown or heard.
//   aln-bugreports06-video-tests [--report ALN-M6M8EG]
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "core/libraries/avplayer/avplayer_source.h"
#include "core/memory.h"
#include "issue26_check.h"
#include "mutant_switch.h"

extern "C" std::uint64_t runtime_disabled_optimizations = 0;
extern "C" void runtime_thread_attach_host(const char*) {}
extern "C" int runtime_file_translate(const char* path, char* out, std::size_t size) {
    return std::snprintf(out, size, "%s", path) < int(size) ? 0 : -1;
}

extern "C" void aln_boot_diag_event(const char*, ...) {}
void Core::MemoryManager::InvalidateMemory(VAddr, u64) {}

namespace {

using namespace Libraries::AvPlayer;
using Clock = std::chrono::steady_clock;

void* PS4_SYSV_ABI Allocate(void*, u32 align, u32 size) {
#ifdef _WIN32
    return _aligned_malloc(size, std::max(align, 16u));
#else
    return std::aligned_alloc(std::max(align, 16u), (size + std::max(align, 16u) - 1) / std::max(align, 16u) * std::max(align, 16u));
#endif
}
void PS4_SYSV_ABI Free(void*, void* memory) {
#ifdef _WIN32
    _aligned_free(memory);
#else
    std::free(memory);
#endif
}

struct Quiet : AvPlayerStateCallback {
    AvPlayerAvSyncMode GetSyncMode() override { return AvPlayerAvSyncMode::Default; }
    bool IsVideoBlank() const override { return false; }
    void OnWarning(u32) override {}
    void OnError() override { failed = true; }
    void OnEOF() override {}
    std::atomic_bool failed = false;
};

double Since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

/// Plays two seconds with `fps` frames of `steps` steps: every picture appears when its time has come.
std::string Play(const std::string& path, double fps, int steps) {
    Quiet state;
    AvPlayerSource player{state};
    AvPlayerInitData init{};
    init.memory_replacement = {nullptr, &Allocate, &Free, &Allocate, &Free};
    init.num_output_video_framebuffers = 4;
    const std::string what = std::to_string(int(fps)) + " FPS";
    if (!player.Init(init, path) || !player.FindStreams()) return "the video does not open";
    for (s32 i = 0; i < player.GetStreamCount(); ++i) {
        if (!player.EnableStream(u32(i))) return "a stream does not open";
    }
    if (!player.Start()) return "the video does not start";
    std::jthread sound{[&player](std::stop_token stop) {
        auto next = Clock::now();
        while (!stop.stop_requested()) {
            AvPlayerFrameInfo info{};
            if (!player.GetAudioData(info)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                next = Clock::now();
                continue;
            }
            const auto& audio = info.details.audio;
            next += std::chrono::nanoseconds(1'000'000'000ull * (audio.size / (2u * audio.channel_count)) / audio.sample_rate);
            std::this_thread::sleep_until(next);
        }
    }};
    const auto opened = Clock::now();
    AvPlayerFrameInfo picture{};
    while (!player.GetVideoData(picture)) {
        if (Since(opened) > 5000.0 || state.failed) return "no first picture";
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const double first = double(player.CurrentTime());
    const auto start = Clock::now();
    auto next = start;
    double worst = 0.0;
    int pictures = 0;
    while (Since(start) < 2000.0) {
        next += std::chrono::nanoseconds(std::uint64_t(1e9 / fps));
        std::this_thread::sleep_until(next);
        for (int step = 1; step < steps; ++step) {
            if (MutantOn("video-held-by-extra-steps")) {
                player.Pause();
                std::this_thread::sleep_for(std::chrono::milliseconds(12));
                player.Resume();
            }
        }
        while (player.GetVideoData(picture)) ++pictures;
        worst = std::max(worst, std::abs(double(player.CurrentTime()) - first - Since(start)));
        if (double(picture.timestamp) > double(player.CurrentTime()) + 1.0) return "a picture before its time at " + what;
    }
    const double behind = double(player.CurrentTime()) - double(picture.timestamp);
    if (worst > 150.0) return "the video's clock is " + std::to_string(int(worst)) + " ms off at " + what;
    if (pictures < 40) return std::to_string(pictures) + " pictures in two seconds at " + what;
    if (behind > 1000.0 / fps + 100.0) return "the picture is " + std::to_string(int(behind)) + " ms late at " + what;
    return {};
}

/// All the rates at the same time.
std::string PlayAll(const std::string& path) {
    const std::pair<double, int> rates[] = {{60, 1}, {30, 2}, {20, 3}, {15, 4}};
    std::string seen[std::size(rates)];
    {
        std::vector<std::jthread> plays;
        for (std::size_t i = 0; i < std::size(rates); ++i) {
            plays.emplace_back([&, i] { seen[i] = Play(path, rates[i].first, rates[i].second); });
        }
    }
    // Every rate's finding: a stall at one must not hide what another one shows.
    std::string all;
    for (const std::string& wrong : seen) {
        if (!wrong.empty()) all += (all.empty() ? "" : "; ") + wrong;
    }
    return all;
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool report = argc == 3 && std::string{argv[1]} == "--report" && std::string{argv[2]} == "ALN-M6M8EG";
    if (argc > 1 && !report) {
        std::puts("usage: aln-bugreports06-video-tests [--report ALN-M6M8EG]");
        return 2;
    }
    constexpr const char* Claim = "a video keeps its own time whatever the frames and their steps";
    for (const char* build : {"CUSA00062-1.06", "CUSA00062-1.00", "CUSA04430-1.00"}) {
        if (report && std::strcmp(build, "CUSA00062-1.06")) continue;
        const CheckedInput input{build};
        const std::string path = std::string{ALN_SOURCE_DIR} + "/game/prepared/" + build + "/video/splash.mp4";
        const std::string seen = CheckProperty(Claim, [&] { return PlayAll(path); });
        const CounterProof proofs[] = {{"video-held-by-extra-steps", "", "the video's clock is"}};
        for (CounterProof proof : proofs) {
            proof.property = Claim;
            CheckMutant(proof, seen, [&] {
                const ActiveMutant mutant{proof.mutant};
                return PlayAll(path);
            });
        }
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
