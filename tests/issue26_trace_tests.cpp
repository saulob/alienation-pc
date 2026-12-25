// Issue #26: the trace of the lost device kept the newest 32 of the 40 dispatches of draw tick 5377833. The same history
// is recorded through the production trace, one process per trace since a process prints one, and through copies of its
// source with one change each. No Vulkan, no window, no game files.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "common/gpu_trace.h"
#include "issue26_check.h"
#include "issue26_trace.h"
#include "test_child_process.h"

namespace Issue26Trace_production {
using namespace Common::GpuTrace;
#include "issue26_trace_scenario.inc"
} // namespace Issue26Trace_production

namespace {

using Issue26::LostTick;
using Issue26::MakeDispatch;
using Issue26::Scenario;
using Issue26::Shape;

constexpr const char* Production = "production";
constexpr const char* ReachedPrefix = "Changed text reached: ";
constexpr u32 Kept = Common::GpuTrace::DispatchesPerSet;
static_assert(Kept == Issue26::NumShaders + 88);

int RunChild(const std::string& mode, const char* path) {
    const size_t colon = mode.find(':');
    if (colon == std::string::npos || !std::freopen(path, "w", stderr)) {
        return 2;
    }
    const std::string id = mode.substr(0, colon);
    const auto scenario = Scenario(std::atoi(mode.c_str() + colon + 1));
    void (*run)(Scenario) = id == Production ? Issue26Trace_production::RunScenario : nullptr;
    for (u32 i = 0; i < TraceMutantCount && !run; ++i) {
        if (id == TraceMutants[i].id) {
            run = TraceMutants[i].run;
        }
    }
    if (!run || scenario >= Scenario::Count) {
        return 2;
    }
    run(scenario);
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

size_t Count(const std::string& text, std::string_view needle) {
    size_t count = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
        ++count;
    }
    return count;
}

bool Has(const std::string& text, std::string_view needle) {
    return text.find(needle) != std::string::npos;
}

std::vector<std::string> Lines(const std::string& text) {
    std::vector<std::string> lines;
    for (size_t start = 0; start < text.size();) {
        const size_t end = std::min(text.find('\n', start), text.size());
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

// What the trace says of one unfinished draw tick: its header and the indented lines after it.
std::vector<std::string> SectionOf(const std::string& text, u64 tick) {
    std::vector<std::string> section;
    const std::string header = "GPU trace: tick " + std::to_string(tick) + " was not completed";
    for (const std::string& line : Lines(text)) {
        if (section.empty() ? line.starts_with(header) : line.starts_with("GPU trace:   ")) {
            section.push_back(line);
        } else if (!section.empty()) {
            break;
        }
    }
    return section;
}

bool IsDispatchLine(const std::string& line) {
    return line.starts_with("GPU trace:   dispatches ") || line.starts_with("GPU trace:     cs ") ||
           line.starts_with("GPU trace:   of these ");
}

std::vector<std::string> ExpectedDispatches(u32 first, u32 shown, u32 total, Shape shape) {
    std::vector<std::string> lines;
    char text[160];
    const u32 omitted = total - shown;
    std::snprintf(text, sizeof(text), "GPU trace:   dispatches %u..%u of %u (oldest first):", omitted + 1, total, total);
    lines.push_back(text);
    u32 indirect = 0;
    u32 barriers = 0;
    for (u32 n = 0; n < shown; ++n) {
        const Issue26::Dispatch d = MakeDispatch(first + n, shape);
        if (n % 4 == 0) {
            lines.push_back("GPU trace:    ");
        }
        if (d.args) {
            std::snprintf(text, sizeof(text), " cs 0x%08llx indirect@0x%llx", static_cast<unsigned long long>(d.cs),
                          static_cast<unsigned long long>(d.args));
        } else {
            std::snprintf(text, sizeof(text), " cs 0x%08llx %ux%ux%u", static_cast<unsigned long long>(d.cs), d.x, d.y,
                          d.z);
        }
        lines.back() += text;
        lines.back() += d.barrier ? " *" : "";
        indirect += d.args != 0;
        barriers += d.barrier;
    }
    if (indirect || barriers || omitted) {
        std::snprintf(text, sizeof(text),
                      "GPU trace:   of these %u: %u indirect (group counts unknown to the CPU), %u after a barrier (*); "
                      "%u older omitted",
                      shown, indirect, barriers, omitted);
        lines.push_back(text);
    }
    return lines;
}

std::string CompareDispatches(const std::string& text, u64 tick, const std::vector<std::string>& expected) {
    std::vector<std::string> printed = SectionOf(text, tick);
    if (printed.empty()) {
        return "tick " + std::to_string(tick) + " is missing from the trace";
    }
    std::erase_if(printed, [](const std::string& line) { return !IsDispatchLine(line); });
    for (size_t i = 0; i < std::max(printed.size(), expected.size()); ++i) {
        const std::string seen = i < printed.size() ? printed[i] : "nothing";
        const std::string wanted = i < expected.size() ? expected[i] : "nothing";
        if (seen != wanted) {
            return "\"" + seen + "\" where \"" + wanted + "\" belongs";
        }
    }
    return {};
}

std::string AllDispatchesOfTheLostTick(const std::string& text) {
    return CompareDispatches(text, LostTick,
                             ExpectedDispatches(0, Issue26::NumShaders, Issue26::NumShaders, Shape::Mixed));
}

std::string CapacityIsExact(const std::string& text) {
    return CompareDispatches(text, LostTick, ExpectedDispatches(0, Kept, Kept, Shape::Direct));
}

std::string OmittedDispatchesAreCounted(const std::string& text) {
    return CompareDispatches(text, LostTick, ExpectedDispatches(1, Kept, Kept + 1, Shape::Direct));
}

std::string NewestDispatchesSurviveAWrap(const std::string& text) {
    return CompareDispatches(text, LostTick, ExpectedDispatches(1000 - Kept, Kept, 1000, Shape::Indirect));
}

std::string SubmissionsKeepTheirOwn(const std::string& text) {
    std::string seen = AllDispatchesOfTheLostTick(text);
    if (seen.empty()) {
        seen = CompareDispatches(text, LostTick + 1, ExpectedDispatches(100, 3, 3, Shape::Mixed));
    }
    return seen.empty() ? CompareDispatches(text, LostTick + 2, {}) : seen;
}

// Four threads that record at once: every dispatch is there once, each thread's in its own order.
std::string ConcurrentDispatchesAreAllThere(const std::string& text) {
    std::map<u32, u32> next;
    u32 found = 0;
    for (const std::string& line : SectionOf(text, LostTick)) {
        for (size_t at = line.starts_with("GPU trace:     cs ") ? line.find(" cs ") : std::string::npos;
             at != std::string::npos; at = line.find(" cs ", at + 1)) {
            unsigned cs = 0, writer = 0, order = 0;
            if (std::sscanf(line.c_str() + at, " cs %x %ux%ux1", &cs, &writer, &order) != 3 ||
                cs != 0x100 * writer + order - 1 || order != ++next[writer]) {
                return "\"" + line + "\" is out of order";
            }
            ++found;
        }
    }
    const u32 written = Issue26::Writers * Issue26::DispatchesPerWriter;
    return found == written ? std::string{} : std::to_string(found) + " of " + std::to_string(written) + " dispatches";
}

struct Property {
    const char* text;
    Scenario scenario;
    std::string (*check)(const std::string&);
};

constexpr Property LostSubmission{"the 40 dispatches of the lost tick are listed in order, as recorded",
                                  Scenario::LostSubmission, AllDispatchesOfTheLostTick};
constexpr Property FullHistory{"a submission of exactly the kept size is listed whole", Scenario::FullHistory,
                               CapacityIsExact};
constexpr Property OneTooMany{"dispatches left out of the list are counted", Scenario::OneTooMany,
                              OmittedDispatchesAreCounted};
constexpr Property Wraparound{"the newest dispatches are listed in order after the history wrapped", Scenario::Wraparound,
                              NewestDispatchesSurviveAWrap};
constexpr Property LongStall{"the earliest unfinished submission is kept while 79 more are recorded",
                             Scenario::LongStall, AllDispatchesOfTheLostTick};
constexpr Property Neighbours{"every submission lists only its own dispatches", Scenario::Neighbours,
                              SubmissionsKeepTheirOwn};
constexpr Property Concurrent{"dispatches recorded by several threads are all listed", Scenario::ConcurrentWriters,
                              ConcurrentDispatchesAreAllThere};

struct Proof {
    const char* mutant;
    const Property& property;
    const char* symptom;
};

constexpr Proof Proofs[] = {
    {"history-of-32", LostSubmission, "\"GPU trace:   dispatches 9..40 of 40"},
    {"ring-off-by-one", Wraparound, "\"GPU trace:     cs 0x00010369 "},
    {"truncation-not-reported", OneTooMany, "\"nothing\" where \"GPU trace:   of these 128"},
    {"indirect-printed-as-direct", LostSubmission, "cs 0xe688ee6e 36x2064384x63\" where"},
    {"earliest-submission-lost", LongStall, "tick 5377833 is missing"},
    {"dispatches-leak-into-next-submission", Neighbours, "\"GPU trace:   dispatches 1..45 of 45"},
    {"present-submission-takes-the-shaders", LostSubmission, "\"GPU trace:   dispatches 1..15 of 15"},
    {"barrier-on-the-next-dispatch", LostSubmission, "\"GPU trace:     cs 0x446e75d5 1x1x1 cs 0x5c8cbb4b"},
};

struct Runner {
    const char* self;
    const std::filesystem::path& folder;

    // The trace of a process of its own, and in g_mutation_reached how often its changed text ran.
    std::string Trace(const char* id, Scenario scenario) const {
        const std::string number = std::to_string(u32(scenario));
        const std::string path = (folder / (std::string{id} + "-" + number + ".txt")).string();
        const int status = RunTestChild(self, (std::string{id} + ":" + number).c_str(), path);
        const std::string text = ReadText(path);
        const size_t reached = text.find(ReachedPrefix);
        if (status != 0 || Count(text, "GPU trace: Vulkan device lost") != 1 || reached == std::string::npos) {
            throw std::runtime_error("the process of " + std::string{id} + ":" + number + " ended with " +
                                     std::to_string(status) + " after " + std::to_string(text.size()) +
                                     " bytes of trace");
        }
        g_mutation_reached = unsigned(std::strtoul(text.c_str() + reached + std::strlen(ReachedPrefix), nullptr, 10));
        return text;
    }
};

// The first failure is the one kept, and the other timelines' ticks never stand for a draw submission.
void CheckFirstCause(const std::string& text) {
    CHECK(Has(text, "GPU trace: tick 5377833 was not completed; it recorded 40 pipelines (40 compute, 0 graphics), 40 "
                    "dispatches"));
    CHECK(Count(text, " was not completed") == 1);
    CHECK(Has(text, "draw timeline: last submitted tick 5377833, last completed tick 5377832"));
    CHECK(Has(text, "present timeline: last submitted tick 91000, last completed tick 0"));
    CHECK(Has(text, "flip timeline: last submitted tick 7, last completed tick 0"));
    CHECK(Has(text, "DEVICE LOST at semwait, result -4, draw tick 5377833"));
    CHECK(!Has(text, "DEVICE LOST at present"));
    for (const u32 cs : Issue26::Shaders) {
        char hash[16];
        std::snprintf(hash, sizeof(hash), " 0x%08x", cs);
        CHECK(Has(text, hash));
    }
    // The revision tells whether the shader's SPIR-V holds the spawn loop passes, and which.
    CHECK(Count(text, " 0x2d04be9f_r4") == 1);
    CHECK(Count(text, "_r") == 1);
    // The submission being built when the device was lost is listed on its own.
    CHECK(Has(text, "GPU trace:   dispatches 1..2 of 2 (oldest first):\nGPU trace:     cs 0x00010258 601x1x1 cs "
                    "0x00010259 602x2x1\n"));
}

// The log keeps the last 64 KiB for a report: the widest dispatch list takes a tenth of it.
void CheckSize(const std::string& text) {
    size_t bytes = 0;
    for (const std::string& line : SectionOf(text, LostTick)) {
        bytes += IsDispatchLine(line) ? line.size() + 1 : 0;
        CHECK(line.size() < 255);
    }
    CHECK(bytes > 0 && bytes < 6554);
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        if (argc != 3 || !ValidTestChildOutput(argv[2], "aln-issue26-trace-")) {
            return 2;
        }
        return RunChild(argv[1], argv[2]);
    }
    const TestTempDir fixture("aln-issue26-trace");
    const Runner runner{argv[0], fixture.path};
    std::map<const Property*, std::string> baselines;
    for (const Property* property :
         {&LostSubmission, &FullHistory, &OneTooMany, &Wraparound, &LongStall, &Neighbours, &Concurrent}) {
        std::string text;
        baselines[property] = CheckProperty(property->text, [&] {
            text = runner.Trace(Production, property->scenario);
            return property->check(text);
        });
        if (property == &LostSubmission) {
            CheckFirstCause(text);
        } else if (property == &Wraparound) {
            CheckSize(text);
        }
    }
    CHECK(TraceMutantCount == std::size(Proofs));
    for (const Proof& proof : Proofs) {
        const auto* known = std::find_if(TraceMutants, TraceMutants + TraceMutantCount, [&](const TraceVariant& variant) {
            return std::strcmp(variant.id, proof.mutant) == 0;
        });
        CHECK_SEEN(known != TraceMutants + TraceMutantCount, proof.mutant);
        CheckMutant({proof.mutant, proof.property.text, proof.symptom}, baselines[&proof.property],
                    [&] { return proof.property.check(runner.Trace(proof.mutant, proof.property.scenario)); });
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
