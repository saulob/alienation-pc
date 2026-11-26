// GPU-side progress for the stall snapshot (boot_diagnostic.c): read from AlnStats on the watchdog thread.
#pragma once
#include <algorithm>
#include <cstdint>
#include "aln_toggles.h"
#include "boot_diagnostic.h"

namespace AlnStallProbe {
inline std::int64_t AgeMs(std::uint64_t since_ns, std::uint64_t now_ns) {
    if (since_ns == 0) {
        return -1;
    }
    return now_ns > since_ns ? std::int64_t((now_ns - since_ns) / 1000000) : 0;
}

inline AlnDiagGpu Sample(std::uint64_t now_ns) {
    AlnDiagGpu out{};
    out.flip_requests = AlnStats::guest_flip_requests.load(std::memory_order_relaxed);
    out.draws = AlnStats::draws.load(std::memory_order_relaxed);
    out.pipelines_built = AlnStats::pipelines_built.load(std::memory_order_relaxed);
    out.tick_wait_ms = AlnStats::tick_wait_ns.load(std::memory_order_relaxed) / 1000000;
    out.gpu_idle_ms = AgeMs(AlnStats::gpu_idle_since_ns.load(std::memory_order_relaxed), now_ns);
    out.pipeline_build_ms = -1;
    if (AlnStats::pipeline_builds_running.load(std::memory_order_relaxed) != 0) {
        out.pipeline_build_ms =
            std::max<std::int64_t>(0, AgeMs(AlnStats::pipeline_builds_since_ns.load(std::memory_order_relaxed), now_ns));
    }
    return out;
}

inline void Probe(AlnDiagGpu* out) {
    *out = Sample(AlnStats::SteadyNs());
}
} // namespace AlnStallProbe
