#pragma once

#include <cstddef>
#include <span>
#include <string_view>

namespace aln {

struct DlcProfile {
    const char* friendly_name;
    const char* title_id;
    const char* content_id;
    const char* label;
    const char* minimum_version;
    // A bundle is its own store entitlement; the game never asks for its label, only for the add-ons it contains,
    // which come as packages of their own.
    bool bundle;
};

inline constexpr size_t kDlcCatalogCount = 21;
inline constexpr size_t kDlcBundleCount = 3;
inline constexpr size_t kDlcAddonCount = kDlcCatalogCount - kDlcBundleCount;
inline constexpr char kDlcTitleId[] = "CUSA00062";
inline constexpr char kDlcContentPrefix[] = "EP9000-CUSA00062_00-";
inline constexpr char kDlcRequiredVersion[] = "1.06";

std::span<const DlcProfile> DlcCatalog();
const DlcProfile* FindDlcByContentId(std::string_view content_id);
const DlcProfile* FindDlcByLabel(std::string_view title_id, std::string_view label);
bool IsDlcBundle(std::string_view content_id);
bool IsSafeTitleId(std::string_view title_id);
bool IsSafeEntitlementLabel(std::string_view label);
bool TitleHasCatalogDlc(std::string_view title_id);
bool BuildSupportsDlc(std::string_view title_id, std::string_view version);
std::string_view ExpectedDlcContentPrefix(std::string_view title_id);

} // namespace aln
