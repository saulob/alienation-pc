#include "addon_install.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <thread>

#include "dlc_view.h"
#include "installed_files.h"
#include "localization/ui_text.h"
#include "path_links.h"
#include "pkg_extract.h"
#include "utf8.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace aln {
namespace fs = std::filesystem;
namespace {

constexpr const char* kMarker = ".aln_addon";
constexpr const char* kFileList = ".aln_addon_files";
constexpr uint64_t kMaxPackageBytes = 512ull << 20;
constexpr uint64_t kMaxExtractedBytes = 256ull << 20;
constexpr uint64_t kFreeSpaceMargin = 16ull << 20;

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

std::string ReadSmall(const fs::path& file) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(file, ec)) || fs::file_size(file, ec) > 65536 || ec) {
        return {};
    }
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

bool PlainDirectory(const fs::path& dir) {
#ifdef _WIN32
    const DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        return false;
    }
#endif
    std::error_code ec;
    return fs::is_directory(fs::symlink_status(dir, ec)) && !ec;
}

// Check only the managed addcont subtree; an owner-controlled junction above game/ is resolved by AddonRoot.
bool PlainAncestors(fs::path dir) {
    std::error_code ec;
    dir = fs::absolute(dir, ec).lexically_normal();
    if (ec || dir.empty()) {
        return false;
    }
    const fs::path boundary = dir.parent_path().parent_path();
    for (; !dir.empty(); dir = dir.parent_path()) {
#ifdef _WIN32
        const DWORD attr = GetFileAttributesW(dir.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
            return false;
        }
#endif
        const fs::file_status status = fs::symlink_status(dir, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) {
            return false;
        }
        if (!ec && fs::exists(status) && !fs::is_directory(status)) {
            return false;
        }
        if (dir == boundary || dir == dir.parent_path()) {
            break;
        }
    }
    return true;
}

InstallResult Failure(InstallStatus status, std::string detail) {
    InstallResult result;
    result.status = status;
    result.detail = std::move(detail);
    return result;
}

struct Stage {
    fs::path path;
    std::string* exception_note = nullptr;

    std::string Cleanup() {
        const fs::path current = path;
        path.clear();
        return current.empty() ? std::string() : CleanupAddonStaging(current);
    }

    ~Stage() {
        if (path.empty()) {
            return;
        }
        const std::string pending = Cleanup();
        if (!pending.empty()) {
            if (exception_note) {
                *exception_note = pending;
            }
            std::fprintf(stderr, "%s\n", pending.c_str());
        }
    }
};

std::string DisplayNameFor(const Addon& addon) {
    return !addon.friendly_name.empty() ? addon.friendly_name : (!addon.title.empty() ? addon.title : addon.label);
}

std::string UnknownReason(const Package& pkg, std::string_view title_id) {
    const std::string category = SfoString(pkg.sfo(), "CATEGORY");
    const std::string sfo_title = SfoString(pkg.sfo(), "TITLE_ID");
    const std::string sfo_cid = SfoString(pkg.sfo(), "CONTENT_ID");
    if (category != "ac") {
        return "Package CATEGORY is not ac";
    }
    if (sfo_title != title_id) {
        return "Package TITLE_ID does not match active title";
    }
    if (!pkg.content_id().empty() && pkg.content_id() != sfo_cid) {
        return "Package header CONTENT_ID differs from param.sfo CONTENT_ID";
    }
    const std::string_view expected_prefix = ExpectedDlcContentPrefix(title_id);
    if (expected_prefix.empty()) {
        return "Active title has no supported DLC catalog";
    }
    if (sfo_cid.size() != 36 || std::string_view(sfo_cid).substr(0, expected_prefix.size()) != expected_prefix) {
        return "Package publisher/content prefix does not match supported catalog";
    }
    if (!IsSafeEntitlementLabel(std::string_view(sfo_cid).substr(20))) {
        return "Package entitlement label is not syntactically valid";
    }
    return "Package CONTENT_ID/label is not in the supported DLC catalog";
}

bool IsFatalStorageError(const InstallResult& result, const fs::path& root) {
    if (result.status == InstallStatus::kNoSpace) {
        return true;
    }
    if (result.status == InstallStatus::kForeignFolder) {
        return root.empty() || !PlainAncestors(root);
    }
    return false;
}

std::string PeekFriendlyName(const fs::path& file, std::string_view title_id) {
    Package pkg;
    if (pkg.Open(file).ok()) {
        Addon addon;
        if (CatalogAddonIdentity(pkg.sfo(), title_id, addon) && pkg.content_id() == addon.content_id) {
            return DisplayNameFor(addon);
        }
    }
    return Utf8(file.filename());
}

bool ValidateInstalledAddonDir(const fs::path& dir, std::string_view title_id, Addon& addon,
                               const DlcProfile* expected_profile) {
    if (!PlainDirectory(dir) || !PlainDirectory(dir / "sce_sys")) {
        return false;
    }
    const std::string sfo = ReadSmall(dir / "sce_sys" / "param.sfo");
    if (expected_profile) {
        if (!CatalogAddonIdentity(sfo, title_id, addon) || addon.content_id != expected_profile->content_id ||
            addon.label != expected_profile->label) {
            return false;
        }
    } else if (!CatalogAddonIdentity(sfo, title_id, addon)) {
        return false;
    }
    if (dir.filename() != addon.label || ReadSmall(dir / kMarker) != addon.content_id + "\n") {
        return false;
    }
    std::error_code walk_ec;
    for (fs::recursive_directory_iterator j(dir, walk_ec), last; !walk_ec && j != last; j.increment(walk_ec)) {
#ifdef _WIN32
        const DWORD attr = GetFileAttributesW(j->path().c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
            return false;
        }
#endif
        const fs::file_status s = j->symlink_status(walk_ec);
        if (walk_ec || (!fs::is_regular_file(s) && !fs::is_directory(s))) {
            return false;
        }
    }
    return !walk_ec;
}

// Removes an add-on folder. The installer's files are those of its list; versions up to 0.3.0 wrote none, and only the
// package's metadata is known of the add-ons they installed.
Retired RetireAddon(const fs::path& dir, const fs::path& keep_as, std::error_code& ec) {
    const FileList list = ReadFileList(dir / kFileList);
    const std::optional<FileStamp> finished = StampOf(dir / kMarker);
    const auto own = [&](const std::string& name, const fs::path& file) {
        if (name == kFileList) {
            return true;
        }
        if (!list.empty()) {
            return Unchanged(list, name, file);
        }
        const std::optional<FileStamp> now = StampOf(file);
        return name.starts_with("sce_sys/") && IsPackageEntryName(name.substr(8)) && now && NotNewer(*now, finished);
    };
    Retired retired;
    for (int attempt = 0; attempt < 10 && !retired.done; ++attempt) {
        if (attempt > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        retired = RetireFolder(dir, kMarker, own, keep_as, ec);
    }
    return retired;
}

} // namespace

std::string CleanupAddonStaging(const fs::path& directory) {
    if (!Utf8(directory.filename()).starts_with(".install-")) {
        return "Refused cleanup of a non-staging directory: " + Utf8(directory);
    }
    for (int attempt = 0; attempt < 10; ++attempt) {
        std::error_code ec;
        if (RemoveOwnedTree(directory, ec)) {
            return {};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return "DLC staging cleanup pending: " + Utf8(directory) +
           ". Close other programs and move this temporary folder aside before retrying.";
}

fs::path AddonRoot(const GameRoots& roots, std::string_view title_id) {
    if (!IsSafeTitleId(title_id) || roots.prepared.empty()) {
        return {};
    }
    std::error_code ec;
    const fs::path absolute = fs::weakly_canonical(fs::absolute(roots.prepared, ec), ec);
    if (ec || absolute.empty() || absolute == absolute.root_path()) {
        return {};
    }
    const fs::path game = fs::weakly_canonical(absolute.parent_path(), ec);
    return ec || game.empty() || game == game.root_path() ? fs::path() : game / "addcont" / std::string(title_id);
}

GameRoots AddonRootsForApp0(const fs::path& app0) {
    fs::path path = fs::absolute(app0).lexically_normal();
    while (path.filename().empty() && path != path.parent_path()) {
        path = path.parent_path();
    }
    return {path.parent_path(), {}};
}

bool AddonFitsFreeSpace(uint64_t available, uint64_t extracted_bytes) {
    return extracted_bytes <= kMaxExtractedBytes && available >= extracted_bytes + kFreeSpaceMargin;
}

bool AddonIdentity(const std::string& sfo, std::string_view title_id, Addon& addon) {
    if (!IsSafeTitleId(title_id) || SfoString(sfo, "CATEGORY") != "ac" || SfoString(sfo, "TITLE_ID") != title_id) {
        return false;
    }
    const std::string id = SfoString(sfo, "CONTENT_ID");
    // PS4 content ID: <6-char publisher>-<TITLE_ID>_00-<16-char label> (36 bytes).
    if (id.size() != 36 || id[6] != '-' || id.substr(7, 9) != title_id || id.substr(16, 4) != "_00-" ||
        !IsSafeEntitlementLabel(std::string_view(id).substr(20))) {
        return false;
    }
    if (!std::all_of(id.begin(), id.begin() + 6,
                     [](unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); })) {
        return false;
    }
    const GameBuild* supported = nullptr;
    for (const GameBuild& build : SupportedBuilds()) {
        if (build.title_id == title_id) {
            supported = &build;
            break;
        }
    }
    if (!supported || id.substr(0, 19) != std::string(supported->content_id).substr(0, 19)) {
        return false;
    }
    addon.content_id = id;
    addon.label = id.substr(20);
    addon.title = SfoString(sfo, "TITLE");
    if (const DlcProfile* profile = FindDlcByContentId(id); profile && profile->title_id == title_id) {
        addon.friendly_name = profile->friendly_name;
    } else {
        addon.friendly_name.clear();
    }
    return true;
}

bool CatalogAddonIdentity(const std::string& sfo, std::string_view title_id, Addon& addon) {
    if (!AddonIdentity(sfo, title_id, addon)) {
        return false;
    }
    const DlcProfile* profile = FindDlcByContentId(addon.content_id);
    if (!profile || title_id != profile->title_id || addon.label != profile->label) {
        return false;
    }
    addon.friendly_name = profile->friendly_name;
    return true;
}

std::vector<Addon> InstalledAddons(const GameRoots& roots, std::string_view title_id,
                                   std::vector<std::string>* diagnostics) {
    std::vector<Addon> out;
    const fs::path root = AddonRoot(roots, title_id);
    const auto note = [&](const std::string& text) {
        if (diagnostics) {
            diagnostics->push_back(text);
        }
    };
    if (root.empty() || !PlainAncestors(root)) {
        note("Unsafe managed add-on root: " + Utf8(root));
        return out;
    }
    if (!PlainDirectory(root)) {
        return out;
    }
    std::error_code ec;
    for (fs::directory_iterator i(root, ec), end; !ec && i != end; i.increment(ec)) {
        const fs::path dir = i->path();
        Addon addon;
        if (!ValidateInstalledAddonDir(dir, title_id, addon, nullptr)) {
            note("Skipping uncatalogued/invalid/incomplete/unsafe add-on: " + Utf8(dir.filename()));
            continue;
        }
        addon.directory = dir;
        out.push_back(std::move(addon));
        if (out.size() == kMaxInstalledAddons) {
            break;
        }
    }
    std::sort(out.begin(), out.end(), [](const Addon& a, const Addon& b) { return a.label < b.label; });
    return out;
}

InstallResult InstallAddon(const fs::path& source, const GameRoots& roots, std::string_view title_id,
                           const InstallHooks& hooks, const ActiveGameContext& active_game,
                           std::string_view source_type) {
    std::string cleanup_note;
    try {
        if (!IsSafeTitleId(title_id)) {
            return Failure(InstallStatus::kWrongGame, "No supported active title");
        }
        std::error_code source_ec;
        if (!fs::is_regular_file(source, source_ec) || fs::file_size(source, source_ec) > kMaxPackageBytes ||
            source_ec) {
            return Failure(InstallStatus::kNotPackage, "Expected a readable local DLC package, at most 512 MiB");
        }
        Package pkg;
        PackageResult result = pkg.Open(source);
        if (!result.ok()) {
            return Failure(InstallStatus::kNotPackage, result.detail);
        }
        Addon addon;
        if (!CatalogAddonIdentity(pkg.sfo(), title_id, addon) || pkg.content_id() != addon.content_id) {
            const std::string category = SfoString(pkg.sfo(), "CATEGORY");
            const std::string reason = UnknownReason(pkg, title_id);
            InstallResult rejected =
                Failure(category == "ac" ? InstallStatus::kUnsupportedDlc : InstallStatus::kWrongGame, reason);
            rejected.diagnostics =
                DiagnoseUnknownDlcPackage(source, pkg, title_id, reason, source_type, active_game);
            return rejected;
        }
        const std::string display = DisplayNameFor(addon);
        if (IsDlcBundle(addon.content_id)) {
            InstallResult bundle = Failure(InstallStatus::kUnsupportedDlc, display);
            bundle.dlc_bundle = true;
            bundle.recognition = "DLC: bundle " + display + " label=" + addon.label + " not installed";
            return bundle;
        }
        const std::vector<Addon> installed = InstalledAddons(roots, title_id);
        for (const Addon& old : installed) {
            if (old.label == addon.label) {
                if (old.content_id != addon.content_id) {
                    return Failure(InstallStatus::kForeignFolder, "Conflicting add-on identity at " + Utf8(old.directory));
                }
                InstallResult up_to_date = Failure(InstallStatus::kUpToDate, "DLC already installed: " + display);
                up_to_date.recognition = "DLC: already installed " + display;
                return up_to_date;
            }
        }
        if (installed.size() >= kMaxInstalledAddons) {
            return Failure(InstallStatus::kWriteFailed, "Add-on limit reached");
        }
        result = pkg.LoadFiles();
        if (!result.ok()) {
            return Failure(InstallStatus::kUnsupportedPackage, result.detail);
        }
        const uint64_t total = pkg.extracted_bytes();
        if (total > kMaxExtractedBytes) {
            return Failure(InstallStatus::kIncomplete, "DLC payload and metadata exceed 256 MiB installer limit");
        }
        const fs::path root = AddonRoot(roots, title_id);
        const fs::path target = root / addon.label;
        if (root.empty() || !PlainAncestors(root)) {
            return Failure(InstallStatus::kForeignFolder,
                           "Unsafe managed add-on directory (symlinks/reparse points inside managed subtree are "
                           "unsupported): " +
                               Utf8(root));
        }
        std::error_code ec;
        if (fs::exists(target, ec) || ec) {
            return Failure(InstallStatus::kForeignFolder,
                           "DLC destination exists or cannot be checked: " + Utf8(target) +
                               ". Close the game, move this incomplete/conflicting folder aside, then retry. Nothing "
                               "was overwritten.");
        }
        fs::create_directories(root, ec);
        if (ec) {
            return Failure(InstallStatus::kWriteFailed, ec.message());
        }
        const fs::space_info space = fs::space(root, ec);
        if (ec || !AddonFitsFreeSpace(space.available, total)) {
            return Failure(InstallStatus::kNoSpace, "Insufficient free space at " + Utf8(root));
        }
        Stage stage;
        stage.exception_note = &cleanup_note;
        const auto fail_staged = [&](InstallStatus status, std::string detail) {
            const std::string pending = stage.Cleanup();
            if (!pending.empty()) {
                detail += (detail.empty() ? "" : " ") + pending;
            }
            return Failure(status, std::move(detail));
        };
        for (int n = 0; n < 100; ++n) {
            const fs::path candidate =
                root / (".install-" + addon.label + "-" +
                        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                        std::to_string(n));
            if (fs::create_directory(candidate, ec)) {
                stage.path = candidate;
                break;
            }
            if (ec) {
                return Failure(InstallStatus::kWriteFailed, ec.message());
            }
        }
        if (stage.path.empty()) {
            return Failure(InstallStatus::kWriteFailed, "Cannot create exclusive DLC staging folder");
        }
        if (hooks.phase) {
            hooks.phase("Installing DLC...");
        }
        if (hooks.progress && !hooks.progress(0, total)) {
            return fail_staged(InstallStatus::kCancelled, {});
        }
        result = pkg.Extract(stage.path,
                             [&](uint64_t done, uint64_t) { return !hooks.progress || hooks.progress(done, total); });
        if (!result.ok()) {
            return fail_staged(result.code == PackageResult::kCancelled ? InstallStatus::kCancelled
                                                                        : InstallStatus::kWriteFailed,
                               result.detail);
        }
        Addon extracted;
        if (!CatalogAddonIdentity(ReadSmall(stage.path / "sce_sys" / "param.sfo"), title_id, extracted) ||
            extracted.content_id != addon.content_id) {
            return fail_staged(InstallStatus::kIncomplete, "Extracted DLC metadata differs from package");
        }
        {
            const std::string files = FileListText(stage.path);
            std::ofstream list(stage.path / kFileList, std::ios::binary);
            list << "{\n  " << files << "\n}\n";
            list.close();
            if (files.empty() || !list) {
                return fail_staged(InstallStatus::kWriteFailed, "Cannot write the list of the DLC's files");
            }
            std::ofstream marker(stage.path / kMarker, std::ios::binary);
            marker << addon.content_id << '\n';
            marker.close();
            if (!marker) {
                return fail_staged(InstallStatus::kWriteFailed, "Cannot write DLC completion marker");
            }
        }
        if (hooks.progress && !hooks.progress(total, total)) {
            return fail_staged(InstallStatus::kCancelled, {});
        }
        fs::rename(stage.path, target, ec);
        if (ec) {
            return fail_staged(InstallStatus::kWriteFailed, ec.message());
        }
        stage.path.clear();
        InstallResult out;
        out.files = pkg.file_count();
        out.bytes = pkg.total_bytes();
        out.recognition = "DLC: installed " + display + " label=" + addon.label;
        out.detail = display;
        return out;
    } catch (const std::exception& e) {
        return Failure(InstallStatus::kWriteFailed,
                       std::string(e.what()) + (cleanup_note.empty() ? "" : " " + cleanup_note));
    }
}

std::vector<fs::path> DiscoverDlcPackages(const fs::path& folder) {
    std::vector<fs::path> packages;
    std::error_code ec;
    if (!fs::is_directory(folder, ec) || ec) {
        return packages;
    }
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code item_ec;
        if (!it->is_regular_file(item_ec) || item_ec) {
            continue;
        }
        if (Lower(Utf8(it->path().extension())) == ".pkg") {
            packages.push_back(it->path());
        }
    }
    std::sort(packages.begin(), packages.end(), [](const fs::path& a, const fs::path& b) {
        const std::string na = Utf8(a.filename()), nb = Utf8(b.filename());
        const std::string la = Lower(na), lb = Lower(nb);
        if (la != lb) {
            return la < lb;
        }
        return na < nb;
    });
    return packages;
}

DlcBatchResult InstallAddonsFromFolder(const fs::path& folder, const GameRoots& roots, std::string_view title_id,
                                       const DlcBatchHooks& hooks, const ActiveGameContext& active_game) {
    DlcBatchResult batch;
    const std::vector<fs::path> packages = DiscoverDlcPackages(folder);
    batch.total = packages.size();
    const fs::path root = AddonRoot(roots, title_id);

    for (size_t i = 0; i < packages.size(); ++i) {
        if (hooks.is_cancelled && hooks.is_cancelled()) {
            batch.cancelled = true;
            break;
        }
        const fs::path& file = packages[i];
        const std::string item_name = PeekFriendlyName(file, title_id);
        if (hooks.on_item) {
            hooks.on_item(i + 1, packages.size(), item_name);
        }
        InstallHooks single_hooks;
        single_hooks.progress = [&](uint64_t done, uint64_t total) {
            if (hooks.is_cancelled && hooks.is_cancelled()) {
                return false;
            }
            return !hooks.progress || hooks.progress(done, total);
        };
        const InstallResult result = InstallAddon(file, roots, title_id, single_hooks, active_game, "folder batch");
        if (result.status == InstallStatus::kInstalled) {
            ++batch.installed;
            batch.log_lines.push_back("DLC: installed " + item_name + " (" + std::to_string(i + 1) + "/" +
                                      std::to_string(packages.size()) + ")");
        } else if (result.status == InstallStatus::kUpToDate) {
            ++batch.already_installed;
            batch.log_lines.push_back("DLC: already installed " + item_name);
        } else if (result.status == InstallStatus::kCancelled) {
            batch.cancelled = true;
            if (!result.detail.empty()) {
                batch.log_lines.push_back("DLC: cancelled (" + result.detail + ")");
            }
            break;
        } else if (result.dlc_bundle) {
            ++batch.bundles;
            batch.log_lines.push_back("DLC: bundle " + item_name + " skipped: the game uses the add-ons it contains");
        } else if (result.status == InstallStatus::kUnsupportedDlc || result.status == InstallStatus::kWrongGame) {
            ++batch.unknown;
            batch.log_lines.push_back("DLC: unsupported package " + Utf8(file.filename()) + " (" + result.detail + ")");
            if (!result.diagnostics.empty()) {
                batch.diagnostics.push_back(result.diagnostics);
            }
        } else {
            ++batch.failed;
            batch.log_lines.push_back("DLC: failed " + Utf8(file.filename()) + " (" + result.detail + ")");
            if (IsFatalStorageError(result, root)) {
                batch.fatal_storage_error = true;
                batch.fatal_detail = result.detail;
                break;
            }
        }
    }
    return batch;
}

std::string FormatDlcBatchSummary(const DlcBatchResult& batch) {
    return "Installed: " + std::to_string(batch.installed) +
           "\nAlready installed: " + std::to_string(batch.already_installed) +
           "\nUnknown: " + std::to_string(batch.unknown) +
           "\nFailed: " + std::to_string(batch.failed) +
           (batch.bundles ? "\nBundles skipped: " + std::to_string(batch.bundles) : std::string());
}

InstallMessage DescribeAddonInstall(const InstallResult& result) {
    if (result.status == InstallStatus::kUpToDate) {
        return {Tr("DLC already installed"), result.detail};
    }
    if (result.ok()) {
        const std::string name = result.detail.empty() ? result.recognition : result.detail;
        return {Tr("DLC installed"), name + Tr(". Start or restart the game to use installed DLC.")};
    }
    if (result.dlc_bundle) {
        return {Tr("DLC bundle"),
                result.detail + Tr(" is a bundle: the game uses only the add-ons it contains. Install their own "
                                   "packages. Nothing was installed.")};
    }
    if (result.status == InstallStatus::kUnsupportedDlc) {
        return {Tr("DLC not supported yet"),
                Tr("This DLC package is not supported yet. Details were written to the session log.")};
    }
    if (result.status == InstallStatus::kWrongGame) {
        return {Tr("Not a supported DLC package"),
                Tr("Select a compatible Alienation DLC package (.pkg). Details were written to the session log.")};
    }
    if (result.status == InstallStatus::kCancelled) {
        return {Tr("DLC installation cancelled"),
                std::string(Tr("Existing files were kept.")) + (result.detail.empty() ? "" : " " + result.detail)};
    }
    return {Tr("DLC installation failed"), result.detail};
}

AddonRemoveResult RemoveAddon(const GameRoots& roots, std::string_view title_id, std::string_view label,
                              const AddonRemoveOptions& options) {
    AddonRemoveResult out;
    out.label = std::string(label);
    if (options.game_running) {
        out.status = AddonRemoveStatus::kGameRunning;
        out.detail = "Close the game before removing DLC.";
        return out;
    }
    if (!IsSafeTitleId(title_id) || !IsSafeEntitlementLabel(label)) {
        out.status = AddonRemoveStatus::kUnknownCatalog;
        out.detail = "Invalid DLC title or entitlement label.";
        return out;
    }
    const DlcProfile* profile = FindDlcByLabel(title_id, label);
    if (!profile) {
        out.status = AddonRemoveStatus::kUnknownCatalog;
        out.detail = "DLC is not in the supported catalog.";
        return out;
    }
    out.display_name = DlcDisplayName(profile->friendly_name);

    const fs::path root = AddonRoot(roots, title_id);
    if (root.empty() || !PlainAncestors(root)) {
        out.status = AddonRemoveStatus::kUnsafeOrInvalid;
        out.detail = "Unsafe managed DLC directory: " + ScrubText(Utf8(root), options.scrub_facts);
        return out;
    }
    const fs::path target = root / std::string(label);
    if (target.parent_path() != root || target.filename() != label) {
        out.status = AddonRemoveStatus::kUnsafeOrInvalid;
        out.detail = "Refused path outside managed DLC directory.";
        return out;
    }

    std::error_code ec;
    const fs::file_status st = fs::symlink_status(target, ec);
    if (ec == std::errc::no_such_file_or_directory || (!ec && !fs::exists(st))) {
        out.status = AddonRemoveStatus::kNotInstalled;
        out.detail = "DLC is not installed.";
        return out;
    }
    if (ec) {
        out.status = AddonRemoveStatus::kUnsafeOrInvalid;
        out.detail = "Cannot inspect DLC directory: " + ScrubText(Utf8(target), options.scrub_facts);
        return out;
    }

    Addon validated;
    if (!ValidateInstalledAddonDir(target, title_id, validated, profile)) {
        out.status = AddonRemoveStatus::kUnsafeOrInvalid;
        out.detail = "Refused to remove incomplete, mismatched or unsafe DLC directory: " +
                     ScrubText(Utf8(target), options.scrub_facts);
        return out;
    }

    if (HoldsMount(target)) {
        out.status = AddonRemoveStatus::kUnsafeOrInvalid;
        out.detail = "Refused to remove a DLC directory with something mounted in it: " +
                     ScrubText(Utf8(target), options.scrub_facts);
        return out;
    }

    // Rename aside inside the managed root before deleting so locked files fail atomically.
    fs::path aside;
    for (int n = 0; n < 100; ++n) {
        const fs::path candidate =
            root / (".removing-" + std::string(label) + "-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                    std::to_string(n));
        if (!fs::exists(fs::symlink_status(candidate, ec))) {
            aside = candidate;
            break;
        }
    }
    if (aside.empty()) {
        out.status = AddonRemoveStatus::kRemoveFailed;
        out.detail = "Could not allocate temporary removal path.";
        return out;
    }
    ec.clear();
    fs::rename(target, aside, ec);
    if (ec) {
        out.status = AddonRemoveStatus::kRemoveFailed;
        out.detail = ScrubText("Could not remove DLC folder (" + ec.message() + "): " + Utf8(target),
                               options.scrub_facts);
        return out;
    }
    const Retired retired =
        RetireAddon(aside, root.parent_path() / (std::string(title_id) + "-" + std::string(label) + ".kept-files"), ec);
    if (!retired.done) {
        out.status = AddonRemoveStatus::kRemoveFailed;
        out.detail = ScrubText("Could not finish removing temporary folder: " + Utf8(aside), options.scrub_facts);
        return out;
    }
    out.kept = retired.kept;
    out.status = AddonRemoveStatus::kRemoved;
    return out;
}

AddonRemoveAllResult RemoveAllAddons(const GameRoots& roots, std::string_view title_id,
                                     const AddonRemoveOptions& options) {
    AddonRemoveAllResult batch;
    if (options.game_running) {
        batch.blocked_by_game = true;
        batch.detail = "Close the game before removing DLC.";
        return batch;
    }
    if (!IsSafeTitleId(title_id) || !TitleHasCatalogDlc(title_id)) {
        return batch;
    }
    const fs::path root = AddonRoot(roots, title_id);
    if (root.empty() || !PlainAncestors(root)) {
        batch.detail = "Unsafe managed DLC directory: " + ScrubText(Utf8(root), options.scrub_facts);
        batch.log_lines.push_back("DLC: " + batch.detail);
        return batch;
    }

    std::vector<const DlcProfile*> ordered;
    for (const DlcProfile& profile : DlcCatalog()) {
        if (profile.title_id == title_id) {
            ordered.push_back(&profile);
        }
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const DlcProfile* a, const DlcProfile* b) {
        const std::string da = DlcDisplayName(a->friendly_name);
        const std::string db = DlcDisplayName(b->friendly_name);
        const std::string la = Lower(da), lb = Lower(db);
        if (la != lb) {
            return la < lb;
        }
        return da != db ? da < db : std::string_view(a->label) < std::string_view(b->label);
    });

    for (const DlcProfile* profile : ordered) {
        std::error_code ec;
        const fs::path target = root / profile->label;
        const fs::file_status st = fs::symlink_status(target, ec);
        if (ec == std::errc::no_such_file_or_directory || (!ec && !fs::exists(st))) {
            continue;
        }
        const AddonRemoveResult res = RemoveAddon(roots, title_id, profile->label, options);
        if (res.status == AddonRemoveStatus::kRemoved) {
            ++batch.removed;
            batch.log_lines.push_back("DLC: removed " + res.display_name);
            if (!res.kept.empty()) {
                ++batch.kept;
                batch.log_lines.push_back("DLC: files that were not the package's kept in " + Utf8(res.kept.filename()));
            }
        } else if (res.status == AddonRemoveStatus::kNotInstalled) {
            continue;
        } else {
            ++batch.failed;
            batch.log_lines.push_back("DLC: could not remove " + res.display_name + ": " + res.detail);
        }
    }
    return batch;
}

std::string FormatDlcRemoveAllSummary(const AddonRemoveAllResult& result) {
    return "Removed: " + std::to_string(result.removed) + "\nFailed: " + std::to_string(result.failed);
}

} // namespace aln
