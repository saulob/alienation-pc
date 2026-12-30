#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "dlc_catalog.h"
#include "dlc_diagnostics.h"
#include "game_install.h"

namespace aln {

inline constexpr size_t kMaxInstalledAddons = 256;

struct Addon {
    std::string content_id;
    std::string label;
    std::string title;
    std::string friendly_name;
    std::filesystem::path directory;
};

struct DlcBatchHooks {
    std::function<void(size_t index, size_t total, const std::string& item_name)> on_item;
    std::function<bool(uint64_t done, uint64_t total)> progress;
    std::function<bool()> is_cancelled;
};

struct DlcBatchResult {
    size_t total = 0;
    size_t installed = 0;
    size_t already_installed = 0;
    size_t unknown = 0;
    size_t failed = 0;
    size_t bundles = 0;
    bool cancelled = false;
    bool fatal_storage_error = false;
    std::string fatal_detail;
    std::vector<std::string> log_lines;
    std::vector<std::vector<std::string>> diagnostics;
};

// game/addcont/<TITLE_ID>
std::filesystem::path AddonRoot(const GameRoots& roots, std::string_view title_id);
GameRoots AddonRootsForApp0(const std::filesystem::path& app0);

// Room for an extracted add-on of `extracted_bytes` (at most 256 MiB) plus a 16 MiB margin.
bool AddonFitsFreeSpace(uint64_t available, uint64_t extracted_bytes);
bool AddonIdentity(const std::string& sfo, std::string_view title_id, Addon& addon);
bool CatalogAddonIdentity(const std::string& sfo, std::string_view title_id, Addon& addon);

std::vector<Addon> InstalledAddons(const GameRoots& roots, std::string_view title_id,
                                   std::vector<std::string>* diagnostics = nullptr);

std::string CleanupAddonStaging(const std::filesystem::path& directory);

InstallResult InstallAddon(const std::filesystem::path& source, const GameRoots& roots, std::string_view title_id,
                           const InstallHooks& hooks = {}, const ActiveGameContext& active_game = {},
                           std::string_view source_type = "single package");

std::vector<std::filesystem::path> DiscoverDlcPackages(const std::filesystem::path& folder);

DlcBatchResult InstallAddonsFromFolder(const std::filesystem::path& folder, const GameRoots& roots,
                                       std::string_view title_id, const DlcBatchHooks& hooks = {},
                                       const ActiveGameContext& active_game = {});

std::string FormatDlcBatchSummary(const DlcBatchResult& batch);
InstallMessage DescribeAddonInstall(const InstallResult& result);

enum class AddonRemoveStatus {
    kRemoved,
    kNotInstalled,
    kUnknownCatalog,
    kUnsafeOrInvalid,
    kGameRunning,
    kRemoveFailed,
};

struct AddonRemoveOptions {
    PrivateFacts scrub_facts;
    bool game_running = false;
};

struct AddonRemoveResult {
    AddonRemoveStatus status = AddonRemoveStatus::kRemoved;
    std::string display_name;
    std::string label;
    std::string detail;
    std::filesystem::path kept; // where files that were not the package's went, empty without any
    bool ok() const { return status == AddonRemoveStatus::kRemoved; }
};

struct AddonRemoveAllResult {
    size_t removed = 0;
    size_t failed = 0;
    size_t kept = 0; // removed add-ons whose folder held files that were not the package's
    bool blocked_by_game = false;
    std::string detail;
    std::vector<std::string> log_lines;
    bool ok() const { return !blocked_by_game && failed == 0; }
};

AddonRemoveResult RemoveAddon(const GameRoots& roots, std::string_view title_id, std::string_view label,
                              const AddonRemoveOptions& options = {});

AddonRemoveAllResult RemoveAllAddons(const GameRoots& roots, std::string_view title_id,
                                     const AddonRemoveOptions& options = {});

std::string FormatDlcRemoveAllSummary(const AddonRemoveAllResult& result);

} // namespace aln
