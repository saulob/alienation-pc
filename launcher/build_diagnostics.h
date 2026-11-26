// Diagnostics for an Alienation build the port does not support: the selection is identified, refused, and what is
// needed to start supporting it is written to the log as one delimited block. Strictly read-only: nothing is unpacked,
// installed, mapped for execution, patched or run, and a result never makes a build supported.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aln {

class Package;
struct GameBuild;

inline constexpr char kBuildDiagnosticsBegin[] = "UNSUPPORTED ALIENATION BUILD DIAGNOSTICS BEGIN";
inline constexpr char kBuildDiagnosticsEnd[] = "UNSUPPORTED ALIENATION BUILD DIAGNOSTICS END";
// Bug Report sends the last kMostLogBytes of a log: the block stays well below it so the lines the launcher writes
// after it cannot push its beginning out.
inline constexpr size_t kBuildDiagnosticsBytes = 32 * 1024;

struct SourceEntry {
    std::string path; // relative, '/' separated
    uint64_t size = 0;
};

struct SourceListing {
    std::vector<SourceEntry> files;
    size_t skipped_links = 0; // symbolic links, junctions and other reparse points, never followed
    bool truncated = false;   // more files than the listing keeps
    std::string error;
};

// One file of the selection, opened for bounded reads.
class SourceReader {
public:
    virtual ~SourceReader() = default;
    virtual uint64_t Size() const = 0;
    virtual bool Read(uint64_t offset, size_t length, std::vector<uint8_t>& out) = 0;
};

// The game the player selected, read-only: an extracted folder or a package's inner file system.
class GameSource {
public:
    virtual ~GameSource() = default;
    virtual bool IsPackage() const = 0;
    virtual SourceListing List() const = 0;
    // nullptr when the path is absent, unsafe (outside the source, through a link) or unreadable.
    virtual std::unique_ptr<SourceReader> Open(const std::string& path) const = 0;
};

std::unique_ptr<GameSource> OpenFolderSource(const std::filesystem::path& folder);
// `package` must have loaded its files and outlive the source.
std::unique_ptr<GameSource> OpenPackageSource(Package& package);

// What the package itself says, for a .pkg selection.
struct PackageFacts {
    std::string file_name;
    uint64_t file_size = 0;
    std::string content_id;
    size_t entries = 0, files = 0;
    uint64_t declared_bytes = 0;
    bool inner_readable = false;
    std::string inner_problem;
};

enum class SourceClass { kAlienation, kProbableAlienation, kOtherGame, kInvalid, kNotAnalyzable };
const char* SourceClassName(SourceClass classification);

struct DiagnosisRequest {
    const GameSource* source = nullptr; // nullptr: the package's files cannot be read
    std::string sfo;
    std::optional<PackageFacts> package;
    std::string refusal;   // why the installer refuses the selection
    std::string context;   // facts that come from the installed game, never from the selection
    std::span<const GameBuild> builds;
    std::function<bool()> cancelled;
};

struct BuildDiagnosis {
    SourceClass classification = SourceClass::kOtherGame;
    std::vector<std::string> evidence;
    std::vector<std::string> lines; // the delimited block; empty for another game
    bool cancelled = false;
};

BuildDiagnosis DiagnoseUnsupportedBuild(const DiagnosisRequest& request);

// Text from the selection made safe for one log line: valid UTF-8, no control characters, at most `most` bytes.
std::string LogSafe(std::string_view text, size_t most = 96);

} // namespace aln
