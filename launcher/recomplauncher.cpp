#include "recomplauncher.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <signal.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <vector>

#include "aln_launcher.h"
#include "game_install.h"
#include "long_path.h"
#include "path_links.h"
#include "paths.h"
#include "utf8.h"

namespace fs = std::filesystem;

namespace aln {
namespace {

#ifdef _WIN32
std::optional<fs::path> Environment(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size <= 1) {
        return std::nullopt;
    }
    std::wstring value(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(name, value.data(), size);
    if (length == 0 || length >= size) {
        return std::nullopt;
    }
    value.resize(length);
    return fs::path(value);
}
#define ALN_ENV(name) Environment(L##name)
#else
std::optional<fs::path> Environment(const char* name) {
    const char* value = std::getenv(name);
    if (!value || !*value) {
        return std::nullopt;
    }
    return PathFromUtf8(value);
}
#define ALN_ENV(name) Environment(name)
#endif

std::string Marker() {
    const std::optional<fs::path> marker = ALN_ENV("RECOMPLAUNCHER");
    return marker ? Utf8(*marker) : std::string();
}

fs::path Comparable(const fs::path& path) {
    std::error_code ec;
    const fs::path canonical = fs::weakly_canonical(path, ec);
    return (ec ? path : canonical).lexically_normal();
}

// True when `inner` is `outer` or inside it.
bool Within(const fs::path& inner, const fs::path& outer) {
    const fs::path relative = Comparable(inner).lexically_relative(Comparable(outer));
    return !relative.empty() && *relative.begin() != "..";
}

std::atomic<bool> g_cancel_requested{false};

#ifdef _WIN32
BOOL WINAPI CancelOnConsoleEvent(DWORD) {
    g_cancel_requested = true;
    return TRUE;
}
#else
void CancelOnSignal(int) { g_cancel_requested = true; }
#endif

void CancelOnRequest() {
#ifdef _WIN32
    SetConsoleCtrlHandler(CancelOnConsoleEvent, TRUE);
#else
    struct sigaction action = {};
    action.sa_handler = CancelOnSignal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGHUP, &action, nullptr);
#endif
}

// One step's share of the bar; a line only when the text or the whole percent changes, so a large copy stays short.
class ProgressLines {
public:
    explicit ProgressLines(std::FILE* out) : out_(out) {}

    void BeginStep(double from, double to) {
        from_ = from;
        to_ = to;
        fraction_ = 0.0;
    }
    void Phase(const char* text) {
        text_ = text ? text : "";
        Print(true);
    }
    void Bytes(uint64_t done, uint64_t total) {
        if (total > 0) {
            fraction_ = std::max(fraction_, double(done > total ? total : done) / double(total));
            Print(false);
        }
    }
    void Done(const char* text) {
        from_ = to_ = 1.0;
        text_ = text;
        Print(true);
    }

private:
    void Print(bool always) {
        const int percent = int((from_ + (to_ - from_) * fraction_) * 100.0);
        if (!always && percent == last_percent_) {
            return;
        }
        last_percent_ = percent;
        std::fprintf(out_, "progress %.2f %s\n", percent / 100.0, text_.c_str());
        std::fflush(out_);
    }

    std::FILE* out_;
    double from_ = 0.0, to_ = 1.0, fraction_ = 0.0;
    int last_percent_ = -1;
    std::string text_;
};

int ExitFor(InstallStatus status) {
    switch (status) {
    case InstallStatus::kInstalled:
    case InstallStatus::kActivated:
    case InstallStatus::kUpToDate:
        return kPrepareOk;
    case InstallStatus::kCancelled:
        return kPrepareCancelled;
    case InstallStatus::kReadFailed:
    case InstallStatus::kSourceDenied:
    case InstallStatus::kForeignFolder:
    case InstallStatus::kUnsafeDestination:
    case InstallStatus::kMountedFolder:
    case InstallStatus::kDestinationDenied:
    case InstallStatus::kInterruptedInstall:
    case InstallStatus::kNoSpace:
    case InstallStatus::kWriteFailed:
    case InstallStatus::kPrepareFailed:
        return kPrepareFailed;
    default:
        return kPrepareRejected;
    }
}

InstallResult InstallStep(const fs::path& source, PackageKind kind, const GameRoots& roots, ProgressLines& progress,
                          const std::function<bool()>& cancelled, std::span<const GameBuild> builds) {
    InstallHooks hooks;
    hooks.expected = kind;
    hooks.phase = [&](const char* text) { progress.Phase(text); };
    hooks.progress = [&](uint64_t done, uint64_t total) {
        progress.Bytes(done, total);
        return !cancelled();
    };
    return InstallGame(source, roots, hooks, builds);
}

void Report(std::FILE* out, const char* what, const InstallResult& result) {
    if (!result.recognition.empty()) {
        std::fprintf(out, "%s\n", result.recognition.c_str());
    }
    for (const std::string& line : result.diagnostics) {
        std::fprintf(out, "%s\n", line.c_str());
    }
    for (const std::string& line : result.trace) {
        std::fprintf(out, "%s\n", line.c_str());
    }
    for (const fs::path& folder : result.kept) {
        std::fprintf(out, "%s: files that are not the installer's kept in %s\n", what, Utf8(folder).c_str());
    }
    if (!result.detail.empty()) {
        std::fprintf(out, "%s: %s\n", what, result.detail.c_str());
    }
}

} // namespace

RecompLauncherData RecompLauncherDataOf(const std::string& marker, const fs::path& data, const fs::path& exe_dir) {
    RecompLauncherData result;
    result.requested = marker == "1" && !data.empty();
    if (!result.requested) {
        return result;
    }
    const std::string shown = Utf8(data);
    std::error_code ec;
    if (!data.is_absolute()) {
        result.error = "RECOMPLAUNCHER_DATA is not an absolute path: " + shown;
    } else if (!fs::is_directory(data, ec)) {
        result.error = "RECOMPLAUNCHER_DATA is not an existing folder: " + shown;
    } else if (Within(exe_dir, data)) {
        result.error = "RECOMPLAUNCHER_DATA is the program's folder or holds it: " + shown;
    } else {
        result.root = PinnedRoot(data).lexically_normal();
    }
    return result;
}

RecompLauncherData RecompLauncherDataFromEnvironment(const fs::path& exe_dir) {
    return RecompLauncherDataOf(Marker(), ALN_ENV("RECOMPLAUNCHER_DATA").value_or(fs::path()), exe_dir);
}

bool RecompLauncherManagesUpdates() { return Marker() == "1"; }

std::string ParsePrepareArguments(std::span<const std::string> args, PrepareRequest& request) {
    request = {};
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        fs::path* target = nullptr;
        std::string value;
        for (const auto& [name, field] : {std::pair{std::string_view("--game"), &request.game},
                                          std::pair{std::string_view("--update"), &request.update}}) {
            if (arg == name && i + 1 < args.size()) {
                target = field;
                value = args[++i];
            } else if (arg.size() > name.size() && arg.starts_with(name) && arg[name.size()] == '=') {
                target = field;
                value = std::string(arg.substr(name.size() + 1));
            }
            if (target) {
                break;
            }
        }
        if (!target) {
            return "unknown argument: " + std::string(arg);
        }
        if (!target->empty()) {
            return "given twice: " + std::string(arg);
        }
        *target = PathFromUtf8(value);
        if (!target->is_absolute()) {
            return "not an absolute path: " + std::string(arg);
        }
    }
    return request.game.empty() ? "--game=PATH is required" : "";
}

int RunPrepare(const PrepareRequest& request, const GameRoots& roots, const std::function<bool()>& cancelled,
               std::FILE* out, std::span<const GameBuild> builds) {
    ProgressLines progress(out);
    const bool with_update = !request.update.empty();
    progress.BeginStep(0.0, with_update ? 0.5 : 1.0);
    const InstallResult game = InstallStep(request.game, PackageKind::kBase, roots, progress, cancelled, builds);
    Report(out, "game", game);
    int exit_code = ExitFor(game.status);
    bool copied = game.status == InstallStatus::kInstalled;
    const InstallResult* failed = &game;
    InstallResult update;
    if (exit_code == kPrepareOk && with_update) {
        progress.BeginStep(0.5, 1.0);
        update = InstallStep(request.update, PackageKind::kUpdate, roots, progress, cancelled, builds);
        Report(out, "update", update);
        // A complete package already is the update: nothing to add, and the game stays ready.
        exit_code = update.status == InstallStatus::kAlreadyContainsUpdate ? kPrepareOk : ExitFor(update.status);
        copied = copied || update.status == InstallStatus::kInstalled;
        failed = &update;
    }
    if (exit_code == kPrepareOk) {
        progress.Done(copied ? "Installed" : "Already installed");
        return exit_code;
    }
    const InstallMessage message = DescribeInstall(*failed);
    std::fprintf(out, "%s %s: %s. %s\n", failed == &update ? "Update" : "Game",
                 exit_code == kPrepareCancelled ? "cancelled" : "not installed", message.title.c_str(),
                 message.text.c_str());
    std::fflush(out);
    return exit_code;
}

} // namespace aln

extern "C" int aln_recomplauncher_prepare(int argc, char** argv) {
    using namespace aln;
    long_paths_enable();
    const std::vector<std::string> args(argv + (argc > 2 ? 2 : argc), argv + argc);
    PrepareRequest request;
    if (const std::string error = ParsePrepareArguments(args, request); !error.empty()) {
        std::printf("Usage: --aln-prepare --game=PATH [--update=PATH]: %s\n", error.c_str());
        return kPrepareUsage;
    }
    fs::path exe_dir;
    if (!ExecutableDirectory(exe_dir)) {
        std::printf("Cannot locate the program's folder\n");
        return kPrepareNoDataRoot;
    }
    // The same folder the game then plays from (FindDataFolder), never the release folder.
    const RecompLauncherData data = RecompLauncherDataFromEnvironment(exe_dir);
    if (!data.requested || !data.error.empty()) {
        std::printf("%s\n", data.requested ? data.error.c_str()
                                           : "Setup runs only from RecompLauncher (RECOMPLAUNCHER=1 and RECOMPLAUNCHER_DATA)");
        return kPrepareNoDataRoot;
    }
    CancelOnRequest();
    std::printf("Data folder %s (%s)\n", Utf8(data.root).c_str(), DataFolderSummary().c_str());
    return RunPrepare(request, DefaultGameRoots(data.root), [] { return g_cancel_requested.load(); }, stdout);
}
