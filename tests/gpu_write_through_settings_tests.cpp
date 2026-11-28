// Issue #13 (ALN-ISSUE13): the launcher's GPU Write-Through choice reaches the video core through alienation.ini,
// off unless a true value is saved, read once per game start. No window, no GPU.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

#include "aln_settings.h"
#include "settings.h"
#include "test_root_guard.h"
#include "utf8.h"
#include "video_core/buffer_cache/guest_write_through.h"

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++g_checks;                                             \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

namespace fs = std::filesystem;
namespace WT = VideoCore::GuestWriteThrough;
constexpr char kLeaf[] = "gpu-write-through-settings-tests";

std::string RootPath() {
    return std::string(ALN_TEST_BUILD_DIR) + "/" + kLeaf;
}

bool PrepareRoot() {
    const std::string root = RootPath();
    if (!aln_test_root_safe(root.c_str(), kLeaf, ALN_TEST_BUILD_DIR, ALN_SOURCE_DIR)) {
        return false;
    }
    std::error_code error;
    fs::remove_all(root, error);
    fs::create_directories(root, error);
    return !error;
}

std::string WriteFile(const std::string& name, const std::string& text) {
    const std::string path = RootPath() + "/" + name;
    std::ofstream(path, std::ios::binary) << text;
    return path;
}

std::string ReadText(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

bool Launcher(const std::string& path) {
    return aln::LauncherSettings(aln::PathFromUtf8(path)).GetBool(aln::kGpuWriteThroughKey, false);
}

// What the game reads at start (AlnSettings::Load reads the same way, once).
bool GameStart(const std::string& path) {
    AlnSettings::Values values;
    AlnSettings::Read(path, values);
    return values.gpu_write_through.load();
}

void ChooseInLauncher(const std::string& path, bool on) {
    aln::LauncherSettings settings(aln::PathFromUtf8(path));
    settings.SetBool(aln::kGpuWriteThroughKey, on);
    CHECK(settings.Save());
}

void TestDefaultIsOff() {
    bool listed = false;
    for (const aln::ManagedSetting& setting : aln::ManagedSettings()) {
        if (setting.key == aln::kGpuWriteThroughKey) {
            listed = true;
            CHECK(setting.default_value == "0");
        }
    }
    CHECK(listed);
    CHECK(!AlnSettings::Values{}.gpu_write_through.load());

    const std::string missing = RootPath() + "/absent.ini";
    CHECK(!Launcher(missing));
    CHECK(!GameStart(missing));

    const std::string older = WriteFile("older.ini", "vsync = 1\nsmaa = 1\nanisotropy = 8\n");
    CHECK(!Launcher(older));
    CHECK(!GameStart(older));
}

void TestLauncherTurnsOnAndOff() {
    const std::string path = WriteFile("toggle.ini", "# kept comment\nsmaa = 1\nunknown_key = kept\n");
    ChooseInLauncher(path, true);
    const std::string saved = ReadText(path);
    CHECK(saved.find("gpu_write_through = 1") != std::string::npos);
    CHECK(saved.find("# kept comment") != std::string::npos);
    CHECK(saved.find("unknown_key = kept") != std::string::npos);
    CHECK(saved.find("smaa = 1") != std::string::npos);
    CHECK(Launcher(path));
    CHECK(GameStart(path));

    ChooseInLauncher(path, false);
    CHECK(ReadText(path).find("gpu_write_through = 0") != std::string::npos);
    CHECK(!Launcher(path));
    CHECK(!GameStart(path));

    ChooseInLauncher(path, true);
    CHECK(GameStart(path));
    aln::LauncherSettings reset(aln::PathFromUtf8(path));
    reset.ResetToDefaults();
    CHECK(reset.Save());
    CHECK(!GameStart(path));
}

// The launcher shows what the game will do, whatever the file holds.
void TestLauncherAndGameAgree() {
    for (const char* value : {"1", "0", "on", "off", "yes", "no", "true", "false", "On", "TRUE", "2", "-1", "maybe",
                              "", " ", "1 # note"}) {
        const std::string path = WriteFile("agree.ini", std::string("gpu_write_through = ") + value + "\n");
        CHECK(Launcher(path) == GameStart(path));
    }
    for (const char* invalid : {"2", "maybe", "enabled", "-1"}) {
        const std::string path = WriteFile("invalid.ini", std::string("gpu_write_through = ") + invalid + "\n");
        CHECK(!GameStart(path));
        CHECK(!Launcher(path));
    }
}

// Read once: a later change of the file does not reach a running game.
void TestSessionKeepsItsChoice() {
    const std::string path = WriteFile("session.ini", "gpu_write_through = 1\n");
    AlnSettings::Values running;
    AlnSettings::Read(path, running);
    ChooseInLauncher(path, false);
    CHECK(running.gpu_write_through.load());
    CHECK(!GameStart(path));
}

void TestStatusLine() {
    CHECK(std::string(WT::StatusLine(false)) == "GPU Write-Through: OFF (default)");
    CHECK(std::string(WT::StatusLine(true)) == "GPU Write-Through: ON (experimental)");
}

std::string Source(const char* relative) {
    return ReadText(std::string(ALN_SOURCE_DIR) + "/" + relative);
}

std::string Function(const std::string& source, const std::string& signature) {
    const auto start = source.find(signature);
    if (start == std::string::npos) {
        return {};
    }
    const auto end = source.find("\n}\n", start);
    return source.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

bool Has(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

void TestGameStartWiring() {
    const std::string shim = Source("gpu/shim/alngpu.cpp");
    const std::string init = Function(shim, "extern \"C\" int alngpu_init(");
    const std::string attach = Function(shim, "void MemoryManager::SetRasterizer(");
    CHECK(Has(init, "AlnSettings::Load(config->settings_file);"));
    CHECK(Has(attach, "const bool write_through = AlnSettings::Get().gpu_write_through.load();"));
    // ALN-SRRNAQ: the hook is installed in every session (full overwrites); the experiment is the flag it passes.
    const auto status = attach.find("StatusLine(write_through)");
    const auto hook = attach.find("runtime_set_guest_write_hook([");
    CHECK(status != std::string::npos && hook != std::string::npos && status < hook);
    CHECK(Has(attach, "static const bool write_through"));
    CHECK(Has(attach, "GuestBulkWrite(reinterpret_cast<VAddr>(dst), src, value, size, write_through)"));
    CHECK(!Has(attach, "if (write_through) {"));

    for (const char* file : {"gpu/shim/alngpu.cpp", "gpu/shadps4/video_core/buffer_cache/guest_write_through.h",
                             "gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp", "src/runtime.c"}) {
        CHECK(!Has(Source(file), "ALN_GPU_WRITE_THROUGH"));
    }
    // No live switch: the in-game Options menu does not offer it.
    CHECK(!Has(Source("gpu/shim/aln_options_menu.h"), "gpu_write_through"));
}

void TestGraphicsPage() {
    const std::string launcher = Source("launcher/launcher.cpp");
    const std::string page = Function(launcher, "    void PageGraphics(trg::Ui& ui) {");
    const auto resolution = page.find("ui.Combo(\"Render resolution\"");
    const auto smaa = page.find("ui.Toggle(\"Anti-aliasing\", kAntiAliasingHelp, kAntiAliasingKey, false, \"Off\", \"SMAA\");");
    const auto filtering = page.find("ui.Combo(\"Texture filtering\"");
    const auto write_through = page.find(
        "ui.Toggle(\"GPU Performance (Experimental)\", kGpuPerformanceHelp, kGpuWriteThroughKey, false, \"Off (Default)\",\n"
        "                  \"On\");");
    const auto end = page.find("ui.EndRows();");
    CHECK(resolution != std::string::npos && smaa != std::string::npos && filtering != std::string::npos);
    CHECK(write_through != std::string::npos && end != std::string::npos);
    CHECK(resolution < smaa && smaa < filtering && filtering < write_through && write_through < end);
    CHECK(Has(launcher, "constexpr char kGpuPerformanceHelp[] =\n    \"May reduce slowdowns during gameplay. If you "
                        "notice issues, turn it Off and restart the game.\";"));
    CHECK(!Has(launcher, "GPU Write-Through (Experimental)"));
    CHECK(!Has(launcher, "readback"));
}

} // namespace

int main() {
    if (!PrepareRoot()) {
        std::printf("FAIL: test folder %s refused or not created\n", RootPath().c_str());
        return 1;
    }
    TestDefaultIsOff();
    TestLauncherTurnsOnAndOff();
    TestLauncherAndGameAgree();
    TestSessionKeepsItsChoice();
    TestStatusLine();
    TestGameStartWiring();
    TestGraphicsPage();
    std::error_code error;
    fs::remove_all(RootPath(), error);
    std::printf("gpu write-through settings tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
