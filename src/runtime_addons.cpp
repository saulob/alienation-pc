#include "addon_install.h"
#include "dlc_catalog.h"
#include "dlc_view.h"
#include "runtime.h"
#include "utf8.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

void PrintLines(const std::vector<std::string>& lines) {
    for (const std::string& line : lines) {
        std::puts(line.c_str());
    }
}

} // namespace

extern "C" void runtime_content_load_addons(const char* app0) {
    try {
        if (!app0 || !*app0) {
            return;
        }
        const auto path = aln::PathFromUtf8(app0);
        std::ifstream in(path / "sce_sys" / "param.sfo", std::ios::binary);
        const std::string sfo{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        const std::string title = aln::SfoString(sfo, "TITLE_ID");
        const aln::GameCheck identity = aln::CheckSfoIdentity(sfo);
        if (identity.state != aln::GameFileState::kValid || !identity.build) {
            std::puts("DLC: 0 installed, 0 active");
            return;
        }
        const aln::GameRoots roots = aln::AddonRootsForApp0(path);
        if (!aln::BuildSupportsDlc(title, identity.build->version)) {
            if (aln::TitleHasCatalogDlc(title)) {
                const std::vector<aln::Addon> addons = aln::InstalledAddons(roots, title);
                std::vector<aln::DlcStartupLogEntry> entries;
                entries.reserve(addons.size());
                for (const aln::Addon& addon : addons) {
                    entries.push_back({addon.friendly_name, addon.label, false});
                }
                const std::string note =
                    "(requires " + std::string(aln::kDlcTitleId) + " " + aln::kDlcRequiredVersion + ")";
                PrintLines(aln::FormatDlcStartupLog(entries, note));
            } else {
                std::puts("DLC: 0 installed, 0 active");
            }
            return;
        }
        std::vector<std::string> diagnostics;
        const std::vector<aln::Addon> addons = aln::InstalledAddons(roots, title, &diagnostics);
        std::vector<aln::DlcStartupLogEntry> entries;
        entries.reserve(addons.size());
        for (const aln::Addon& addon : addons) {
            if (aln::IsDlcBundle(addon.content_id)) {
                entries.push_back({addon.friendly_name, addon.label, false});
                continue;
            }
            const bool active = runtime_content_addon(addon.label.c_str(), aln::Utf8(addon.directory).c_str()) == 0;
            if (!active) {
                std::fprintf(stderr, "DLC: skipped unregistrable add-on %s\n", addon.label.c_str());
            }
            entries.push_back({addon.friendly_name, addon.label, active});
        }
        for (const std::string& line : diagnostics) {
            std::printf("DLC: %s\n", line.c_str());
        }
        PrintLines(aln::FormatDlcStartupLog(entries));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "DLC: cannot load add-ons: %s\n", e.what());
    }
}
