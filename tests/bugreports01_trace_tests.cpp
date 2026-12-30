// The reports ALN-G88X4L, ALN-MQ2MMS, ALN-UT46H3, ALN-Q9NHM3 and ALN-Z4QR4W: version 0.3.0 left out all but the newest 32
// dispatches of a tick and the shaders of the ticks between the first and the last one, and named the tick the GPU had
// reached when the wait began. The same ticks go through the trace of this version, one process per trace since a process
// prints one, and through copies of its source with one change each. No Vulkan, no window, no game files.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "bugreports01_trace.h"
#include "common/device_lost.h"
#include "common/gpu_trace.h"
#include "issue26_check.h"
#include "test_child_process.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

namespace BugReports01Trace_production {
using namespace Common::GpuTrace;
#include "bugreports01_replay.inc"
} // namespace BugReports01Trace_production

namespace BugReports01Wait_production {
using namespace Vulkan;
#include "bugreports01_wait.inc"
} // namespace BugReports01Wait_production

namespace {

using BugReports01::Dispatch;
using BugReports01::DispatchOf;
using BugReports01::NumReports;
using BugReports01::Report;
using BugReports01::Reports;
using BugReports01::ShaderOf;
using BugReports01::StallTicks;
using BugReports01::Tick;
using BugReports01::WaitOutcome;

constexpr const char* Production = "production";
constexpr const char* ReachedPrefix = "Changed text reached: ";

int RunChild(const std::string& mode, const char* path) {
    const size_t colon = mode.find(':');
    if (colon == std::string::npos || !std::freopen(path, "w", stderr)) {
        return 2;
    }
    const std::string id = mode.substr(0, colon);
    const u32 history = u32(std::strtoul(mode.c_str() + colon + 1, nullptr, 10));
    void (*run)(u32) = id == Production ? BugReports01Trace_production::Replay : nullptr;
    for (u32 i = 0; i < ReplayMutantCount && !run; ++i) {
        if (id == ReplayMutants[i].id) {
            run = ReplayMutants[i].run;
        }
    }
    if (!run || history > BugReports01::LongStall) {
        return 2;
    }
    run(history);
    std::fprintf(stderr, "%s%u\n", ReachedPrefix, g_mutation_reached.load());
    std::fflush(stderr);
    return 0;
}

std::string ReadText(const std::string& path) {
    std::string text;
    if (FILE* file = std::fopen(path.c_str(), "rb")) {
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

struct Runner {
    const char* self;
    const std::filesystem::path& folder;

    // The trace of a process of its own, and in g_mutation_reached how often its changed text ran.
    std::string Trace(const char* id, u32 history) const {
        const std::string number = std::to_string(history);
        const std::string path = (folder / (std::string{id} + "-" + number + ".txt")).string();
        const int status = RunTestChild(self, (std::string{id} + ":" + number).c_str(), path);
        const std::string text = ReadText(path);
        const size_t reached = text.find(ReachedPrefix);
        if (status != 0 || text.find("GPU trace: Vulkan device lost") == std::string::npos ||
            reached == std::string::npos) {
            throw std::runtime_error("the process of " + std::string{id} + ":" + number + " ended with " +
                                     std::to_string(status) + " after " + std::to_string(text.size()) +
                                     " bytes of trace");
        }
        g_mutation_reached = unsigned(std::strtoul(text.c_str() + reached + std::strlen(ReachedPrefix), nullptr, 10));
        return text;
    }
};

std::string Hash(u32 value) {
    char text[16];
    std::snprintf(text, sizeof(text), " 0x%08x", value);
    return text;
}

// What the trace says of one unfinished tick: the pipelines, and the dispatches with their groups.
struct Section {
    std::string header;
    std::string shaders;
    std::string dispatches;
};

Section SectionOf(const std::string& text, u64 tick) {
    Section section;
    const std::string start = "GPU trace: tick " + std::to_string(tick) + " was not completed";
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string_view line{text.data() + at, end - at};
        at = end + 1;
        if (section.header.empty()) {
            section.header = line.starts_with(start) ? std::string{line} : std::string{};
        } else if (!line.starts_with("GPU trace:   ")) {
            break;
        } else if (constexpr std::string_view cs = "GPU trace:   cs"; line.starts_with(cs)) {
            section.shaders += line.substr(cs.size());
        } else if (constexpr std::string_view dispatch = "GPU trace:     cs"; line.starts_with(dispatch)) {
            section.dispatches += line.substr(dispatch.size() - 3);
        }
    }
    return section;
}

// The first tick lists up to 128 dispatches, the last one 32, the ones between them 8.
u32 DispatchesListed(const Tick& tick, size_t place, size_t ticks) {
    const u32 limit = place == 0 ? 128 : ticks <= 4 || place + 1 == ticks ? 32 : 8;
    return std::min(tick.dispatches, limit);
}

std::string CompareTick(const std::string& text, const Tick& tick, u32 listed) {
    const std::string name = "tick " + std::to_string(tick.tick);
    const Section section = SectionOf(text, tick.tick);
    const std::string counts = " it recorded " + std::to_string(tick.compute + tick.graphics) + " pipelines (" +
                               std::to_string(tick.compute) + " compute, " + std::to_string(tick.graphics) +
                               " graphics), " + std::to_string(tick.dispatches) + " dispatches";
    if (section.header.find(counts) == std::string::npos) {
        return name + ": \"" + section.header + "\" where \"" + counts + "\" belongs";
    }
    std::string shaders;
    for (u32 n = 0; n < tick.compute; ++n) {
        shaders += Hash(ShaderOf(tick, n));
    }
    if (section.shaders != shaders) {
        return name + " names " + std::to_string(std::ranges::count(section.shaders, 'x')) + " of its " +
               std::to_string(tick.compute) + " compute shaders";
    }
    std::string dispatches;
    for (u32 n = tick.dispatches - listed; n < tick.dispatches; ++n) {
        const Dispatch d = DispatchOf(tick, n);
        dispatches += " cs" + Hash(d.cs) + " " +
                      (d.x == 0 ? "indirect"
                                : std::to_string(d.x) + "x" + std::to_string(d.y) + "x" + std::to_string(d.z)) +
                      " *";
    }
    return section.dispatches == dispatches ? std::string{} : name + " lists other dispatches:" + section.dispatches;
}

std::string EveryTickNamesItsShaders(const std::string& text, u32 history) {
    const Report& report = Reports[history];
    for (size_t n = 0; n < report.ticks.size(); ++n) {
        const Tick& tick = report.ticks[n];
        if (std::string seen = CompareTick(text, tick, DispatchesListed(tick, n, report.ticks.size())); !seen.empty()) {
            return seen;
        }
    }
    const std::string first = "draw timeline: last submitted tick " + std::to_string(report.waited) +
                              ", last completed tick " + std::to_string(report.completed);
    return text.find(first) != std::string::npos ? std::string{} : "\"" + first + "\" is missing";
}

std::string LeftOutTicksAreCounted(const std::string& text, u32) {
    constexpr u32 Named = 8;
    for (u32 n = 0; n < StallTicks; ++n) {
        const Tick tick = BugReports01::StalledTick(n);
        const bool named = n < Named || n + 1 == StallTicks;
        if (named) {
            if (std::string seen = CompareTick(text, tick, tick.dispatches); !seen.empty()) {
                return seen;
            }
        } else if (const Section section = SectionOf(text, tick.tick);
                   section.header.empty() || !section.shaders.empty()) {
            return "tick " + std::to_string(tick.tick) + ": \"" + section.header + "\" with" + section.shaders;
        }
    }
    const std::string_view total = "unfinished draw ticks in total, ";
    const size_t at = text.find(total);
    if (at == std::string::npos) {
        return "no total";
    }
    const std::string said = text.substr(at + total.size(), text.find('\n', at) - at - total.size());
    return said == "3 without their shaders listed" ? std::string{} : "of 12 ticks \"" + said + "\"";
}

// The GPU finished three more ticks while the wait ran.
std::string LossNamesTheTickReached(WaitOutcome (*run)(u64, u64, u64), const Report& report) {
    const u64 known = report.completed - 3;
    const WaitOutcome out = run(known, report.completed, report.waited);
    if (out.waits != 4) {
        return std::to_string(out.waits) + " waits";
    }
    return out.known == report.completed ? std::string{}
                                         : "the loss names a tick " + std::to_string(report.completed - out.known) +
                                               " before the last one reached";
}

struct Property {
    const char* text;
    std::string (*check)(const std::string&, u32);
};

constexpr Property Named{"every unfinished tick of a report names its shaders and its newest dispatches",
                         EveryTickNamesItsShaders};
constexpr Property Counted{"ticks listed without their shaders are counted", LeftOutTicksAreCounted};
constexpr const char* Reached = "a loss during a wait names the last tick the GPU reached";

void CheckTrace(const Runner& runner, const Property& property, u32 history, const char* mutant, const char* symptom) {
    const auto traced = [&](const char* id) { return property.check(runner.Trace(id, history), history); };
    const std::string baseline = CheckProperty(property.text, [&] { return traced(Production); });
    if (mutant) {
        CheckMutant({mutant, property.text, symptom}, baseline, [&] { return traced(mutant); });
    }
}

void CheckWait(const Report& report) {
    const std::string baseline = CheckProperty(
        Reached, [&] { return LossNamesTheTickReached(BugReports01Wait_production::LoseDeviceWhileWaiting, report); });
    CHECK(WaitMutantCount == 1);
    CheckMutant({WaitMutants[0].id, Reached, "a tick 3 before the last one reached"}, baseline,
                [&] { return LossNamesTheTickReached(WaitMutants[0].run, report); });
}

// ALN_SIMULATE_DEVICE_LOST counts waits, not the slices one wait takes.
void SimulationCountsWaits() {
    using namespace Common::DeviceLost;
    struct Lost {};
    Monitor monitor{Hooks{
        [](const char*) {},
        [](const RootCause&) {},
        [](FaultInfo&) {},
        [](const char*, int) { throw Lost{}; },
        [] { throw Lost{}; },
    }};
    monitor.ArmSimulation(Operation::WaitSemaphores, 3);
    u32 finished = 0;
    try {
        for (; finished < 5; ++finished) {
            u32 slices = 0;
            WaitWhileHealthy(monitor, Operation::WaitSemaphores, "semwait", 1, Common::GpuTrace::Timeline::Draw,
                             [&] { return ++slices < 10 ? Timeout : Success; });
        }
    } catch (const Lost&) {
    }
    CHECK_SEEN(finished == 2, std::to_string(finished));
}

} // namespace

int main(int argc, char** argv) {
    const Report* only = nullptr;
    if (argc == 3 && std::string_view{argv[1]} == "--report") {
        only = std::ranges::find_if(Reports, [&](const Report& r) { return std::string_view{argv[2]} == r.id; });
        if (only == std::end(Reports)) {
            std::printf("FAIL no report %s\n", argv[2]);
            return 2;
        }
    } else if (argc != 1) {
        return argc == 3 && ValidTestChildOutput(argv[2], "aln-bugreports01-trace-") ? RunChild(argv[1], argv[2]) : 2;
    }
    const TestTempDir fixture("aln-bugreports01-trace");
    const Runner runner{argv[0], fixture.path};
    CHECK(ReplayMutantCount == 2);
    for (u32 n = 0; n < NumReports; ++n) {
        if (only && only != &Reports[n]) {
            continue;
        }
        const CheckedInput input(Reports[n].id);
        // The only report with more than four unfinished ticks.
        const bool between = std::string_view{Reports[n].id} == "ALN-G88X4L";
        CheckTrace(runner, Named, n, between ? "ticks-between-only-counted" : nullptr,
                   "tick 1034665 names 0 of its 3 compute shaders");
    }
    if (!only) {
        CheckTrace(runner, Counted, BugReports01::LongStall, "unnamed-ticks-not-told", "\"0 without their shaders listed\"");
    }
    CheckWait(only ? *only : Reports[0]);
    SimulationCountsWaits();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
