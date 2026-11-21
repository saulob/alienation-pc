#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "game_profile.h"
#include "log_scrubber.h"

namespace aln {

class Package;

inline constexpr char kDlcDiagnosticsBegin[] = "ALIENATION DLC DIAGNOSTICS BEGIN";
inline constexpr char kDlcDiagnosticsEnd[] = "ALIENATION DLC DIAGNOSTICS END";

struct ActiveGameContext {
    std::string title_id;
    std::string version;
    std::string region;
    std::string label;
    std::string eboot_sha256;
    PrivateFacts scrub_facts;

    static ActiveGameContext FromBuild(const GameBuild* build, std::string eboot_sha256 = {},
                                       const PrivateFacts& facts = {});
};

struct DlcDiagnosticInput {
    std::string reason;
    std::string source_type;
    std::filesystem::path source_path;
    uint64_t package_size = 0;
    std::string package_sha256;
    std::string expected_title_id;
    ActiveGameContext active_game;
    bool pkg_parsed = false;
    bool pfs_readable = false;
    size_t entry_count = 0;
    size_t file_count = 0;
    uint64_t payload_bytes = 0;
    uint64_t extracted_bytes = 0;
    std::string header_content_id;
    std::string sfo;
};

std::vector<std::string> BuildUnknownDlcDiagnostics(const DlcDiagnosticInput& input);

// Probes an already-opened Package without writing anything and builds the scrubbed diagnostic block.
std::vector<std::string> DiagnoseUnknownDlcPackage(const std::filesystem::path& source_path, Package& pkg,
                                                   std::string_view expected_title_id, std::string_view reason,
                                                   std::string_view source_type,
                                                   const ActiveGameContext& active_game = {});

} // namespace aln
