#include "dlc_catalog.h"

#include <algorithm>
#include <array>

namespace aln {
namespace {

constexpr std::array<DlcProfile, kDlcCatalogCount> kDlcCatalog = {{
    {"ALIENATION Weapons Supply Pack", kDlcTitleId, "EP9000-CUSA00062_00-ANALLWEAPONS0001", "ANALLWEAPONS0001", kDlcRequiredVersion},
    {"ALIENATION Lava Bullet Colour", kDlcTitleId, "EP9000-CUSA00062_00-ANBULLETCOLOR001", "ANBULLETCOLOR001", kDlcRequiredVersion},
    {"ALIENATION Amaranth Bullet Colour", kDlcTitleId, "EP9000-CUSA00062_00-ANBULLETCOLOR002", "ANBULLETCOLOR002", kDlcRequiredVersion},
    {"ALIENATION Topaz Bullet Colour", kDlcTitleId, "EP9000-CUSA00062_00-ANBULLETCOLOR003", "ANBULLETCOLOR003", kDlcRequiredVersion},
    {"ALIENATION Bullet Colours Pack", kDlcTitleId, "EP9000-CUSA00062_00-ANBULLETCOLORPKG", "ANBULLETCOLORPKG", kDlcRequiredVersion},
    {"ALIENATION Conquerors Pack", kDlcTitleId, "EP9000-CUSA00062_00-CONQUERORSPACK00", "CONQUERORSPACK00", kDlcRequiredVersion},
    {"ALIENATION The Devastator", kDlcTitleId, "EP9000-CUSA00062_00-ANLASERGUN000001", "ANLASERGUN000001", kDlcRequiredVersion},
    {"ALIENATION BioSpecialist Veteran Hero", kDlcTitleId, "EP9000-CUSA00062_00-ANLEVEL15HEALER1", "ANLEVEL15HEALER1", kDlcRequiredVersion},
    {"ALIENATION Saboteur Veteran Hero", kDlcTitleId, "EP9000-CUSA00062_00-ANLEVEL15NINJA01", "ANLEVEL15NINJA01", kDlcRequiredVersion},
    {"ALIENATION Tank Veteran Hero", kDlcTitleId, "EP9000-CUSA00062_00-ANLEVEL15TANK001", "ANLEVEL15TANK001", kDlcRequiredVersion},
    {"ALIENATION The Collapser", kDlcTitleId, "EP9000-CUSA00062_00-ANSPHEREGUN00001", "ANSPHEREGUN00001", kDlcRequiredVersion},
    {"ALIENATION Veteran Heroes Pack", kDlcTitleId, "EP9000-CUSA00062_00-ANSTARTLEVEL0015", "ANSTARTLEVEL0015", kDlcRequiredVersion},
    {"ALIENATION Black Armour Paint Colour", kDlcTitleId, "EP9000-CUSA00062_00-ANSUITPAINT00001", "ANSUITPAINT00001", kDlcRequiredVersion},
    {"ALIENATION Gold Armour Paint Colour", kDlcTitleId, "EP9000-CUSA00062_00-ANSUITPAINT00002", "ANSUITPAINT00002", kDlcRequiredVersion},
    {"ALIENATION Chrome Armour Paint Colour", kDlcTitleId, "EP9000-CUSA00062_00-ANSUITPAINT00003", "ANSUITPAINT00003", kDlcRequiredVersion},
    {"ALIENATION Armour Paint Pack", kDlcTitleId, "EP9000-CUSA00062_00-ANSUITPAINTPKG01", "ANSUITPAINTPKG01", kDlcRequiredVersion},
    {"ALIENATION Survivors Pack", kDlcTitleId, "EP9000-CUSA00062_00-SURVIVORSPACK000", "SURVIVORSPACK000", kDlcRequiredVersion},
    {"ALIENATION Vortex Grenade", kDlcTitleId, "EP9000-CUSA00062_00-ANVORTEXGRENADE1", "ANVORTEXGRENADE1", kDlcRequiredVersion},
    {"ALIENATION Primary Weapon Hack", kDlcTitleId, "EP9000-CUSA00062_00-ANWEAPONHACK0001", "ANWEAPONHACK0001", kDlcRequiredVersion},
}};

} // namespace

std::span<const DlcProfile> DlcCatalog() {
    return kDlcCatalog;
}

const DlcProfile* FindDlcByContentId(std::string_view content_id) {
    for (const DlcProfile& profile : kDlcCatalog) {
        if (content_id == profile.content_id) {
            return &profile;
        }
    }
    return nullptr;
}

const DlcProfile* FindDlcByLabel(std::string_view title_id, std::string_view label) {
    for (const DlcProfile& profile : kDlcCatalog) {
        if (title_id == profile.title_id && label == profile.label) {
            return &profile;
        }
    }
    return nullptr;
}

bool IsSafeTitleId(std::string_view title_id) {
    return title_id.size() == 9 && title_id.substr(0, 4) == "CUSA" &&
           std::all_of(title_id.begin() + 4, title_id.end(), [](unsigned char c) { return c >= '0' && c <= '9'; });
}

bool IsSafeEntitlementLabel(std::string_view label) {
    return label.size() == 16 && std::all_of(label.begin(), label.end(), [](unsigned char c) {
               return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
           });
}

bool TitleHasCatalogDlc(std::string_view title_id) {
    return title_id == kDlcTitleId;
}

bool BuildSupportsDlc(std::string_view title_id, std::string_view version) {
    return title_id == kDlcTitleId && version == kDlcRequiredVersion;
}

std::string_view ExpectedDlcContentPrefix(std::string_view title_id) {
    return title_id == kDlcTitleId ? std::string_view(kDlcContentPrefix) : std::string_view();
}

} // namespace aln
