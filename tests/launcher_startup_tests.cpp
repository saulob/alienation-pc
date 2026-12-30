#include "test_temp_dir.h"
// The launcher opens without Vulkan: the Vulkan probe on scripted systems, the graphics card list and its crash marker,
// the probe's delay after the window is shown, the saved card, and the launcher renderer option's path through the
// arguments. No window, no SDL, no Vulkan and no game; tools/test-linux-launcher.sh compiles and runs it on Linux too.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "startup_timing.h"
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

size_t Count(const std::string& text, const std::string& part) {
    size_t count = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) {
        ++count;
    }
    return count;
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
    const TestTempDir fixture("aln-launcher-startup");
    const auto& folder = fixture.path;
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
    // A game installation that failed in the launcher keeps the log detailed in the game's own process too.
    CHECK((GameProcessArguments({"--user", "u"}, "a.log", true) ==
           std::vector<std::string>{"--user", "u", "--aln-game", "--log", "a.log", "--aln-detailed-log"}));
    const std::string game_start = ReadAll(std::filesystem::path(ALN_SOURCE_DIR) / "src" / "loader.c");
    CHECK(Contains(game_start, std::string{"!strcmp(argv[i], \""} + aln::kDetailedLogArgument + "\")) detailed_log = 1;"));
    CHECK(Contains(game_start, "runtime_log_set_detailed(aln_detailed_logging(settings_file) || detailed_log);"));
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
    CHECK(run.find("StartGraphicsDetection(") > shown && run.find("gpu_names_ =") == std::string::npos);
    CHECK(app.find("aln_gpu_names") == std::string::npos && app.find("ListGpuNames") == std::string::npos);
    // The marker and the probe run only inside the detection's thread; the loop takes the result without waiting, and
    // the thread has finished before the launcher hands Vulkan to the game.
    const std::string detect = Between(app, "void StartGraphicsDetection(bool retry) {", "void ShowGraphicsCards(");
    CHECK(Contains(detect, "host_.Request().software_recovery()") && Contains(detect, "UserDir() / kGpuProbeMarker") &&
          detect.find("graphics_detection_.Start(") < detect.find("DetectGraphicsCards(") &&
          detect.find("DetectGraphicsCards(") < detect.find("aln_gpu_probe(&probe);"));
    CHECK(Count(app, "DetectGraphicsCards(") == 1 && Count(app, "aln_gpu_probe(") == 1);
    const size_t taken = run.find("graphics_detection_.Take()", loop);
    const size_t waited = run.find("graphics_detection_.Wait();");
    CHECK(taken != std::string::npos && waited > taken && waited < run.find("aln_startup_phase(\"launcher loop ended\");") &&
          waited < run.find("host_.Close();"));
    CHECK(run.find("graphics_detection_.Busy()", loop) < run.find("GraphicsProbeDue(", loop));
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

// The startup line names each step's time.
void TestStartupSteps() {
    aln::launcher::StartupSteps steps(1000);
    steps.Done("displays", 1002);
    steps.Done("fonts", 1010);
    steps.Done("updater", 4915);
    CHECK(steps.Total() == 3915);
    CHECK(steps.Line() == "pages ready in 3915 ms: displays 2, fonts 8, updater 3905");
    CHECK(aln::launcher::StartupSteps(5).Line() == "pages ready in 0 ms");
}

// The window shows, then the UI thread stops presenting for about 2 s while clicks queue; they are
// applied in a burst afterwards. The trace names the gap between arriving and handling, the click and the block.
void TestInteractionTrace() {
    using aln::launcher::InputEvent;
    aln::launcher::InteractionTrace stalled(1000, false);
    stalled.Event(InputEvent::kMotion, 1300, 1300, true);
    stalled.Event(InputEvent::kMotion, 1400, 1400, true);
    for (uint64_t end = 1016; end <= 1500; end += 16) {
        CHECK(stalled.Frame(end, {{"events", 0}, {"frame pacing", 14}, {"build", 1}, {"present", 1}}).empty());
    }
    stalled.Event(InputEvent::kButtonDown, 1900, 3700, true);
    stalled.Event(InputEvent::kButtonUp, 1950, 3716, true);
    stalled.Event(InputEvent::kFocus, 2000, 3700, false);
    CHECK(stalled.Frame(3700, {{"events", 2}, {"frame pacing", 0}, {"build", 1}, {"present", 3}, {"after frame", 2190}}).empty());
    stalled.Release(3716, 120.6f, 641.2f, true, false, false);
    stalled.Release(5000, 0.0f, 0.0f, false, true, true);
    CHECK(stalled.PageShown(3733, "Controls") ==
          "input after showing (ms): focus 1000 (handled 2700), motion 300, down 900 (handled 2700), up 950 (handled 2716), "
          "key none, pad none; release 2716 at 120,641 on an item; page Controls shown 2733");
    CHECK(stalled.PageShown(4000, "DLC").empty() && !stalled.Done());
    std::vector<std::string> closing = stalled.Close(9000);
    CHECK(closing.size() == 1 && closing[0] == "startup: longest UI block 2204 ms at 496 ms after showing (after frame 2190 ms), "
                                               "32 frames in 8000 ms");
    CHECK(stalled.Done() && stalled.Close(9500).empty());

    // A quiet opening that lasts the settle time: one block line from the loop, then only the input line on closing.
    aln::launcher::InteractionTrace quiet(0, true);
    int lines = 0;
    for (uint64_t end = 16; end < aln::launcher::InteractionTrace::kSettleMs + 100; end += 16) {
        if (!quiet.Frame(end, {{"build", 1}, {"present", 15}}).empty()) ++lines;
    }
    CHECK(lines == 1);
    closing = quiet.Close(20000);
    CHECK(closing.size() == 1 && closing[0] == "input after showing (ms): focus 0, motion none, down none, up none, key none, "
                                               "pad none; no page change");

    // Keyboard and gamepad count as first input; an event ImGui did not take is named; later firsts are kept.
    aln::launcher::InteractionTrace keys(0, true);
    keys.Event(InputEvent::kKey, 40, 41, true);
    keys.Event(InputEvent::kKey, 90, 90, true);
    keys.Event(InputEvent::kGamepad, 60, 60, false);
    keys.Release(70, 5.0f, 6.0f, false, true, true);
    CHECK(keys.PageShown(100, "DLC") == "input after showing (ms): focus 0, motion none, down none, up none, key 40 (handled 41), "
                                        "pad 60 not in imgui; release 70 at 5,6 on no item, disabled, popup open; page DLC shown 100");
}

// One sidebar click while the graphics cards are being detected: true when the page changed before detection ended.
// `start` begins the detection with the given job and returns at once or, as a probe on the UI thread does, after it.
bool ClickAppliedDuringDetection(const std::function<void(std::function<GraphicsCards()>)>& start,
                                 const std::function<bool()>& finished) {
    std::atomic<int> page{0};
    std::atomic<bool> saw_click{false};
    start([&] {
        const auto give_up = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
        while (page.load() == 0 && std::chrono::steady_clock::now() < give_up) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        saw_click = page.load() != 0;
        GraphicsCards cards;
        cards.state = GraphicsCards::State::kProbed;
        cards.names = {"Card"};
        return cards;
    });
    page = 7;  // the UI thread's next frame applies the queued click
    for (int frame = 0; !finished() && frame < 2000; ++frame) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return saw_click;
}

void TestDetectionKeepsTheWindowResponsive() {
    GraphicsCards before;
    const bool old_way = ClickAppliedDuringDetection([&](std::function<GraphicsCards()> job) { before = job(); },
                                                     [] { return true; });
    CHECK(!old_way && before.names.size() == 1);

    GraphicsDetection detection;
    std::optional<GraphicsCards> taken;
    const bool new_way = ClickAppliedDuringDetection(
        [&](std::function<GraphicsCards()> job) {
            CHECK(detection.Start(std::move(job)) && detection.Busy());
            CHECK(!detection.Start([] { return GraphicsCards{}; }));
        },
        [&] { return (taken = detection.Take()).has_value(); });
    CHECK(new_way && taken && taken->state == GraphicsCards::State::kProbed && taken->names == std::vector<std::string>{"Card"});
    CHECK(!detection.Busy() && !detection.Take());

    // Another detection after the first one was taken; Wait and the destructor join a running one.
    std::atomic<bool> release{false};
    CHECK(detection.Start([&] {
        while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return GraphicsCards{};
    }));
    CHECK(!detection.Take() && detection.Busy());
    release = true;
    detection.Wait();
    CHECK(!detection.Busy() && !detection.Take());
    {
        GraphicsDetection closing;
        std::atomic<bool> ran{false};
        CHECK(closing.Start([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            ran = true;
            return GraphicsCards{};
        }));
        closing.Wait();
        CHECK(ran.load());
    }
}

int main() {
    const fs::path source(ALN_SOURCE_DIR);
    TestVulkanProbe();
    TestGraphicsCards();
    TestProbeWaitsForShownFrames();
    TestSavedCard();
    TestRendererOption();
    TestStartupSources(source);
    TestStartupSteps();
    TestInteractionTrace();
    TestDetectionKeepsTheWindowResponsive();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
