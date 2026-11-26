// The launcher opens without Vulkan: the Vulkan probe on scripted systems, the graphics card list and its crash marker,
// the probe's delay after the window is shown, the saved card, and the launcher renderer option's path through the
// arguments. No window, no SDL, no Vulkan and no game; tools/test-linux-launcher.sh compiles and runs it on Linux too.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "aln_graphics.h"
#include "aln_vulkan_probe.h"
#include "game_process.h"
#include "graphics_cards.h"
#include "update_restart_arguments.h"

namespace fs = std::filesystem;
using namespace aln;
namespace probe = AlnVulkanProbe;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(cond)) {                                                   \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);          \
            ++g_failures;                                                \
        }                                                                \
    } while (0)

bool Contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::string ReadAll(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

std::string Between(const std::string& text, const std::string& from, const std::string& to) {
    const size_t start = text.find(from);
    if (start == std::string::npos) {
        return {};
    }
    const size_t end = text.find(to, start + from.size());
    return end == std::string::npos ? std::string() : text.substr(start, end - start);
}

// ---- Vulkan probe ----

struct ScriptedVulkan final : probe::Source {
    bool loader = true;
    bool entry_points = true;
    bool version_ok = true;
    uint32_t version = probe::MakeVersion(1, 3);
    probe::InstanceOutcome instance = probe::InstanceOutcome::Created;
    bool enumerates = true;
    std::vector<probe::Device> devices;
    int code = 0;
    std::vector<std::string> calls;

    bool OpenLoader() override {
        calls.push_back("loader");
        return loader;
    }
    bool LoadEntryPoints() override {
        calls.push_back("entry");
        return entry_points;
    }
    bool QueryInstanceVersion(uint32_t& out, int& result) override {
        calls.push_back("version");
        out = version;
        result = version_ok ? 0 : code;
        return version_ok;
    }
    probe::InstanceOutcome CreateInstance(int& result) override {
        calls.push_back("instance");
        result = instance == probe::InstanceOutcome::Created ? 0 : code;
        return instance;
    }
    bool EnumerateDevices(std::vector<probe::Device>& out, int& result) override {
        calls.push_back("devices");
        result = enumerates ? 0 : code;
        if (enumerates) {
            out = devices;
        } else {
            out = {{"half written", true}};
        }
        return enumerates;
    }
};

constexpr uint32_t kRequired = probe::MakeVersion(1, 3);

void TestVulkanProbe() {
    {
        ScriptedVulkan vulkan;
        vulkan.devices = {{"AMD Radeon RX 580", true}};
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.available() && report.usable_count() == 1);
        CHECK(probe::UsableNames(report, 16) == std::vector<std::string>{"AMD Radeon RX 580"});
        CHECK(probe::Describe(report, kRequired).cause.empty());
    }
    {
        // No loader (vulkan-1.dll or libvulkan.so.1 missing): nothing else is touched.
        ScriptedVulkan vulkan;
        vulkan.loader = false;
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.status == probe::Status::LoaderMissing && report.devices.empty());
        CHECK(vulkan.calls == std::vector<std::string>{"loader"});
        CHECK(Contains(probe::Describe(report, kRequired).cause, "not installed"));
    }
    {
        // A damaged loader without vkGetInstanceProcAddr.
        ScriptedVulkan vulkan;
        vulkan.entry_points = false;
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.status == probe::Status::EntryPointMissing);
        CHECK((vulkan.calls == std::vector<std::string>{"loader", "entry"}));
        CHECK(Contains(probe::Describe(report, kRequired).cause, "damaged"));
    }
    for (const uint32_t minor : {0u, 1u, 2u}) {
        // An old runtime never reaches instance creation, where the renderer's own path asserts.
        ScriptedVulkan vulkan;
        vulkan.version = probe::MakeVersion(1, minor);
        vulkan.devices = {{"Integrated GPU", true}};
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.status == probe::Status::ApiTooOld && report.devices.empty() && vulkan.calls.size() == 3);
        CHECK(Contains(probe::Describe(report, kRequired).cause, "supports only 1." + std::to_string(minor) + ", but Vulkan 1.3"));
        CHECK(Contains(probe::SummaryLine(report, 3), "status=api_too_old api=1." + std::to_string(minor)));
    }
    {
        ScriptedVulkan vulkan;
        vulkan.version = probe::MakeVersion(1, 3) | 275;
        vulkan.devices = {{"GPU", true}};
        CHECK(probe::Run(vulkan, kRequired).available());
        vulkan.version = probe::MakeVersion(1, 4);
        CHECK(probe::Run(vulkan, kRequired).available());
    }
    {
        ScriptedVulkan vulkan;
        vulkan.version_ok = false;
        vulkan.code = -3;
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.status == probe::Status::VersionQueryFailed && report.code == -3);
        CHECK(Contains(probe::Describe(report, kRequired).cause, "error -3"));
    }
    {
        // VK_ERROR_INCOMPATIBLE_DRIVER: no driver installed for this loader.
        ScriptedVulkan vulkan;
        vulkan.instance = probe::InstanceOutcome::IncompatibleDriver;
        vulkan.code = -9;
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.status == probe::Status::NoDriver && vulkan.calls.back() == "instance");
        CHECK(Contains(probe::Describe(report, kRequired).cause, "No Vulkan graphics driver"));
    }
    {
        ScriptedVulkan vulkan;
        vulkan.instance = probe::InstanceOutcome::Failed;
        vulkan.code = -3;
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.status == probe::Status::InstanceFailed && report.code == -3 && vulkan.calls.back() == "instance");
    }
    {
        // A failed enumeration keeps nothing it may have half written.
        ScriptedVulkan vulkan;
        vulkan.enumerates = false;
        vulkan.code = -4;
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.status == probe::Status::EnumerationFailed && report.devices.empty() && report.code == -4);
        CHECK(probe::UsableNames(report, 16).empty());
    }
    {
        ScriptedVulkan vulkan;
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.status == probe::Status::NoDriver && probe::UsableNames(report, 16).empty());
    }
    {
        // Cards without the features the game needs: found, not usable.
        ScriptedVulkan vulkan;
        vulkan.devices = {{"Old GPU", false}, {"Older GPU", false}};
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.status == probe::Status::NoUsableDevice && report.devices.size() == 2 && report.usable_count() == 0);
        CHECK(Contains(probe::Describe(report, kRequired).cause, "No graphics card here supports Vulkan 1.3"));
    }
    {
        // Several cards: usable ones only, once each, in order; the log line never names one.
        ScriptedVulkan vulkan;
        vulkan.devices = {{"Integrated", false}, {"NVIDIA GeForce RTX 4070", true}, {"NVIDIA GeForce RTX 4070", true},
                          {"AMD Radeon 780M", true}, {"", true}};
        const probe::Report report = probe::Run(vulkan, kRequired);
        CHECK(report.available() && report.usable_count() == 4);
        CHECK((probe::UsableNames(report, 16) == std::vector<std::string>{"NVIDIA GeForce RTX 4070", "AMD Radeon 780M"}));
        CHECK(probe::UsableNames(report, 1).size() == 1);
        const std::string line = probe::SummaryLine(report, 41);
        CHECK(line == "Launcher: startup: vulkan probe status=available api=1.3 code=0 devices=5 usable=4 duration_ms=41");
        CHECK(!Contains(line, "NVIDIA") && !Contains(line, "AMD"));
    }
    for (const probe::Status status :
         {probe::Status::LoaderMissing, probe::Status::EntryPointMissing, probe::Status::VersionQueryFailed,
          probe::Status::ApiTooOld, probe::Status::NoDriver, probe::Status::InstanceFailed, probe::Status::EnumerationFailed,
          probe::Status::NoUsableDevice}) {
        probe::Report report;
        report.status = status;
        const probe::Problem problem = probe::Describe(report, kRequired);
        CHECK(!problem.cause.empty() && !problem.advice.empty());
        CHECK(std::string(probe::StatusName(status)) != "unknown");
    }
}

// ---- Graphics card list ----

AlnGpuProbe Answer(probe::Status status, const std::vector<std::string>& names) {
    AlnGpuProbe result{};
    result.status = static_cast<int>(status);
    for (const std::string& name : names) {
        std::snprintf(result.names[result.count++], sizeof(result.names[0]), "%s", name.c_str());
    }
    return result;
}

void TestGraphicsCards() {
    const fs::path folder = fs::temp_directory_path() / "aln_launcher_startup_tests";
    fs::remove_all(folder);
    fs::create_directories(folder);
    const fs::path marker = folder / kGpuProbeMarker;

    {
        bool marked_while_probing = false;
        int before = 0;
        const GraphicsCards cards = DetectGraphicsCards(
            false, false, marker, [&] { ++before; },
            [&] {
                marked_while_probing = fs::exists(marker);
                return Answer(probe::Status::Available, {"AMD Radeon RX 580", "", "Intel(R) UHD Graphics 630"});
            });
        CHECK(marked_while_probing && !fs::exists(marker) && before == 1);
        CHECK(cards.state == GraphicsCards::State::kProbed && cards.vulkan == probe::Status::Available);
        CHECK((cards.names == std::vector<std::string>{"AMD Radeon RX 580", "Intel(R) UHD Graphics 630"}));
        CHECK(std::string(GraphicsCardsProblem(cards)).empty());
    }
    {
        // A count out of range and a name without its terminator stay inside the answer.
        AlnGpuProbe odd = Answer(probe::Status::Available, {});
        odd.count = 1000;
        for (char& c : odd.names[0]) {
            c = 'x';
        }
        const GraphicsCards cards = DetectGraphicsCards(false, false, marker, nullptr, [&] { return odd; });
        CHECK(cards.names.size() == 1 && cards.names[0].size() == sizeof(odd.names[0]));
        odd.count = -5;
        CHECK(DetectGraphicsCards(false, false, marker, nullptr, [&] { return odd; }).names.empty());
    }
    {
        const GraphicsCards cards =
            DetectGraphicsCards(false, false, marker, nullptr, [] { return Answer(probe::Status::ApiTooOld, {}); });
        CHECK(cards.state == GraphicsCards::State::kProbed && cards.names.empty() && !fs::exists(marker));
        CHECK(std::string(GraphicsCardsProblem(cards)) == "This system does not support Vulkan 1.3");
    }
    for (const probe::Status status : {probe::Status::LoaderMissing, probe::Status::EntryPointMissing, probe::Status::NoDriver,
                                       probe::Status::InstanceFailed, probe::Status::EnumerationFailed,
                                       probe::Status::VersionQueryFailed}) {
        const GraphicsCards cards = DetectGraphicsCards(false, false, marker, nullptr, [&] { return Answer(status, {}); });
        CHECK(cards.names.empty() && std::string(GraphicsCardsProblem(cards)) == "Vulkan is not available on this system");
        CHECK(!fs::exists(marker));
    }
    {
        const GraphicsCards cards =
            DetectGraphicsCards(false, false, marker, nullptr, [] { return Answer(probe::Status::NoUsableDevice, {}); });
        CHECK(std::string(GraphicsCardsProblem(cards)) == "No graphics card found");
    }
    {
        // Software recovery never touches Vulkan and writes no marker.
        int probes = 0;
        const GraphicsCards cards = DetectGraphicsCards(true, false, marker, nullptr, [&] {
            ++probes;
            return Answer(probe::Status::Available, {"X"});
        });
        CHECK(probes == 0 && cards.state == GraphicsCards::State::kSkipped && cards.names.empty() && !fs::exists(marker));
        CHECK(Contains(GraphicsCardsProblem(cards), "software recovery mode"));
    }
    {
        // A probe that never returned left its marker: the next start does not ask the driver again...
        { std::ofstream(marker) << "left behind\n"; }
        int probes = 0;
        const auto count = [&] {
            ++probes;
            return Answer(probe::Status::Available, {"NVIDIA GeForce RTX 4070"});
        };
        GraphicsCards cards = DetectGraphicsCards(false, false, marker, nullptr, count);
        CHECK(probes == 0 && cards.state == GraphicsCards::State::kInterrupted && fs::exists(marker));
        CHECK(Contains(GraphicsCardsProblem(cards), "did not finish last time"));
        cards = DetectGraphicsCards(false, false, marker, nullptr, count);
        CHECK(probes == 0 && cards.state == GraphicsCards::State::kInterrupted);
        // ...until the player asks; a finished probe removes it.
        cards = DetectGraphicsCards(false, true, marker, nullptr, count);
        CHECK(probes == 1 && cards.state == GraphicsCards::State::kProbed && cards.names.size() == 1 && !fs::exists(marker));
        cards = DetectGraphicsCards(false, false, marker, nullptr, count);
        CHECK(probes == 2 && cards.state == GraphicsCards::State::kProbed);
    }
    {
        const GraphicsCards before;
        CHECK(before.state == GraphicsCards::State::kNotAsked &&
              std::string(GraphicsCardsProblem(before)) == "Detecting graphics cards...");
    }
    fs::remove_all(folder);
}

// The probe freezes the UI thread, so it waits for a few complete frames after the window is shown.
void TestProbeWaitsForShownFrames() {
    CHECK(kProbeAfterFrames == 3 && kProbeAfterSeconds == 0.5);
    CHECK(!GraphicsProbeDue(0, 0.0) && !GraphicsProbeDue(1, 0.02));
    CHECK(!GraphicsProbeDue(kProbeAfterFrames - 1, kProbeAfterSeconds + 1.0));
    CHECK(!GraphicsProbeDue(kProbeAfterFrames + 100, kProbeAfterSeconds - 0.001));
    CHECK(GraphicsProbeDue(kProbeAfterFrames, kProbeAfterSeconds));
    CHECK(GraphicsProbeDue(kProbeAfterFrames + 1, kProbeAfterSeconds + 3.0));
    // At the 60 Hz cap the frames come first; a slow renderer (4 frames a second) waits for the third frame.
    int frames = 0;
    double due_at = -1.0;
    for (double t = 1.0 / 60.0; t < 2.0 && due_at < 0.0; t += 1.0 / 60.0) {
        due_at = GraphicsProbeDue(++frames, t) ? t : -1.0;
    }
    CHECK(due_at >= 0.5 && due_at < 0.52);
    frames = 0;
    due_at = -1.0;
    for (double t = 0.25; t < 5.0 && due_at < 0.0; t += 0.25) {
        due_at = GraphicsProbeDue(++frames, t) ? t : -1.0;
    }
    CHECK(due_at == 0.75);
}

// A list that could not be made leaves the saved card alone; a list that lacks it falls back as before.
void TestSavedCard() {
    CHECK(AlnGraphics::ResolveGpuByName({}, "NVIDIA GeForce RTX 4070") == -1);
    CHECK(AlnGraphics::ResolveGpuByName({}, "") == -1);
    CHECK(AlnGraphics::ResolveGpuByName({"AMD Radeon 780M", "NVIDIA GeForce RTX 4070"}, "NVIDIA GeForce RTX 4070") == 1);
    CHECK(AlnGraphics::ResolveGpuByName({"AMD Radeon 780M"}, "NVIDIA GeForce RTX 4070") == 0);
}

// --launcher-renderer belongs to this start of the launcher only.
void TestRendererOption() {
    const std::vector<std::string> launcher = {"boot.bin", "--launcher", "--launcher-renderer", "software", "--user", "u",
                                               "--log", "old.log", "--aln-skip-launcher", "--strict-imports"};
    const std::vector<std::string> game = GameProcessArguments(launcher, "logs/alienation_042.log");
    CHECK((game == std::vector<std::string>{"boot.bin", "--user", "u", "--strict-imports", "--aln-game", "--log",
                                            "logs/alienation_042.log"}));
    CHECK((GameProcessArguments({"--launcher-renderer", "direct3d11"}, "") == std::vector<std::string>{"--aln-game"}));
    // An update restart is the same player's start: the recovery mode stays, the launcher is forced as before.
    CHECK((UpdateRestartArguments({"--launcher-renderer", "software", "--aln-skip-launcher"}) ==
           std::vector<std::string>{"--launcher-renderer", "software", "--launcher"}));
}

// The wiring the logic above needs; the logic itself is tested on its own.
void TestStartupSources(const fs::path& source) {
    const std::string app = ReadAll(source / "launcher" / "launcher.cpp");
    const std::string run = Between(app, "bool Run(Outcome& outcome) {", "Outcome Frame() {");
    const size_t opened = run.find("host_.Open(options)");
    const size_t shown = run.find("host_.Show();");
    const size_t loop = run.find("while (outcome == Outcome::kRunning) {");
    const size_t drawn = run.find("host_.EndFrame(LauncherTheme().bg);", loop);
    const size_t due = run.find("GraphicsProbeDue(++frames_shown, ImGui::GetTime() - shown_at)");
    CHECK(opened != std::string::npos && opened < shown && shown < loop && loop < drawn && drawn < due &&
          due != std::string::npos);
    CHECK(run.find("DetectGraphics(") > shown && run.find("gpu_names_ =") == std::string::npos);
    CHECK(app.find("aln_gpu_names") == std::string::npos && app.find("ListGpuNames") == std::string::npos);
    const std::string detect = Between(app, "void DetectGraphics(bool retry) {", "void NormalizeGraphicsCard() {");
    CHECK(Contains(detect, "host_.Request().software_recovery()") && Contains(detect, "UserDir() / kGpuProbeMarker") &&
          Contains(detect, "aln_gpu_probe(&probe);"));
    const std::string normalize = Between(app, "void NormalizeGraphicsCard() {", "void TrackPlacement()");
    CHECK(Contains(normalize, "if (found >= 0 && gpu_names_[found] != current) {"));
    const std::string combo = Between(app, "void GraphicsCardCombo() {", "void MonitorCombo()");
    CHECK(Contains(combo, "GraphicsCardsProblem(cards_)") && Contains(combo, "graphics_retry_ = true;") &&
          combo.find("settings_.Set") > combo.find("GraphicsCardsProblem"));
    // Play still asks whether this system can run the game.
    const std::string play = Between(app, "void RequestPlay() {", "bool GraphicsUsable() {");
    CHECK(play.find("!GraphicsUsable()") < play.find("play_.Request("));

    const std::string host = ReadAll(source / "launcher" / "host.cpp");
    CHECK(!host.empty() && host.find("aln_gpu_probe") == std::string::npos && host.find("ulkan") == std::string::npos);

    // The probe never reaches the renderer's asserting instance, and puts the shared dispatcher back.
    const std::string list = ReadAll(source / "gpu" / "shim" / "aln_gpu_list.cpp");
    CHECK(!list.empty() && list.find("CreateInstance(Frontend") == std::string::npos && list.find("ASSERT") == std::string::npos);
    CHECK(Contains(list, "saved_(VULKAN_HPP_DEFAULT_DISPATCHER)") && Contains(list, "VULKAN_HPP_DEFAULT_DISPATCHER = saved_;"));
    CHECK(Contains(list, "Vulkan::CreateProbeInstance()") && Contains(list, "AlnVulkanProbe::Run(source, Vulkan::TargetVulkanApiVersion)"));

    const std::string loader = ReadAll(source / "src" / "loader.c");
    CHECK(Contains(loader, "else if (!strcmp(argv[i], \"--launcher-renderer\") && i+1<argc) launcher_renderer=argv[++i];"));
    CHECK(Contains(loader, "game_process,log_started ? log_path : NULL,launcher_renderer};"));
    // Never saved: only the two launcher windows read it.
    size_t uses = 0;
    for (size_t at = app.find("launcher_renderer"); at != std::string::npos; at = app.find("launcher_renderer", at + 1)) {
        ++uses;
    }
    CHECK(uses == 2 && ReadAll(source / "launcher" / "settings.cpp").find("launcher_renderer") == std::string::npos);
    const std::string header = ReadAll(source / "launcher" / "aln_launcher.h");
    CHECK(Contains(header, "const char *launcher_renderer;") && !Contains(header, "aln_gpu_names"));
}

} // namespace

int main() {
    const fs::path source(ALN_SOURCE_DIR);
    TestVulkanProbe();
    TestGraphicsCards();
    TestProbeWaitsForShownFrames();
    TestSavedCard();
    TestRendererOption();
    TestStartupSources(source);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
