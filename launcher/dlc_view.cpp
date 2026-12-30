#include "dlc_view.h"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <unordered_set>

#include "addon_install.h"
#include "utf8.h"

namespace aln {
namespace {

std::string LowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string PluralPackages(size_t count) {
    return std::to_string(count) + (count == 1 ? " DLC package" : " DLC packages");
}

} // namespace

const char* DlcRowView::StateLabel() const {
    switch (state) {
    case DlcItemState::kInstalled: return "Installed";
    case DlcItemState::kNotInstalled: return "Not installed";
    case DlcItemState::kInactive: return "Inactive";
    case DlcItemState::kNotUsed: return "Not used";
    }
    return "";
}

std::string DlcDisplayName(std::string_view friendly_name) {
    constexpr std::string_view kPrefix = "ALIENATION ";
    if (friendly_name.size() > kPrefix.size() &&
        std::equal(kPrefix.begin(), kPrefix.end(), friendly_name.begin(),
                   [](char a, char b) { return std::toupper(static_cast<unsigned char>(b)) == a; })) {
        friendly_name.remove_prefix(kPrefix.size());
    }
    while (!friendly_name.empty() && friendly_name.front() == ' ') {
        friendly_name.remove_prefix(1);
    }
    return std::string(friendly_name);
}

bool IsDlcInstalledOnDisk(DlcItemState state) {
    return state != DlcItemState::kNotInstalled;
}

void SortDlcRowsForDisplay(std::vector<DlcRowView>& rows) {
    std::stable_sort(rows.begin(), rows.end(), [](const DlcRowView& a, const DlcRowView& b) {
        const bool a_installed = IsDlcInstalledOnDisk(a.state);
        const bool b_installed = IsDlcInstalledOnDisk(b.state);
        if (a_installed != b_installed) {
            return a_installed;
        }
        const std::string la = LowerAscii(a.display_name);
        const std::string lb = LowerAscii(b.display_name);
        if (la != lb) {
            return la < lb;
        }
        if (a.display_name != b.display_name) {
            return a.display_name < b.display_name;
        }
        const std::string_view ka = a.profile ? a.profile->label : "";
        const std::string_view kb = b.profile ? b.profile->label : "";
        return ka < kb;
    });
}

DlcPageView BuildDlcPageView(GameFileState files, const GameBuild* build, const GameRoots& roots) {
    DlcPageView view;
    view.card_title = "DLC";

    const std::vector<Addon> installed = InstalledAddons(roots, kDlcTitleId);
    std::unordered_set<std::string> present_content_ids;
    for (const Addon& addon : installed) {
        if (const DlcProfile* profile = FindDlcByContentId(addon.content_id);
            profile && addon.label == profile->label) {
            present_content_ids.insert(addon.content_id);
        }
    }

    const bool ready = files == GameFileState::kValid && build != nullptr;
    const bool active = ready && BuildSupportsDlc(build->title_id, build->version);
    view.active_in_runtime = active;
    view.can_install = active;

    const auto catalog = DlcCatalog();
    view.total_count = kDlcAddonCount;
    view.rows.reserve(catalog.size());
    for (const DlcProfile& profile : catalog) {
        const bool present = present_content_ids.contains(profile.content_id);
        if (profile.bundle) {
            // Only a bundle folder left by an earlier build is shown, so it can be removed.
            if (present) {
                ++view.unused_count;
                view.rows.push_back({&profile, DlcDisplayName(profile.friendly_name), DlcItemState::kNotUsed});
            }
            continue;
        }
        if (present) {
            ++view.installed_count;
        }
        DlcItemState state = DlcItemState::kNotInstalled;
        if (present) {
            state = active ? DlcItemState::kInstalled : DlcItemState::kInactive;
        }
        view.rows.push_back({&profile, DlcDisplayName(profile.friendly_name), state});
    }

    SortDlcRowsForDisplay(view.rows);

    if (!ready) {
        view.status = DlcCardStatus::kAttention;
        view.card_detail = "Install a supported game first";
        view.disabled_reason = "Install a supported game on the Play page before installing DLC.";
    } else if (std::string_view(build->title_id) == kDlcTitleId && !active) {
        view.status = DlcCardStatus::kAttention;
        view.card_detail = "DLC requires game update 1.06";
        view.disabled_reason =
            "DLC requires game update 1.06. Install update 1.06 on the Play page to install or activate European DLC.";
    } else if (!active) {
        view.status = DlcCardStatus::kAttention;
        view.card_detail = "DLC requires CUSA00062 1.06";
        view.disabled_reason = "European CUSA00062 DLC is not available for " + std::string(build->label) + ".";
    } else {
        view.status = DlcCardStatus::kReady;
        view.card_detail = std::to_string(view.installed_count) + " of " + std::to_string(view.total_count) + " installed";
    }

    return view;
}

std::vector<std::string> FormatDlcStartupLog(const std::vector<DlcStartupLogEntry>& entries,
                                             std::string_view summary_note) {
    struct Item {
        std::string name;
        std::string label;
    };
    std::unordered_set<std::string> seen_labels;
    std::vector<Item> active_items;
    std::vector<Item> inactive_items;
    for (const DlcStartupLogEntry& entry : entries) {
        if (entry.label.empty() || !seen_labels.insert(entry.label).second) {
            continue;
        }
        std::string compact = DlcDisplayName(entry.friendly_name);
        if (compact.empty()) {
            compact = entry.label;
        }
        (entry.active ? active_items : inactive_items).push_back({std::move(compact), entry.label});
    }

    const auto by_name = [](const Item& a, const Item& b) {
        const std::string la = LowerAscii(a.name);
        const std::string lb = LowerAscii(b.name);
        if (la != lb) {
            return la < lb;
        }
        if (a.name != b.name) {
            return a.name < b.name;
        }
        return a.label < b.label;
    };
    std::sort(active_items.begin(), active_items.end(), by_name);
    std::sort(inactive_items.begin(), inactive_items.end(), by_name);

    const size_t total = active_items.size() + inactive_items.size();
    std::vector<std::string> lines;
    std::string summary =
        "DLC: " + std::to_string(total) + " installed, " + std::to_string(active_items.size()) + " active";
    if (!summary_note.empty()) {
        summary += ' ';
        summary.append(summary_note);
    }
    lines.push_back(std::move(summary));

    const auto append_group = [&](const std::vector<Item>& group, const char* state_word) {
        const size_t shown = std::min(group.size(), kDlcStartupLogDetailLimit);
        for (size_t i = 0; i < shown; ++i) {
            lines.push_back("DLC " + std::string(state_word) + " [" + std::to_string(i + 1) + "/" +
                            std::to_string(group.size()) + "]: " + group[i].name + " [" + group[i].label + "]");
        }
        if (group.size() > kDlcStartupLogDetailLimit) {
            const size_t omitted = group.size() - kDlcStartupLogDetailLimit;
            lines.push_back("DLC: " + std::to_string(omitted) + " additional " + state_word +
                            (omitted == 1 ? " add-on not listed" : " add-ons not listed"));
        }
    };
    append_group(active_items, "active");
    append_group(inactive_items, "inactive");
    return lines;
}

DlcFeedback FormatDlcSingleFeedback(const InstallResult& result) {
    const std::string raw_name = result.detail.empty() ? result.recognition : result.detail;
    const std::string name = raw_name.empty() ? "DLC" : DlcDisplayName(raw_name);
    if (result.status == InstallStatus::kUpToDate) {
        return {name + " is already installed", false};
    }
    if (result.ok()) {
        return {"Installed " + name, false};
    }
    if (result.dlc_bundle) {
        return {DlcDisplayName(result.detail) + " is a bundle: install the add-ons it contains", true};
    }
    if (result.status == InstallStatus::kUnsupportedDlc) {
        return {"DLC not supported yet, see log", true};
    }
    if (result.status == InstallStatus::kWrongGame) {
        return {"Not a supported DLC package, see log", true};
    }
    if (result.status == InstallStatus::kCancelled) {
        return {"DLC installation cancelled", true};
    }
    return {"Could not install DLC, see log", true};
}

DlcFeedback FormatDlcBatchFeedback(const DlcBatchResult& batch) {
    if (batch.total == 0) {
        return {"No .pkg files found in the selected folder.", true};
    }
    const bool has_issues = batch.unknown > 0 || batch.failed > 0 || batch.fatal_storage_error;
    if (!batch.cancelled && !has_issues && batch.bundles == 0) {
        if (batch.installed > 0 && batch.already_installed == 0) {
            return {"Installed " + PluralPackages(batch.installed), false};
        }
        if (batch.installed == 0 && batch.already_installed > 0) {
            return {"All " + PluralPackages(batch.already_installed) + " already installed", false};
        }
    }

    std::vector<std::string> parts;
    if (batch.installed > 0) {
        parts.push_back("Installed " + std::to_string(batch.installed));
    }
    if (batch.already_installed > 0) {
        parts.push_back("already installed " + std::to_string(batch.already_installed));
    }
    if (batch.unknown > 0) {
        parts.push_back(std::to_string(batch.unknown) + " unsupported");
    }
    if (batch.failed > 0) {
        parts.push_back(std::to_string(batch.failed) + " failed");
    }
    if (batch.bundles > 0) {
        parts.push_back(std::to_string(batch.bundles) + (batch.bundles == 1 ? " bundle" : " bundles") +
                        " skipped (install the add-ons they contain)");
    }

    std::string text;
    if (batch.cancelled) {
        text = parts.empty() ? "DLC installation cancelled" : "Cancelled: ";
    }
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            text += ", ";
        }
        text += parts[i];
    }
    if (batch.fatal_storage_error && !batch.fatal_detail.empty()) {
        text += text.empty() ? batch.fatal_detail : " (" + batch.fatal_detail + ")";
    } else if (has_issues) {
        text += ", see log";
    }
    return {text, has_issues || batch.cancelled};
}

DlcFeedback FormatDlcRemoveFeedback(const AddonRemoveResult& result) {
    const std::string name = result.display_name.empty() ? result.label : result.display_name;
    if (result.ok()) {
        return {"Removed " + name + (result.kept.empty() ? "" : ", other files kept in " + Utf8(result.kept.filename())), false};
    }
    if (result.status == AddonRemoveStatus::kGameRunning) {
        return {"Close the game before removing DLC.", true};
    }
    return {"Could not remove " + name + ", see log", true};
}

DlcFeedback FormatDlcRemoveAllFeedback(const AddonRemoveAllResult& result) {
    if (result.blocked_by_game) {
        return {"Close the game before removing DLC.", true};
    }
    if (result.failed == 0) {
        if (result.removed == 0) {
            return {};
        }
        return {"Removed " + PluralPackages(result.removed) + (result.kept ? ", other files kept, see log" : ""), false};
    }
    if (result.removed == 0) {
        return {"Could not remove " + std::to_string(result.failed) + " DLC, see log", true};
    }
    return {"Removed " + std::to_string(result.removed) + " DLC, could not remove " +
                std::to_string(result.failed) + ", see log",
            true};
}

} // namespace aln
