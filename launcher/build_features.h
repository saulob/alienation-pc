// The port's build-specific features on a build it does not support: each feature's sites searched in the selection's
// executable, bytecode and stream.dat, and judged by the same functions the loader and launcher use. Patching functions
// only ever run on a scratch copy. Nothing here makes a build supported.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "build_scan.h"

namespace aln {

struct GameBuild;
struct ExecutableLayout;

namespace features {

enum class Truth { kExecutableSite, kScriptSite, kDataSite, kResourceValidation, kBuildProfile };
enum class Discovery { kUnique, kMissing, kAmbiguous, kPartial, kUnavailable, kNotAnalyzed };
enum class Verdict { kAccepted, kRejected, kNotApplicable, kNotAnalyzable };

const char* TruthName(Truth truth);
const char* DiscoveryName(Discovery discovery);
const char* VerdictName(Verdict verdict);

// The production check run with one supported build's own site table.
struct ProfileVerdict {
    std::string profile;
    Verdict verdict = Verdict::kNotAnalyzable;
    std::string detail;
};

struct Feature {
    std::string name;
    Truth truth = Truth::kExecutableSite;
    std::string supported;  // the supported builds that have it today
    std::string source;     // where its sites are defined
    std::string production; // the function that decides, in the loader or the launcher
    Discovery discovery = Discovery::kNotAnalyzed;
    std::vector<std::string> evidence; // anchors, offsets and relations, a few short lines
    Verdict located = Verdict::kNotAnalyzable; // the production check on the sites found in this selection
    std::string located_detail;
    std::vector<ProfileVerdict> profiles;
    std::string limitation;
};

// The executable as the loader maps it: relocations applied with `image` as the base, and at least kImageGuard zeroed
// bytes readable past `size`.
inline constexpr size_t kImageGuard = 4096;
struct ImageInput {
    const uint8_t* image = nullptr;
    uint64_t size = 0;
    std::vector<scan::Range> code;
    const ExecutableLayout* layout = nullptr;
};

struct StreamBlock {
    uint64_t offset = 0;
    uint32_t zsize = 0, dsize = 0, units = 0, type = 0;
};

// stream.dat: its block chain as walked and a bounded range reader.
struct StreamInput {
    std::function<bool(uint64_t offset, size_t length, std::vector<uint8_t>& out)> read;
    uint64_t size = 0;
    std::vector<StreamBlock> blocks;
    bool complete = false;
    uint64_t payload_budget = 256ull << 20; // bytes of block payloads the identity checks may read
};

// The inflated Stated bytecode block, with at least kImageGuard zeroed bytes past `size`.
struct BytecodeInput {
    std::vector<uint8_t> sdat;
    size_t size = 0;
    StreamBlock block;
};

struct Inputs {
    std::span<const GameBuild> builds;
    const ImageInput* image = nullptr;
    std::string image_absent;
    const StreamInput* stream = nullptr;
    std::string stream_absent;
    const BytecodeInput* bytecode = nullptr;
    std::string bytecode_absent;
    std::function<bool()> cancelled;
};

std::vector<Feature> MapFeatures(const Inputs& inputs);

// The runtime features no build-specific site or data block decides.
std::span<const char* const> NotBuildSpecific();

} // namespace features
} // namespace aln
