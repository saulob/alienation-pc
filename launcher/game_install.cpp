#include "game_install.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iterator>
#include <optional>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "boot_image.h"
#include "build_diagnostics.h"
#include "crypto.h"
#include "localization/ui_text.h"
#include "pkg_extract.h"
#include "utf8.h"

namespace aln {
namespace {

namespace fs = std::filesystem;

constexpr uint64_t kSpaceMargin = 256ull << 20;
constexpr int kRenameAttempts = 10;

InstallResult Failure(InstallStatus status, std::string detail = {}) {
    InstallResult result;
    result.status = status;
    result.detail = std::move(detail);
    return result;
}

fs::path WithSuffix(const fs::path& dir, const char* suffix) {
    return dir.parent_path() / (dir.filename().native() + PathFromUtf8(suffix).native());
}

bool IsWithin(const fs::path& child, const fs::path& parent) {
    const fs::path relative = child.lexically_relative(parent);
    return !relative.empty() && *relative.begin() != "..";
}

fs::path Normal(const fs::path& path) {
    std::error_code ec;
    const fs::path absolute = fs::weakly_canonical(fs::absolute(path, ec), ec);
    return (ec ? path : absolute).lexically_normal();
}

// The antivirus scanner can hold a freshly written folder for a moment.
bool RenameWithRetry(const fs::path& from, const fs::path& to) {
    for (int attempt = 0; attempt < kRenameAttempts; ++attempt) {
        std::error_code ec;
        fs::rename(from, to, ec);
        if (!ec) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    return false;
}

// Hard links need both paths on one volume: the drive on Windows, the device of the nearest existing folder elsewhere.
bool SameVolume(const fs::path& a, const fs::path& b) {
#ifdef _WIN32
    return a.root_name() == b.root_name();
#else
    const auto device = [](fs::path path) {
        std::error_code ec;
        while (!path.empty() && !fs::exists(path, ec)) {
            path = path.parent_path();
        }
        struct stat info;
        return !path.empty() && stat(path.c_str(), &info) == 0 ? std::optional<dev_t>(info.st_dev) : std::nullopt;
    };
    const auto first = device(a), second = device(b);
    return first && second && *first == *second;
#endif
}

// An existing folder is only replaced when it is empty or already holds what the installer writes there.
bool IsReplaceable(const fs::path& dir, const char* own_file) {
    std::error_code ec;
    if (!fs::exists(dir, ec)) {
        return true;
    }
    return fs::is_directory(dir, ec) && (fs::is_empty(dir, ec) || fs::exists(dir / own_file, ec));
}

bool RemoveOwnedTree(const fs::path& path, std::error_code& ec);

class StagingGuard {
public:
    explicit StagingGuard(fs::path dir) : dir_(std::move(dir)) {}
    ~StagingGuard() {
        if (armed_) {
            std::error_code ec;
            RemoveOwnedTree(dir_, ec);
        }
    }
    void Release() { armed_ = false; }

private:
    fs::path dir_;
    bool armed_ = true;
};

struct SourceFile {
    fs::path relative;
    uint64_t size;
};

bool IsLinkOrJunction(const fs::path& path) {
    std::error_code ec;
    if (fs::is_symlink(fs::symlink_status(path, ec))) {
        return true;
    }
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return false;
#endif
}

bool RemoveReparsePoint(const fs::path& path, std::error_code& ec) {
#ifdef _WIN32
    if (RemoveDirectoryW(path.c_str()) || DeleteFileW(path.c_str())) {
        return true;
    }
    ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
    return false;
#else
    return fs::remove(path, ec);
#endif
}

// A reparse point is removed itself, never followed: libc++'s remove_all recurses into a Windows junction.
bool RemoveOwnedTree(const fs::path& path, std::error_code& ec) {
    ec.clear();
    if (IsLinkOrJunction(path)) {
        return RemoveReparsePoint(path, ec);
    }
    fs::remove_all(path, ec);
    return !ec;
}

bool HasLinkedComponent(const fs::path& path) {
    std::error_code ec;
    const fs::path absolute = fs::absolute(path, ec);
    if (ec || !absolute.is_absolute()) {
        return true;
    }
    fs::path prefix = absolute.root_path();
    for (const auto& part : absolute.relative_path()) {
        if (part.empty() || part == ".") {
            continue;
        }
        prefix /= part;
        if (IsLinkOrJunction(prefix)) {
            return true;
        }
    }
    return false;
}

bool HasProtectedSegment(const fs::path& path) {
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

bool UnsafeSourcePath(const fs::path& path) {
    return path.empty() || HasProtectedSegment(path) || HasLinkedComponent(path);
}

// Skipped as scripts/game_view.py skips them: extraction leftovers, markers and installer staging/backup folders.
bool IsSkipped(const fs::path& name) {
    const std::string text = Utf8(name);
    return text == ".pkg_extracted" || text == kPreparedMarker || (text.size() > 5 && text.ends_with(".part")) ||
           text.ends_with(".install-temp") || text.ends_with(".install-backup") || text.ends_with(".install-update") ||
           text.ends_with(".removing");
}

std::string JsonQuote(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out + "\"";
}

struct CopyContext {
    const InstallHooks* hooks;
    uint64_t done, total;
    bool cancelled;
};

enum class Transfer { kLinked, kCopied, kCancelled, kFailed };

#ifdef _WIN32
DWORD CALLBACK CopyProgress(LARGE_INTEGER, LARGE_INTEGER transferred, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD,
                            HANDLE, HANDLE, LPVOID data) {
    auto* context = static_cast<CopyContext*>(data);
    if (context->hooks->progress &&
        !context->hooks->progress(context->done + uint64_t(transferred.QuadPart), context->total)) {
        context->cancelled = true;
        return PROGRESS_CANCEL;
    }
    return PROGRESS_CONTINUE;
}

// A hard link costs no space; another drive gets a copy.
Transfer TransferFile(const fs::path& from, const fs::path& to, CopyContext& copy, std::string& error) {
    if (CreateHardLinkW(to.c_str(), from.c_str(), nullptr)) {
        return Transfer::kLinked;
    }
    if (CopyFileExW(from.c_str(), to.c_str(), CopyProgress, &copy, nullptr, COPY_FILE_FAIL_IF_EXISTS)) {
        return Transfer::kCopied;
    }
    error = "error " + std::to_string(GetLastError());
    return copy.cancelled ? Transfer::kCancelled : Transfer::kFailed;
}
#else
Transfer TransferFile(const fs::path& from, const fs::path& to, CopyContext& copy, std::string& error) {
    std::error_code ec;
    fs::create_hard_link(from, to, ec);
    if (!ec) {
        return Transfer::kLinked;
    }
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!in || !out) {
        error = "cannot open the file";
        return Transfer::kFailed;
    }
    std::vector<char> block(1u << 20);
    uint64_t transferred = 0;
    while (in.read(block.data(), std::streamsize(block.size())).gcount() > 0) {
        out.write(block.data(), in.gcount());
        transferred += uint64_t(in.gcount());
        if (!out) {
            error = "cannot write the file";
            return Transfer::kFailed;
        }
        if (copy.hooks->progress && !copy.hooks->progress(copy.done + transferred, copy.total)) {
            copy.cancelled = true;
            return Transfer::kCancelled;
        }
    }
    if (!in.eof() || !out.flush()) {
        error = "cannot copy the file";
        return Transfer::kFailed;
    }
    return Transfer::kCopied;
}
#endif

InstallStatus FromCheck(const GameCheck& check) {
    switch (check.state) {
    case GameFileState::kValid: return InstallStatus::kInstalled;
    case GameFileState::kMissing: return InstallStatus::kIncomplete;
    case GameFileState::kReadError: return InstallStatus::kReadFailed;
    case GameFileState::kDifferentVersion:
        return check.detail.starts_with("param.sfo TITLE_ID") || check.detail.starts_with("param.sfo CONTENT_ID")
                   ? InstallStatus::kWrongGame
                   : InstallStatus::kWrongVersion;
    }
    return InstallStatus::kIncomplete;
}

std::string HexDigest(const uint8_t (&digest)[32]) {
    static const char digits[] = "0123456789abcdef";
    std::string hex;
    for (const uint8_t byte : digest) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    return hex;
}

std::string PackageEbootSha256(Package& package) {
    std::vector<uint8_t> eboot;
    uint8_t digest[32];
    if (!package.ReadFile("eboot.bin", 512ull << 20, eboot).ok() || !crypto::Sha256(eboot.data(), eboot.size(), digest)) {
        return {};
    }
    return HexDigest(digest);
}

PackageFacts FactsOf(const fs::path& file, const Package& package, const PackageResult& loaded) {
    PackageFacts facts;
    facts.file_name = Utf8(file.filename());
    std::error_code ec;
    facts.file_size = fs::file_size(file, ec);
    facts.content_id = package.content_id();
    facts.entries = package.entry_count();
    facts.files = package.file_count();
    facts.declared_bytes = package.total_bytes();
    facts.inner_readable = loaded.ok();
    facts.inner_problem = loaded.detail;
    return facts;
}

// An Alienation build the port does not support is refused with its diagnostics in the log; anything else keeps its
// failure. The selection is only read, and no diagnosis lets an installation go on.
InstallResult UnsupportedOrFailure(const GameCheck& check, DiagnosisRequest request, std::span<const GameBuild> builds,
                                   const InstallHooks& hooks) {
    if (check.state != GameFileState::kDifferentVersion) {
        return Failure(FromCheck(check), check.detail);
    }
    if (hooks.phase) {
        hooks.phase("Analyzing this version of the game...");
    }
    request.refusal = check.detail;
    request.builds = builds;
    request.cancelled = [&hooks] { return hooks.progress && !hooks.progress(0, 0); };
    BuildDiagnosis diagnosis = DiagnoseUnsupportedBuild(request);
    if (diagnosis.cancelled) {
        return Failure(InstallStatus::kCancelled);
    }
    InstallResult result = Failure(diagnosis.classification == SourceClass::kAlienation ? InstallStatus::kUnsupportedBuild
                                                                                        : FromCheck(check),
                                   check.detail);
    result.diagnostics = std::move(diagnosis.lines);
    return result;
}

InstallResult UnsupportedOrFailure(const GameCheck& check, const fs::path& folder, std::span<const GameBuild> builds,
                                   const InstallHooks& hooks) {
    if (check.state != GameFileState::kDifferentVersion) {
        return Failure(FromCheck(check), check.detail);
    }
    const std::unique_ptr<GameSource> source = OpenFolderSource(folder);
    DiagnosisRequest request;
    request.source = source.get();
    std::vector<uint8_t> sfo;
    if (std::unique_ptr<SourceReader> file = source->Open("sce_sys/param.sfo"); file && file->Size() <= (1u << 20)) {
        file->Read(0, size_t(file->Size()), sfo);
    }
    request.sfo.assign(sfo.begin(), sfo.end());
    return UnsupportedOrFailure(check, std::move(request), builds, hooks);
}

InstallResult UnsupportedOrFailure(const GameCheck& check, const fs::path& file, Package& package, const PackageResult& loaded,
                                   std::span<const GameBuild> builds, const InstallHooks& hooks, std::string context = {}) {
    const std::unique_ptr<GameSource> source = loaded.ok() ? OpenPackageSource(package) : nullptr;
    DiagnosisRequest request;
    request.source = source.get();
    request.sfo = package.sfo();
    request.package = FactsOf(file, package, loaded);
    request.context = std::move(context);
    return UnsupportedOrFailure(check, std::move(request), builds, hooks);
}

// The folders the installer writes: the prepared game and the boot image, each with a staging and a backup folder.
struct Layout {
    explicit Layout(const GamePaths& target)
        : app0(Normal(target.app0)), image(Normal(target.image_dir)), app0_stage(WithSuffix(app0, ".install-temp")),
          app0_backup(WithSuffix(app0, ".install-backup")), image_stage(WithSuffix(image, ".install-temp")),
          image_backup(WithSuffix(image, ".install-backup")) {}

    bool OverlapsManaged(const fs::path& source, bool allow_exact_app0) const {
        const fs::path app0_update = WithSuffix(app0, ".install-update");
        const fs::path app0_removing = WithSuffix(app0, ".removing");
        const fs::path image_removing = WithSuffix(image, ".removing");
        for (const fs::path& own :
             {app0_stage, app0_backup, app0_update, app0_removing, image, image_stage, image_backup, image_removing}) {
            if (source == own || IsWithin(source, own) || IsWithin(own, source)) {
                return true;
            }
        }
        if (source == app0) {
            return !allow_exact_app0;
        }
        return IsWithin(source, app0) || IsWithin(app0, source);
    }

    fs::path app0, image, app0_stage, app0_backup, image_stage, image_backup;
};

bool OverlapsPackageSource(const fs::path& source, const GameRoots& roots, std::span<const GameBuild> builds) {
    if (source.empty() || HasProtectedSegment(source)) {
        return true;
    }
    const fs::path prepared_root = Normal(roots.prepared);
    const fs::path image_root = Normal(roots.image);
    for (const fs::path& root : {prepared_root, image_root}) {
        if (source == root || IsWithin(source, root) || IsWithin(root, source)) {
            return true;
        }
    }
    for (const GameBuild& build : builds) {
        if (Layout(BuildPaths(roots, build)).OverlapsManaged(source, false)) {
            return true;
        }
    }
    return false;
}

// Allows reading an exact prepared build folder (same or another build) while rejecting staging, backup, image,
// ancestor, nested-subdirectory and symlink/junction sources.
bool OverlapsFolderSource(const fs::path& source, const GameRoots& roots, std::span<const GameBuild> builds) {
    if (source.empty() || source == source.root_path() || HasProtectedSegment(source)) {
        return true;
    }
    const fs::path prepared_root = Normal(roots.prepared);
    const fs::path image_root = Normal(roots.image);
    if (source == prepared_root || IsWithin(prepared_root, source) || source == image_root ||
        IsWithin(image_root, source) || IsWithin(source, image_root)) {
        return true;
    }
    for (const GameBuild& build : builds) {
        if (Layout(BuildPaths(roots, build)).OverlapsManaged(source, true)) {
            return true;
        }
    }
    return false;
}

// Creates the parent folders, checks the free space and clears old staging folders.
InstallResult PrepareStaging(const Layout& layout, uint64_t needed) {
    std::error_code ec;
    for (const fs::path& dir : {layout.app0.parent_path(), layout.image.parent_path()}) {
        fs::create_directories(dir, ec);
        if (ec) {
            return Failure(InstallStatus::kWriteFailed, "cannot create " + Utf8(dir) + ": " + ec.message());
        }
    }
    const fs::space_info space = fs::space(layout.app0.parent_path(), ec);
    if (!ec && needed && space.available < needed + kSpaceMargin) {
        return Failure(InstallStatus::kNoSpace,
                       "needs " + std::to_string(needed) + " bytes, " + std::to_string(space.available) + " available");
    }
    for (const fs::path& dir : {layout.app0_stage, layout.image_stage}) {
        if (!RemoveOwnedTree(dir, ec) || fs::exists(dir, ec)) {
            return Failure(InstallStatus::kWriteFailed, "cannot clear " + Utf8(dir));
        }
    }
    return {};
}

// The marker scripts/game_view.py writes, so the development tools see an installed game as prepared. A marker that is
// a link into an installed game is removed, not written through.
bool WriteMarker(const fs::path& app0, const fs::path& source, size_t linked, size_t copied, const GameBuild& build,
                 const char* scope) {
    std::error_code ec;
    fs::remove(app0 / kPreparedMarker, ec);
    std::ofstream marker(app0 / kPreparedMarker, std::ios::binary | std::ios::trunc);
    marker << "{\n  \"layers\": [\n    " << JsonQuote(Utf8(source)) << "\n  ],\n  \"description\": \""
           << build.title_id << ' ' << build.version << "\",\n  \"link\": " << linked << ",\n  \"copy\": " << copied
           << ",\n  \"replaced\": 0,\n  \"version\": \"" << build.version << "\",\n  \"scope\": \"" << scope << "\"\n}";
    return bool(marker.flush());
}

InstallResult Activate(const Layout& layout, StagingGuard& app0_guard, StagingGuard* image_guard);

// Builds the boot image from the staged game, checks both and swaps them in. Until the swap the current installation
// is untouched; a failed swap puts it back.
InstallResult BuildAndActivate(const Layout& layout, StagingGuard& app0_guard, StagingGuard& image_guard,
                               const InstallHooks& hooks, std::span<const GameBuild> builds, const GameBuild& build,
                               uint64_t total) {
    const auto phase = [&](const char* text) {
        if (hooks.phase) {
            hooks.phase(text);
        }
    };
    phase("Preparing the game...");
    if (const std::string error = BuildBootImage(layout.app0_stage, layout.image_stage); !error.empty()) {
        return Failure(InstallStatus::kPrepareFailed, error);
    }

    phase("Verifying the installation...");
    const GameCheck installed = CheckGameFiles({layout.app0_stage, layout.image_stage}, builds);
    if (installed.state != GameFileState::kValid || installed.build != &build) {
        return Failure(InstallStatus::kPrepareFailed, installed.detail);
    }
    if (hooks.progress && !hooks.progress(total, total)) {
        return Failure(InstallStatus::kCancelled);
    }
    phase("Finishing...");
    return Activate(layout, app0_guard, &image_guard);
}

// Puts the staged folders in place of the installed ones; without an image the installed image is removed, since it
// was built from another installation. A failed step puts the installed folders back.
InstallResult Activate(const Layout& layout, StagingGuard& app0_guard, StagingGuard* image_guard) {
    std::error_code ec;
    const fs::path &app0 = layout.app0, &image = layout.image;
    const bool had_app0 = fs::exists(app0, ec), had_image = fs::exists(image, ec);
    if ((!had_app0 && fs::exists(layout.app0_backup, ec)) || (!had_image && fs::exists(layout.image_backup, ec))) {
        return Failure(InstallStatus::kWriteFailed, "an interrupted installation left its backup next to " + Utf8(app0));
    }
    if (!RemoveOwnedTree(layout.app0_backup, ec) || !RemoveOwnedTree(layout.image_backup, ec)) {
        return Failure(InstallStatus::kWriteFailed, "cannot clear the previous backup");
    }
    if (had_app0 && !RenameWithRetry(app0, layout.app0_backup)) {
        return Failure(InstallStatus::kWriteFailed, "cannot move aside " + Utf8(app0));
    }
    if (!RenameWithRetry(layout.app0_stage, app0)) {
        if (had_app0) {
            RenameWithRetry(layout.app0_backup, app0);
        }
        return Failure(InstallStatus::kWriteFailed, "cannot activate " + Utf8(app0));
    }
    const auto restore_app0 = [&] {
        RenameWithRetry(app0, layout.app0_stage);
        if (had_app0) {
            RenameWithRetry(layout.app0_backup, app0);
        }
    };
    if (had_image && !RenameWithRetry(image, layout.image_backup)) {
        restore_app0();
        return Failure(InstallStatus::kWriteFailed, "cannot move aside " + Utf8(image));
    }
    if (image_guard && !RenameWithRetry(layout.image_stage, image)) {
        if (had_image) {
            RenameWithRetry(layout.image_backup, image);
        }
        restore_app0();
        return Failure(InstallStatus::kWriteFailed, "cannot activate " + Utf8(image));
    }
    app0_guard.Release();
    if (image_guard) {
        image_guard->Release();
    }
    RemoveOwnedTree(layout.app0_backup, ec);
    RemoveOwnedTree(layout.image_backup, ec);
    return {};
}

// Lays the files of `from` into `to` as links (copies across volumes); the installed game is not changed.
InstallResult LinkTree(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    std::vector<SourceFile> files;
    uint64_t total = 0;
    for (fs::recursive_directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec)) {
            const uint64_t size = it->file_size(ec);
            files.push_back({it->path().lexically_relative(from), size});
            total += size;
        }
    }
    if (ec) {
        return Failure(InstallStatus::kReadFailed, "cannot list " + Utf8(from) + ": " + ec.message());
    }
    const InstallHooks no_progress;
    CopyContext copy{&no_progress, 0, total, false};
    for (const SourceFile& file : files) {
        fs::create_directories((to / file.relative).parent_path(), ec);
        if (ec) {
            return Failure(InstallStatus::kWriteFailed, "cannot create " + Utf8(to / file.relative.parent_path()));
        }
        std::string error;
        if (TransferFile(from / file.relative, to / file.relative, copy, error) == Transfer::kFailed) {
            return Failure(InstallStatus::kWriteFailed, "cannot copy " + Utf8(file.relative) + " (" + error + ")");
        }
        copy.done += file.size;
    }
    return {};
}

// Lays the files of an unpacked update over the staged game. A staged file is replaced, never written through: it may
// be a link into the installed game.
InstallResult OverlayUpdate(const fs::path& update, const fs::path& staged) {
    std::error_code ec;
    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(update, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec)) {
            files.push_back(it->path());
        }
    }
    if (ec) {
        return Failure(InstallStatus::kReadFailed, "cannot list " + Utf8(update) + ": " + ec.message());
    }
    for (const fs::path& from : files) {
        const fs::path to = staged / from.lexically_relative(update);
        fs::create_directories(to.parent_path(), ec);
        if (ec) {
            return Failure(InstallStatus::kWriteFailed, "cannot create " + Utf8(to.parent_path()));
        }
        fs::remove(to, ec);
        fs::rename(from, to, ec);
        if (ec) {
            return Failure(InstallStatus::kWriteFailed, "cannot place " + Utf8(to));
        }
    }
    return {};
}

InstallStatus FromPackage(PackageResult::Code code) {
    switch (code) {
    case PackageResult::kOk: return InstallStatus::kInstalled;
    case PackageResult::kNotPackage: return InstallStatus::kNotPackage;
    case PackageResult::kUnsupported: return InstallStatus::kUnsupportedPackage;
    case PackageResult::kIncomplete: return InstallStatus::kIncomplete;
    case PackageResult::kReadFailed: return InstallStatus::kReadFailed;
    case PackageResult::kWriteFailed: return InstallStatus::kWriteFailed;
    case PackageResult::kCancelled: return InstallStatus::kCancelled;
    }
    return InstallStatus::kReadFailed;
}

// The build the launcher runs, when its files still pass the readiness check.
const GameBuild* ActiveValidBuild(const GameRoots& roots, std::span<const GameBuild> builds) {
    const GameBuild* active = LastPreparedBuild(roots, builds);
    if (!active) {
        return nullptr;
    }
    const GameCheck check = CheckGameFiles(BuildPaths(roots, *active), builds);
    return check.state == GameFileState::kValid && check.build == active ? active : nullptr;
}

// Makes a complete build the newest prepared one, which is how ActiveBuildPaths picks the active build. Only the small
// marker is written.
bool ActivatePrepared(const fs::path& app0) {
    if (IsLinkOrJunction(app0)) {
        return false;
    }
    std::error_code ec;
    fs::last_write_time(app0 / kPreparedMarker, fs::file_time_type::clock::now(), ec);
    return !ec;
}

// Reinstalling the active, ready build repairs it with Install game; Install update never re-applies the active update.
bool RepairActive(const InstallHooks& hooks) {
    return hooks.replace_active && hooks.expected != PackageKind::kUpdate;
}

bool ReplacingCompletePackage(const GameRoots& roots, const InstallHooks& hooks, const GameBuild& build) {
    return hooks.expected == PackageKind::kUpdate && hooks.replace_complete_package &&
           InstalledProvenance(BuildPaths(roots, build).app0, build) == InstallProvenance::kCompletePackage;
}

// A selected build that needs no copying. The active build itself is up to date. A complete folder of any other build
// that passes the readiness check becomes the active one, whether it is older or newer. Nothing is returned when the
// build has to be installed.
std::optional<InstallResult> ReuseInstalledBuild(const GameRoots& roots, std::span<const GameBuild> builds,
                                                 const GameBuild& build, const InstallHooks& hooks) {
    if (ReplacingCompletePackage(roots, hooks, build)) {
        return std::nullopt;
    }
    if (ActiveValidBuild(roots, builds) == &build) {
        if (RepairActive(hooks)) {
            return std::nullopt;
        }
        return Failure(InstallStatus::kUpToDate, build.label);
    }
    const GamePaths target = BuildPaths(roots, build);
    const GameCheck prepared = CheckGameFiles(target, builds);
    if (prepared.state != GameFileState::kValid || prepared.build != &build) {
        return std::nullopt;
    }
    if (!ActivatePrepared(target.app0)) {
        return Failure(InstallStatus::kWriteFailed, "cannot activate " + Utf8(target.app0));
    }
    InstallResult result;
    result.status = InstallStatus::kActivated;
    result.build = &build;
    result.installed_complete_package = prepared.alias != nullptr;
    return result;
}

// Install update upgrades the active game: an update of another title is refused, whatever other title is installed.
std::optional<InstallResult> RefuseUpdateOfOtherTitle(const GameRoots& roots, const InstallHooks& hooks,
                                                      std::span<const GameBuild> builds, const GameBuild& update) {
    if (hooks.expected != PackageKind::kUpdate || !IsUpdateBuild(update)) {
        return std::nullopt;
    }
    const GameBuild* active = LastPreparedBuild(roots, builds);
    if (!active || std::string_view(active->title_id) == update.title_id) {
        return std::nullopt;
    }
    InstallResult result = Failure(InstallStatus::kUpdateForOtherTitle, std::string(update.label) + " is an update of " +
                                                                             update.title_id + ", the active game is " +
                                                                             active->label);
    result.update_title_id = update.title_id;
    result.installed_title_id = active->title_id;
    return result;
}

// Install update never goes back: an update older than the active update of its title is refused. Going back is Remove
// update, or Install game with the base package.
std::optional<InstallResult> RefuseOlderUpdate(const GameRoots& roots, const InstallHooks& hooks,
                                               std::span<const GameBuild> builds, const GameBuild& update) {
    if (hooks.expected != PackageKind::kUpdate || !IsUpdateBuild(update)) {
        return std::nullopt;
    }
    const GameBuild* active = LastPreparedBuild(roots, builds);
    if (!active || active == &update || std::string_view(active->title_id) != update.title_id || !IsUpdateBuild(*active) ||
        std::string_view(FinishedLayer(update).app_ver) >= FinishedLayer(*active).app_ver) {
        return std::nullopt;
    }
    InstallResult result = Failure(InstallStatus::kOlderUpdate,
                                   std::string(update.label) + " is older than the active " + active->label);
    result.installed_label = active->label;
    return result;
}

// An update is laid over its base package only, and an active complete package already contains every update up to its
// own version. A complete package in the update's own folder that is not active is left to ReuseInstalledBuild when it
// is ready; replacing it with the update laid over the base needs the player's confirmation.
std::optional<InstallResult> RefuseUpdateOverCompletePackage(const GameRoots& roots, const InstallHooks& hooks,
                                                    std::span<const GameBuild> builds, const GameBuild& update) {
    if (hooks.expected != PackageKind::kUpdate || !IsUpdateBuild(update)) {
        return std::nullopt;
    }
    const GameBuild* active = LastPreparedBuild(roots, builds);
    const GamePaths own = BuildPaths(roots, update);
    if (InstalledProvenance(own.app0, update) == InstallProvenance::kCompletePackage) {
        if (hooks.replace_complete_package) {
            return std::nullopt;
        }
        InstallResult result;
        if (active == &update) {
            result = Failure(InstallStatus::kAlreadyContainsUpdate,
                             std::string(update.label) + " is the active complete package");
            result.contained_version = update.version;
        } else {
            const GameCheck check = CheckGameFiles(own, builds);
            if (check.state == GameFileState::kValid && check.build == &update) {
                return std::nullopt;
            }
            result = Failure(InstallStatus::kCompletePackageNeedsReplace,
                             Utf8(own.app0) + " holds a complete package that is not ready: " + check.detail);
        }
        result.installed_complete_package = true;
        result.installed_label = BuildDisplayName(update);
        result.build = &update;
        return result;
    }
    if (!active || std::string_view(active->title_id) != update.title_id ||
        InstalledProvenance(BuildPaths(roots, *active).app0, *active) != InstallProvenance::kCompletePackage ||
        std::string_view(FinishedLayer(update).app_ver) > FinishedLayer(*active).app_ver) {
        return std::nullopt;
    }
    InstallResult result = Failure(InstallStatus::kAlreadyContainsUpdate,
                                   std::string(update.label) + " is part of the complete package installed as " +
                                       active->label);
    result.contained_version = active->version;
    result.installed_label = BuildDisplayName(*active);
    return result;
}

// The action's package kind, the active title and the active update's version, checked before anything is written.
std::optional<InstallResult> RefuseForAction(const GameRoots& roots, const InstallHooks& hooks,
                                             std::span<const GameBuild> builds, const GameBuild& build, bool update) {
    if (hooks.expected == PackageKind::kBase && update) {
        return Failure(InstallStatus::kExpectedBasePackage, std::string("update package for ") + build.label);
    }
    if (hooks.expected == PackageKind::kUpdate && !update) {
        return Failure(InstallStatus::kExpectedUpdatePackage, std::string("base package for ") + build.label);
    }
    if (std::optional<InstallResult> refused = RefuseUpdateOfOtherTitle(roots, hooks, builds, build)) {
        return refused;
    }
    if (std::optional<InstallResult> refused = RefuseUpdateOverCompletePackage(roots, hooks, builds, build)) {
        return refused;
    }
    return RefuseOlderUpdate(roots, hooks, builds, build);
}

// A package that names a supported build but carries another executable is refused and diagnosed before anything is
// unpacked; nothing is returned when the installation should go on. An update without an executable is checked once it
// is laid over its base.
std::optional<InstallResult> RejectForeignExecutable(const fs::path& file, Package& package, const PackageResult& loaded,
                                                     const GameCheck& identity, std::span<const GameBuild> builds,
                                                     const InstallHooks& hooks) {
    const std::string sha = PackageEbootSha256(package);
    if (sha == identity.build->eboot_sha256 || (sha.empty() && !identity.alias)) {
        return std::nullopt;
    }
    GameCheck check;
    check.state = GameFileState::kDifferentVersion;
    check.detail = identity.alias      ? "the complete package's eboot.bin is not the supported build's"
                   : identity.layer > 0 ? "the update's eboot.bin is not the supported build's"
                                        : "eboot.bin is not the supported build";
    check.build = identity.build;
    return UnsupportedOrFailure(check, file, package, loaded, builds, hooks);
}

// A package that finishes its build by itself: the base package of a build without updates.
InstallResult InstallBasePackage(const fs::path& source, Package& package, const PackageResult& loaded, const Layout& layout,
                                 const InstallHooks& hooks, std::span<const GameBuild> builds, const GameBuild& build) {
    const auto phase = [&](const char* text) {
        if (hooks.phase) {
            hooks.phase(text);
        }
    };
    if (!IsReplaceable(layout.app0, kPreparedMarker) || !IsReplaceable(layout.image, "boot.bin")) {
        return Failure(InstallStatus::kForeignFolder, Utf8(layout.app0) + " or " + Utf8(layout.image));
    }
    if (!loaded.ok()) {
        return Failure(FromPackage(loaded.code), loaded.detail);
    }
    const uint64_t total = package.total_bytes();
    if (InstallResult prepared = PrepareStaging(layout, total); !prepared.ok()) {
        return prepared;
    }
    StagingGuard app0_guard(layout.app0_stage), image_guard(layout.image_stage);

    phase("Unpacking the game files...");
    if (const PackageResult extracted = package.Extract(layout.app0_stage, hooks.progress); !extracted.ok()) {
        return Failure(FromPackage(extracted.code), extracted.detail);
    }
    if (!WriteMarker(layout.app0_stage, source, 0, package.file_count(), build, "full")) {
        return Failure(InstallStatus::kWriteFailed, "cannot write the preparation marker");
    }
    phase("Checking the game files...");
    const GameCheck unpacked = CheckGameTree(layout.app0_stage, builds);
    if (unpacked.state != GameFileState::kValid || unpacked.build != &build) {
        return UnsupportedOrFailure(unpacked, source, package, loaded, builds, hooks);
    }
    if (InstallResult activated = BuildAndActivate(layout, app0_guard, image_guard, hooks, builds, build, total);
        !activated.ok()) {
        return activated;
    }

    InstallResult result;
    result.bytes = total;
    result.files = package.file_count();
    result.build = &build;
    return result;
}

// An update laid over the installed base build of its title, staged and checked like any other installation.
InstallResult InstallUpdatePackage(const fs::path& source, Package& package, const PackageResult& loaded, const Layout& layout,
                                   const GameRoots& roots, const InstallHooks& hooks, std::span<const GameBuild> builds,
                                   const GameBuild& build) {
    const auto phase = [&](const char* text) {
        if (hooks.phase) {
            hooks.phase(text);
        }
    };
    const GameBuild* base_build = BaseBuildOf(build, builds);
    if (!base_build) {
        return Failure(InstallStatus::kWrongVersion, std::string("no base package for ") + build.label);
    }
    const GamePaths base = BuildPaths(roots, *base_build);
    if (const GameCheck base_check = CheckGameTree(base.app0, builds);
        base_check.state != GameFileState::kValid || base_check.build != base_build) {
        return Failure(InstallStatus::kUpdateNeedsBase, base_check.detail);
    }
    if (!IsReplaceable(layout.app0, kPreparedMarker) || !IsReplaceable(layout.image, "boot.bin")) {
        return Failure(InstallStatus::kForeignFolder, Utf8(layout.app0) + " or " + Utf8(layout.image));
    }
    if (!loaded.ok()) {
        return Failure(FromPackage(loaded.code), loaded.detail);
    }
    const uint64_t total = package.total_bytes();
    // The base's files are linked; the update's are unpacked in full.
    if (InstallResult prepared = PrepareStaging(layout, total); !prepared.ok()) {
        return prepared;
    }
    StagingGuard app0_guard(layout.app0_stage), image_guard(layout.image_stage);

    const fs::path update_dir = WithSuffix(layout.app0, ".install-update");
    std::error_code ec;
    if (!RemoveOwnedTree(update_dir, ec)) {
        return Failure(InstallStatus::kWriteFailed, "cannot clear " + Utf8(update_dir));
    }
    phase("Unpacking the update...");
    if (const PackageResult extracted = package.Extract(update_dir, hooks.progress); !extracted.ok()) {
        RemoveOwnedTree(update_dir, ec);
        return Failure(FromPackage(extracted.code), extracted.detail);
    }
    phase("Copying the game files...");
    InstallResult staged = StageUpdate(base.app0, update_dir, layout.app0_stage);
    RemoveOwnedTree(update_dir, ec);
    if (!staged.ok()) {
        return staged;
    }
    if (!WriteMarker(layout.app0_stage, source, 0, package.file_count(), build, "full")) {
        return Failure(InstallStatus::kWriteFailed, "cannot write the preparation marker");
    }
    phase("Checking the game files...");
    const GameCheck merged = CheckGameTree(layout.app0_stage, builds);
    if (merged.state != GameFileState::kValid || merged.build != &build) {
        return UnsupportedOrFailure(merged, source, package, loaded, builds, hooks,
                                    "laid over the installed " + std::string(base_build->label) + " (its eboot.bin " +
                                        base_build->eboot_sha256 + "), the staged game's eboot.bin hashes to " +
                                        (merged.eboot_sha256.empty() ? std::string("nothing readable") : merged.eboot_sha256));
    }
    if (InstallResult activated = BuildAndActivate(layout, app0_guard, image_guard, hooks, builds, build, total);
        !activated.ok()) {
        return activated;
    }

    InstallResult result;
    result.bytes = total;
    result.files = package.file_count();
    result.build = &build;
    return result;
}

} // namespace

InstallResult StageUpdate(const fs::path& base_app0, const fs::path& update_dir, const fs::path& staged_app0) {
    if (InstallResult linked = LinkTree(base_app0, staged_app0); !linked.ok()) {
        return linked;
    }
    return OverlayUpdate(update_dir, staged_app0);
}

namespace {

constexpr char kRemovingSuffix[] = ".removing";

bool SafeDestinationRoot(const fs::path& root) {
    if (root.empty() || !root.is_absolute() || HasProtectedSegment(root) || HasLinkedComponent(root)) {
        return false;
    }
    const fs::path norm = Normal(root);
    if (norm.empty() || !norm.is_absolute() || norm == norm.root_path() || HasProtectedSegment(norm)) {
        return false;
    }
    std::error_code ec;
    if (fs::exists(norm / ".git", ec) || fs::exists(norm / ".claude", ec)) {
        return false;
    }
    return true;
}

bool SafeDestinationRoots(const GameRoots& roots) {
    if (!SafeDestinationRoot(roots.prepared) || !SafeDestinationRoot(roots.image)) {
        return false;
    }
    const fs::path prepared = Normal(roots.prepared);
    const fs::path image = Normal(roots.image);
    return prepared != image && !IsWithin(prepared, image) && !IsWithin(image, prepared);
}

// The build's own two folders, directly in the roots and named after the build; nothing else is ever removed.
bool OwnedFolders(const GameRoots& roots, const GameBuild& build, const Layout& layout) {
    if (!SafeDestinationRoots(roots)) {
        return false;
    }
    const auto owned = [&](const fs::path& dir, const fs::path& root) {
        return dir.parent_path() == Normal(root) && dir.filename() == PathFromUtf8(build.folder) && !IsLinkOrJunction(dir) &&
               !IsLinkOrJunction(root);
    };
    return owned(layout.app0, roots.prepared) && owned(layout.image, roots.image);
}

bool RemoveAside(const fs::path& aside, std::string& detail) {
    std::error_code ec;
    if (!fs::exists(aside, ec)) {
        return true;
    }
    if (!RemoveOwnedTree(aside, ec)) {
        detail += (detail.empty() ? "" : "; ") + Utf8(aside) + " left for later: " + ec.message();
        return false;
    }
    return true;
}

} // namespace

RemoveResult RemoveInstalledUpdate(const GameRoots& roots, const GameBuild& build, std::span<const GameBuild> builds) {
    RemoveResult result;
    const auto fail = [&](RemoveStatus status, std::string detail) {
        result.status = status;
        result.detail = std::move(detail);
        return result;
    };
    if (!BaseBuildOf(build, builds)) {
        return fail(RemoveStatus::kNotUpdate, std::string(build.label) + " is not an update");
    }
    const Layout layout(BuildPaths(roots, build));
    if (!OwnedFolders(roots, build, layout)) {
        return fail(RemoveStatus::kForeignFolder, Utf8(layout.app0) + " is not the update's own folder");
    }
    std::error_code ec;
    if (!fs::exists(layout.app0, ec) && !fs::exists(layout.image, ec)) {
        return fail(RemoveStatus::kNotInstalled, std::string(build.label) + " is not installed");
    }
    std::string sfo;
    {
        std::ifstream sfo_file(layout.app0 / "sce_sys" / "param.sfo", std::ios::binary);
        sfo.assign(std::istreambuf_iterator<char>(sfo_file), std::istreambuf_iterator<char>());
    }
    if (fs::exists(layout.app0, ec) && CheckSfoIdentity(sfo, builds).build != &build) {
        return fail(RemoveStatus::kForeignFolder, Utf8(layout.app0) + " does not hold " + build.label);
    }
    if (const PackageAlias* alias = PackageAliasOf(build, sfo)) {
        return fail(RemoveStatus::kNotUpdate, std::string(build.label) + " was installed from a " + alias->name +
                                                   ", a complete game: no update to remove");
    }
    const fs::path app0_aside = WithSuffix(layout.app0, kRemovingSuffix);
    const fs::path image_aside = WithSuffix(layout.image, kRemovingSuffix);
    RemoveAside(app0_aside, result.detail);
    RemoveAside(image_aside, result.detail);
    if (fs::exists(app0_aside, ec) || fs::exists(image_aside, ec)) {
        return fail(RemoveStatus::kInUse, "an earlier removal is still in use: " + result.detail);
    }
    if (fs::exists(layout.app0, ec) && !RenameWithRetry(layout.app0, app0_aside)) {
        return fail(RemoveStatus::kInUse, Utf8(layout.app0) + " is in use");
    }
    if (fs::exists(layout.image, ec) && !RenameWithRetry(layout.image, image_aside)) {
        if (fs::exists(app0_aside, ec)) {
            RenameWithRetry(app0_aside, layout.app0);
        }
        return fail(RemoveStatus::kInUse, Utf8(layout.image) + " is in use");
    }
    RemoveAside(app0_aside, result.detail);
    RemoveAside(image_aside, result.detail);
    return result;
}

std::vector<const GameBuild*> InstalledUpdatesOf(const GameRoots& roots, std::string_view title_id,
                                                 std::span<const GameBuild> builds) {
    std::vector<const GameBuild*> updates;
    for (const GameBuild* build : PreparedBuilds(roots, builds)) {
        if (title_id == build->title_id &&
            InstalledProvenance(BuildPaths(roots, *build).app0, *build) == InstallProvenance::kUpdateLayers) {
            updates.push_back(build);
        }
    }
    return updates;
}

RemoveAllResult RemoveInstalledUpdatesOf(const GameRoots& roots, std::string_view title_id,
                                         std::span<const GameBuild> builds) {
    RemoveAllResult result;
    if (!InstalledUpdatesOf(roots, title_id, builds).empty()) {
        const auto base = std::find_if(builds.begin(), builds.end(), [&](const GameBuild& build) {
            return !IsUpdateBuild(build) && title_id == build.title_id;
        });
        const GameCheck check = base == builds.end() ? GameCheck{} : CheckGameFiles(BuildPaths(roots, *base), builds);
        if (base == builds.end() || check.state != GameFileState::kValid || check.build != &*base) {
            result.base_missing = true;
            result.detail = "the base of " + std::string(title_id) + " is not ready: " + check.detail;
            return result;
        }
    }
    for (const GameBuild& build : builds) {
        if (!IsUpdateBuild(build) || title_id != build.title_id ||
            InstalledProvenance(BuildPaths(roots, build).app0, build) == InstallProvenance::kCompletePackage) {
            continue;
        }
        const RemoveResult removed = RemoveInstalledUpdate(roots, build, builds);
        if (removed.status == RemoveStatus::kRemoved) {
            ++result.removed;
        } else if (removed.status != RemoveStatus::kNotInstalled) {
            ++result.failed;
        }
        if (!removed.detail.empty() && removed.status != RemoveStatus::kNotInstalled) {
            result.detail += (result.detail.empty() ? "" : "; ") + removed.detail;
        }
    }
    for (const GameBuild& build : builds) {
        if (IsUpdateBuild(build) || title_id != build.title_id) {
            continue;
        }
        const fs::path base_app0 = BuildPaths(roots, build).app0;
        if (result.removed > 0 && PreparationScope(base_app0) == "full") {
            ActivatePrepared(base_app0);
        }
        result.base_selected = LastPreparedBuild(roots, builds) == &build;
    }
    return result;
}

bool FinishInterruptedRemovals(const GameRoots& roots, std::span<const GameBuild> builds) {
    bool clean = true;
    std::string detail;
    for (const GameBuild& build : builds) {
        if (!IsUpdateBuild(build)) {
            continue;
        }
        const Layout layout(BuildPaths(roots, build));
        if (!OwnedFolders(roots, build, layout)) {
            continue;
        }
        clean = RemoveAside(WithSuffix(layout.app0, kRemovingSuffix), detail) && clean;
        clean = RemoveAside(WithSuffix(layout.image, kRemovingSuffix), detail) && clean;
    }
    return clean;
}

namespace {

// Activate's steps, in order: app0 aside, stage to app0, image aside, image stage to image, backups removed. The new
// installation is kept only when its image is in place too; otherwise the previous one is put back.
bool RecoverActivation(const Layout& layout) {
    std::error_code ec;
    const auto exists = [&](const fs::path& path) { return fs::exists(path, ec); };
    bool restored = true;
    const bool swap_unfinished = exists(layout.image_stage) || (!exists(layout.image) && exists(layout.image_backup)) ||
                                 (!exists(layout.app0) && exists(layout.app0_backup));
    if (swap_unfinished) {
        if (exists(layout.app0_backup)) {
            if (exists(layout.app0)) {
                RemoveOwnedTree(layout.app0_stage, ec);
                restored = RenameWithRetry(layout.app0, layout.app0_stage);
            }
            restored = restored && RenameWithRetry(layout.app0_backup, layout.app0);
        }
        if (restored && !exists(layout.image) && exists(layout.image_backup)) {
            restored = RenameWithRetry(layout.image_backup, layout.image);
        }
    }
    if (restored && exists(layout.app0) && exists(layout.image)) {
        RemoveOwnedTree(layout.app0_backup, ec);
        RemoveOwnedTree(layout.image_backup, ec);
    }
    if (restored) {
        for (const fs::path& leftover :
             {layout.app0_stage, layout.image_stage, WithSuffix(layout.app0, ".install-update")}) {
            RemoveOwnedTree(leftover, ec);
        }
    }
    for (const fs::path& left : {layout.app0_backup, layout.image_backup, layout.app0_stage, layout.image_stage}) {
        restored = restored && !exists(left);
    }
    return restored;
}

} // namespace

bool FinishInterruptedInstalls(const GameRoots& roots, std::span<const GameBuild> builds) {
    bool clean = true;
    for (const GameBuild& build : builds) {
        const Layout layout(BuildPaths(roots, build));
        if (OwnedFolders(roots, build, layout)) {
            clean = RecoverActivation(layout) && clean;
        }
    }
    return clean;
}

std::vector<InstalledBuild> InstalledBuilds(const GameRoots& roots, std::span<const GameBuild> builds) {
    std::vector<InstalledBuild> installed;
    const GameBuild* active = LastPreparedBuild(roots, builds);
    for (const GameBuild* build : PreparedBuilds(roots, builds)) {
        const GamePaths paths = BuildPaths(roots, *build);
        const InstallProvenance provenance = InstalledProvenance(paths.app0, *build);
        if (provenance == InstallProvenance::kNone) {
            continue;
        }
        std::error_code ec;
        installed.push_back({build, provenance, build == active, fs::is_regular_file(paths.image_dir / "boot.bin", ec)});
    }
    return installed;
}

InstallResult ActivateInstalledBuild(const GameRoots& roots, const GameBuild& build, std::span<const GameBuild> builds) {
    const Layout layout(BuildPaths(roots, build));
    if (!OwnedFolders(roots, build, layout)) {
        return Failure(InstallStatus::kForeignFolder, Utf8(layout.app0) + " is not the build's own folder");
    }
    if (std::optional<InstallResult> reused = ReuseInstalledBuild(roots, builds, build, InstallHooks{})) {
        reused->build = &build;
        return *reused;
    }
    const GameCheck check = CheckGameFiles(BuildPaths(roots, build), builds);
    return Failure(check.state == GameFileState::kReadError ? InstallStatus::kReadFailed : InstallStatus::kIncomplete,
                   std::string(build.label) + " is not ready: " + check.detail);
}

bool RefusedPackageKind(InstallStatus status) {
    return status == InstallStatus::kExpectedBasePackage || status == InstallStatus::kExpectedUpdatePackage;
}

InstallResult InstallGame(const fs::path& source, const GameRoots& roots, const InstallHooks& hooks,
                          std::span<const GameBuild> builds) {
    if (!SafeDestinationRoots(roots)) {
        return Failure(InstallStatus::kForeignFolder, Utf8(roots.prepared) + " or " + Utf8(roots.image));
    }
    if (UnsafeSourcePath(source)) {
        return Failure(InstallStatus::kOverlapping, Utf8(source));
    }
    std::error_code ec;
    const fs::path normalized = Normal(source);
    const bool is_dir = fs::is_directory(source, ec);
    if (is_dir ? OverlapsFolderSource(normalized, roots, builds)
               : OverlapsPackageSource(normalized, roots, builds)) {
        return Failure(InstallStatus::kOverlapping, Utf8(normalized));
    }
    FinishInterruptedInstalls(roots, builds);
    return is_dir ? InstallFromFolder(source, roots, hooks, builds)
                  : InstallFromPackage(source, roots, hooks, builds);
}

// The package as recognized from its param.sfo: its build, whether it is the base or an update, and the base an update
// goes over.
static std::string PackageRecognition(const fs::path& file, const GameCheck& identity, std::span<const GameBuild> builds) {
    const GameBuild& build = *identity.build;
    if (identity.alias) {
        return "package recognized: " + Utf8(file.filename()) + " is " + BuildDisplayName(build) + " (" +
               identity.alias->name + ", " + BuildMetadataText(build, identity.alias) + ", CATEGORY " +
               identity.alias->category + ", accepted only with the eboot.bin " + build.eboot_sha256 + ")";
    }
    std::string text = "package recognized: " + Utf8(file.filename()) + " is " + build.label + " (" +
                       (identity.layer > 0 ? "update" : "base") + ", " + BuildMetadataText(build) + ", layer " +
                       std::to_string(identity.layer + 1) + " of " + std::to_string(build.layers.size());
    if (const GameBuild* base = BaseBuildOf(build, builds); base && identity.layer > 0) {
        text += std::string(", laid over ") + base->label;
    }
    return text + ")";
}

InstallResult InstallFromPackage(const fs::path& package_file, const GameRoots& roots, const InstallHooks& hooks,
                                 std::span<const GameBuild> builds) {
    const auto phase = [&](const char* text) {
        if (hooks.phase) {
            hooks.phase(text);
        }
    };
    phase("Checking the package...");
    if (!SafeDestinationRoots(roots)) {
        return Failure(InstallStatus::kForeignFolder, Utf8(roots.prepared) + " or " + Utf8(roots.image));
    }
    if (UnsafeSourcePath(package_file)) {
        return Failure(InstallStatus::kOverlapping, Utf8(package_file));
    }
    const fs::path source = Normal(package_file);
    std::error_code ec;
    if (!fs::is_regular_file(source, ec)) {
        return Failure(InstallStatus::kNotPackage, Utf8(source));
    }
    if (OverlapsPackageSource(source, roots, builds)) {
        return Failure(InstallStatus::kOverlapping, Utf8(source));
    }
    Package package;
    if (const PackageResult opened = package.Open(source); !opened.ok()) {
        return Failure(FromPackage(opened.code), opened.detail);
    }
    const GameCheck identity = CheckPackageIdentity(package.sfo(), builds);
    if (identity.state != GameFileState::kValid) {
        if (identity.state == GameFileState::kDifferentVersion) {
            const PackageResult loaded = package.LoadFiles();
            return UnsupportedOrFailure(identity, source, package, loaded, builds, hooks);
        }
        return Failure(FromCheck(identity), identity.detail);
    }
    const GameBuild& build = *identity.build;
    const std::string recognition = PackageRecognition(source, identity, builds);
    const auto recognized = [&](InstallResult result) {
        result.recognition = recognition;
        result.complete_package = identity.alias != nullptr;
        return result;
    };
    if (std::optional<InstallResult> refused = RefuseForAction(roots, hooks, builds, build, identity.layer > 0)) {
        return recognized(*refused);
    }
    const Layout layout(BuildPaths(roots, build));
    if (!OwnedFolders(roots, build, layout)) {
        return recognized(Failure(InstallStatus::kForeignFolder, Utf8(layout.app0) + " or " + Utf8(layout.image)));
    }
    if (std::optional<InstallResult> reused = ReuseInstalledBuild(roots, builds, build, hooks)) {
        return recognized(*reused);
    }
    const PackageResult loaded = package.LoadFiles();
    if (loaded.ok()) {
        if (std::optional<InstallResult> foreign = RejectForeignExecutable(source, package, loaded, identity, builds, hooks)) {
            return recognized(*foreign);
        }
    }
    if (identity.layer > 0) {
        return recognized(InstallUpdatePackage(source, package, loaded, layout, roots, hooks, builds, build));
    }
    return recognized(InstallBasePackage(source, package, loaded, layout, hooks, builds, build));
}

InstallResult InstallFromFolder(const fs::path& source_dir, const GameRoots& roots, const InstallHooks& hooks,
                                std::span<const GameBuild> builds) {
    const auto phase = [&](const char* text) {
        if (hooks.phase) {
            hooks.phase(text);
        }
    };
    std::error_code ec;
    phase("Checking the game folder...");
    if (!SafeDestinationRoots(roots)) {
        return Failure(InstallStatus::kForeignFolder, Utf8(roots.prepared) + " or " + Utf8(roots.image));
    }
    if (UnsafeSourcePath(source_dir)) {
        return Failure(InstallStatus::kOverlapping, Utf8(source_dir));
    }
    const fs::path source = Normal(source_dir);
    if (!fs::is_regular_file(source / "eboot.bin", ec) || !fs::is_regular_file(source / "sce_sys" / "param.sfo", ec)) {
        return Failure(InstallStatus::kNotGameFolder, Utf8(source));
    }
    if (OverlapsFolderSource(source, roots, builds)) {
        return Failure(InstallStatus::kOverlapping, Utf8(source));
    }
    const GameCheck check = CheckGameTree(source, builds);
    if (check.state != GameFileState::kValid) {
        return UnsupportedOrFailure(check, source, builds, hooks);
    }
    const GameBuild& build = *check.build;
    const bool update_folder = hooks.expected == PackageKind::kUpdate && IsUpdateBuild(build) && !check.alias;
    if (std::optional<InstallResult> refused = RefuseForAction(roots, hooks, builds, build, update_folder)) {
        refused->complete_package = check.alias != nullptr;
        return *refused;
    }
    const Layout layout(BuildPaths(roots, build));
    if (!OwnedFolders(roots, build, layout)) {
        return Failure(InstallStatus::kForeignFolder, Utf8(layout.app0) + " or " + Utf8(layout.image));
    }
    if (std::optional<InstallResult> reused = ReuseInstalledBuild(roots, builds, build, hooks)) {
        return *reused;
    }
    if (!IsReplaceable(layout.app0, kPreparedMarker) || !IsReplaceable(layout.image, "boot.bin")) {
        return Failure(InstallStatus::kForeignFolder, Utf8(layout.app0) + " or " + Utf8(layout.image));
    }

    std::vector<SourceFile> files;
    uint64_t total = 0;
    for (fs::recursive_directory_iterator it(source, ec), end; !ec && it != end; it.increment(ec)) {
        if (IsLinkOrJunction(it->path()) || IsSkipped(it->path().filename())) {
            if (it->is_directory(ec)) {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (it->is_regular_file(ec)) {
            const uint64_t size = it->file_size(ec);
            files.push_back({it->path().lexically_relative(source), size});
            total += size;
        }
    }
    if (ec) {
        return Failure(InstallStatus::kReadFailed, "cannot list " + Utf8(source) + ": " + ec.message());
    }

    // The same drive gets hard links, which need no space.
    if (InstallResult prepared = PrepareStaging(layout, SameVolume(source, layout.app0) ? 0 : total);
        !prepared.ok()) {
        return prepared;
    }
    StagingGuard app0_guard(layout.app0_stage), image_guard(layout.image_stage);

    phase("Copying the game files...");
    CopyContext copy{&hooks, 0, total, false};
    size_t linked = 0;
    for (const SourceFile& file : files) {
        const fs::path from = source / file.relative, to = layout.app0_stage / file.relative;
        fs::create_directories(to.parent_path(), ec);
        if (ec) {
            return Failure(InstallStatus::kWriteFailed, "cannot create " + Utf8(to.parent_path()) + ": " + ec.message());
        }
        std::string error;
        switch (TransferFile(from, to, copy, error)) {
        case Transfer::kLinked: ++linked; break;
        case Transfer::kCopied: break;
        case Transfer::kCancelled: return Failure(InstallStatus::kCancelled);
        case Transfer::kFailed:
            return Failure(InstallStatus::kWriteFailed, "cannot copy " + Utf8(file.relative) + " (" + error + ")");
        }
        copy.done += file.size;
        if (hooks.progress && !hooks.progress(copy.done, total)) {
            return Failure(InstallStatus::kCancelled);
        }
    }
    if (!WriteMarker(layout.app0_stage, source, linked, files.size() - linked, build, "full")) {
        return Failure(InstallStatus::kWriteFailed, "cannot write the preparation marker");
    }
    if (InstallResult activated = BuildAndActivate(layout, app0_guard, image_guard, hooks, builds, build, total);
        !activated.ok()) {
        return activated;
    }

    InstallResult result;
    result.bytes = total;
    result.files = files.size();
    result.linked = linked;
    result.build = &build;
    return result;
}

InstallMessage DescribeInstall(InstallStatus status) {
    switch (status) {
    case InstallStatus::kInstalled:
        return {Tr("Game installed"), Tr("Alienation is ready to play.")};
    case InstallStatus::kCancelled:
        return {Tr("Installation cancelled"), Tr("The installed game was not changed.")};
    case InstallStatus::kNotPackage:
        return {Tr("Not a PS4 package"), Tr("Select the Alienation .pkg file.")};
    case InstallStatus::kUnsupportedPackage:
        return {Tr("This package cannot be unpacked"),
                Tr("It is encrypted for a PS4 console. Select a decrypted (fake) PKG of the game.")};
    case InstallStatus::kNotGameFolder:
        return {Tr("Not a game folder"),
                Tr("Select the folder that contains eboot.bin, sce_module and sce_sys.")};
    case InstallStatus::kWrongGame:
        return {Tr("Wrong game"), Tr("This is not Alienation.")};
    case InstallStatus::kWrongVersion:
        return {Tr("Different version of Alienation"),
                Tr("This port supports ") + SupportedBuildsText() + "."};
    case InstallStatus::kIncomplete:
        return {Tr("Game files missing"),
                Tr("The package or folder is incomplete or some of the game's files are missing. Copy or download it again.")};
    case InstallStatus::kReadFailed:
        return {Tr("Could not read the game files"),
                Tr("The package or folder could not be read or is damaged. Check it, then try again.")};
    case InstallStatus::kOverlapping:
        return {Tr("Choose another source"),
                Tr("Select a game package or extracted game folder, not a temporary staging, backup, boot image or parent folder.")};
    case InstallStatus::kForeignFolder:
        return {Tr("Could not install the game"),
                Tr("The port's game folder holds other files. Move them out and try again.")};
    case InstallStatus::kNoSpace:
        return {Tr("Not enough free space"),
                Tr("The game needs about 2.5 GB and an update up to 1.7 GB more. Free up disk space and try again.")};
    case InstallStatus::kWriteFailed:
        return {Tr("Could not install the game"), Tr("The game files could not be written next to the port.")};
    case InstallStatus::kPrepareFailed:
        return {Tr("Could not prepare the game"),
                Tr("The game's code could not be prepared. The log has the details.")};
    case InstallStatus::kUpdateNeedsBase:
        return {Tr("Base game required"),
                Tr("This package is an update. Install the base game package of the same title ID (CUSA number) first, "
                   "then install the update.")};
    case InstallStatus::kActivated:
        return {Tr("Game activated"), Tr("The selected build is now the active game.")};
    case InstallStatus::kUpToDate:
        return {Tr("Already up to date"), Tr("This version is already the active game.")};
    case InstallStatus::kUnsupportedBuild:
        return {Tr("Alienation version not supported yet"),
                Tr("This is Alienation, but not a version this port supports (") + SupportedBuildsText() +
                    Tr("). Nothing was installed or changed. A diagnostic report was written to the log: send it with "
                       "Bug Report to help support this version.")};
    case InstallStatus::kUnsupportedDlc:
        return {Tr("DLC not supported yet"),
                Tr("This DLC package is not supported yet. Details were written to the session log.")};
    case InstallStatus::kExpectedBasePackage:
        return {Tr("This is an update package"),
                Tr("Install game needs the base game. Use Install update for an update package.")};
    case InstallStatus::kExpectedUpdatePackage:
        return {Tr("This is the base game package"),
                Tr("Install update needs an update package. Use Install game for the base game.")};
    case InstallStatus::kUpdateForOtherTitle:
        return {Tr("Update for another game version"),
                Tr("Install the matching game version before applying this update.")};
    case InstallStatus::kAlreadyContainsUpdate:
        return {Tr("This game already contains this update"),
                Tr("It was installed from a complete package that includes the update, so there is nothing to apply. "
                   "Nothing was changed.")};
    case InstallStatus::kOlderUpdate:
        return {Tr("A newer update is installed"),
                Tr("This update is older than the installed one. Remove the installed update first to go back.")};
    case InstallStatus::kCompletePackageNeedsReplace:
        return {Tr("The installed complete package is not ready"),
                Tr("This version's folder holds a complete package that does not pass the check. Nothing was changed. "
                   "Use Replace with update on the Play page to lay this update over the base game instead.")};
    }
    return {Tr("Could not install the game"), Tr("An unexpected error occurred.")};
}

InstallMessage DescribeInstall(const InstallResult& result) {
    InstallMessage message = DescribeInstall(result.status);
    if (result.status == InstallStatus::kUpdateForOtherTitle) {
        message.title = Tr("This update is for ") + result.update_title_id + Tr(", but the installed game is ") +
                        result.installed_title_id;
    } else if (result.status == InstallStatus::kOlderUpdate) {
        message.title = Tr("A newer update is installed: ") + result.installed_label;
    } else if (result.status == InstallStatus::kAlreadyContainsUpdate) {
        message.title = Tr("This game already contains version ") + result.contained_version;
    } else if (result.status == InstallStatus::kActivated && result.installed_complete_package && result.build) {
        message = {Tr(std::string("Version ")) + result.build->version + Tr(" activated"),
                   Tr("It was already installed from a complete package, so nothing was copied.")};
    } else if (result.status == InstallStatus::kExpectedUpdatePackage && result.complete_package) {
        message = {Tr("This is a complete game package"),
                   Tr("It holds the base game and its update together. Use Install game for it.")};
    }
    return message;
}

} // namespace aln
