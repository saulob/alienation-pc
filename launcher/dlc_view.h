#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "dlc_catalog.h"
#include "game_files.h"

namespace aln {

struct DlcBatchResult;
struct InstallResult;
struct AddonRemoveResult;
struct AddonRemoveAllResult;

enum class DlcCardStatus { kReady, kAttention };
// kNotUsed: a bundle's own folder, which the game never asks for.
enum class DlcItemState { kInstalled, kNotInstalled, kInactive, kNotUsed };

struct DlcRowView {
    const DlcProfile* profile = nullptr;
    std::string display_name;
    DlcItemState state = DlcItemState::kNotInstalled;

    const char* StateLabel() const;
    bool IsInstalledOnDisk() const { return state != DlcItemState::kNotInstalled; }
    bool CanRemove() const { return IsInstalledOnDisk(); }
};

struct DlcPageView {
    DlcCardStatus status = DlcCardStatus::kAttention;
    std::string card_title;
    std::string card_detail;
    bool can_install = false;
    bool active_in_runtime = false;
    std::string disabled_reason;
    size_t installed_count = 0;
    size_t unused_count = 0;
    size_t total_count = kDlcAddonCount;
    std::vector<DlcRowView> rows;

    bool CanRemoveAll() const { return installed_count + unused_count > 0; }
};

struct DlcFeedback {
    std::string text;
    bool is_error = false;
    bool empty() const { return text.empty(); }
};

inline constexpr size_t kDlcStartupLogDetailLimit = 32;

struct DlcStartupLogEntry {
    std::string friendly_name;
    std::string label;
    bool active = false;
};

std::string DlcDisplayName(std::string_view friendly_name);
bool IsDlcInstalledOnDisk(DlcItemState state);
void SortDlcRowsForDisplay(std::vector<DlcRowView>& rows);
DlcPageView BuildDlcPageView(GameFileState files, const GameBuild* build, const GameRoots& roots);
std::vector<std::string> FormatDlcStartupLog(const std::vector<DlcStartupLogEntry>& entries,
                                             std::string_view summary_note = {});

DlcFeedback FormatDlcSingleFeedback(const InstallResult& result);
DlcFeedback FormatDlcBatchFeedback(const DlcBatchResult& batch);
DlcFeedback FormatDlcRemoveFeedback(const AddonRemoveResult& result);
DlcFeedback FormatDlcRemoveAllFeedback(const AddonRemoveAllResult& result);

} // namespace aln
