// The Graphics card row's list. The launcher never needs Vulkan to open: a list that could not be made is empty and the
// saved choice is left as it is.
#pragma once

#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

#include "aln_gpu_probe.h"
#include "aln_graphics.h"
#include "aln_vulkan_probe.h"

namespace aln {

struct GraphicsCards {
    enum class State { kNotAsked, kSkipped, kInterrupted, kProbed };
    State state = State::kNotAsked;
    AlnVulkanProbe::Status vulkan = AlnVulkanProbe::Status::LoaderMissing;
    std::vector<std::string> names;
};

inline constexpr char kGpuProbeMarker[] = "gpu_probe.pending";

// The probe runs on the UI thread and freezes the window while it does, so it waits until the shown launcher has drawn
// a few complete frames.
inline constexpr int kProbeAfterFrames = 3;
inline constexpr double kProbeAfterSeconds = 0.5;
inline bool GraphicsProbeDue(int frames_shown, double seconds_shown) {
    return frames_shown >= kProbeAfterFrames && seconds_shown >= kProbeAfterSeconds;
}

// Asks Vulkan for the cards. `skip` leaves Vulkan alone (software recovery). The marker exists only while the probe
// runs: a driver that ends the process inside it leaves the marker, and later starts do not ask again until the player
// asks (`retry`).
inline GraphicsCards DetectGraphicsCards(bool skip, bool retry, const std::filesystem::path& marker,
                                         const std::function<void()>& before, const std::function<AlnGpuProbe()>& probe) {
    GraphicsCards cards;
    if (skip) {
        cards.state = GraphicsCards::State::kSkipped;
        return cards;
    }
    std::error_code ec;
    if (std::filesystem::exists(marker, ec) && !retry) {
        cards.state = GraphicsCards::State::kInterrupted;
        return cards;
    }
    {
        std::ofstream pending(marker, std::ios::binary | std::ios::trunc);
        pending << "graphics card detection started\n";
    }
    if (before) {
        before();
    }
    const AlnGpuProbe result = probe();
    std::filesystem::remove(marker, ec);
    cards.state = GraphicsCards::State::kProbed;
    cards.vulkan = static_cast<AlnVulkanProbe::Status>(result.status);
    const int count = result.count < 0 ? 0 : (result.count > ALN_GPU_PROBE_MAX ? ALN_GPU_PROBE_MAX : result.count);
    std::vector<std::string> names;
    for (int i = 0; i < count; ++i) {
        const char* name = result.names[i];
        const void* end = std::memchr(name, 0, sizeof(result.names[i]));
        names.emplace_back(name, end ? static_cast<const char*>(end) - name : sizeof(result.names[i]));
    }
    cards.names = AlnGraphics::GpuChoices(names);
    return cards;
}

// What the Graphics card row shows when there is no card to choose; empty when there are cards.
inline const char* GraphicsCardsProblem(const GraphicsCards& cards) {
    using State = GraphicsCards::State;
    using Status = AlnVulkanProbe::Status;
    if (!cards.names.empty()) {
        return "";
    }
    switch (cards.state) {
    case State::kNotAsked: return "Detecting graphics cards...";
    case State::kSkipped: return "Graphics card detection is off in software recovery mode";
    case State::kInterrupted: return "Graphics card detection was skipped (it did not finish last time)";
    case State::kProbed: break;
    }
    switch (cards.vulkan) {
    case Status::ApiTooOld: return "This system does not support Vulkan 1.3";
    case Status::NoUsableDevice:
    case Status::Available: return "No graphics card found";
    default: return "Vulkan is not available on this system";
    }
}

} // namespace aln
