#include "addon_install.h"
#include "dlc_catalog.h"
#include "dlc_diagnostics.h"
#include "dlc_view.h"
#include "localization/ui_text.h"
#include "options.h"
#include "page_icons.h"
#include "pkg_extract.h"
#include "runtime.h"
#include "utf8.h"

#include <algorithm>
#include <tuple>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <io.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winioctl.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace aln;

namespace {

std::vector<std::string> registered_addons;
std::set<std::string> refused_addon_labels;
int checks = 0;
int failures = 0;

#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            ++failures;                                                                                                \
            std::cout << "FAIL " << __LINE__ << ": " << #c << '\n';                                                    \
        }                                                                                                              \
    } while (0)

#define CHECK_MSG(c, msg)                                                                                              \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            ++failures;                                                                                                \
            std::cout << "FAIL " << __LINE__ << ": " << (msg) << '\n';                                                 \
        }                                                                                                              \
    } while (0)

void Append16(std::string& out, uint16_t v) { out.append(reinterpret_cast<const char*>(&v), 2); }
void Append32(std::string& out, uint32_t v) { out.append(reinterpret_cast<const char*>(&v), 4); }
void AppendBe32(std::string& out, uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        out.push_back(char(v >> shift));
    }
}

std::string Sfo(const std::map<std::string, std::string>& fields) {
    std::string keys, values, index;
    for (const auto& [key, value] : fields) {
        Append16(index, uint16_t(keys.size()));
        Append16(index, 0x0204);
        Append32(index, uint32_t(value.size() + 1));
        Append32(index, uint32_t(value.size() + 1));
        Append32(index, uint32_t(values.size()));
        keys += key + '\0';
        values += value + '\0';
    }
    std::string out("\0PSF", 4);
    Append32(out, 0x101u);
    Append32(out, uint32_t(20 + index.size()));
    Append32(out, uint32_t(20 + index.size() + keys.size()));
    Append32(out, uint32_t(fields.size()));
    return out + index + keys + values;
}

fs::path g_isolated_scratch;

fs::path NormalizeTestPath(const fs::path& path) {
    std::error_code ec;
    const fs::path resolved = fs::weakly_canonical(path, ec);
    return (ec ? path : resolved).lexically_normal();
}

bool HasForbiddenSegment(const fs::path& path) {
    for (const fs::path& part : path) {
        std::string name = Utf8(part);
        for (char& ch : name) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (name == ".git" || name == ".claude") {
            return true;
        }
    }
    return false;
}

void AssertIsolatedPath(const fs::path& path) {
    if (path.empty() || !path.is_absolute() || HasForbiddenSegment(path)) {
        std::cerr << "FATAL: unsafe test path rejected: " << Utf8(path) << '\n';
        std::exit(2);
    }
    const fs::path norm = NormalizeTestPath(path);
    const fs::path repo = NormalizeTestPath(fs::path(ALN_SOURCE_DIR));
    const fs::path rel_repo = norm.lexically_relative(repo);
    if (norm == repo || (!rel_repo.empty() && *rel_repo.begin() != "..") || HasForbiddenSegment(norm)) {
        std::cerr << "FATAL: test path targets repository: " << Utf8(path) << '\n';
        std::exit(2);
    }
    if (!g_isolated_scratch.empty()) {
        const fs::path rel = norm.lexically_relative(g_isolated_scratch);
        if (rel.empty() || *rel.begin() == "..") {
            std::cerr << "FATAL: test path escapes isolated scratch dir: " << Utf8(path) << '\n';
            std::exit(2);
        }
    }
}

void Write(const fs::path& path, const std::string& text) {
    AssertIsolatedPath(path);
    fs::create_directories(path.parent_path());
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << text;
}

std::string ReadFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

std::string ReadSource(const char* relative) {
    return ReadFile(fs::path(ALN_SOURCE_DIR) / relative);
}

void WriteSfoOnlyPackage(const fs::path& file, const std::string& header_content_id, const std::string& sfo) {
    std::string pkg(0x1000, '\0');
    const auto put32 = [&](size_t at, uint32_t value) {
        std::string be;
        AppendBe32(be, value);
        pkg.replace(at, 4, be);
    };
    const uint32_t sfo_offset = 0x1020;
    const uint32_t total = uint32_t(sfo_offset + sfo.size());
    put32(0x00, 0x7F434E54);
    put32(0x10, 1);
    put32(0x18, 0x1000);
    pkg.replace(0x40, std::min<size_t>(header_content_id.size(), 0x24), header_content_id.substr(0, 0x24));
    put32(0x434, total);
    std::string entry;
    AppendBe32(entry, 0x1000);
    entry.append(12, '\0');
    AppendBe32(entry, sfo_offset);
    AppendBe32(entry, uint32_t(sfo.size()));
    entry.append(8, '\0');
    Write(file, pkg + entry + sfo);
}

void PlaceValidInstalledAddon(const GameRoots& roots, const DlcProfile& profile) {
    const fs::path root = AddonRoot(roots, profile.title_id);
    AssertIsolatedPath(root);
    const fs::path dir = root / profile.label;
    const std::map<std::string, std::string> fields = {
        {"CATEGORY", "ac"},
        {"TITLE_ID", profile.title_id},
        {"CONTENT_ID", profile.content_id},
        {"TITLE", profile.friendly_name},
        {"VERSION", "01.00"},
    };
    Write(dir / "sce_sys" / "param.sfo", Sfo(fields));
    Write(dir / ".aln_addon", std::string(profile.content_id) + "\n");
}

std::string JoinLines(const std::vector<std::string>& lines) {
    std::string joined;
    for (const std::string& line : lines) {
        joined += line + '\n';
    }
    return joined;
}

const GameBuild* FindBuild(std::string_view folder) {
    for (const GameBuild& build : SupportedBuilds()) {
        if (folder == build.folder) {
            return &build;
        }
    }
    return nullptr;
}

#ifdef _WIN32
bool CreateJunction(const fs::path& link, const fs::path& target) {
    fs::create_directory(link);
    HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    struct {
        DWORD tag;
        WORD length, reserved, sub_offset, sub_length, print_offset, print_length;
        wchar_t text[2048];
    } data{};
    const std::wstring print = fs::absolute(target).wstring();
    const std::wstring sub = std::wstring(L"\\??\\") + print;
    data.tag = IO_REPARSE_TAG_MOUNT_POINT;
    data.sub_length = WORD(sub.size() * 2);
    data.print_offset = WORD((sub.size() + 1) * 2);
    data.print_length = WORD(print.size() * 2);
    std::memcpy(data.text, sub.c_str(), (sub.size() + 1) * 2);
    std::memcpy(reinterpret_cast<char*>(data.text) + data.print_offset, print.c_str(), (print.size() + 1) * 2);
    data.length = WORD(8 + data.print_offset + data.print_length + 2);
    DWORD done = 0;
    const bool ok =
        DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, DWORD(8 + data.length), nullptr, 0, &done, nullptr);
    CloseHandle(handle);
    return ok;
}
#endif

void TestCatalog() {
    constexpr std::array<const char*, 21> kExpectedOrder = {
        "ALIENATION Weapons Supply Pack",
        "ALIENATION Lava Bullet Colour",
        "ALIENATION Amaranth Bullet Colour",
        "ALIENATION Topaz Bullet Colour",
        "ALIENATION Bullet Colours Pack",
        "ALIENATION Conquerors Pack",
        "ALIENATION The Devastator",
        "ALIENATION BioSpecialist Veteran Hero",
        "ALIENATION Saboteur Veteran Hero",
        "ALIENATION Tank Veteran Hero",
        "ALIENATION The Collapser",
        "ALIENATION Veteran Heroes Pack",
        "ALIENATION Black Armour Paint Colour",
        "ALIENATION Gold Armour Paint Colour",
        "ALIENATION Chrome Armour Paint Colour",
        "ALIENATION Armour Paint Pack",
        "ALIENATION Survivors Pack",
        "ALIENATION Vortex Grenade",
        "ALIENATION Primary Weapon Hack",
        "ALIENATION Commando Voice",
        "ALIENATION DLC Season Pass",
    };

    const auto catalog = DlcCatalog();
    CHECK(catalog.size() == 21);
    std::set<std::string> content_ids, labels, names;
    for (size_t i = 0; i < catalog.size(); ++i) {
        const DlcProfile& entry = catalog[i];
        CHECK(std::string(entry.friendly_name) == kExpectedOrder[i]);
        CHECK(std::string(entry.title_id) == "CUSA00062");
        CHECK(std::string(entry.minimum_version) == "1.06");
        CHECK(std::string_view(entry.content_id).starts_with("EP9000-CUSA00062_00-"));
        CHECK(std::string_view(entry.content_id).size() == 36);
        CHECK(std::string_view(entry.content_id).substr(20) == entry.label);
        CHECK(IsSafeEntitlementLabel(entry.label));
        CHECK(FindDlcByContentId(entry.content_id) == &entry);
        CHECK(FindDlcByLabel("CUSA00062", entry.label) == &entry);
        content_ids.insert(entry.content_id);
        labels.insert(entry.label);
        names.insert(entry.friendly_name);
    }
    CHECK(content_ids.size() == 21);
    CHECK(labels.size() == 21);
    CHECK(names.size() == 21);
    CHECK(BuildSupportsDlc("CUSA00062", "1.06"));
    CHECK(!BuildSupportsDlc("CUSA00062", "1.00"));
    CHECK(!BuildSupportsDlc("CUSA04430", "1.00"));
    CHECK(FindDlcByContentId("EP9000-CUSA00062_00-UNKNOWNDLC000001") == nullptr);
}

void TestIdentityAndDiagnostics(const fs::path& scratch) {
    const GameRoots roots{scratch / "diag" / "game" / "prepared", scratch / "diag" / "game" / "image"};
    const GameBuild* eu106 = FindBuild("CUSA00062-1.06");
    CHECK(eu106 != nullptr);

    PrivateFacts facts;
    facts.user_names = {"testplayer"};
    facts.profile_folders = {"/home/testplayer"};
    const ActiveGameContext ctx = ActiveGameContext::FromBuild(eu106, eu106->eboot_sha256, facts);

    const std::map<std::string, std::string> valid_fields = {
        {"CATEGORY", "ac"},
        {"TITLE_ID", "CUSA00062"},
        {"CONTENT_ID", "EP9000-CUSA00062_00-ANALLWEAPONS0001"},
        {"TITLE", "ALIENATION Weapons Supply Pack"},
        {"VERSION", "01.00"},
    };
    Addon addon;
    CHECK(AddonIdentity(Sfo(valid_fields), "CUSA00062", addon));
    CHECK(CatalogAddonIdentity(Sfo(valid_fields), "CUSA00062", addon));
    CHECK(addon.label == "ANALLWEAPONS0001");
    CHECK(addon.friendly_name == "ALIENATION Weapons Supply Pack");
    CHECK(!AddonIdentity(Sfo(valid_fields), "CUSA04430", addon));
    CHECK(!AddonIdentity(Sfo(valid_fields), "../escape", addon));

    for (const char* bad_id : {"EP9000-CUSA00062_00-../evil000000000", "EP9000-CUSA00062_00-ANALLWEAPONS000/",
                               "EP9000-CUSA00062_00-ANALLWEAPONS0001X"}) {
        auto bad = valid_fields;
        bad["CONTENT_ID"] = bad_id;
        CHECK(!AddonIdentity(Sfo(bad), "CUSA00062", addon));
    }

    // Wrong category rejected with diagnostics.
    {
        auto fields = valid_fields;
        fields["CATEGORY"] = "gp";
        const fs::path pkg = scratch / "diag-pkgs" / "wrong-cat.pkg";
        WriteSfoOnlyPackage(pkg, fields["CONTENT_ID"], Sfo(fields));
        const InstallResult res = InstallAddon(pkg, roots, "CUSA00062", {}, ctx);
        CHECK(!res.ok() && res.status == InstallStatus::kWrongGame);
        const std::string text = JoinLines(res.diagnostics);
        CHECK(text.find(kDlcDiagnosticsBegin) != std::string::npos);
        CHECK(text.find("CATEGORY is ac: no") != std::string::npos);
        CHECK(text.find("No DLC was installed") != std::string::npos);
        CHECK(text.find(kDlcDiagnosticsEnd) != std::string::npos);
    }

    // Wrong title rejected with diagnostics.
    {
        auto fields = valid_fields;
        fields["TITLE_ID"] = "CUSA04430";
        fields["CONTENT_ID"] = "HP9000-CUSA04430_00-ANALLWEAPONS0001";
        const fs::path pkg = scratch / "diag-pkgs" / "wrong-title.pkg";
        WriteSfoOnlyPackage(pkg, fields["CONTENT_ID"], Sfo(fields));
        const InstallResult res = InstallAddon(pkg, roots, "CUSA00062", {}, ctx);
        CHECK(!res.ok() && res.status == InstallStatus::kUnsupportedDlc);
        const std::string text = JoinLines(res.diagnostics);
        CHECK(text.find("TITLE_ID matches: no") != std::string::npos);
        CHECK(text.find("No DLC was installed") != std::string::npos);
    }

    // Wrong publisher rejected with diagnostics.
    {
        auto fields = valid_fields;
        fields["CONTENT_ID"] = "UP9999-CUSA00062_00-ANALLWEAPONS0001";
        const fs::path pkg = scratch / "diag-pkgs" / "wrong-pub.pkg";
        WriteSfoOnlyPackage(pkg, fields["CONTENT_ID"], Sfo(fields));
        const InstallResult res = InstallAddon(pkg, roots, "CUSA00062", {}, ctx);
        CHECK(!res.ok() && res.status == InstallStatus::kUnsupportedDlc);
        const std::string text = JoinLines(res.diagnostics);
        CHECK(text.find("CONTENT_ID prefix matches: no") != std::string::npos);
        CHECK(text.find("CONTENT_ID/label cataloged: no") != std::string::npos);
    }

    // Unknown label / unknown CONTENT_ID rejected with full diagnostics + scrubbing.
    {
        auto fields = valid_fields;
        fields["CONTENT_ID"] = "EP9000-CUSA00062_00-ANFUTUREDLC00001";
        fields["TITLE"] = "ALIENATION Future Pack";
        fields["FORMAT"] = "obs";
        const fs::path pkg = scratch / "diag-pkgs" / "unknown-label.PKG";
        WriteSfoOnlyPackage(pkg, fields["CONTENT_ID"], Sfo(fields));
        const InstallResult res = InstallAddon(pkg, roots, "CUSA00062", {}, ctx);
        CHECK(!res.ok() && res.status == InstallStatus::kUnsupportedDlc);
        CHECK(DescribeAddonInstall(res).title == "DLC not supported yet");
        const std::string text = JoinLines(res.diagnostics);
        CHECK(text.find(kDlcDiagnosticsBegin) != std::string::npos);
        CHECK(text.find("Source filename: unknown-label.PKG") != std::string::npos);
        CHECK(text.find("Package SHA-256:") != std::string::npos);
        CHECK(text.find("TITLE_ID: CUSA00062") != std::string::npos);
        CHECK(text.find("active build label: CUSA00062 1.06") != std::string::npos);
        CHECK(text.find(eu106->eboot_sha256) != std::string::npos);
        CHECK(text.find("CONTENT_ID: EP9000-CUSA00062_00-ANFUTUREDLC00001") != std::string::npos);
        CHECK(text.find("entitlement/add-on label: ANFUTUREDLC00001") != std::string::npos);
        CHECK(text.find("FORMAT: obs") != std::string::npos);
        CHECK(text.find("CATEGORY is ac: yes") != std::string::npos);
        CHECK(text.find("TITLE_ID matches: yes") != std::string::npos);
        CHECK(text.find("CONTENT_ID prefix matches: yes") != std::string::npos);
        CHECK(text.find("entitlement label syntactically valid: yes") != std::string::npos);
        CHECK(text.find("CONTENT_ID/label cataloged: no") != std::string::npos);
        CHECK(text.find("No DLC was installed") != std::string::npos);
        CHECK(text.find(kDlcDiagnosticsEnd) != std::string::npos);
        CHECK(text.find("testplayer") == std::string::npos);
        CHECK(InstalledAddons(roots, "CUSA00062").empty());
    }

    // Corrupt PKG and non-PKG rejected.
    {
        const fs::path non_pkg = scratch / "diag-pkgs" / "not-a-pkg.pkg";
        Write(non_pkg, "plain text file");
        CHECK(InstallAddon(non_pkg, roots, "CUSA00062").status == InstallStatus::kNotPackage);

        const fs::path corrupt = scratch / "diag-pkgs" / "corrupt.pkg";
        std::string bad_hdr(0x1000, '\0');
        bad_hdr[0] = 0x7F;
        bad_hdr[1] = 'C';
        bad_hdr[2] = 'N';
        bad_hdr[3] = 'T';
        Write(corrupt, bad_hdr);
        CHECK(InstallAddon(corrupt, roots, "CUSA00062").status == InstallStatus::kNotPackage);
    }
}

void TestInstalledContractAndRuntime(const fs::path& scratch) {
    const GameRoots roots{scratch / "contract" / "game" / "prepared", scratch / "contract" / "game" / "image"};
    const auto catalog = DlcCatalog();

#ifdef _WIN32
    for (bool release_early : {true, false}) {
        const fs::path staged = scratch / (release_early ? ".install-retry" : ".install-pending");
        const fs::path locked = staged / "sce_sys" / "held.bin";
        Write(locked, "held");
        HANDLE held = CreateFileW(locked.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        std::thread release;
        if (release_early) {
            release = std::thread([held] {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                CloseHandle(held);
            });
        }
        const std::string note = CleanupAddonStaging(staged);
        if (release_early) {
            release.join();
            CHECK(note.empty());
            CHECK(!fs::exists(staged));
        } else {
            CHECK(note.find(Utf8(staged)) != std::string::npos);
            CHECK(fs::exists(locked));
            CloseHandle(held);
            CHECK(CleanupAddonStaging(staged).empty());
        }
    }
#endif

    CHECK(AddonRootsForApp0(roots.prepared / "CUSA00062-1.06").prepared ==
          AddonRootsForApp0(roots.prepared / "CUSA00062-1.06" / "").prepared);

    const fs::path root = AddonRoot(roots, "CUSA00062");
    const fs::path dir = root / catalog[0].label;
    const std::map<std::string, std::string> fields = {
        {"CATEGORY", "ac"},
        {"TITLE_ID", "CUSA00062"},
        {"CONTENT_ID", catalog[0].content_id},
        {"TITLE", catalog[0].friendly_name},
    };
    // Incomplete destination (no .aln_addon marker) must not appear Installed.
    Write(dir / "sce_sys" / "param.sfo", Sfo(fields));
    CHECK(InstalledAddons(roots, "CUSA00062").empty());

    // Valid completion marker activates discovery.
    Write(dir / ".aln_addon", std::string(catalog[0].content_id) + "\n");
    CHECK(InstalledAddons(roots, "CUSA00062").size() == 1);

    // Unknown installed folder is preserved (never deleted) and ignored by the 19-row catalog count.
    const fs::path unknown_dir = root / "ANUNLISTEDDLC001";
    Write(unknown_dir / "keep.txt", "preserve-me");

    // Runtime discovery respects CUSA00062 1.06 (official + complete package) and keeps 1.00 inactive.
    const fs::path app0 = roots.prepared / "CUSA00062-1.06";
    std::map<std::string, std::string> game = {
        {"CATEGORY", "gp"},
        {"TITLE_ID", "CUSA00062"},
        {"CONTENT_ID", "EP9000-CUSA00062_00-ALIENATIONGAMEEU"},
        {"APP_VER", "01.06"},
        {"VERSION", "01.00"},
    };
    Write(app0 / "sce_sys" / "param.sfo", Sfo(game));
    registered_addons.clear();
    runtime_content_load_addons(Utf8(app0 / "").c_str());
    CHECK(registered_addons.size() == 1 && registered_addons[0] == catalog[0].label);

    // Complete-package 1.06 alias activates DLC too.
    registered_addons.clear();
    game["CATEGORY"] = "gd";
    game["APP_VER"] = "01.00";
    game["VERSION"] = "01.06";
    Write(app0 / "sce_sys" / "param.sfo", Sfo(game));
    runtime_content_load_addons(Utf8(app0).c_str());
    CHECK(registered_addons.size() == 1);

    // CUSA00062 1.00 keeps files on disk and registers 0 in runtime.
    registered_addons.clear();
    game["VERSION"] = "01.00";
    game["APP_VER"] = "01.00";
    Write(app0 / "sce_sys" / "param.sfo", Sfo(game));
    runtime_content_load_addons(Utf8(app0).c_str());
    CHECK(registered_addons.empty());
    CHECK(fs::exists(dir / ".aln_addon"));
    CHECK(fs::exists(unknown_dir / "keep.txt"));

    // CUSA04430 1.00 registers 0 in runtime.
    registered_addons.clear();
    game["TITLE_ID"] = "CUSA04430";
    game["CONTENT_ID"] = "HP9000-CUSA04430_00-ALIENATIONGAMEKR";
    Write(app0 / "sce_sys" / "param.sfo", Sfo(game));
    runtime_content_load_addons(Utf8(app0).c_str());
    CHECK(registered_addons.empty());

#ifdef _WIN32
    const fs::path owner = scratch / "owner-games-junction";
    CHECK(CreateJunction(owner, scratch / "contract" / "game"));
    CHECK(InstalledAddons({owner / "prepared", {}}, "CUSA00062").size() == 1);
    CHECK(RemoveDirectoryW(owner.c_str()));

    const fs::path moved = scratch / "parked-addcont";
    const fs::path managed = root.parent_path();
    fs::rename(managed, moved);
    CHECK(CreateJunction(managed, moved));
    CHECK(InstalledAddons(roots, "CUSA00062").empty());
    CHECK(RemoveDirectoryW(managed.c_str()));
    fs::rename(moved, managed);
#endif

    // Wrong marker or mismatched directory name is not exposed.
    Write(dir / ".aln_addon", "wrong\n");
    CHECK(InstalledAddons(roots, "CUSA00062").empty());
    Write(dir / ".aln_addon", std::string(catalog[0].content_id) + "\n");
    fs::rename(dir, root / "WRONGDIRECTORY00");
    CHECK(InstalledAddons(roots, "CUSA00062").empty());
    fs::rename(root / "WRONGDIRECTORY00", dir);
    CHECK(InstalledAddons(roots, "CUSA04430").empty());

    // Already-installed package is idempotent (even on SFO-only package, detected before LoadFiles).
    const fs::path upper_pkg = scratch / "contract-pkgs" / "01_ALREADY.PKG";
    WriteSfoOnlyPackage(upper_pkg, catalog[0].content_id, Sfo(fields));
    CHECK(InstallAddon(upper_pkg, roots, "CUSA00062").status == InstallStatus::kUpToDate);
}

void TestBatchAndPageViews(const fs::path& scratch) {
    const GameRoots roots{scratch / "batch" / "game" / "prepared", scratch / "batch" / "game" / "image"};
    const auto catalog = DlcCatalog();
    const GameBuild* eu100 = FindBuild("CUSA00062-1.00");
    const GameBuild* eu106 = FindBuild("CUSA00062-1.06");
    const GameBuild* kr100 = FindBuild("CUSA04430-1.00");
    CHECK(eu100 && eu106 && kr100);

    // Every catalog entry in alphabetical order; the two bundles are shown only when a folder of theirs is on disk.
    constexpr std::array<const char*, 21> kAllNames = {
        "Amaranth Bullet Colour",
        "Armour Paint Pack",
        "BioSpecialist Veteran Hero",
        "Black Armour Paint Colour",
        "Bullet Colours Pack",
        "Chrome Armour Paint Colour",
        "Commando Voice",
        "Conquerors Pack",
        "DLC Season Pass",
        "Gold Armour Paint Colour",
        "Lava Bullet Colour",
        "Primary Weapon Hack",
        "Saboteur Veteran Hero",
        "Survivors Pack",
        "Tank Veteran Hero",
        "The Collapser",
        "The Devastator",
        "Topaz Bullet Colour",
        "Veteran Heroes Pack",
        "Vortex Grenade",
        "Weapons Supply Pack",
    };
    const auto profile_named = [&](std::string_view name) -> const DlcProfile* {
        for (const DlcProfile& profile : catalog) {
            if (DlcDisplayName(profile.friendly_name) == name) {
                return &profile;
            }
        }
        return nullptr;
    };
    CHECK(kDlcAddonCount == 18 && kDlcBundleCount == 3);
    for (const char* name : kAllNames) {
        const DlcProfile* profile = profile_named(name);
        CHECK(profile != nullptr);
        CHECK(profile && profile->bundle == (std::string_view(name) == "Conquerors Pack" ||
                                             std::string_view(name) == "Survivors Pack" ||
                                             std::string_view(name) == "DLC Season Pass"));
    }

    CHECK(DlcDisplayName("ALIENATION Weapons Supply Pack") == "Weapons Supply Pack");
    CHECK(DlcDisplayName("ALIENATION Lava Bullet Colour") == "Lava Bullet Colour");
    CHECK(DlcDisplayName("Vortex Grenade") == "Vortex Grenade");

    // No game installed -> actions disabled, clear message, the 18 add-ons in compact alphabetical rows.
    {
        const DlcPageView view = BuildDlcPageView(GameFileState::kMissing, nullptr, roots);
        CHECK(!view.can_install);
        CHECK(view.card_detail == "Install a supported game first");
        CHECK(view.rows.size() == kDlcAddonCount);
        size_t i = 0;
        for (const char* name : kAllNames) {
            if (profile_named(name)->bundle || i >= view.rows.size()) {
                continue;
            }
            CHECK(view.rows[i].display_name == name);
            CHECK(view.rows[i].display_name.find("ALIENATION") == std::string::npos);
            CHECK(view.rows[i].state == DlcItemState::kNotInstalled);
            ++i;
        }
    }

    // Rows on disk come first, each group alphabetical: add-ons in the expected state, bundle folders as Not used;
    // every add-on once, a bundle only when its folder exists.
    const auto check_grouped_order = [&](const DlcPageView& view, const std::set<std::string>& installed_ids,
                                         DlcItemState expected_installed_state) {
        std::vector<std::pair<std::string, DlcItemState>> on_disk;
        std::vector<std::string> missing;
        for (const char* name : kAllNames) {
            const DlcProfile* profile = profile_named(name);
            const bool present = installed_ids.contains(profile->content_id);
            if (present) {
                on_disk.emplace_back(name, profile->bundle ? DlcItemState::kNotUsed : expected_installed_state);
            } else if (!profile->bundle) {
                missing.emplace_back(name);
            }
        }
        CHECK(view.rows.size() == on_disk.size() + missing.size());
        if (view.rows.size() != on_disk.size() + missing.size()) {
            return;
        }
        std::set<std::string> seen_labels;
        for (size_t i = 0; i < on_disk.size(); ++i) {
            CHECK(view.rows[i].display_name == on_disk[i].first);
            CHECK(view.rows[i].state == on_disk[i].second);
            CHECK(view.rows[i].IsInstalledOnDisk() && view.rows[i].CanRemove());
            seen_labels.insert(view.rows[i].profile->label);
        }
        for (size_t i = 0; i < missing.size(); ++i) {
            const DlcRowView& row = view.rows[on_disk.size() + i];
            CHECK(row.display_name == missing[i]);
            CHECK(row.state == DlcItemState::kNotInstalled && !row.IsInstalledOnDisk() && !row.CanRemove());
            seen_labels.insert(row.profile->label);
        }
        CHECK(seen_labels.size() == view.rows.size());
    };

    // Bullet Colours Pack and a Conquerors Pack folder (a bundle, left by an earlier build): the add-on counts, the
    // bundle is shown Not used and stays removable.
    std::set<std::string> installed_ids;
    PlaceValidInstalledAddon(roots, catalog[4]); // Bullet Colours Pack
    PlaceValidInstalledAddon(roots, catalog[5]); // Conquerors Pack
    installed_ids.insert(catalog[4].content_id);
    installed_ids.insert(catalog[5].content_id);
    {
        const DlcPageView view = BuildDlcPageView(GameFileState::kValid, eu106, roots);
        CHECK(view.installed_count == 1 && view.unused_count == 1 && view.total_count == kDlcAddonCount);
        CHECK(view.card_detail == "1 of 18 installed");
        CHECK(view.CanRemoveAll());
        CHECK(view.rows.size() == 19 && view.rows[0].display_name == "Bullet Colours Pack" &&
              view.rows[0].state == DlcItemState::kInstalled);
        CHECK(view.rows.size() == 19 && view.rows[1].display_name == "Conquerors Pack" &&
              view.rows[1].state == DlcItemState::kNotUsed && std::string(view.rows[1].StateLabel()) == "Not used");
        CHECK(view.rows.size() == 19 && view.rows[2].display_name == "Amaranth Bullet Colour");
        check_grouped_order(view, installed_ids, DlcItemState::kInstalled);

        // Inactive (under CUSA00062 1.00) also groups first in alphabetical order ahead of Not installed.
        const DlcPageView inactive_view = BuildDlcPageView(GameFileState::kValid, eu100, roots);
        CHECK(inactive_view.installed_count == 1 && inactive_view.CanRemoveAll());
        check_grouped_order(inactive_view, installed_ids, DlcItemState::kInactive);
    }

    // The first 12 catalog entries on disk (Conquerors Pack among them): 11 add-ons installed.
    for (size_t i = 0; i < 12; ++i) {
        if (!installed_ids.contains(catalog[i].content_id)) {
            PlaceValidInstalledAddon(roots, catalog[i]);
            installed_ids.insert(catalog[i].content_id);
        }
    }
    {
        const DlcPageView view = BuildDlcPageView(GameFileState::kValid, eu106, roots);
        CHECK(view.can_install && view.active_in_runtime);
        CHECK(view.installed_count == 11 && view.unused_count == 1 && view.total_count == 18);
        CHECK(view.card_detail == "11 of 18 installed");
        check_grouped_order(view, installed_ids, DlcItemState::kInstalled);
    }

    // CUSA00062 1.00 keeps files on disk, shows them Inactive (grouped first), disables actions with 1.06 message.
    {
        const DlcPageView view = BuildDlcPageView(GameFileState::kValid, eu100, roots);
        CHECK(!view.can_install && !view.active_in_runtime);
        CHECK(view.card_detail == "DLC requires game update 1.06");
        CHECK(view.installed_count == 11);
        check_grouped_order(view, installed_ids, DlcItemState::kInactive);
    }

    // CUSA04430 1.00 disables European DLC actions.
    {
        const DlcPageView view = BuildDlcPageView(GameFileState::kValid, kr100, roots);
        CHECK(!view.can_install && !view.active_in_runtime);
    }

    // Every catalog folder on disk: all 18 add-ons installed, the 3 bundles Not used.
    for (size_t i = 12; i < catalog.size(); ++i) {
        PlaceValidInstalledAddon(roots, catalog[i]);
        installed_ids.insert(catalog[i].content_id);
    }
    {
        const DlcPageView view = BuildDlcPageView(GameFileState::kValid, eu106, roots);
        CHECK(view.installed_count == 18 && view.unused_count == 3 && view.total_count == 18);
        CHECK(view.card_detail == "18 of 18 installed");
        check_grouped_order(view, installed_ids, DlcItemState::kInstalled);
    }

    // Feedback formatters stay concise and omit zero-value clutter.
    {
        InstallResult single_ok;
        single_ok.status = InstallStatus::kInstalled;
        single_ok.detail = "ALIENATION Armour Paint Pack";
        const DlcFeedback fb_ok = FormatDlcSingleFeedback(single_ok);
        CHECK(fb_ok.text == "Installed Armour Paint Pack" && !fb_ok.is_error);

        InstallResult single_dup;
        single_dup.status = InstallStatus::kUpToDate;
        single_dup.detail = "ALIENATION Armour Paint Pack";
        const DlcFeedback fb_dup = FormatDlcSingleFeedback(single_dup);
        CHECK(fb_dup.text == "Armour Paint Pack is already installed" && !fb_dup.is_error);

        DlcBatchResult clean_batch;
        clean_batch.total = 19;
        clean_batch.installed = 19;
        const DlcFeedback fb_batch = FormatDlcBatchFeedback(clean_batch);
        CHECK(fb_batch.text == "Installed 19 DLC packages" && !fb_batch.is_error);
        CHECK(fb_batch.text.find("Unknown") == std::string::npos);
        CHECK(fb_batch.text.find("Failed") == std::string::npos);

        DlcBatchResult dup_batch;
        dup_batch.total = 19;
        dup_batch.already_installed = 19;
        const DlcFeedback fb_dup_batch = FormatDlcBatchFeedback(dup_batch);
        CHECK(fb_dup_batch.text == "All 19 DLC packages already installed" && !fb_dup_batch.is_error);

        AddonRemoveResult rm_ok;
        rm_ok.status = AddonRemoveStatus::kRemoved;
        rm_ok.display_name = "Armour Paint Pack";
        const DlcFeedback fb_rm = FormatDlcRemoveFeedback(rm_ok);
        CHECK(fb_rm.text == "Removed Armour Paint Pack" && !fb_rm.is_error);

        AddonRemoveAllResult rm_all_ok;
        rm_all_ok.removed = 19;
        const DlcFeedback fb_rm_all = FormatDlcRemoveAllFeedback(rm_all_ok);
        CHECK(fb_rm_all.text == "Removed 19 DLC packages" && !fb_rm_all.is_error);
        CHECK(fb_rm_all.text.find("Failed") == std::string::npos);

        AddonRemoveAllResult rm_all_fail;
        rm_all_fail.failed = 1;
        const DlcFeedback fb_rm_fail = FormatDlcRemoveAllFeedback(rm_all_fail);
        CHECK(fb_rm_fail.text == "Could not remove 1 DLC, see log" && fb_rm_fail.is_error);

        AddonRemoveAllResult rm_all_empty;
        CHECK(FormatDlcRemoveAllFeedback(rm_all_empty).empty());
    }

    // Batch discovery is non-recursive, accepts uppercase .PKG, and sorts deterministically.
    const fs::path folder = scratch / "batch-folder";
    const std::map<std::string, std::string> already_sfo = {
        {"CATEGORY", "ac"},
        {"TITLE_ID", "CUSA00062"},
        {"CONTENT_ID", catalog[0].content_id},
        {"TITLE", catalog[0].friendly_name},
    };
    const std::map<std::string, std::string> unknown_sfo = {
        {"CATEGORY", "ac"},
        {"TITLE_ID", "CUSA00062"},
        {"CONTENT_ID", "EP9000-CUSA00062_00-ANUNKNOWNDLC9999"},
        {"TITLE", "ALIENATION Unknown Pack"},
    };
    WriteSfoOnlyPackage(folder / "b_unknown.pkg", unknown_sfo.at("CONTENT_ID"), Sfo(unknown_sfo));
    WriteSfoOnlyPackage(folder / "A_ALREADY.PKG", catalog[0].content_id, Sfo(already_sfo));
    Write(folder / "c_corrupt.pkg", "not a valid pkg");
    Write(folder / "ignore.txt", "ignored");
    WriteSfoOnlyPackage(folder / "nested" / "sub.pkg", catalog[1].content_id, Sfo(already_sfo));

    const std::vector<fs::path> discovered = DiscoverDlcPackages(folder);
    CHECK(discovered.size() == 3);
    if (discovered.size() == 3) {
        CHECK(Utf8(discovered[0].filename()) == "A_ALREADY.PKG");
        CHECK(Utf8(discovered[1].filename()) == "b_unknown.pkg");
        CHECK(Utf8(discovered[2].filename()) == "c_corrupt.pkg");
    }

    // Batch continues after unknown package and corrupt package, reporting accurate counts.
    const DlcBatchResult batch = InstallAddonsFromFolder(folder, roots, "CUSA00062");
    CHECK(batch.total == 3);
    CHECK(batch.installed == 0);
    CHECK(batch.already_installed == 1);
    CHECK(batch.unknown == 1);
    CHECK(batch.failed == 1);
    CHECK(!batch.cancelled);
    CHECK(batch.diagnostics.size() == 1);
    const std::string summary = FormatDlcBatchSummary(batch);
    CHECK(summary == "Installed: 0\nAlready installed: 1\nUnknown: 1\nFailed: 1");

    // Batch cancellation stops scheduling additional packages and keeps already-installed DLCs.
    size_t seen_items = 0;
    DlcBatchHooks cancel_hooks;
    cancel_hooks.on_item = [&](size_t, size_t, const std::string&) { ++seen_items; };
    cancel_hooks.is_cancelled = [&] { return seen_items >= 1; };
    const DlcBatchResult cancelled = InstallAddonsFromFolder(folder, roots, "CUSA00062", cancel_hooks);
    CHECK(cancelled.cancelled);
    CHECK(seen_items == 1);
    CHECK(cancelled.already_installed == 1);
    CHECK(InstalledAddons(roots, "CUSA00062").size() == 21);
}

// The runtime registers exactly the add-ons the launcher lists as Installed: catalog add-ons (Commando Voice,
// ANCOMMSMSGPACK01, among them), never a bundle nor an uncatalogued label.
void TestBundlesAndCatalogConsistency(const fs::path& scratch) {
    const fs::path base = scratch / "bundles";
    const GameRoots roots{base / "game" / "prepared", base / "game" / "image"};
    const fs::path root = AddonRoot(roots, "CUSA00062");
    const GameBuild* eu106 = FindBuild("CUSA00062-1.06");
    const DlcProfile* weapons = FindDlcByLabel("CUSA00062", "ANALLWEAPONS0001");
    const DlcProfile* conquerors = FindDlcByLabel("CUSA00062", "CONQUERORSPACK00");
    const DlcProfile* survivors = FindDlcByLabel("CUSA00062", "SURVIVORSPACK000");
    const DlcProfile* season = FindDlcByLabel("CUSA00062", "ANSEASONPASS0000");
    const DlcProfile* comms = FindDlcByLabel("CUSA00062", "ANCOMMSMSGPACK01");
    CHECK(eu106 && weapons && !weapons->bundle && conquerors && conquerors->bundle && survivors && survivors->bundle);
    CHECK(season && season->bundle && comms && !comms->bundle);
    if (!eu106 || !weapons || !conquerors || !survivors || !season || !comms) {
        return;
    }
    const std::string unlisted = "EP9000-CUSA00062_00-ANUNLISTEDDLC003";
    CHECK(!FindDlcByContentId(unlisted));
    CHECK(IsDlcBundle(conquerors->content_id) && IsDlcBundle(survivors->content_id) && IsDlcBundle(season->content_id));
    CHECK(!IsDlcBundle(weapons->content_id) && !IsDlcBundle(comms->content_id) && !IsDlcBundle(unlisted) &&
          !IsDlcBundle(""));

    const auto listing = [&] {
        std::vector<std::string> out;
        std::error_code ec;
        for (fs::recursive_directory_iterator i(base, ec), end; !ec && i != end; i.increment(ec)) {
            out.push_back(Utf8(fs::relative(i->path(), base)) + ":" +
                          (i->is_regular_file() ? std::to_string(i->file_size()) : std::string("dir")));
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    const auto package_sfo = [](const std::string& content_id, const std::string& title) {
        return Sfo({{"CATEGORY", "ac"}, {"TITLE_ID", "CUSA00062"}, {"CONTENT_ID", content_id}, {"TITLE", title}});
    };
    Write(base / "user" / "savedata" / "CUSA00062" / "SAVE0000" / "data.bin", "save");

    // A bundle package is recognised and refused before anything is written.
    const fs::path pkgs = scratch / "bundle-pkgs";
    WriteSfoOnlyPackage(pkgs / "conquerors.pkg", conquerors->content_id,
                        package_sfo(conquerors->content_id, conquerors->friendly_name));
    const std::vector<std::string> before = listing();
    const InstallResult bundle = InstallAddon(pkgs / "conquerors.pkg", roots, "CUSA00062");
    CHECK(bundle.status == InstallStatus::kUnsupportedDlc && bundle.dlc_bundle && bundle.diagnostics.empty());
    CHECK(listing() == before && !fs::exists(root / conquerors->label));
    CHECK(DescribeAddonInstall(bundle).title == "DLC bundle");
    CHECK_MSG(FormatDlcSingleFeedback(bundle).text == "Conquerors Pack is a bundle: install the add-ons it contains",
              "bundle feedback: " + FormatDlcSingleFeedback(bundle).text);

    // A label outside the catalog is refused as an unknown package with its diagnostics block.
    WriteSfoOnlyPackage(pkgs / "unlisted.pkg", unlisted, package_sfo(unlisted, "ALIENATION Unlisted"));
    const InstallResult unknown = InstallAddon(pkgs / "unlisted.pkg", roots, "CUSA00062");
    CHECK(unknown.status == InstallStatus::kUnsupportedDlc && !unknown.dlc_bundle && !unknown.diagnostics.empty());
    CHECK(DescribeAddonInstall(unknown).title == "DLC not supported yet");
    CHECK(listing() == before);

    // A folder batch counts the bundle apart, never as unknown or failed, and writes nothing.
    const DlcBatchResult batch = InstallAddonsFromFolder(pkgs, roots, "CUSA00062");
    CHECK(batch.total == 2 && batch.bundles == 1 && batch.unknown == 1 && batch.failed == 0 && batch.installed == 0);
    CHECK(FormatDlcBatchSummary(batch) == "Installed: 0\nAlready installed: 0\nUnknown: 1\nFailed: 0\nBundles skipped: 1");
    CHECK_MSG(FormatDlcBatchFeedback(batch).text ==
                  "1 unsupported, 1 bundle skipped (install the add-ons they contain), see log",
              "batch feedback: " + FormatDlcBatchFeedback(batch).text);
    CHECK(listing() == before);

    // On disk: two add-ons, a bundle folder and complete uncatalogued folders, as an earlier test build left them.
    PlaceValidInstalledAddon(roots, *weapons);
    PlaceValidInstalledAddon(roots, *comms);
    PlaceValidInstalledAddon(roots, *conquerors);
    for (const std::string label : {"ANUNLISTEDDLC003", "ANUNLISTEDDLC002"}) {
        const std::string id = "EP9000-CUSA00062_00-" + label;
        Write(root / label / "sce_sys" / "param.sfo", package_sfo(id, "ALIENATION Uncatalogued"));
        Write(root / label / ".aln_addon", id + "\n");
    }
    std::vector<std::string> notes;
    const std::vector<Addon> found = InstalledAddons(roots, "CUSA00062", &notes);
    CHECK(found.size() == 3);
    for (const Addon& addon : found) {
        CHECK(FindDlcByContentId(addon.content_id) != nullptr);
    }
    const std::string joined = JoinLines(notes);
    CHECK(joined.find("ANUNLISTEDDLC003") != std::string::npos && joined.find("ANUNLISTEDDLC002") != std::string::npos);

    const DlcPageView view = BuildDlcPageView(GameFileState::kValid, eu106, roots);
    CHECK(view.installed_count == 2 && view.unused_count == 1 && view.rows.size() == kDlcAddonCount + 1);
    std::vector<std::string> listed_installed;
    for (const DlcRowView& row : view.rows) {
        if (row.state == DlcItemState::kInstalled) {
            listed_installed.push_back(row.profile->label);
        }
    }
    std::sort(listed_installed.begin(), listed_installed.end());

    // Official 1.06 and the complete 1.06 package register exactly the rows the launcher shows as Installed.
    const fs::path app0 = roots.prepared / "CUSA00062-1.06";
    for (const auto& [category, app_ver, version] :
         {std::tuple{"gp", "01.06", "01.00"}, std::tuple{"gd", "01.00", "01.06"}}) {
        Write(app0 / "sce_sys" / "param.sfo", Sfo({{"CATEGORY", category},
                                                   {"TITLE_ID", "CUSA00062"},
                                                   {"CONTENT_ID", "EP9000-CUSA00062_00-ALIENATIONGAMEEU"},
                                                   {"APP_VER", app_ver},
                                                   {"VERSION", version}}));
        registered_addons.clear();
        runtime_content_load_addons(Utf8(app0).c_str());
        std::sort(registered_addons.begin(), registered_addons.end());
        CHECK_MSG(registered_addons == listed_installed,
                  std::string("runtime registered ") + JoinLines(registered_addons) + "launcher lists " +
                      JoinLines(listed_installed));
    }
    CHECK((listed_installed == std::vector<std::string>{"ANALLWEAPONS0001", "ANCOMMSMSGPACK01"}));
    CHECK(fs::exists(root / "ANUNLISTEDDLC003" / ".aln_addon") && fs::exists(root / "ANUNLISTEDDLC002" / ".aln_addon"));
    CHECK(ReadFile(base / "user" / "savedata" / "CUSA00062" / "SAVE0000" / "data.bin") == "save");

    // The bundle folder stays removable; afterwards only the add-on is on the page.
    CHECK(RemoveAddon(roots, "CUSA00062", conquerors->label).ok());
    const DlcPageView after = BuildDlcPageView(GameFileState::kValid, eu106, roots);
    CHECK(after.installed_count == 2 && after.unused_count == 0 && after.rows.size() == kDlcAddonCount);
    CHECK(fs::exists(root / weapons->label / ".aln_addon"));
}

// Damaged packages are refused without writing anything; the free-space rule; a locked file never leaves a removal
// half done in a way that still passes as installed.
void TestPackageIntegrityAndStorage(const fs::path& scratch) {
    const fs::path base = scratch / "integrity";
    const GameRoots roots{base / "game" / "prepared", base / "game" / "image"};
    const fs::path root = AddonRoot(roots, "CUSA00062");
    const DlcProfile* weapons = FindDlcByLabel("CUSA00062", "ANALLWEAPONS0001");
    const DlcProfile* vortex = FindDlcByLabel("CUSA00062", "ANVORTEXGRENADE1");
    CHECK(weapons && vortex);
    if (!weapons || !vortex) {
        return;
    }
    const std::string good_sfo =
        Sfo({{"CATEGORY", "ac"}, {"TITLE_ID", "CUSA00062"}, {"CONTENT_ID", weapons->content_id}, {"TITLE", "W"}});
    Write(base / "user" / "alienation.ini", "[launcher]\n");
    const auto unchanged = [&] { return !fs::exists(root) && ReadFile(base / "user" / "alienation.ini") == "[launcher]\n"; };

    const fs::path pkgs = scratch / "integrity-pkgs";
    WriteSfoOnlyPackage(pkgs / "whole.pkg", weapons->content_id, good_sfo);
    const std::string whole = ReadFile(pkgs / "whole.pkg");
    Write(pkgs / "truncated.pkg", whole.substr(0, 0x1010));
    std::string flipped = whole;
    flipped[0x1020] = 'X'; // the SFO magic
    Write(pkgs / "bad-sfo.pkg", flipped);
    WriteSfoOnlyPackage(pkgs / "other-header.pkg", vortex->content_id, good_sfo);
    Write(pkgs / "empty.pkg", "");
    for (const char* name : {"truncated.pkg", "bad-sfo.pkg", "other-header.pkg", "empty.pkg"}) {
        const InstallResult result = InstallAddon(pkgs / name, roots, "CUSA00062");
        CHECK_MSG(!result.ok() && result.status != InstallStatus::kUpToDate && !result.dlc_bundle,
                  std::string(name) + " was not refused");
        CHECK_MSG(unchanged(), std::string(name) + " changed the installation");
    }

    CHECK(AddonFitsFreeSpace(300ull << 20, 256ull << 20));
    CHECK(AddonFitsFreeSpace((16ull << 20) + 1, 1));
    CHECK(!AddonFitsFreeSpace(16ull << 20, 1));
    CHECK(!AddonFitsFreeSpace(0, 0));
    CHECK(!AddonFitsFreeSpace(UINT64_MAX, (256ull << 20) + 1));

#ifdef _WIN32
    // A file of the add-on held open without delete sharing: the removal fails, and afterwards the add-on is either
    // still installed as it was or no longer passes as installed; once the file is released it is removed.
    PlaceValidInstalledAddon(roots, *weapons);
    const fs::path held_file = root / weapons->label / "sce_sys" / "held.bin";
    Write(held_file, "held");
    HANDLE held = CreateFileW(held_file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE);
    const AddonRemoveResult locked = RemoveAddon(roots, "CUSA00062", weapons->label);
    CHECK(locked.status == AddonRemoveStatus::kRemoveFailed);
    const std::vector<Addon> during = InstalledAddons(roots, "CUSA00062");
    const bool kept = during.size() == 1 && fs::exists(root / weapons->label / ".aln_addon");
    CHECK(kept || during.empty());
    CloseHandle(held);
    if (kept) {
        CHECK(RemoveAddon(roots, "CUSA00062", weapons->label).ok());
    }
    CHECK(InstalledAddons(roots, "CUSA00062").empty() && !fs::exists(root / weapons->label));
#endif
}

void TestAddonRemoval(const fs::path& scratch) {
    const fs::path base = scratch / "remove";
    const GameRoots roots{base / "game" / "prepared", base / "game" / "image"};
    const auto catalog = DlcCatalog();
    const GameBuild* eu100 = FindBuild("CUSA00062-1.00");
    const GameBuild* eu106 = FindBuild("CUSA00062-1.06");
    CHECK(eu100 && eu106);

    // Plant base game, update, saves, settings, and an unknown add-on folder that must never be touched.
    const fs::path base_file = roots.prepared / "CUSA00062-1.00" / "eboot.bin";
    const fs::path update_file = roots.prepared / "CUSA00062-1.06" / "eboot.bin";
    const fs::path save_file = base / "user" / "savedata" / "save0.dat";
    const fs::path settings_file = base / "user" / "alienation.ini";
    const fs::path unknown_addon = AddonRoot(roots, "CUSA00062") / "ANUNKNOWNFOLDER1" / "keep.txt";
    const fs::path other_title_addon = AddonRoot(roots, "CUSA04430") / catalog[0].label / "keep.txt";
    Write(base_file, "base");
    Write(update_file, "update");
    Write(save_file, "save");
    Write(settings_file, "settings");
    Write(unknown_addon, "unknown");
    Write(other_title_addon, "kr");

    const auto check_protected_intact = [&] {
        CHECK(fs::exists(base_file) && ReadFile(base_file) == "base");
        CHECK(fs::exists(update_file) && ReadFile(update_file) == "update");
        CHECK(fs::exists(save_file) && ReadFile(save_file) == "save");
        CHECK(fs::exists(settings_file) && ReadFile(settings_file) == "settings");
        CHECK(fs::exists(unknown_addon) && ReadFile(unknown_addon) == "unknown");
        CHECK(fs::exists(other_title_addon) && ReadFile(other_title_addon) == "kr");
    };

    // With zero installed: Remove all is disabled in the view and is a safe no-op in the domain API.
    {
        const DlcPageView empty_view = BuildDlcPageView(GameFileState::kValid, eu106, roots);
        CHECK(!empty_view.CanRemoveAll());
        CHECK(empty_view.installed_count == 0);
        for (const DlcRowView& row : empty_view.rows) {
            CHECK(!row.CanRemove());
        }
        const AddonRemoveAllResult noop = RemoveAllAddons(roots, "CUSA00062");
        CHECK(noop.ok() && noop.removed == 0 && noop.failed == 0);
        CHECK(RemoveAddon(roots, "CUSA00062", catalog[0].label).status == AddonRemoveStatus::kNotInstalled);
    }

    // Install all 19 catalog DLCs via valid installed contract.
    for (const DlcProfile& profile : catalog) {
        PlaceValidInstalledAddon(roots, profile);
    }

    // Game-running guard blocks both individual removal and Remove all without deleting anything.
    {
        AddonRemoveOptions running_opts;
        running_opts.game_running = true;
        CHECK(RemoveAddon(roots, "CUSA00062", catalog[0].label, running_opts).status ==
              AddonRemoveStatus::kGameRunning);
        const AddonRemoveAllResult blocked = RemoveAllAddons(roots, "CUSA00062", running_opts);
        CHECK(blocked.blocked_by_game && !blocked.ok() && blocked.removed == 0);
        CHECK(InstalledAddons(roots, "CUSA00062").size() == 21);
    }

    // Path traversal, unknown catalog labels, and wrong TITLE_ID are refused without touching files.
    CHECK(RemoveAddon(roots, "CUSA00062", "../escape").status == AddonRemoveStatus::kUnknownCatalog);
    CHECK(RemoveAddon(roots, "CUSA00062", "..\\escape").status == AddonRemoveStatus::kUnknownCatalog);
    CHECK(RemoveAddon(roots, "CUSA00062", "ANUNKNOWNFOLDER1").status == AddonRemoveStatus::kUnknownCatalog);
    CHECK(RemoveAddon(roots, "CUSA04430", catalog[0].label).status == AddonRemoveStatus::kUnknownCatalog);
    CHECK(RemoveAddon(roots, "../escape", catalog[0].label).status == AddonRemoveStatus::kUnknownCatalog);
    check_protected_intact();

    // Individual removal of an Installed DLC moves it to the Not installed group and decrements count (19 -> 18).
    {
        const AddonRemoveResult res = RemoveAddon(roots, "CUSA00062", catalog[2].label); // Amaranth Bullet Colour
        CHECK(res.ok() && res.display_name == "Amaranth Bullet Colour");
        CHECK(!fs::exists(AddonRoot(roots, "CUSA00062") / catalog[2].label));
        const DlcPageView view = BuildDlcPageView(GameFileState::kValid, eu106, roots);
        CHECK(view.installed_count == 17 && view.card_detail == "17 of 18 installed");
        CHECK(view.CanRemoveAll());
        CHECK(view.rows.size() == kDlcCatalogCount);
        CHECK(view.rows[0].display_name == "Armour Paint Pack");
        CHECK(view.rows[0].state == DlcItemState::kInstalled && view.rows[0].CanRemove());
        CHECK(view.rows[17].state == DlcItemState::kInstalled && view.rows[17].CanRemove());
        CHECK(view.rows.back().display_name == "Amaranth Bullet Colour");
        CHECK(view.rows.back().state == DlcItemState::kNotInstalled && !view.rows.back().CanRemove());
        CHECK(RemoveAddon(roots, "CUSA00062", catalog[2].label).status == AddonRemoveStatus::kNotInstalled);
    }

    // Inactive DLC (under CUSA00062 1.00) groups first and can still be removed safely, moving to Not installed group.
    {
        const DlcPageView before = BuildDlcPageView(GameFileState::kValid, eu100, roots);
        CHECK(before.installed_count == 17 && before.CanRemoveAll());
        CHECK(before.rows[0].display_name == "Armour Paint Pack");
        CHECK(before.rows[0].state == DlcItemState::kInactive && before.rows[0].CanRemove());
        const AddonRemoveResult res = RemoveAddon(roots, "CUSA00062", before.rows[0].profile->label);
        CHECK(res.ok());
        const DlcPageView after = BuildDlcPageView(GameFileState::kValid, eu100, roots);
        CHECK(after.installed_count == 16);
        CHECK(after.rows[0].display_name == "BioSpecialist Veteran Hero");
        CHECK(after.rows[0].state == DlcItemState::kInactive && after.rows[0].CanRemove());
        const size_t last = after.rows.size() - 1;
        CHECK(after.rows[last - 1].display_name == "Amaranth Bullet Colour");
        CHECK(after.rows[last - 1].state == DlcItemState::kNotInstalled && !after.rows[last - 1].CanRemove());
        CHECK(after.rows[last].display_name == "Armour Paint Pack");
        CHECK(after.rows[last].state == DlcItemState::kNotInstalled && !after.rows[last].CanRemove());
    }

    // Incomplete, invalid-marker, and mismatched-CONTENT_ID directories are refused and preserved.
    const fs::path root = AddonRoot(roots, "CUSA00062");
    {
        // Incomplete: remove marker from catalog[0] (Weapons Supply Pack).
        fs::remove(root / catalog[0].label / ".aln_addon");
        PrivateFacts facts;
        facts.user_names = {"testplayer"};
        AddonRemoveOptions opts{facts, false};
        const AddonRemoveResult res = RemoveAddon(roots, "CUSA00062", catalog[0].label, opts);
        CHECK(res.status == AddonRemoveStatus::kUnsafeOrInvalid);
        CHECK(fs::exists(root / catalog[0].label / "sce_sys" / "param.sfo"));

        // Invalid marker on catalog[1] (Lava Bullet Colour).
        Write(root / catalog[1].label / ".aln_addon", "WRONG-CONTENT-ID\n");
        CHECK(RemoveAddon(roots, "CUSA00062", catalog[1].label).status == AddonRemoveStatus::kUnsafeOrInvalid);
        CHECK(fs::exists(root / catalog[1].label / ".aln_addon"));

        // Mismatched CONTENT_ID in param.sfo on catalog[3] (Topaz Bullet Colour).
        const std::map<std::string, std::string> wrong_sfo = {
            {"CATEGORY", "ac"},
            {"TITLE_ID", "CUSA00062"},
            {"CONTENT_ID", catalog[4].content_id},
            {"TITLE", catalog[4].friendly_name},
        };
        Write(root / catalog[3].label / "sce_sys" / "param.sfo", Sfo(wrong_sfo));
        CHECK(RemoveAddon(roots, "CUSA00062", catalog[3].label).status == AddonRemoveStatus::kUnsafeOrInvalid);
        CHECK(fs::exists(root / catalog[3].label / "sce_sys" / "param.sfo"));
    }

    // Junction / symlink destination is refused and its target remains intact.
    const fs::path external_target = base / "external-keep";
    Write(external_target / "precious.txt", "do-not-delete");
    const fs::path link_slot = root / catalog[2].label; // currently not installed
#ifdef _WIN32
    CHECK(CreateJunction(link_slot, external_target));
    CHECK(RemoveAddon(roots, "CUSA00062", catalog[2].label).status == AddonRemoveStatus::kUnsafeOrInvalid);
    CHECK(fs::exists(external_target / "precious.txt"));
    CHECK(RemoveDirectoryW(link_slot.c_str()));
#else
    std::error_code sym_ec;
    fs::create_directory_symlink(external_target, link_slot, sym_ec);
    if (!sym_ec) {
        CHECK(RemoveAddon(roots, "CUSA00062", catalog[2].label).status == AddonRemoveStatus::kUnsafeOrInvalid);
        CHECK(fs::exists(external_target / "precious.txt"));
        fs::remove(link_slot, sym_ec);
    }
#endif

    // Remove all removes remaining valid DLCs while refusing & preserving the 3 invalid ones and reporting counts.
    {
        const AddonRemoveAllResult partial = RemoveAllAddons(roots, "CUSA00062");
        CHECK(partial.removed == 16);
        CHECK(partial.failed == 3);
        CHECK(!partial.ok());
        CHECK(FormatDlcRemoveAllSummary(partial) == "Removed: 16\nFailed: 3");
        CHECK(fs::exists(root / catalog[0].label / "sce_sys" / "param.sfo"));
        CHECK(fs::exists(root / catalog[1].label / ".aln_addon"));
        CHECK(fs::exists(root / catalog[3].label / "sce_sys" / "param.sfo"));
        check_protected_intact();
    }

    // Restore clean 19 valid installed DLCs and verify Remove all removes all 19 cleanly -> 0 of 19 installed.
    fs::remove_all(root / catalog[0].label);
    fs::remove_all(root / catalog[1].label);
    fs::remove_all(root / catalog[3].label);
    for (const DlcProfile& profile : catalog) {
        PlaceValidInstalledAddon(roots, profile);
    }
    CHECK(InstalledAddons(roots, "CUSA00062").size() == 21);
    {
        const AddonRemoveAllResult all = RemoveAllAddons(roots, "CUSA00062");
        CHECK(all.ok() && all.removed == 21 && all.failed == 0);
        CHECK(FormatDlcRemoveAllSummary(all) == "Removed: 21\nFailed: 0");
        CHECK(InstalledAddons(roots, "CUSA00062").empty());
        const DlcPageView view = BuildDlcPageView(GameFileState::kValid, eu106, roots);
        CHECK(view.installed_count == 0 && view.card_detail == "0 of 18 installed");
        CHECK(!view.CanRemoveAll());
        CHECK(view.rows.size() == kDlcAddonCount);
        CHECK(view.rows.front().display_name == "Amaranth Bullet Colour");
        CHECK(view.rows.back().display_name == "Weapons Supply Pack");
        for (size_t i = 0; i < view.rows.size(); ++i) {
            CHECK(view.rows[i].state == DlcItemState::kNotInstalled && !view.rows[i].CanRemove());
            if (i > 0) {
                CHECK(view.rows[i - 1].display_name < view.rows[i].display_name);
            }
        }
        check_protected_intact();
    }
}

void TestLauncherContracts() {
    CHECK(std::size(kPageOrder) == 11);
    CHECK(kPageOrder[0] == PageId::kPlay);
    CHECK(kPageOrder[1] == PageId::kDlc);
    CHECK(std::string(PageName(PageId::kDlc)) == "DLC");
    CHECK(FindPageIcon(PageId::kDlc) != nullptr);
    CHECK(!RenderPageIcon(PageId::kDlc, 24).empty());

    const std::string launcher_src = ReadSource("launcher/launcher.cpp");
    const std::string dlc_page_src = ReadSource("launcher/dlc_page.cpp");
    const std::string online_src = ReadSource("src/runtime_online.cpp");

    CHECK(launcher_src.find("case PageId::kDlc:") != std::string::npos);
    CHECK(launcher_src.find("PageDlc(ui)") != std::string::npos);
    CHECK(launcher_src.find("ALN_LOCAL_DLC_BUILD") == std::string::npos);
    CHECK(launcher_src.find("updater_ = std::make_unique<trg::update::UpdateController>") != std::string::npos);
    CHECK(launcher_src.find("RefreshDlc();") != std::string::npos);
    CHECK(launcher_src.find("SetFeedback(FormatDlcSingleFeedback(*outcome))") != std::string::npos);
    CHECK(launcher_src.find("SetFeedback(FormatDlcBatchFeedback(*batch))") != std::string::npos);
    CHECK(launcher_src.find("SetFeedback(FormatDlcRemoveFeedback(removed))") != std::string::npos);
    CHECK(launcher_src.find("SetFeedback(FormatDlcRemoveAllFeedback(removed))") != std::string::npos);
    CHECK(launcher_src.find("DlcRemovalAllowed()") != std::string::npos);
    CHECK(launcher_src.find("RemoveSingleDlc(") != std::string::npos);
    CHECK(launcher_src.find("RemoveAllDlc()") != std::string::npos);
    CHECK(launcher_src.find("Close the game before removing DLC.") != std::string::npos);

    // DLC removal feedback must stay contextual inside the DLC page rather than duplicating top-level SetStatus chrome.
    const size_t rm_pos = launcher_src.find("bool DlcRemovalAllowed()");
    const size_t rm_end = launcher_src.find("bool DlcInstallAllowed()", rm_pos);
    CHECK(rm_pos != std::string::npos && rm_end != std::string::npos);
    if (rm_pos != std::string::npos && rm_end != std::string::npos) {
        const std::string rm_body = launcher_src.substr(rm_pos, rm_end - rm_pos);
        CHECK(rm_body.find("SetStatus(") == std::string::npos);
    }

    // Play page must not contain the DLC installer.
    const size_t play_pos = launcher_src.find("void PagePlay(");
    const size_t play_end = launcher_src.find("static bool UseBuiltInChooser()", play_pos);
    CHECK(play_pos != std::string::npos && play_end != std::string::npos);
    if (play_pos != std::string::npos && play_end != std::string::npos) {
        const std::string play_body = launcher_src.substr(play_pos, play_end - play_pos);
        CHECK(play_body.find("Install DLC") == std::string::npos);
    }

    CHECK(dlc_page_src.find("Install DLC...") != std::string::npos);
    CHECK(dlc_page_src.find("Install all from folder...") != std::string::npos);
    CHECK(dlc_page_src.find("view_.rows") != std::string::npos);
    CHECK(dlc_page_src.find("row.display_name") != std::string::npos);
    CHECK(dlc_page_src.find("DlcItemState::kInstalled") != std::string::npos);
    CHECK(dlc_page_src.find("DlcItemState::kNotInstalled") != std::string::npos);
    CHECK(dlc_page_src.find("DlcItemState::kInactive") != std::string::npos);
    CHECK(dlc_page_src.find("actions_disabled") != std::string::npos);
    CHECK(dlc_page_src.find("row.CanRemove()") != std::string::npos);
    CHECK(dlc_page_src.find("if (view_.CanRemoveAll())") != std::string::npos);
    CHECK(dlc_page_src.find("SecondaryDestructiveButton(\"Remove all\"") != std::string::npos);
    CHECK(dlc_page_src.find("SecondaryDestructiveButton(\"Remove\"") != std::string::npos);
    CHECK(dlc_page_src.find("DestructiveConfirmButton(all ? \"Remove all\" : \"Remove\"") != std::string::npos);
    CHECK(dlc_page_src.find("AccentButton") == std::string::npos);
    CHECK(dlc_page_src.find("ImGuiCond_Always") != std::string::npos);
    CHECK(dlc_page_src.find("vp->GetCenter()") != std::string::npos);
    CHECK(dlc_page_src.find("DrawConfirmModal") != std::string::npos);
    CHECK(dlc_page_src.find("Remove all DLC") != std::string::npos);
    CHECK(dlc_page_src.find("Remove DLC") != std::string::npos);
    CHECK(dlc_page_src.find("This does not affect saves or the installed game.") != std::string::npos);
    CHECK(dlc_page_src.find("FormatDlcBatchSummary") == std::string::npos);
    CHECK(dlc_page_src.find("FormatDlcRemoveAllSummary") == std::string::npos);
    CHECK(dlc_page_src.find("fs::remove_all") == std::string::npos);
    CHECK(dlc_page_src.find("filesystem::remove_all") == std::string::npos);
    CHECK(!online_src.empty());
}

void TestRealPackages(const fs::path& scratch, int argc, char** argv) {
    const char* env = std::getenv("ALN_TEST_DLC_PACKAGES");
    if (argc != 3 && (!env || !*env)) {
        std::cout << "skipped: ALN_TEST_DLC_PACKAGES is not set (real DLC packages)\n";
        return;
    }
    const fs::path packages_dir = PathFromUtf8(argc == 3 ? argv[1] : env);
    const fs::path output = argc == 3 ? PathFromUtf8(argv[2]) : scratch / "real";
    std::error_code ec;
    if (!fs::is_directory(packages_dir, ec) || ec) {
        std::cerr << "DLC package folder is missing or unreadable: " << Utf8(packages_dir) << '\n';
        ++failures;
        return;
    }

    const std::vector<fs::path> files = DiscoverDlcPackages(packages_dir);
    CHECK(files.size() == 19);

    struct FileStamp {
        uint64_t size;
        fs::file_time_type mtime;
    };
    std::map<fs::path, FileStamp> before_stamps;
    std::set<std::string> matched_cids;
    for (const fs::path& file : files) {
        before_stamps[file] = {fs::file_size(file), fs::last_write_time(file)};
        Package pkg;
        CHECK(pkg.Open(file).ok());
        Addon addon;
        CHECK(CatalogAddonIdentity(pkg.sfo(), "CUSA00062", addon));
        CHECK(pkg.content_id() == addon.content_id);
        CHECK(SfoString(pkg.sfo(), "CATEGORY") == "ac");
        CHECK(SfoString(pkg.sfo(), "TITLE_ID") == "CUSA00062");
        CHECK(SfoString(pkg.sfo(), "TITLE") == addon.friendly_name);
        CHECK(!InstallAddon(file, {output / "wrong-title" / "prepared", {}}, "CUSA04430").ok());
        matched_cids.insert(addon.content_id);
    }
    CHECK(matched_cids.size() == 19);

    // Exercise cancellation before & during extraction and conflicting destination preservation on first real PKG.
    if (!files.empty()) {
        const fs::path& first = files.front();
        const GameRoots cancel_roots{scratch / "real-cancel" / "prepared", scratch / "real-cancel" / "image"};
        InstallHooks cancel_before;
        cancel_before.progress = [](uint64_t, uint64_t) { return false; };
        CHECK(InstallAddon(first, cancel_roots, "CUSA00062", cancel_before).status == InstallStatus::kCancelled);
        CHECK(InstalledAddons(cancel_roots, "CUSA00062").empty());
        CHECK(fs::is_empty(AddonRoot(cancel_roots, "CUSA00062")));

        int calls = 0;
        InstallHooks cancel_during;
        cancel_during.progress = [&](uint64_t, uint64_t) { return ++calls == 1; };
        CHECK(InstallAddon(first, cancel_roots, "CUSA00062", cancel_during).status == InstallStatus::kCancelled);
        CHECK(fs::is_empty(AddonRoot(cancel_roots, "CUSA00062")));

        Package pkg;
        CHECK(pkg.Open(first).ok());
        Addon identity;
        CHECK(CatalogAddonIdentity(pkg.sfo(), "CUSA00062", identity));
        const fs::path dest = AddonRoot(cancel_roots, "CUSA00062") / identity.label;
        Write(dest / "keep.txt", "untouched");
        const InstallResult refused = InstallAddon(first, cancel_roots, "CUSA00062");
        CHECK(refused.status == InstallStatus::kForeignFolder);
        CHECK(fs::exists(dest / "keep.txt"));
        CHECK(refused.detail.find(Utf8(dest)) != std::string::npos);
        CHECK(pkg.LoadFiles().ok());
        CHECK(pkg.extracted_bytes() > pkg.total_bytes());
    }

    // Install the 17 add-ons into a temporary test root (the 2 bundles are skipped), then reinstall idempotently.
    const GameRoots real_roots{output / "game" / "prepared", output / "game" / "image"};
    const DlcBatchResult first_run = InstallAddonsFromFolder(packages_dir, real_roots, "CUSA00062");
    CHECK(first_run.total == 19);
    CHECK(first_run.installed == 17 && first_run.bundles == 2);
    CHECK(first_run.already_installed == 0);
    CHECK(first_run.unknown == 0);
    CHECK(first_run.failed == 0);
    CHECK(InstalledAddons(real_roots, "CUSA00062").size() == 17);

    const GameBuild* eu106 = FindBuild("CUSA00062-1.06");
    const GameBuild* eu100 = FindBuild("CUSA00062-1.00");
    CHECK(BuildDlcPageView(GameFileState::kValid, eu106, real_roots).card_detail == "17 of 18 installed");
    CHECK(BuildDlcPageView(GameFileState::kValid, eu100, real_roots).installed_count == 17);
    CHECK(BuildDlcPageView(GameFileState::kValid, eu100, real_roots).rows[0].state == DlcItemState::kInactive);

    const DlcBatchResult second_run = InstallAddonsFromFolder(packages_dir, real_roots, "CUSA00062");
    CHECK(second_run.installed == 0);
    CHECK(second_run.already_installed == 17 && second_run.bundles == 2);
    CHECK(second_run.unknown == 0);
    CHECK(second_run.failed == 0);
    CHECK(!fs::exists(output / "user"));

    // Verify source PKGs were never modified.
    for (const auto& [file, before] : before_stamps) {
        CHECK(fs::file_size(file) == before.size);
        CHECK(fs::last_write_time(file) == before.mtime);
    }
}

std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(std::move(line));
    }
    return lines;
}

template <class Fn>
std::vector<std::string> CaptureStdoutLines(const fs::path& capture_file, Fn&& fn) {
    fs::create_directories(capture_file.parent_path());
    std::fflush(stdout);
#ifdef _WIN32
    const int saved = _dup(_fileno(stdout));
    FILE* cap = std::fopen(Utf8(capture_file).c_str(), "wb");
    if (saved >= 0 && cap) {
        _dup2(_fileno(cap), _fileno(stdout));
        fn();
        std::fflush(stdout);
        _dup2(saved, _fileno(stdout));
        _close(saved);
        std::fclose(cap);
    } else {
        if (saved >= 0) {
            _close(saved);
        }
        if (cap) {
            std::fclose(cap);
        }
    }
#else
    const int saved = dup(fileno(stdout));
    FILE* cap = std::fopen(Utf8(capture_file).c_str(), "wb");
    if (saved >= 0 && cap) {
        dup2(fileno(cap), fileno(stdout));
        fn();
        std::fflush(stdout);
        dup2(saved, fileno(stdout));
        close(saved);
        std::fclose(cap);
    } else {
        if (saved >= 0) {
            close(saved);
        }
        if (cap) {
            std::fclose(cap);
        }
    }
#endif
    return SplitLines(ReadFile(capture_file));
}

void TestSupportedBuildParity(const fs::path& scratch) {
    struct BuildDlcPolicy {
        const char* folder;
        const char* title_id;
        const char* version;
        bool has_catalog_dlc;
        bool activates_eu_dlc;
        size_t expected_runtime_active;
        const char* expected_card_detail;
    };
    constexpr std::array<BuildDlcPolicy, 3> kExpectedPolicies = {{
        {"CUSA00062-1.00", "CUSA00062", "1.00", true, false, 0, "DLC requires game update 1.06"},
        {"CUSA00062-1.06", "CUSA00062", "1.06", true, true, 18, "18 of 18 installed"},
        {"CUSA04430-1.00", "CUSA04430", "1.00", false, false, 0, "DLC requires CUSA00062 1.06"},
    }};

    const fs::path base = scratch / "build-parity";
    const GameRoots roots{base / "game" / "prepared", base / "game" / "image"};
    for (const DlcProfile& profile : DlcCatalog()) {
        PlaceValidInstalledAddon(roots, profile);
    }

    std::set<std::string> covered_policies;
    for (const GameBuild& build : SupportedBuilds()) {
        const BuildDlcPolicy* policy = nullptr;
        for (const BuildDlcPolicy& candidate : kExpectedPolicies) {
            if (std::string_view(build.folder) == candidate.folder) {
                policy = &candidate;
                break;
            }
        }
        CHECK_MSG(policy != nullptr,
                  std::string("SupportedBuild ") + build.folder + " (" + build.title_id + " " + build.version +
                      ") is missing an explicit DLC policy");
        if (!policy) {
            continue;
        }
        covered_policies.insert(policy->folder);
        const std::string tag = std::string("DLC policy [") + build.folder + "]";
        CHECK_MSG(std::string_view(build.title_id) == policy->title_id, tag + ": unexpected title_id");
        CHECK_MSG(std::string_view(build.version) == policy->version, tag + ": unexpected version");
        CHECK_MSG(TitleHasCatalogDlc(build.title_id) == policy->has_catalog_dlc, tag + ": TitleHasCatalogDlc mismatch");
        CHECK_MSG(BuildSupportsDlc(build.title_id, build.version) == policy->activates_eu_dlc,
                  tag + ": BuildSupportsDlc mismatch");

        const DlcPageView view = BuildDlcPageView(GameFileState::kValid, &build, roots);
        CHECK_MSG(view.can_install == policy->activates_eu_dlc, tag + ": view.can_install mismatch");
        CHECK_MSG(view.active_in_runtime == policy->activates_eu_dlc, tag + ": view.active_in_runtime mismatch");
        CHECK_MSG(view.card_detail == policy->expected_card_detail,
                  tag + ": card_detail was '" + view.card_detail + "', expected '" + policy->expected_card_detail + "'");
        for (const DlcRowView& row : view.rows) {
            if (row.profile && row.profile->bundle) {
                CHECK_MSG(row.state == DlcItemState::kNotUsed, tag + ": bundle row " + row.display_name + " must be Not used");
            } else if (policy->activates_eu_dlc) {
                CHECK_MSG(row.state == DlcItemState::kInstalled, tag + ": row " + row.display_name + " must be Installed");
            } else {
                CHECK_MSG(row.state != DlcItemState::kInstalled,
                          tag + ": row " + row.display_name + " must never report Installed");
                if (policy->has_catalog_dlc) {
                    CHECK_MSG(row.state == DlcItemState::kInactive,
                              tag + ": row " + row.display_name + " must be Inactive");
                }
            }
        }

        const PackageLayer& layer = FinishedLayer(build);
        const fs::path app0 = roots.prepared / build.folder;
        Write(app0 / "sce_sys" / "param.sfo", Sfo({
                                                  {"CATEGORY", layer.update ? "gp" : "gd"},
                                                  {"TITLE_ID", build.title_id},
                                                  {"CONTENT_ID", build.content_id},
                                                  {"APP_VER", layer.app_ver},
                                                  {"VERSION", layer.sfo_version},
                                              }));
        registered_addons.clear();
        refused_addon_labels.clear();
        const std::vector<std::string> log_lines =
            CaptureStdoutLines(base / (std::string("log-") + build.folder + ".txt"),
                               [&] { runtime_content_load_addons(Utf8(app0).c_str()); });
        CHECK_MSG(registered_addons.size() == policy->expected_runtime_active,
                  tag + ": runtime registered " + std::to_string(registered_addons.size()) + " add-ons, expected " +
                      std::to_string(policy->expected_runtime_active));
        CHECK_MSG(!log_lines.empty(), tag + ": startup DLC log was empty");
        if (policy->activates_eu_dlc) {
            CHECK_MSG(log_lines.size() == 22 && log_lines[0] == "DLC: 21 installed, 18 active",
                      tag + ": expected 21 installed, 18 active (the 3 bundles inactive) + 21 detail lines");
        } else if (policy->has_catalog_dlc) {
            CHECK_MSG(log_lines.size() == 22 && log_lines[0].rfind("DLC: 21 installed, 0 active", 0) == 0,
                      tag + ": expected 21 installed, 0 active + 21 inactive detail lines");
        } else {
            CHECK_MSG(log_lines.size() == 1 && log_lines[0] == "DLC: 0 installed, 0 active",
                      tag + ": incompatible title must log only 'DLC: 0 installed, 0 active'");
        }
    }
    CHECK_MSG(covered_policies.size() == kExpectedPolicies.size(),
              "SupportedBuilds() does not cover every expected DLC policy entry");

    // Unknown future builds must never default to DLC-compatible.
    CHECK_MSG(!BuildSupportsDlc("CUSA99999", "1.06"), "unknown title CUSA99999 1.06 must not support EU DLC");
    CHECK_MSG(!BuildSupportsDlc("CUSA00062", "1.07"), "unknown version CUSA00062 1.07 must not default to compatible");
    CHECK_MSG(!BuildSupportsDlc("CUSA04430", "1.06"), "unknown version CUSA04430 1.06 must not support EU DLC");
}

void TestLanguageParity(const fs::path& scratch) {
    // Launcher Tr() English fallback must return safe non-empty strings for every DLC page label.
    constexpr std::array<const char*, 14> kRequiredUiStrings = {
        "DLC",
        "Install DLC...",
        "Install all from folder...",
        "Add-on packages",
        "Installed",
        "Not installed",
        "Inactive",
        "Remove",
        "Remove all",
        "Remove DLC",
        "Remove all DLC",
        "Cancel",
        "DLC not supported yet",
        "Close the game before removing DLC.",
    };
    for (const char* text : kRequiredUiStrings) {
        const char* translated = Tr(text);
        CHECK_MSG(translated != nullptr && std::string_view(translated) == text,
                  std::string("Language fallback failed for string: ") + text);
    }

    const fs::path base = scratch / "lang-parity";
    const GameRoots roots{base / "game" / "prepared", base / "game" / "image"};
    const auto catalog = DlcCatalog();
    const GameBuild* eu106 = FindBuild("CUSA00062-1.06");
    CHECK(eu106 != nullptr);
    PlaceValidInstalledAddon(roots, catalog[4]); // Bullet Colours Pack
    PlaceValidInstalledAddon(roots, catalog[5]); // Conquerors Pack

    const DlcPageView baseline = BuildDlcPageView(GameFileState::kValid, eu106, roots);
    const std::vector<Addon> baseline_addons = InstalledAddons(roots, "CUSA00062");

    // Every game text language across supported builds must leave DLC identity, storage, detection and sort invariant.
    constexpr std::array<const char*, 18> kLanguages = {
        "en", "bport", "da", "de", "es", "fi", "fr", "it", "las",
        "nl", "nor", "pol", "port", "ru", "sw", "cn", "jp", "kr",
    };
    for (const char* lang : kLanguages) {
        const std::string tag = std::string("Language parity [") + lang + "]";
        const std::vector<Addon> found = InstalledAddons(roots, "CUSA00062");
        CHECK_MSG(found.size() == baseline_addons.size(), tag + ": InstalledAddons count changed");
        for (size_t i = 0; i < std::min(found.size(), baseline_addons.size()); ++i) {
            CHECK_MSG(found[i].content_id == baseline_addons[i].content_id &&
                          found[i].label == baseline_addons[i].label &&
                          found[i].directory == baseline_addons[i].directory,
                      tag + ": installed addon identity/path changed");
        }
        const DlcPageView view = BuildDlcPageView(GameFileState::kValid, eu106, roots);
        CHECK_MSG(view.installed_count == baseline.installed_count && view.rows.size() == baseline.rows.size(),
                  tag + ": DlcPageView counts changed");
        for (size_t i = 0; i < std::min(view.rows.size(), baseline.rows.size()); ++i) {
            CHECK_MSG(view.rows[i].profile == baseline.rows[i].profile &&
                          view.rows[i].display_name == baseline.rows[i].display_name &&
                          view.rows[i].state == baseline.rows[i].state,
                      tag + ": row ordering or state changed at index " + std::to_string(i));
        }
    }

    // Even if display labels were localized, installed/inactive stay grouped first and identities remain unchanged.
    std::vector<DlcRowView> localized_rows = {
        {&catalog[0], "Zeta Not Installed", DlcItemState::kNotInstalled},
        {&catalog[1], "Alpha Not Installed", DlcItemState::kNotInstalled},
        {&catalog[2], "Omega Inactive", DlcItemState::kInactive},
        {&catalog[3], "Beta Installed", DlcItemState::kInstalled},
    };
    SortDlcRowsForDisplay(localized_rows);
    CHECK_MSG(localized_rows[0].display_name == "Beta Installed" && localized_rows[0].profile == &catalog[3],
              "Language sort: Installed row must sort alphabetically inside installed group");
    CHECK_MSG(localized_rows[1].display_name == "Omega Inactive" && localized_rows[1].profile == &catalog[2],
              "Language sort: Inactive row must stay in installed group");
    CHECK_MSG(localized_rows[2].display_name == "Alpha Not Installed" && localized_rows[2].profile == &catalog[1],
              "Language sort: Not installed group must follow installed group alphabetically");
    CHECK_MSG(localized_rows[3].display_name == "Zeta Not Installed" && localized_rows[3].profile == &catalog[0],
              "Language sort: Not installed tail mismatch");
}

void TestStartupDlcLogging(const fs::path& scratch) {
    const auto catalog = DlcCatalog();

    // 0 installed
    {
        const std::vector<std::string> lines = FormatDlcStartupLog({});
        CHECK_MSG(lines.size() == 1 && lines[0] == "DLC: 0 installed, 0 active",
                  "Startup log (0 installed): expected single zero summary line");
    }

    // 19 installed / 19 active -> exact alphabetical order, compact names, labels, no ALIENATION/CONTENT_ID spam.
    constexpr std::array<std::pair<const char*, const char*>, 21> kExpected21 = {{
        {"Amaranth Bullet Colour", "ANBULLETCOLOR002"},
        {"Armour Paint Pack", "ANSUITPAINTPKG01"},
        {"BioSpecialist Veteran Hero", "ANLEVEL15HEALER1"},
        {"Black Armour Paint Colour", "ANSUITPAINT00001"},
        {"Bullet Colours Pack", "ANBULLETCOLORPKG"},
        {"Chrome Armour Paint Colour", "ANSUITPAINT00003"},
        {"Commando Voice", "ANCOMMSMSGPACK01"},
        {"Conquerors Pack", "CONQUERORSPACK00"},
        {"DLC Season Pass", "ANSEASONPASS0000"},
        {"Gold Armour Paint Colour", "ANSUITPAINT00002"},
        {"Lava Bullet Colour", "ANBULLETCOLOR001"},
        {"Primary Weapon Hack", "ANWEAPONHACK0001"},
        {"Saboteur Veteran Hero", "ANLEVEL15NINJA01"},
        {"Survivors Pack", "SURVIVORSPACK000"},
        {"Tank Veteran Hero", "ANLEVEL15TANK001"},
        {"The Collapser", "ANSPHEREGUN00001"},
        {"The Devastator", "ANLASERGUN000001"},
        {"Topaz Bullet Colour", "ANBULLETCOLOR003"},
        {"Veteran Heroes Pack", "ANSTARTLEVEL0015"},
        {"Vortex Grenade", "ANVORTEXGRENADE1"},
        {"Weapons Supply Pack", "ANALLWEAPONS0001"},
    }};
    {
        std::vector<DlcStartupLogEntry> entries;
        for (const DlcProfile& profile : catalog) {
            entries.push_back({profile.friendly_name, profile.label, true});
        }
        // Add a duplicate entry defensively to verify deduplication.
        entries.push_back({catalog[0].friendly_name, catalog[0].label, true});
        const std::vector<std::string> lines = FormatDlcStartupLog(entries);
        CHECK_MSG(lines.size() == 22, "Startup log (21/21 active): expected 22 lines");
        CHECK_MSG(!lines.empty() && lines[0] == "DLC: 21 installed, 21 active",
                  "Startup log (21/21 active): wrong summary line");
        for (size_t i = 0; i < kExpected21.size() && i + 1 < lines.size(); ++i) {
            const std::string expected = "DLC active [" + std::to_string(i + 1) + "/21]: " + kExpected21[i].first +
                                         " [" + kExpected21[i].second + "]";
            CHECK_MSG(lines[i + 1] == expected,
                      "Startup log (21/21 active) line " + std::to_string(i + 1) + ": got '" + lines[i + 1] +
                          "', expected '" + expected + "'");
            CHECK_MSG(lines[i + 1].find("ALIENATION") == std::string::npos,
                      "Startup log must not repeat ALIENATION prefix");
            CHECK_MSG(lines[i + 1].find("EP9000-") == std::string::npos,
                      "Startup log must not spam CONTENT_ID in normal listing");
        }
    }

    // 19 installed / 0 active (inactive build)
    {
        std::vector<DlcStartupLogEntry> entries;
        for (const DlcProfile& profile : catalog) {
            entries.push_back({profile.friendly_name, profile.label, false});
        }
        const std::vector<std::string> lines = FormatDlcStartupLog(entries, "(requires CUSA00062 1.06)");
        CHECK_MSG(lines.size() == 22, "Startup log (21/0 inactive): expected 22 lines");
        CHECK_MSG(!lines.empty() && lines[0] == "DLC: 21 installed, 0 active (requires CUSA00062 1.06)",
                  "Startup log (21/0 inactive): wrong summary line");
        CHECK_MSG(lines.size() >= 22 &&
                      lines[1] == "DLC inactive [1/21]: Amaranth Bullet Colour [ANBULLETCOLOR002]" &&
                      lines[21] == "DLC inactive [21/21]: Weapons Supply Pack [ANALLWEAPONS0001]",
                  "Startup log (21/0 inactive): wrong alphabetical inactive entries");
    }

    // Mixed active/inactive (19 installed, 17 active, 2 inactive) through real runtime_content_load_addons
    {
        const fs::path base = scratch / "startup-log-mixed";
        const GameRoots roots{base / "game" / "prepared", base / "game" / "image"};
        for (const DlcProfile& profile : catalog) {
            PlaceValidInstalledAddon(roots, profile);
        }
        const fs::path app0 = roots.prepared / "CUSA00062-1.06";
        Write(app0 / "sce_sys" / "param.sfo", Sfo({
                                                  {"CATEGORY", "gp"},
                                                  {"TITLE_ID", "CUSA00062"},
                                                  {"CONTENT_ID", "EP9000-CUSA00062_00-ALIENATIONGAMEEU"},
                                                  {"APP_VER", "01.06"},
                                                  {"VERSION", "01.00"},
                                              }));
        registered_addons.clear();
        refused_addon_labels = {"ANALLWEAPONS0001"};
        const std::vector<std::string> lines =
            CaptureStdoutLines(base / "mixed.log", [&] { runtime_content_load_addons(Utf8(app0).c_str()); });
        refused_addon_labels.clear();
        CHECK_MSG(registered_addons.size() == 17, "Startup log (mixed): expected 17 registered active add-ons");
        for (const std::string& label : registered_addons) {
            CHECK_MSG(!IsDlcBundle(std::string(kDlcContentPrefix) + label), "Startup log (mixed): a bundle was registered");
        }
        CHECK_MSG(lines.size() == 22, "Startup log (mixed): expected 1 summary + 17 active + 4 inactive lines");
        CHECK_MSG(!lines.empty() && lines[0] == "DLC: 21 installed, 17 active",
                  "Startup log (mixed): wrong summary line");
        if (lines.size() == 22) {
            CHECK_MSG(lines[1] == "DLC active [1/17]: Amaranth Bullet Colour [ANBULLETCOLOR002]",
                      "Startup log (mixed): wrong first active line");
            CHECK_MSG(lines[17] == "DLC active [17/17]: Vortex Grenade [ANVORTEXGRENADE1]",
                      "Startup log (mixed): wrong last active line");
            CHECK_MSG(lines[18] == "DLC inactive [1/4]: Conquerors Pack [CONQUERORSPACK00]",
                      "Startup log (mixed): wrong first inactive line");
            CHECK_MSG(lines[19] == "DLC inactive [2/4]: DLC Season Pass [ANSEASONPASS0000]",
                      "Startup log (mixed): wrong second inactive line");
            CHECK_MSG(lines[20] == "DLC inactive [3/4]: Survivors Pack [SURVIVORSPACK000]",
                      "Startup log (mixed): wrong third inactive line");
            CHECK_MSG(lines[21] == "DLC inactive [4/4]: Weapons Supply Pack [ANALLWEAPONS0001]",
                      "Startup log (mixed): wrong fourth inactive line");
        }
    }

    // Large-count detail cap: 256 active -> 32 listed + concise remainder line (no 256-line log spam).
    {
        std::vector<DlcStartupLogEntry> many;
        many.reserve(256);
        for (size_t i = 0; i < 256; ++i) {
            char label[17];
            std::snprintf(label, sizeof(label), "TESTDLC%09zu", i);
            many.push_back({"ALIENATION Synthetic " + std::string(label), label, true});
        }
        const std::vector<std::string> lines = FormatDlcStartupLog(many);
        CHECK_MSG(lines.size() == 1 + kDlcStartupLogDetailLimit + 1,
                  "Startup log (256 cap): expected summary + 32 detail + 1 remainder line");
        CHECK_MSG(!lines.empty() && lines[0] == "DLC: 256 installed, 256 active",
                  "Startup log (256 cap): wrong summary line");
        CHECK_MSG(lines.back() == "DLC: 224 additional active add-ons not listed",
                  "Startup log (256 cap): got '" + lines.back() + "'");
    }

    // Large-count detail cap for inactive add-ons too.
    {
        std::vector<DlcStartupLogEntry> many_inactive;
        for (size_t i = 0; i < 40; ++i) {
            char label[17];
            std::snprintf(label, sizeof(label), "INACTDL%09zu", i);
            many_inactive.push_back({"Synthetic Inactive " + std::string(label), label, false});
        }
        const std::vector<std::string> lines = FormatDlcStartupLog(many_inactive);
        CHECK_MSG(lines.size() == 1 + kDlcStartupLogDetailLimit + 1,
                  "Startup log (40 inactive cap): expected summary + 32 detail + 1 remainder line");
        CHECK_MSG(lines.back() == "DLC: 8 additional inactive add-ons not listed",
                  "Startup log (40 inactive cap): got '" + lines.back() + "'");
    }

    // AppContent lookup/list/mount/enqueue paths in src/runtime_content.c must not log per query.
    const auto calls_stdio_log = [](std::string_view text) {
        constexpr std::array<std::string_view, 8> kLogCalls = {
            "printf(", "fprintf(", "vprintf(", "vfprintf(", "puts(", "fputs(", "putchar(", "fwrite(",
        };
        for (std::string_view call : kLogCalls) {
            size_t pos = text.find(call);
            while (pos != std::string_view::npos) {
                const bool boundary =
                    pos == 0 || !(std::isalnum(static_cast<unsigned char>(text[pos - 1])) || text[pos - 1] == '_');
                if (boundary) {
                    return true;
                }
                pos = text.find(call, pos + 1);
            }
        }
        return false;
    };
    const std::string content_src = ReadSource("src/runtime_content.c");
    for (const char* fn_name : {"addon_list(", "addon_mount(", "addon_enqueue_download(", "addon_info("}) {
        const size_t start = content_src.find(fn_name);
        const size_t end = start == std::string::npos ? std::string::npos : content_src.find("\n}", start);
        CHECK_MSG(start != std::string::npos && end != std::string::npos,
                  std::string("src/runtime_content.c missing ") + fn_name);
        if (start != std::string::npos && end != std::string::npos) {
            const std::string body = content_src.substr(start, end - start);
            CHECK_MSG(!calls_stdio_log(body),
                      std::string("src/runtime_content.c ") + fn_name + " must not spam logs");
        }
    }
}

} // namespace

extern "C" int runtime_content_addon(const char* label, const char*) {
    if (label && refused_addon_labels.contains(label)) {
        return -1;
    }
    registered_addons.emplace_back(label);
    return 0;
}

int main(int argc, char** argv) {
    const fs::path scratch =
        fs::temp_directory_path() /
        ("aln-addon-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    g_isolated_scratch = NormalizeTestPath(scratch);
    AssertIsolatedPath(g_isolated_scratch);
    TestCatalog();
    TestIdentityAndDiagnostics(scratch);
    TestInstalledContractAndRuntime(scratch);
    TestBatchAndPageViews(scratch);
    TestAddonRemoval(scratch);
    TestBundlesAndCatalogConsistency(scratch);
    TestPackageIntegrityAndStorage(scratch);
    TestSupportedBuildParity(scratch);
    TestLanguageParity(scratch);
    TestStartupDlcLogging(scratch);
    TestLauncherContracts();
    TestRealPackages(scratch, argc, argv);
    std::error_code ec;
    fs::remove_all(scratch, ec);
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
