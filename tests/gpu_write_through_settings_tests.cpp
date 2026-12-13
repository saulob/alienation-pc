// GPU Write-Through is no launcher setting: old alienation.ini files that hold it stay off in the game and lose the line
// on the next save, and only the developer switch ALN_DEV_GPU_WRITE_THROUGH=1 turns it on. No window, no GPU.
#include <cstdio>
#include <cstdlib>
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

AlnTestTemp fixture{};

std::string RootPath() {
    return fixture.path;
}

bool PrepareRoot() {
    return aln_test_temp_create(&fixture, kLeaf, ALN_SOURCE_DIR);
}

std::string WriteFile(const std::string& name, const std::string& text) {
    const std::string path = RootPath() + "/" + name;
    std::ofstream(path, std::ios::binary) << text;
    return path;
}

bool Has(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

std::string ReadText(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

// What the game reads at start (AlnSettings::Load reads the same way, once).
bool GameStart(const std::string& path) {
    AlnSettings::Values values;
    AlnSettings::Read(path, values);
    return values.gpu_write_through.load();
}

void SetDevSwitch(const char* value) {
#ifdef _WIN32
    _putenv_s("ALN_DEV_GPU_WRITE_THROUGH", value ? value : "");
#else
    if (value) {
        setenv("ALN_DEV_GPU_WRITE_THROUGH", value, 1);
    } else {
        unsetenv("ALN_DEV_GPU_WRITE_THROUGH");
    }
#endif
}

void TestNoSettingAndDefaultOff() {
    for (const aln::ManagedSetting& setting : aln::ManagedSettings()) {
        CHECK(setting.key != "gpu_write_through");
    }
    CHECK(!AlnSettings::Values{}.gpu_write_through.load());
    CHECK(!GameStart(RootPath() + "/absent.ini"));
    CHECK(!GameStart(WriteFile("older.ini", "vsync = 1\nsmaa = 1\nanisotropy = 8\n")));
}

// Files the experimental option wrote can never turn it on again.
void TestOldFilesStayOff() {
    for (const char* value : {"1", "0", "on", "true", "yes", "TRUE", "2", "maybe", ""}) {
        const std::string path = WriteFile("old.ini", std::string("smaa = 1\ngpu_write_through = ") + value + "\n");
        CHECK(!GameStart(path));
    }
    const std::string kept = WriteFile("kept.ini", "# kept comment\nsmaa = 1\ngpu_write_through = 1\nunknown_key = kept\n");
    aln::LauncherSettings settings(aln::PathFromUtf8(kept));
    settings.Set("anisotropy", "4");
    CHECK(settings.Save());
    const std::string saved = ReadText(kept);
    CHECK(!Has(saved, "gpu_write_through"));
    CHECK(Has(saved, "# kept comment") && Has(saved, "smaa = 1") && Has(saved, "unknown_key = kept"));
    CHECK(!GameStart(kept));

    const std::string reset = WriteFile("reset.ini", "gpu_write_through = 1\n");
    aln::LauncherSettings defaults(aln::PathFromUtf8(reset));
    defaults.ResetToDefaults();
    CHECK(defaults.Save());
    CHECK(!Has(ReadText(reset), "gpu_write_through"));
    CHECK(!GameStart(reset));
}

// The developer switch is exactly 1; the setting file takes no part.
void TestDeveloperSwitch() {
    SetDevSwitch(nullptr);
    CHECK(!AlnSettings::DevGpuWriteThrough());
    for (const char* off : {"0", "", "on", "true", "yes", "2", "1 "}) {
        SetDevSwitch(off);
        CHECK(!AlnSettings::DevGpuWriteThrough());
    }
    SetDevSwitch("1");
    CHECK(AlnSettings::DevGpuWriteThrough());

    const std::string path = WriteFile("switch.ini", "gpu_write_through = 0\n");
    AlnSettings::Load(path);
    CHECK(AlnSettings::Get().gpu_write_through.load());
    SetDevSwitch(nullptr);
    AlnSettings::Load(WriteFile("old_on.ini", "gpu_write_through = 1\n"));
    CHECK(!AlnSettings::Get().gpu_write_through.load());
    AlnSettings::Load(RootPath() + "/missing.ini");
    CHECK(!AlnSettings::Get().gpu_write_through.load());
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
    // No live switch: the in-game Options menu does not offer it, and the setting file never turns it on.
    CHECK(!Has(Source("gpu/shim/aln_settings.cpp"), "key == \"gpu_write_through\""));
    CHECK(!Has(Source("gpu/shim/aln_options_menu.h"), "gpu_write_through"));
}

void TestGraphicsPage() {
    const std::string launcher = Source("launcher/launcher.cpp");
    const std::string page = Function(launcher, "    void PageGraphics(trg::Ui& ui) {");
    const auto resolution = page.find("ui.Combo(\"Render resolution\"");
    const auto smaa = page.find("ui.Toggle(\"Anti-aliasing\", kAntiAliasingHelp, kAntiAliasingKey, false, \"Off\", \"SMAA\");");
    const auto filtering = page.find("ui.Combo(\"Texture filtering\"");
    const auto help = page.find("ui.Help(VisualDiagnosticsHelp(settings_).c_str());");
    CHECK(resolution != std::string::npos && smaa != std::string::npos && filtering != std::string::npos);
    CHECK(help != std::string::npos && resolution < smaa && smaa < filtering && filtering < help);
    CHECK(!Has(page, "GPU Performance") && !Has(page, "Write-Through") && !Has(page, "Toggle(\"GPU"));
    for (const char* file : {"launcher/launcher.cpp", "launcher/settings.cpp", "launcher/settings.h"}) {
        const std::string text = Source(file);
        CHECK(!Has(text, "GPU Performance") && !Has(text, "kGpuPerformanceHelp") && !Has(text, "kGpuWriteThroughKey"));
    }
    CHECK(Has(Source("launcher/settings.h"), "kObsoleteGpuWriteThroughKey[] = \"gpu_write_through\""));
    CHECK(Has(Source("launcher/settings.cpp"), "key == kObsoleteGpuWriteThroughKey"));
    CHECK(!Has(Source("launcher/settings.cpp"), "{kObsoleteGpuWriteThroughKey"));
}

} // namespace

int main() {
    if (!PrepareRoot()) {
        std::printf("FAIL: test folder %s refused or not created\n", RootPath().c_str());
        return 1;
    }
    TestNoSettingAndDefaultOff();
    TestOldFilesStayOff();
    TestDeveloperSwitch();
    TestStatusLine();
    TestGameStartWiring();
    TestGraphicsPage();
    CHECK(aln_test_temp_remove(&fixture, ALN_SOURCE_DIR));
    std::printf("gpu write-through settings tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
