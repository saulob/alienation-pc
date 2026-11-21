#include "dlc_diagnostics.h"

#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <set>
#include <system_error>

#include "dlc_catalog.h"
#include "game_files.h"
#include "pkg_extract.h"
#include "utf8.h"

namespace aln {
namespace {

class LineBuilder {
public:
    __attribute__((format(printf, 2, 3))) void Add(const char* format, ...) {
        va_list args;
        va_start(args, format);
        va_list copy;
        va_copy(copy, args);
        const int length = std::vsnprintf(nullptr, 0, format, copy);
        va_end(copy);
        std::string text(length > 0 ? static_cast<size_t>(length) : 0, '\0');
        if (length > 0) {
            std::vsnprintf(text.data(), text.size() + 1, format, args);
        }
        va_end(args);
        lines_.push_back(std::move(text));
    }

    void AddRaw(std::string line) { lines_.push_back(std::move(line)); }

    std::vector<std::string> Scrubbed(const PrivateFacts& facts) {
        std::vector<std::string> out;
        out.reserve(lines_.size());
        for (const std::string& line : lines_) {
            out.push_back(ScrubText(line, facts));
        }
        return out;
    }

private:
    std::vector<std::string> lines_;
};

const char* YesNo(bool value) {
    return value ? "yes" : "no";
}

std::string Shown(std::string_view value) {
    return value.empty() ? "(missing)" : std::string(value);
}

std::string RegionPrefixOf(std::string_view content_id) {
    if (content_id.size() < 2) {
        return "(missing)";
    }
    const std::string_view two = content_id.substr(0, 2);
    const char* region = "unknown";
    if (two == "EP") {
        region = "Europe";
    } else if (two == "UP") {
        region = "USA";
    } else if (two == "HP") {
        region = "Asia/Hong Kong";
    } else if (two == "JP") {
        region = "Japan";
    } else if (two == "KP") {
        region = "Korea";
    }
    const size_t dash = content_id.find('-');
    const std::string_view publisher = dash != std::string_view::npos ? content_id.substr(0, dash) : two;
    return std::string(publisher) + " (" + region + ")";
}

std::string ExtractLabel(std::string_view content_id) {
    return content_id.size() > 20 ? std::string(content_id.substr(20)) : std::string();
}

} // namespace

ActiveGameContext ActiveGameContext::FromBuild(const GameBuild* build, std::string eboot_sha256,
                                               const PrivateFacts& facts) {
    ActiveGameContext context;
    context.scrub_facts = facts;
    if (build) {
        context.title_id = build->title_id;
        context.version = build->version;
        context.region = build->region;
        context.label = build->label;
        context.eboot_sha256 = eboot_sha256.empty() ? build->eboot_sha256 : std::move(eboot_sha256);
    } else {
        context.eboot_sha256 = std::move(eboot_sha256);
    }
    return context;
}

std::vector<std::string> BuildUnknownDlcDiagnostics(const DlcDiagnosticInput& input) {
    LineBuilder out;
    out.AddRaw(kDlcDiagnosticsBegin);
    out.Add("Reason: %s", Shown(input.reason).c_str());
    out.Add("Source type: %s", Shown(input.source_type).c_str());
    out.Add("Source filename: %s", Shown(Utf8(input.source_path.filename())).c_str());
    out.Add("Package size: %llu bytes", static_cast<unsigned long long>(input.package_size));
    out.Add("Package SHA-256: %s", Shown(input.package_sha256).c_str());

    out.AddRaw("Active game:");
    out.Add("  TITLE_ID: %s", Shown(input.active_game.title_id).c_str());
    out.Add("  game version/profile: %s", Shown(input.active_game.version).c_str());
    out.Add("  region: %s", Shown(input.active_game.region).c_str());
    out.Add("  active build label: %s", Shown(input.active_game.label).c_str());
    out.Add("  known eboot SHA-256: %s", Shown(input.active_game.eboot_sha256).c_str());

    const std::string title = SfoString(input.sfo, "TITLE");
    const std::string title_id = SfoString(input.sfo, "TITLE_ID");
    const std::string sfo_cid = SfoString(input.sfo, "CONTENT_ID");
    const std::string effective_cid = !sfo_cid.empty() ? sfo_cid : input.header_content_id;
    const std::string category = SfoString(input.sfo, "CATEGORY");
    const std::string app_ver = SfoString(input.sfo, "APP_VER");
    const std::string version = SfoString(input.sfo, "VERSION");
    const std::string label = ExtractLabel(effective_cid);

    out.AddRaw("Package identification:");
    out.Add("  TITLE: %s", Shown(title).c_str());
    out.Add("  TITLE_ID: %s", Shown(title_id).c_str());
    out.Add("  CONTENT_ID: %s", Shown(sfo_cid).c_str());
    if (!input.header_content_id.empty() && input.header_content_id != sfo_cid) {
        out.Add("  header CONTENT_ID: %s", input.header_content_id.c_str());
    }
    out.Add("  region/content prefix: %s", RegionPrefixOf(effective_cid).c_str());
    out.Add("  CATEGORY: %s", Shown(category).c_str());
    out.Add("  APP_VER: %s", Shown(app_ver).c_str());
    out.Add("  VERSION: %s", Shown(version).c_str());
    out.Add("  entitlement/add-on label: %s", Shown(label).c_str());

    const std::set<std::string> standard_keys = {"TITLE", "TITLE_ID", "CONTENT_ID", "CATEGORY", "APP_VER", "VERSION"};
    const std::vector<SfoField> fields = SfoFields(input.sfo);
    bool printed_other = false;
    for (const SfoField& field : fields) {
        if (standard_keys.contains(field.key)) {
            continue;
        }
        if (!printed_other) {
            out.AddRaw("  Other param.sfo fields:");
            printed_other = true;
        }
        out.Add("    %s: %s", field.key.c_str(), Shown(field.value).c_str());
    }
    if (!printed_other) {
        out.AddRaw("  Other param.sfo fields: (none)");
    }

    out.AddRaw("Package structure summary:");
    out.Add("  PKG parsing succeeded: %s", YesNo(input.pkg_parsed));
    out.Add("  PFS metadata readable: %s", YesNo(input.pfs_readable));
    out.Add("  PKG entry count: %zu", input.entry_count);
    if (input.pfs_readable) {
        out.Add("  PFS file count: %zu", input.file_count);
        out.Add("  payload size estimate: %llu bytes", static_cast<unsigned long long>(input.payload_bytes));
        out.Add("  extracted size estimate: %llu bytes", static_cast<unsigned long long>(input.extracted_bytes));
    } else {
        out.AddRaw("  PFS file count: (unavailable)");
        out.AddRaw("  payload size estimate: (unavailable)");
        out.Add("  extracted size estimate: %llu bytes (metadata only)",
                static_cast<unsigned long long>(input.extracted_bytes));
    }

    const std::string_view expected_title =
        !input.expected_title_id.empty() ? std::string_view(input.expected_title_id) : std::string_view(kDlcTitleId);
    const std::string_view expected_prefix = ExpectedDlcContentPrefix(expected_title);
    const bool category_is_ac = category == "ac";
    const bool title_matches = title_id == expected_title;
    const bool prefix_matches = !expected_prefix.empty() && effective_cid.size() == 36 &&
                                std::string_view(effective_cid).substr(0, expected_prefix.size()) == expected_prefix;
    const bool label_valid = IsSafeEntitlementLabel(label);
    const DlcProfile* catalog_match =
        FindDlcByContentId(effective_cid);
    const bool cataloged = catalog_match != nullptr && title_id == catalog_match->title_id &&
                           label == catalog_match->label &&
                           (input.header_content_id.empty() || input.header_content_id == catalog_match->content_id);

    out.AddRaw("Catalog comparison:");
    out.Add("  expected title: %.*s", static_cast<int>(expected_title.size()), expected_title.data());
    out.Add("  expected publisher/content prefix: %s",
            expected_prefix.empty() ? "(none for this title)" : std::string(expected_prefix).c_str());
    out.Add("  CATEGORY is ac: %s", YesNo(category_is_ac));
    out.Add("  TITLE_ID matches: %s", YesNo(title_matches));
    out.Add("  CONTENT_ID prefix matches: %s", YesNo(prefix_matches));
    out.Add("  entitlement label syntactically valid: %s", YesNo(label_valid));
    out.Add("  CONTENT_ID/label cataloged: %s", YesNo(cataloged));

    out.AddRaw("No DLC was installed");
    out.AddRaw(kDlcDiagnosticsEnd);
    return out.Scrubbed(input.active_game.scrub_facts);
}

std::vector<std::string> DiagnoseUnknownDlcPackage(const std::filesystem::path& source_path, Package& pkg,
                                                   std::string_view expected_title_id, std::string_view reason,
                                                   std::string_view source_type, const ActiveGameContext& active_game) {
    DlcDiagnosticInput input;
    input.reason = std::string(reason);
    input.source_type = std::string(source_type);
    input.source_path = source_path;
    std::error_code ec;
    const uintmax_t size = std::filesystem::file_size(source_path, ec);
    input.package_size = ec ? 0 : static_cast<uint64_t>(size);
    input.package_sha256 = Sha256Hex(source_path);
    input.expected_title_id = std::string(expected_title_id);
    input.active_game = active_game;
    input.pkg_parsed = true;
    input.entry_count = pkg.entry_count();
    input.header_content_id = pkg.content_id();
    input.sfo = pkg.sfo();
    const PackageResult pfs = pkg.LoadFiles();
    input.pfs_readable = pfs.ok();
    if (pfs.ok()) {
        input.file_count = pkg.file_count();
        input.payload_bytes = pkg.total_bytes();
    }
    input.extracted_bytes = pkg.extracted_bytes();
    return BuildUnknownDlcDiagnostics(input);
}

} // namespace aln
