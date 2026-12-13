// Focused tests of the launcher's renderer choice and frame presentation: renderer order, module pinning, teardown order,
// the frame cap, the loop monitor's telemetry and the source contracts of the launcher's loops. No window, no renderer.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "frame_pacer.h"
#include "launcher_renderer.h"

namespace fs = std::filesystem;
using namespace aln;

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

std::string ReadAll(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    std::string result = text.str();
    std::erase(result, '\r');
    return result;
}

std::string Between(const std::string& text, const std::string& from, const std::string& to) {
    const size_t start = text.find(from);
    if (start == std::string::npos) {
        return {};
    }
    const size_t end = text.find(to, start + from.size());
    return end == std::string::npos ? std::string() : text.substr(start, end - start);
}

size_t Count(const std::string& text, const std::string& needle) {
    size_t count = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) {
        ++count;
    }
    return count;
}

bool Contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::string Join(const std::vector<std::string>& events) {
    std::string text;
    for (const std::string& event : events) {
        text += event + " ";
    }
    return text;
}

// Windows: Direct3D 11, then software. Linux: SDL's choice, then software. Software recovery: software only.
void TestRendererPolicy() {
    const std::vector<std::string_view> windows = LauncherRendererOrder(true);
    CHECK(windows.size() == 2 && windows[0] == "direct3d11" && windows[1] == "software");
    CHECK(LauncherRendererOrder(true, kLauncherRendererAuto) == windows);
    CHECK(LauncherRendererOrder(true, kLauncherRendererDirect3D11) == windows);
    const std::vector<std::string_view> other = LauncherRendererOrder(false);
    CHECK(other.size() == 2 && other[0].empty() && other[1] == "software");
    CHECK(LauncherRendererOrder(false, kLauncherRendererDirect3D11) == other);
    for (const bool on_windows : {true, false}) {
        const std::vector<std::string_view> software = LauncherRendererOrder(on_windows, kLauncherRendererSoftware);
        CHECK(software.size() == 1 && software[0] == "software");
        // The launcher never draws through Vulkan or OpenGL, by default or by request, and always ends on software.
        for (const char* request : {"auto", "software", "direct3d11", "vulkan", "opengl", ""}) {
            const std::vector<std::string_view> order = LauncherRendererOrder(on_windows, request);
            CHECK(!order.empty() && order.back() == "software");
            for (const std::string_view name : order) {
                CHECK(name.empty() || name == "software" || name == "direct3d11");
            }
        }
    }
    const std::vector<std::string_view> pins = RendererModulesToPin("direct3d11");
    CHECK(pins.size() == 2 && pins[0] == "d3d11.dll" && pins[1] == "dxgi.dll");
    CHECK(RendererModulesToPin("software").empty() && RendererModulesToPin("").empty() &&
          RendererModulesToPin("opengl").empty() && RendererModulesToPin("vulkan").empty() &&
          RendererModulesToPin("direct3d12").empty());

    // ALN_LAUNCHER_RENDERER and --launcher-renderer: only exact names, case aside; Direct3D 11 is Windows only.
    struct Case {
        const char* value;
        bool windows;
        std::string_view name;
        bool valid;
    };
    for (const Case& c : {Case{nullptr, true, "auto", true}, Case{"", true, "auto", true}, Case{"auto", true, "auto", true},
                          Case{"AUTO", false, "auto", true}, Case{"software", true, "software", true},
                          Case{"Software", false, "software", true}, Case{"direct3d11", true, "direct3d11", true},
                          Case{"Direct3D11", true, "direct3d11", true}, Case{"direct3d11", false, "auto", false},
                          Case{"direct3d", true, "auto", false}, Case{"opengl", true, "auto", false},
                          Case{"vulkan", false, "auto", false}, Case{" direct3d11", true, "auto", false},
                          Case{"1", true, "auto", false}, Case{"--launcher", true, "auto", false}}) {
        const RendererRequest request = ParseLauncherRendererRequest(c.value, c.windows);
        CHECK(request.name == c.name && request.valid == c.valid);
        CHECK(request.software_recovery() == (c.name == "software"));
        CHECK(request.label() == (c.valid ? c.name : std::string_view("invalid")));
    }
    CHECK(std::string_view(kLauncherRendererVariable) == "ALN_LAUNCHER_RENDERER");
    CHECK(std::string_view(kLauncherRendererOption) == "--launcher-renderer");

    // The option wins over the variable; an empty variable is no request.
    const RendererRequest neither = ChooseLauncherRendererRequest(nullptr, nullptr, true);
    CHECK(neither.name == "auto" && neither.valid && neither.source == "default");
    const RendererRequest empty = ChooseLauncherRendererRequest(nullptr, "", true);
    CHECK(empty.name == "auto" && empty.source == "default");
    const RendererRequest variable = ChooseLauncherRendererRequest(nullptr, "software", false);
    CHECK(variable.software_recovery() && variable.source == "environment");
    const RendererRequest option = ChooseLauncherRendererRequest("software", "direct3d11", true);
    CHECK(option.software_recovery() && option.source == "option");
    const RendererRequest over = ChooseLauncherRendererRequest("auto", "software", true);
    CHECK(over.name == "auto" && !over.software_recovery() && over.source == "option");
    const RendererRequest bad = ChooseLauncherRendererRequest("gdi", "software", true);
    CHECK(!bad.valid && bad.name == "auto" && bad.label() == "invalid" && bad.source == "option");
}

// A scripted system: every SDL and Dear ImGui object an attempt creates is counted while it lives. Textures remember the
// renderer that made them, so a texture of an earlier renderer, or an object used after its release, is counted too.
class FakeSystem final : public RendererSteps {
public:
    std::vector<std::string> broken_pins;
    std::vector<std::pair<std::string, RendererStage>> failing;  // renderer, the stage where it fails
    std::vector<std::string> events, pinned, teardown;
    int windows = 0, renderers = 0, textures = 0, images = 0, contexts = 0, platforms = 0, backends = 0;
    int double_frees = 0, leaks_at_attempt = 0, stale_uses = 0, uses_after_release = 0, order_errors = 0;

    std::string PinModules(std::string_view renderer) override {
        if (Live() != 0) {
            ++leaks_at_attempt;
        }
        current_ = std::string(renderer);
        events.push_back("pin:" + current_);
        for (const std::string_view module : RendererModulesToPin(renderer)) {
            if (std::find(broken_pins.begin(), broken_pins.end(), std::string(module)) != broken_pins.end()) {
                return std::string(module);
            }
            pinned.emplace_back(module);
        }
        return {};
    }
    bool OpenWindow() override { return Make(RendererStage::kWindow, "window", windows); }
    bool OpenRenderer(std::string_view) override {
        Use(windows);
        if (!Make(RendererStage::kRenderer, "renderer", renderers)) {
            return false;
        }
        renderer_id_ = ++next_id_;
        return true;
    }
    bool CreateProbeTexture() override {
        Use(renderers);
        if (!Make(RendererStage::kTexture, "texture", textures)) {
            return false;
        }
        probe_owner_ = renderer_id_;
        return true;
    }
    bool UploadProbeTexture() override { return UseProbe() && Step(RendererStage::kUpload, "upload"); }
    bool ClearProbe() override { return Use(renderers) && Step(RendererStage::kClear, "clear"); }
    bool DrawProbe() override { return UseProbe() && Step(RendererStage::kDraw, "draw"); }
    bool PresentProbe() override { return Use(renderers) && Step(RendererStage::kPresent, "present"); }
    void DestroyProbeTexture() override {
        events.push_back("destroy_texture");
        Free(textures);
        probe_owner_ = 0;
    }
    void ConfigureVsync() override {
        Use(renderers);
        events.push_back("vsync");
    }
    bool CreateImGui() override { return Make(RendererStage::kImGuiContext, "imgui", contexts); }
    bool InitImGuiPlatform() override {
        Use(windows);
        Use(contexts);
        return Make(RendererStage::kImGuiPlatform, "platform", platforms);
    }
    bool InitImGuiRenderer() override {
        Use(renderers);
        Use(contexts);
        return Make(RendererStage::kImGuiRenderer, "backend", backends);
    }
    std::string LastError() override { return "scripted " + std::string(RendererStageName(last_)); }

    // The launcher's own pictures and frames once a renderer opened: LauncherHost::CreateTexture, DestroyTexture, EndFrame.
    int CreateImage() {
        if (!Use(renderers)) {
            return 0;
        }
        ++images;
        image_owners_.push_back({++next_id_, renderer_id_});
        return next_id_;
    }
    void DestroyImage(int image) {
        const auto found = std::find_if(image_owners_.begin(), image_owners_.end(), [image](const auto& i) { return i.first == image; });
        if (found == image_owners_.end()) {
            ++double_frees;
            return;
        }
        image_owners_.erase(found);
        Free(images);
    }
    void DrawFrame() {
        Use(windows);
        Use(renderers);
        Use(contexts);
        Use(platforms);
        Use(backends);
        for (const auto& [image, owner] : image_owners_) {
            stale_uses += owner != renderer_id_;
        }
    }

    // The host's ReleaseWindow: pictures, probe texture, ImGui renderer then platform backend, context, renderer, window;
    // only what exists. The pinned modules stay.
    void Release() {
        events.push_back("release");
        Drop("images", images, textures + images > 0 && renderers == 0);
        image_owners_.clear();
        Drop("probe", textures, false);
        probe_owner_ = 0;
        Drop("imgui_renderer", backends, contexts == 0);
        Drop("imgui_platform", platforms, contexts == 0);
        Drop("imgui_context", contexts, backends + platforms > 0);
        Drop("renderer", renderers, textures + images + backends > 0);
        renderer_id_ = 0;
        Drop("window", windows, renderers + platforms > 0);
    }

    int Live() const { return windows + renderers + textures + images + contexts + platforms + backends; }

    RendererSelection Select(bool on_windows, std::string_view request = kLauncherRendererAuto) {
        return SelectLauncherRenderer(
            LauncherRendererOrder(on_windows, request), [this](std::string_view name) { return RunRendererAttempt(*this, name); },
            [this] { Release(); });
    }

private:
    bool Fails(RendererStage stage) {
        for (const auto& [name, at] : failing) {
            if (name == current_ && at == stage) {
                last_ = stage;
                return true;
            }
        }
        return false;
    }
    bool Make(RendererStage stage, const char* what, int& count) {
        events.push_back(what);
        if (Fails(stage)) {
            return false;
        }
        ++count;
        return true;
    }
    bool Step(RendererStage stage, const char* what) {
        events.push_back(what);
        return !Fails(stage);
    }
    bool Use(int count) {
        uses_after_release += count == 0;
        return count != 0;
    }
    bool UseProbe() {
        stale_uses += probe_owner_ != renderer_id_;
        return Use(textures) && Use(renderers);
    }
    void Free(int& count) {
        if (count <= 0) {
            ++double_frees;
            return;
        }
        --count;
    }
    void Drop(const char* what, int& count, bool too_early) {
        if (count > 0) {
            order_errors += too_early;
            teardown.emplace_back(what);
        }
        while (count > 0) {
            Free(count);
        }
    }

    std::string current_;
    RendererStage last_ = RendererStage::kRenderer;
    int next_id_ = 0, renderer_id_ = 0, probe_owner_ = 0;
    std::vector<std::pair<int, int>> image_owners_;  // picture, renderer
};

void TestRendererSelection() {
    using V = std::vector<std::string>;
    const V full = {"pin:direct3d11", "window", "renderer", "texture", "upload", "clear", "draw", "present",
                    "destroy_texture", "vsync", "imgui", "platform", "backend"};

    // The Windows default: Direct3D 11 with both modules pinned before anything is created, validated to the backends.
    FakeSystem plain;
    RendererSelection selection = plain.Select(true);
    CHECK(selection.opened && selection.effective == "direct3d11" && !selection.fallback);
    CHECK(plain.events == full && plain.pinned == (V{"d3d11.dll", "dxgi.dll"}));
    CHECK(plain.windows == 1 && plain.renderers == 1 && plain.textures == 0 && plain.contexts == 1 && plain.platforms == 1 &&
          plain.backends == 1 && plain.double_frees == 0);
    CHECK(RendererResultLine(selection) == "Launcher: startup: renderer effective=direct3d11 fallback=0");
    CHECK(RendererAttemptLine(selection.attempts[0]) == "Launcher: startup: renderer attempt=direct3d11 result=ok");

    // A failure at any stage releases that attempt, then software opens on a clean slate.
    for (const RendererStage stage :
         {RendererStage::kWindow, RendererStage::kRenderer, RendererStage::kTexture, RendererStage::kUpload,
          RendererStage::kClear, RendererStage::kDraw, RendererStage::kPresent, RendererStage::kImGuiContext,
          RendererStage::kImGuiPlatform, RendererStage::kImGuiRenderer}) {
        FakeSystem system;
        system.failing = {{"direct3d11", stage}};
        selection = system.Select(true);
        CHECK(selection.opened && selection.effective == "software" && selection.fallback);
        CHECK(selection.attempts.size() == 2 && selection.attempts[0].failure && !selection.attempts[1].failure);
        CHECK(selection.attempts[0].failure->stage == stage);
        CHECK(selection.attempts[0].failure->reason == std::string("scripted ") + RendererStageName(stage));
        CHECK(system.leaks_at_attempt == 0 && system.double_frees == 0);
        CHECK(Count(Join(system.events), "release") == 1);
        CHECK(system.windows == 1 && system.renderers == 1 && system.textures == 0 && system.contexts == 1 &&
              system.backends == 1);
        const size_t release = Join(system.events).find("release");
        CHECK(Join(system.events).find("pin:software") > release);
        const std::string first = Join(system.events).substr(0, release);
        // The probe texture is destroyed whatever step of the frame failed, and nothing after a failed step runs.
        CHECK(Count(first, "texture") == Count(first, "destroy_texture") * 2 ||
              (stage == RendererStage::kTexture && Count(first, "destroy_texture") == 0));
        CHECK((first.find("imgui") == std::string::npos) == (stage <= RendererStage::kPresent));
        CHECK((first.find("vsync") == std::string::npos) == (stage <= RendererStage::kPresent));
        CHECK(Contains(RendererResultLine(selection),
                       std::string("effective=software fallback=1 fallback_reason=direct3d11_") + RendererStageName(stage)));
        CHECK(Contains(RendererAttemptLine(selection.attempts[0]),
                       std::string("attempt=direct3d11 result=failed stage=") + RendererStageName(stage)));
    }

    // A module that cannot be pinned skips Direct3D 11 before any window or device exists.
    FakeSystem failed_pin;
    failed_pin.broken_pins = {"dxgi.dll"};
    selection = failed_pin.Select(true);
    CHECK(selection.opened && selection.effective == "software" && selection.fallback);
    CHECK(selection.attempts[0].failure->stage == RendererStage::kPin &&
          selection.attempts[0].failure->reason == "cannot keep dxgi.dll loaded");
    CHECK((V(failed_pin.events.begin(), failed_pin.events.begin() + 3) == V{"pin:direct3d11", "release", "pin:software"}));
    CHECK(failed_pin.pinned == V{"d3d11.dll"});

    // Nothing opens: every attempt released, nothing alive, and the player is told what failed where.
    FakeSystem none;
    none.failing = {{"direct3d11", RendererStage::kRenderer}, {"software", RendererStage::kPresent}};
    selection = none.Select(true);
    CHECK(!selection.opened && selection.effective.empty() && selection.attempts.size() == 2);
    CHECK(none.Live() == 0 && none.double_frees == 0 && Count(Join(none.events), "release") == 2);
    CHECK(RendererResultLine(selection) == "Launcher: startup: renderer effective=none");
    const std::string text = RendererFailureText(selection);
    CHECK(Contains(text, "direct3d11 (renderer): scripted renderer") && Contains(text, "software (present): scripted present"));

    // Software recovery: one attempt, no module pinned, no Direct3D 11.
    FakeSystem recovery;
    selection = recovery.Select(true, kLauncherRendererSoftware);
    CHECK(selection.opened && selection.effective == "software" && !selection.fallback && recovery.pinned.empty());
    CHECK(Join(recovery.events).find("direct3d11") == std::string::npos);
    FakeSystem recovery_failed;
    recovery_failed.failing = {{"software", RendererStage::kDraw}};
    selection = recovery_failed.Select(false, kLauncherRendererSoftware);
    CHECK(!selection.opened && selection.attempts.size() == 1 && recovery_failed.Live() == 0);

    // Linux: SDL's own choice, then software.
    FakeSystem first_linux;
    selection = first_linux.Select(false);
    CHECK(selection.opened && selection.effective == "accelerated" && !selection.fallback && first_linux.pinned.empty());
    FakeSystem software_linux;
    software_linux.failing = {{"", RendererStage::kImGuiRenderer}};
    selection = software_linux.Select(false);
    CHECK(selection.opened && selection.effective == "software" && selection.fallback && software_linux.Live() == 5);
    CHECK(Contains(RendererResultLine(selection), "fallback_reason=accelerated_imgui_renderer"));

    CHECK(RendererRequestLine({}, LauncherRendererOrder(true)) ==
          "Launcher: startup: renderer requested=auto source=default order=direct3d11,software");
    CHECK(RendererRequestLine(ChooseLauncherRendererRequest("software", nullptr, false), LauncherRendererOrder(false, "software")) ==
          "Launcher: startup: renderer requested=software source=option order=software");
    CHECK(RendererRequestLine({}, LauncherRendererOrder(false)) ==
          "Launcher: startup: renderer requested=auto source=default order=accelerated,software");
    CHECK(StartupFailureLine(StartupFailure::kSdlVideo, "x") == "Launcher: startup: failed kind=sdl_video detail=x");
    CHECK(Contains(StartupFailureLine(StartupFailure::kNoDisplay, "x"), "kind=no_display"));
    CHECK(Contains(StartupFailureLine(StartupFailure::kRenderer, "x"), "kind=renderer"));
}

constexpr int kCycles = 20;
int g_cycles = 0;

// One launcher session on an opened renderer: pictures made, frames drawn, one picture dropped, then the host's release.
void RunSession(FakeSystem& system) {
    const int header = system.CreateImage();
    const int prompt = system.CreateImage();
    CHECK(header != 0 && prompt != 0 && header != prompt);
    for (int frame = 0; frame < 3; ++frame) {
        system.DrawFrame();
    }
    system.DestroyImage(prompt);
    system.DrawFrame();
    system.Release();
}

bool Clean(const FakeSystem& system) {
    return system.Live() == 0 && system.double_frees == 0 && system.leaks_at_attempt == 0 && system.stale_uses == 0 &&
           system.uses_after_release == 0 && system.order_errors == 0;
}

// Opening and closing the launcher again and again in one process, with the production selection and attempt on fakes:
// Direct3D 11 each time, Direct3D 11 failing at a different stage each time, and software recovery with Direct3D 11 broken.
void TestRendererCycles() {
    using V = std::vector<std::string>;
    const V teardown = {"images", "imgui_renderer", "imgui_platform", "imgui_context", "renderer", "window"};

    FakeSystem d3d;
    for (int cycle = 0; cycle < kCycles; ++cycle, ++g_cycles) {
        d3d.events.clear();
        d3d.teardown.clear();
        const RendererSelection selection = d3d.Select(true);
        CHECK(selection.opened && selection.effective == "direct3d11" && !selection.fallback);
        CHECK(d3d.events.size() > 2 && d3d.events[0] == "pin:direct3d11" && d3d.events[1] == "window");
        RunSession(d3d);
        CHECK(d3d.teardown == teardown);
        CHECK(Clean(d3d));
    }
    CHECK(d3d.pinned.size() == 2 * kCycles);
    for (size_t i = 0; i < d3d.pinned.size(); ++i) {
        CHECK(d3d.pinned[i] == (i % 2 ? "dxgi.dll" : "d3d11.dll"));
    }

    const std::vector<RendererStage> stages = {RendererStage::kPin,          RendererStage::kWindow,
                                               RendererStage::kRenderer,     RendererStage::kTexture,
                                               RendererStage::kUpload,       RendererStage::kClear,
                                               RendererStage::kDraw,         RendererStage::kPresent,
                                               RendererStage::kImGuiContext, RendererStage::kImGuiPlatform,
                                               RendererStage::kImGuiRenderer};
    FakeSystem fallback;
    for (int cycle = 0; cycle < kCycles; ++cycle, ++g_cycles) {
        const RendererStage stage = stages[cycle % stages.size()];
        fallback.events.clear();
        fallback.teardown.clear();
        fallback.broken_pins.clear();
        fallback.failing.clear();
        if (stage == RendererStage::kPin) {
            fallback.broken_pins = {"d3d11.dll"};
        } else {
            fallback.failing = {{"direct3d11", stage}};
        }
        const RendererSelection selection = fallback.Select(true);
        CHECK(selection.opened && selection.effective == "software" && selection.fallback);
        CHECK(selection.attempts.size() == 2 && selection.attempts[0].failure && selection.attempts[0].failure->stage == stage);
        const std::string events = Join(fallback.events);
        const size_t released = events.find("release");
        CHECK(released != std::string::npos && released < events.find("pin:software") && Count(events, "release") == 1);
        CHECK(fallback.teardown.empty() == (stage <= RendererStage::kWindow));
        RunSession(fallback);
        CHECK(Clean(fallback));
    }

    // A launcher that opens nothing leaves nothing behind, and the next start is a whole one.
    FakeSystem restart;
    restart.failing = {{"direct3d11", RendererStage::kPresent}, {"software", RendererStage::kImGuiRenderer}};
    const RendererSelection none = restart.Select(true);
    CHECK(!none.opened && Clean(restart) && !RendererFailureText(none).empty());
    restart.failing.clear();
    const RendererSelection again = restart.Select(true);
    CHECK(again.opened && again.effective == "direct3d11" && !again.fallback);
    RunSession(restart);
    CHECK(Clean(restart));

    // Software recovery never touches Direct3D 11, even when nothing of it would work.
    FakeSystem recovery;
    recovery.broken_pins = {"d3d11.dll", "dxgi.dll"};
    for (const RendererStage stage : stages) {
        recovery.failing.push_back({"direct3d11", stage});
    }
    for (int cycle = 0; cycle < kCycles; ++cycle, ++g_cycles) {
        const RendererSelection selection = recovery.Select(true, kLauncherRendererSoftware);
        CHECK(selection.opened && selection.effective == "software" && !selection.fallback && selection.attempts.size() == 1);
        RunSession(recovery);
        CHECK(Clean(recovery));
    }
    CHECK(recovery.pinned.empty() && Join(recovery.events).find("direct3d11") == std::string::npos);
}

void TestHostSource(const fs::path& source) {
    const std::string host = ReadAll(source / "launcher" / "host.cpp");
    CHECK(Count(host, "SDL_CreateRenderer(") == 1);
    CHECK(host.find("SDL_HINT_RENDER_DRIVER") == std::string::npos);
    CHECK(Count(host, "std::getenv(kLauncherRendererVariable)") == 1);
    CHECK(host.find("ChooseLauncherRendererRequest(options.renderer_option, std::getenv(kLauncherRendererVariable), kWindows)") !=
          std::string::npos);
    CHECK(host.find("has an unknown value, using the default renderer") != std::string::npos);

    // Each step does what its name says, on the host's own objects.
    const std::string steps = Between(host, "class LauncherHost::AttemptSteps final : public RendererSteps {", "bool LauncherHost::Fail(");
    CHECK(!steps.empty());
    for (const char* call : {"PinRendererModules(renderer, host_.pinned_modules_)", "SDL_CreateWindowWithProperties(props)",
                             "SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true", "SDL_CreateRenderer(host_.window_,",
                             "SDL_CreateTexture(host_.renderer_,", "SDL_UpdateTexture(host_.probe_texture_,",
                             "SDL_RenderClear(host_.renderer_)", "SDL_RenderTexture(host_.renderer_, host_.probe_texture_,",
                             "SDL_RenderPresent(host_.renderer_)", "SDL_DestroyTexture(host_.probe_texture_);",
                             "ImGui::CreateContext()", "ImGui_ImplSDL3_InitForSDLRenderer(host_.window_, host_.renderer_)",
                             "ImGui_ImplSDLRenderer3_Init(host_.renderer_)"}) {
        CHECK(steps.find(call) != std::string::npos);
    }
    // The Windows software renderer stays on GDI, set before the renderer creates the window surface.
    const std::string open_renderer = Between(steps, "bool OpenRenderer(", "bool CreateProbeTexture()");
    const size_t gdi_guard = open_renderer.find("if (kWindows && renderer == kLauncherRendererSoftware) {");
    const size_t gdi = open_renderer.find("SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION, \"0\", SDL_HINT_OVERRIDE);");
    CHECK(gdi_guard != std::string::npos && gdi_guard < gdi && gdi < open_renderer.find("SDL_CreateRenderer("));
    CHECK(Count(host, "SDL_HINT_FRAMEBUFFER_ACCELERATION") == 1);

    const std::string pin_module = Between(host, "bool PinModule(std::string_view name) {", "int64_t ThreadCpuNs()");
    CHECK(pin_module.find("LoadLibraryExW(") != std::string::npos);
    CHECK(pin_module.find("LOAD_LIBRARY_SEARCH_SYSTEM32") != std::string::npos);
    CHECK(pin_module.find("GET_MODULE_HANDLE_EX_FLAG_PIN") != std::string::npos);
    CHECK(host.find("FreeLibrary") == std::string::npos && host.find("SDL_UnloadObject") == std::string::npos);
    CHECK(host.find("Sleep(") == std::string::npos);
    const std::string pin_all = Between(host, "std::string PinRendererModules(", "#ifdef _WIN32");
    CHECK(pin_all.find("RendererModulesToPin(renderer)") != std::string::npos &&
          pin_all.find("return std::string(module);") != std::string::npos);

    // Open: the production selection and attempt, the host's release between attempts, a controlled failure.
    const std::string open = Between(host, "bool LauncherHost::Open(", "void LauncherHost::LogPlacement(");
    const size_t requested = open.find("RendererRequestLine(request_, order)");
    const size_t selected = open.find("SelectLauncherRenderer(");
    const size_t attempt = open.find("RunRendererAttempt(steps, name)");
    const size_t release = open.find("[this] { ReleaseWindow(); }");
    const size_t failed = open.find("return Fail(StartupFailure::kRenderer, failure_text_);");
    const size_t telemetry = open.find("RendererSelectedLine(renderer_name_, selection.fallback, pinned_modules_");
    CHECK(requested != std::string::npos && requested < selected && selected < attempt && attempt < release &&
          release < failed && failed < telemetry && telemetry != std::string::npos);
    CHECK(Count(open, "return Fail(") == 3 && open.find("Close();") == std::string::npos);
    CHECK(host.find("Launcher: window %dx%d at %.2fx display scale, %s renderer") != std::string::npos);
    const std::string log_line = Between(host, "void LogLine(const std::string& line) {", "}");
    CHECK(log_line.find("std::fflush(stdout);") != std::string::npos);

    // Release: textures, ImGui renderer then platform backend, context, renderer, window; the pinned modules stay.
    const std::string released = Between(host, "void LauncherHost::ReleaseWindow() {", "void LauncherHost::Close() {");
    const size_t textures = released.find("SDL_DestroyTexture(texture);");
    const size_t probe = released.find("SDL_DestroyTexture(probe_texture_);");
    const size_t backend = released.find("ImGui_ImplSDLRenderer3_Shutdown();");
    const size_t platform = released.find("ImGui_ImplSDL3_Shutdown();");
    const size_t context = released.find("ImGui::DestroyContext(imgui_);");
    const size_t renderer = released.find("SDL_DestroyRenderer(renderer_);");
    const size_t window = released.find("SDL_DestroyWindow(window_);");
    CHECK(textures != std::string::npos && textures < probe && probe < backend && backend < platform && platform < context &&
          context < renderer && renderer < window && window != std::string::npos);
    for (const char* guard : {"if (imgui_renderer_) {", "if (imgui_platform_) {", "if (imgui_) {", "if (renderer_) {",
                              "if (window_) {", "if (probe_texture_) {"}) {
        CHECK(released.find(guard) != std::string::npos);
    }
    CHECK(Count(released, "= nullptr;") == 4 && Count(released, "= false;") == 2);

    // Close releases the window, then SDL. A second Close does nothing.
    const std::string close = Between(host, "void LauncherHost::Close() {", "bool LauncherHost::PumpEvents()");
    const size_t done = close.find("if (!video_) {\n        return;\n    }");
    const size_t closing = close.find("aln_startup_phase(\"launcher host closing\");");
    const size_t window_released = close.find("ReleaseWindow();");
    const size_t quit = close.find("SDL_Quit();");
    CHECK(done != std::string::npos && done < closing && closing < window_released && window_released < quit &&
          quit != std::string::npos);
    CHECK(close.find("video_ = gamepad_ = false;", quit) != std::string::npos);
    const std::string gamepad = Between(host, "video_ = true;", "const std::vector<Display> displays");
    CHECK(gamepad.find("gamepad_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);") != std::string::npos);
    const std::string destroy = Between(host, "void LauncherHost::DestroyTexture(", "void LauncherHost::ReleaseWindow()");
    CHECK(destroy.find("if (found != textures_.end()) {") != std::string::npos);
}

// The launcher closes before the game starts in this process, and a separate game process is started only by Frame.
void TestLifecycle(const fs::path& source) {
    const std::string app = ReadAll(source / "launcher" / "launcher.cpp");
    const std::string run = Between(app, "bool Run(Outcome& outcome) {", "Outcome Frame() {");
    const size_t loop_end = run.find("aln_startup_phase(\"launcher loop ended\");");
    const size_t closed = run.find("host_.Close();");
    CHECK(loop_end != std::string::npos && closed != std::string::npos && loop_end < closed);
    CHECK(run.find("return true;", closed) != std::string::npos);
    CHECK(run.find("StartGameProcess") == std::string::npos);

    const std::string entry = Between(app, "extern \"C\" AlnLauncherResult aln_launcher_run(", "\n}\n");
    const size_t ran = entry.find("app.Run(outcome)");
    const size_t started = entry.find("app.game_process_started()");
    CHECK(ran != std::string::npos && started != std::string::npos && ran < started);
    const size_t result = entry.find("ALN_LAUNCHER_PLAY : ALN_LAUNCHER_QUIT");
    CHECK(result != std::string::npos && started < result);
    // A launcher that cannot draw says so in a system message box and starts nothing.
    const std::string failed = Between(entry, "if (!app.Run(outcome)) {", "}");
    CHECK(failed.find("return ReportLauncherFailure(app.failure_text());") != std::string::npos &&
          failed.find("PlayOrExplain") == std::string::npos && failed.find("ALN_LAUNCHER_PLAY") == std::string::npos);
    const std::string report = Between(app, "AlnLauncherResult ReportLauncherFailure(", "AlnLauncherResult ExplainInWindow(");
    CHECK(report.find("ShowNativeError(") != std::string::npos && report.find("return ALN_LAUNCHER_BLOCKED;") != std::string::npos);
    CHECK(Count(app, "host_.Close()") == 1);
    // One definition and one start on each path (the launcher's Play and Play without the launcher), never a second
    // process; the saved settings go with it so the session-only cheats reach the game process as arguments.
    CHECK(Count(app, "StartGameProcess(") == 3);
    CHECK(Count(app, "bool StartGameProcess(const AlnLauncherConfig& config, const LauncherSettings& settings, "
                     "std::string& error) {") == 1);
    CHECK(Count(app, "StartGameProcess(config_, settings_, error)") == 1 &&
          Count(app, "StartGameProcess(config, settings, error)") == 1);
    const std::string start = Between(app, "bool StartGameProcess(", "enum class Outcome");
    const size_t session = start.find("SessionCheatArguments(settings)");
    const size_t created = start.find("CreateGameProcess(");
    CHECK(session != std::string::npos && created != std::string::npos && session < created);
    const std::string frame = Between(app, "Outcome Frame() {", "ImGuiIO& io = ImGui::GetIO();");
    const size_t separate = frame.find("if (!SeparateGameProcess(config_, settings_)) {");
    const size_t frame_start = frame.find("if (StartGameProcess(config_, settings_, error)) {");
    const size_t marked = frame.find("game_process_started_ = true;", frame_start);
    CHECK(separate != std::string::npos && frame_start != std::string::npos && separate < frame_start &&
          marked != std::string::npos && frame.find("return Outcome::kPlay;", marked) != std::string::npos);

    const std::string explain = Between(app, "AlnLauncherResult ExplainInWindow(", "AlnLauncherResult PlayOrExplain(");
    CHECK(explain.find("LauncherHost host;") != std::string::npos && explain.find("host.Open(options)") != std::string::npos);
    CHECK(explain.find("SDL_CreateRenderer") == std::string::npos && explain.find("host.WaitForFrame()") != std::string::npos);
    CHECK(explain.find("PumpEvents") == std::string::npos && explain.find("SDL_Delay(") == std::string::npos);
    CHECK(explain.find("options.renderer_option = config.launcher_renderer;") != std::string::npos &&
          explain.find("ShowNativeError(") != std::string::npos);
    CHECK(Between(app, "bool Run(Outcome& outcome) {", "host_.Open(options)").find(
              "options.renderer_option = config_.launcher_renderer;") != std::string::npos);
    const std::string play = Between(app, "AlnLauncherResult PlayOrExplain(", "} // namespace\n} // namespace aln");
    const size_t play_separate = play.find("if (!SeparateGameProcess(config, settings)) {");
    const size_t play_start = play.find("if (StartGameProcess(config, settings, error)) {");
    CHECK(play.find("LauncherHost") == std::string::npos && play_separate != std::string::npos &&
          play_start != std::string::npos && play_separate < play_start &&
          play.find("return ALN_LAUNCHER_GAME_STARTED;", play_start) != std::string::npos);

    // The game's renderer is Vulkan: the launcher's choice never reaches the video core.
    const std::string shim = ReadAll(source / "gpu" / "shim" / "window.cpp");
    CHECK(!shim.empty());
    CHECK(shim.find("SDL_SOFTWARE_RENDERER") == std::string::npos && shim.find("direct3d11") == std::string::npos &&
          shim.find("SDL_CreateRenderer") == std::string::npos);
    for (const char* file : {"gpu/shim/window.cpp", "gpu/shim/alngpu.cpp", "src/loader.c", "launcher/launcher.cpp"}) {
        const std::string text = ReadAll(source / file);
        CHECK(!text.empty() && text.find("ALN_LAUNCHER_RENDERER") == std::string::npos &&
              text.find("kLauncherRendererVariable") == std::string::npos &&
              text.find("SDL_HINT_FRAMEBUFFER_ACCELERATION") == std::string::npos);
    }
}

// ---- Frame presentation ----

struct LoopRun {
    int frames = 0;
    int64_t slept_ns = 0;
};

// The launcher's visible loop on a virtual clock: the frame cap's waits, a render of render_ns and a present that blocks
// until the next VSync of sdl_vsync_ns.
LoopRun SimulateVisibleLoop(int64_t interval_ns, int64_t render_ns, int64_t sdl_vsync_ns, int64_t oversleep_ns,
                            int64_t duration_ns) {
    FramePacer pacer(interval_ns);
    LoopRun run;
    int64_t now = 0, last_present = 0;
    while (now < duration_ns) {
        const FrameWait next = pacer.Next(now);
        if (!next.draw) {
            now += next.wait_ns + oversleep_ns;
            run.slept_ns += next.wait_ns + oversleep_ns;
            continue;
        }
        now += render_ns;
        if (sdl_vsync_ns > 0 && now < last_present + sdl_vsync_ns) {
            run.slept_ns += last_present + sdl_vsync_ns - now;
            now = last_present + sdl_vsync_ns;
        }
        last_present = now;
        ++run.frames;
    }
    return run;
}

bool TelemetryTokensOnly(const std::string& line) {
    const std::string prefix = "Launcher telemetry: ";
    if (line.rfind(prefix, 0) != 0) {
        return false;
    }
    for (size_t i = prefix.size(); i < line.size(); ++i) {
        const char c = line[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '=' || c == '.' || c == ' ')) {
            return false;
        }
    }
    return true;
}

struct MonitorRun {
    int samples = 0, first = 0, rate = 0, stall = 0;
    std::optional<LoopSample> last;
};

// Frames every period_ns with the given times; the UI thread's CPU clock runs at a quarter of the wall clock.
MonitorRun FeedMonitor(int64_t period_ns, const FrameTimes& times, int64_t seconds, int64_t wait_ns = 0) {
    LoopMonitor monitor;
    MonitorRun run;
    for (int64_t t = 0; t <= seconds * kNsPerSecond; t += period_ns) {
        monitor.Waited(wait_ns);
        if (std::optional<LoopSample> sample = monitor.FrameDrawn(t, times, t / 4)) {
            ++run.samples;
            run.first += sample->first ? 1 : 0;
            run.rate += sample->excessive_rate ? 1 : 0;
            run.stall += sample->present_stall ? 1 : 0;
            run.last = sample;
        }
    }
    return run;
}

void TestFrameCap() {
    const int64_t interval = kLauncherFrameNs;

    // The 60 Hz cap does not follow the monitor: a 240 Hz VSync does not rebuild the UI 240 times a second.
    CHECK(kLauncherTargetHz == 60 && interval == 16'666'666 && FramePacer().interval_ns() == interval);
    // 60, 120, 144, 165 and 240 Hz VSync, and VSync off (or the software renderer, whose VSync is turned off).
    for (const int64_t vsync : {int64_t(16'666'666), int64_t(8'333'333), int64_t(6'944'444), int64_t(6'060'606),
                                int64_t(4'166'666), int64_t(0)}) {
        const LoopRun run = SimulateVisibleLoop(interval, 2 * kNsPerMs, vsync, 300'000, 10 * kNsPerSecond);
        CHECK(run.frames >= 590 && run.frames <= 601);
        const LoopRun exact = SimulateVisibleLoop(interval, 2 * kNsPerMs, vsync, 0, 10 * kNsPerSecond);
        CHECK(exact.frames >= 590 && exact.frames <= 601);
    }
    // A 59.94 Hz display paces a VSync renderer slightly below the cap, never above it.
    const LoopRun ntsc = SimulateVisibleLoop(interval, 2 * kNsPerMs, 16'683'350, 0, 10 * kNsPerSecond);
    CHECK(ntsc.frames >= 595 && ntsc.frames <= 600);
    // No drift over a minute despite the system oversleeping each wait.
    const LoopRun minute = SimulateVisibleLoop(interval, kNsPerMs, 0, 500'000, 60 * kNsPerSecond);
    CHECK(minute.frames >= 3595 && minute.frames <= 3601);
    // A slow frame (the software renderer on a large window) runs at its own rate: no catch-up burst afterwards.
    const LoopRun slow = SimulateVisibleLoop(interval, 40 * kNsPerMs, 0, 0, 10 * kNsPerSecond);
    CHECK(slow.frames >= 249 && slow.frames <= 251);
    const LoopRun uncapped = SimulateVisibleLoop(0, 2 * kNsPerMs, 4'166'666, 0, 10 * kNsPerSecond);
    CHECK(uncapped.frames >= 2390);

    // A wait is never longer than one frame and never zero, and a stall is one frame, not a burst.
    FramePacer sweep;
    sweep.Next(0);
    int64_t worst = 0;
    bool spun = false;
    for (int64_t t = 0; t < 4 * interval; t += 37'000) {
        const FrameWait next = sweep.Next(t);
        spun = spun || (!next.draw && next.wait_ns <= 0);
        worst = next.draw ? worst : std::max(worst, next.wait_ns);
    }
    CHECK(!spun && worst <= interval);
    FramePacer stall;
    stall.Next(0);
    CHECK(stall.Next(10 * kNsPerSecond).draw && !stall.Next(10 * kNsPerSecond + 1).draw);
    FramePacer late;
    late.Next(0);
    CHECK(late.Next(interval + 5 * kNsPerMs).draw && late.Next(2 * interval).draw);
    FramePacer backwards;
    backwards.Next(10 * kNsPerSecond);
    CHECK(backwards.Next(0).wait_ns <= interval);
    // The first frame and the first frame after a restore are drawn at once, then the cap applies again.
    FramePacer restored;
    CHECK(restored.Next(5 * kNsPerSecond).draw);
    const FrameWait right_after = restored.Next(5 * kNsPerSecond + kNsPerMs);
    CHECK(!right_after.draw && right_after.wait_ns == interval - kNsPerMs);
    restored.Reset();
    CHECK(restored.Next(5 * kNsPerSecond + 2 * kNsPerMs).draw);
    CHECK(!restored.Next(5 * kNsPerSecond + 3 * kNsPerMs).draw);
    // A frame due late by less than a frame keeps the schedule; a long stall restarts it from now.
    FramePacer phase;
    phase.Next(0);
    CHECK(phase.Next(interval + 3 * kNsPerMs).draw);
    CHECK(phase.Next(2 * interval).draw);
    FramePacer restart;
    restart.Next(0);
    CHECK(restart.Next(5 * interval).draw);
    CHECK(!restart.Next(6 * interval - 1).draw && restart.Next(6 * interval).draw);
    FramePacer hidden(0);
    bool always = true;
    for (int i = 0; i < 1000; ++i) {
        always = always && hidden.Next(i).draw;
    }
    CHECK(always);
    CHECK(kMinimizedSleepMs >= 30);
}

void TestMonitor() {
    const int64_t interval = kLauncherFrameNs;

    // The field run's pathological software present: 4 frames a second, about 245 ms each inside SDL_RenderPresent.
    const FrameTimes field{4 * kNsPerMs, 2 * kNsPerMs, 245 * kNsPerMs};
    const MonitorRun slow = FeedMonitor(251 * kNsPerMs, field, 30);
    CHECK(slow.samples >= 4 && slow.first == 1 && slow.stall == 1 && slow.rate == 0);
    CHECK(slow.last && slow.last->max_present_ns == 245 * kNsPerMs && slow.last->slow_presents == slow.last->frames);

    // A normal accelerated frame at 60 Hz: no anomaly, and the UI thread's CPU share is measured, not inferred.
    const FrameTimes normal{2 * kNsPerMs, kNsPerMs / 2, kNsPerMs};
    const MonitorRun steady = FeedMonitor(interval, normal, 30, interval - 3'500'000);
    CHECK(steady.samples >= 4 && steady.first == 1 && steady.stall == 0 && steady.rate == 0);
    CHECK(steady.last && steady.last->hz > 59.0 && steady.last->hz < 61.0);
    CHECK(steady.last && steady.last->cpu_pct >= 24 && steady.last->cpu_pct <= 25);

    // A VSync-blocked present at 30 Hz is not a stall, nor are occasional slow presents.
    const MonitorRun vsync30 = FeedMonitor(33'333'333, {2 * kNsPerMs, kNsPerMs, 30 * kNsPerMs}, 30);
    CHECK(vsync30.samples >= 4 && vsync30.stall == 0);
    LoopMonitor mixed;
    int mixed_stalls = 0, mixed_samples = 0;
    int frame = 0;
    for (int64_t t = 0; t <= 30 * kNsPerSecond; t += interval, ++frame) {
        const FrameTimes times{kNsPerMs, kNsPerMs, frame % 10 == 0 ? 120 * kNsPerMs : kNsPerMs};
        if (std::optional<LoopSample> sample = mixed.FrameDrawn(t, times)) {
            ++mixed_samples;
            mixed_stalls += sample->present_stall ? 1 : 0;
            CHECK(sample->cpu_pct == -1);
        }
    }
    CHECK(mixed_samples >= 4 && mixed_stalls == 0);
    // An uncapped loop still reports the excessive rate, once.
    const MonitorRun fast = FeedMonitor(4'166'666, normal, 30);
    CHECK(fast.rate == 1 && fast.stall == 0);
    // Nothing before the warm-up, and minimizing starts it again.
    LoopMonitor warmup;
    bool early = false;
    for (int64_t t = 0; t < LoopMonitor::kWarmupNs; t += 4'000'000) {
        early = early || warmup.FrameDrawn(t, normal).has_value();
    }
    CHECK(!early);
    warmup.Reset();
    CHECK(!warmup.FrameDrawn(100 * kNsPerSecond, normal).has_value());

    // The CPU share starts again with the window after a minimize, and stays within 0..100 whatever the clocks say.
    LoopMonitor cpu;
    int64_t t = 0;
    for (; t <= LoopMonitor::kWarmupNs + LoopMonitor::kWindowNs + kNsPerSecond; t += interval) {
        cpu.FrameDrawn(t, normal, 50 * kNsPerSecond);
    }
    cpu.Reset();
    std::optional<LoopSample> after;
    const int64_t restored_at = t + 60 * kNsPerSecond;
    for (t = restored_at; !after && t <= restored_at + 20 * kNsPerSecond; t += interval) {
        after = cpu.FrameDrawn(t, normal, 50 * kNsPerSecond + (t - restored_at) / 10);
    }
    CHECK(after && after->cpu_pct >= 9 && after->cpu_pct <= 10 && !after->first);
    LoopMonitor clocks;
    std::optional<LoopSample> over, under;
    for (t = 0; !over && t <= 20 * kNsPerSecond; t += interval) {
        over = clocks.FrameDrawn(t, normal, t * 3);
    }
    for (; !under && t <= 40 * kNsPerSecond; t += interval) {
        under = clocks.FrameDrawn(t, normal, 0);
    }
    CHECK(over && over->cpu_pct == 100 && under && under->cpu_pct == 0);

    // Waits count only inside a sample window, so time spent minimized or warming up is never reported as waiting.
    LoopMonitor waits;
    waits.Waited(10 * kNsPerSecond);
    std::optional<LoopSample> waited;
    for (t = 0; !waited && t <= 20 * kNsPerSecond; t += interval) {
        waited = waits.FrameDrawn(t, normal);
        waits.Waited(kNsPerMs);
    }
    CHECK(waited && waited->wait_ns <= waited->frames * kNsPerMs);
}

void TestTelemetryLines() {
    LoopSample sample;
    sample.frames = 20;
    sample.elapsed_ns = 5 * kNsPerSecond;
    sample.hz = 4.0;
    sample.total = {80 * kNsPerMs, 40 * kNsPerMs, 4900 * kNsPerMs};
    sample.max_present_ns = 300 * kNsPerMs;
    sample.slow_presents = 20;
    const std::string sample_line = LoopSampleLine("software", sample);
    CHECK(sample_line ==
          "Launcher telemetry: loop_sample renderer=software frames=20 elapsed_ms=5000 effective_hz=4.0 avg_build_ms=4.0 "
          "avg_submit_ms=2.0 avg_present_ms=245.0 avg_wait_ms=0.0 present_pct=98 wait_pct=0");
    CHECK(sample_line.find("busy") == std::string::npos && sample_line.find("cpu") == std::string::npos);
    sample.cpu_pct = 12;
    CHECK(LoopSampleLine("direct3d11", sample).find(" ui_thread_cpu_pct=12") != std::string::npos);
    const std::string stall_line = PresentStallLine("software", sample);
    CHECK(stall_line.rfind("Launcher telemetry: event=launcher_present_stall renderer=software frames=20", 0) == 0);
    CHECK(stall_line.find("max_present_ms=300.0 slow_presents=20 threshold_ms=50") != std::string::npos);
    CHECK(ExcessiveRateLine("software", sample).find("event=launcher_frame_pacing_excessive target_hz=60") != std::string::npos);
    CHECK(PacingModeLine("direct3d11", {true, true}) ==
          "Launcher telemetry: frame_pacing renderer=direct3d11 requested_vsync=1 effective_vsync=1 pacing=vsync target_hz=60");
    CHECK(PacingModeLine("software", {true, false}) ==
          "Launcher telemetry: frame_pacing renderer=software requested_vsync=1 effective_vsync=0 pacing=fallback target_hz=60");
    CHECK(RendererSelectedLine("software", false, 0, "auto", "default") ==
          "Launcher telemetry: renderer_selected renderer=software fallback=0 pinned_modules=0 requested=auto source=default");
    CHECK(RendererSelectedLine("direct3d11", false, 2, "auto", "default") ==
          "Launcher telemetry: renderer_selected renderer=direct3d11 fallback=0 pinned_modules=2 requested=auto source=default");
    CHECK(RendererSelectedLine("software", true, 2, "direct3d11", "environment") ==
          "Launcher telemetry: renderer_selected renderer=software fallback=1 pinned_modules=2 requested=direct3d11 "
          "source=environment");
    CHECK(RendererSelectedLine("software", false, 0, "software", "option") ==
          "Launcher telemetry: renderer_selected renderer=software fallback=0 pinned_modules=0 requested=software source=option");
    CHECK(RendererSelectedLine("opengl", false, 0, ParseLauncherRendererRequest("C:\\x", false).label(), "option") ==
          "Launcher telemetry: renderer_selected renderer=opengl fallback=0 pinned_modules=0 requested=invalid source=option");

    // Only tokens: no user input, path or free text reaches a telemetry line.
    const std::string hostile = "Direct3D C:\\Users\\someone\\game /home/x";
    CHECK(RendererLabel(hostile).find_first_of("\\/: ") == std::string::npos && RendererLabel("") == "unknown");
    for (const std::string& line : {sample_line, stall_line, ExcessiveRateLine(hostile, sample),
                                    PacingModeLine(hostile, {true, false}),
                                    RendererSelectedLine(hostile, true, 0, hostile, hostile), LoopSampleLine(hostile, sample)}) {
        CHECK(TelemetryTokensOnly(line));
    }
}

// The real loops: events before every frame, waits only between frames, one timed present per frame.
void TestLoopSource(const fs::path& source) {
    const std::string host = ReadAll(source / "launcher" / "host.cpp");
    const std::string wait = Between(host, "bool LauncherHost::WaitForFrame() {", "void LauncherHost::NoteFrameDrawn(");
    const size_t pump = wait.find("PumpEvents()");
    const size_t ready = wait.find("return true;");
    CHECK(pump != std::string::npos && ready != std::string::npos && pump < ready && ready < wait.find("SDL_DelayNS("));
    CHECK(wait.find("SDL_Delay(kMinimizedSleepMs)") != std::string::npos && wait.find("monitor_.Waited(") != std::string::npos);
    CHECK(wait.find("pacer_.Reset();") != std::string::npos && wait.find("monitor_.Reset();") != std::string::npos);
    // Minimized: events (close, restore) are still handled every sleep, and no frame is built or presented.
    const size_t minimized = wait.find("if (Minimized()) {");
    const size_t nap = wait.find("SDL_Delay(kMinimizedSleepMs);");
    CHECK(minimized != std::string::npos && pump < minimized && minimized < nap && nap < wait.find("continue;", nap) &&
          wait.find("continue;", nap) < wait.find("pacer_.Next("));
    CHECK(wait.find("for (;;) {") < pump && kMinimizedSleepMs > 0 && kMinimizedSleepMs <= 50);
    CHECK(wait.find("SDL_RenderPresent") == std::string::npos && wait.find("BeginFrame") == std::string::npos);
    CHECK(Count(host, "SDL_RenderPresent(renderer_)") == 1);
    const std::string end_frame = Between(host, "void LauncherHost::EndFrame(", "bool LauncherHost::Fullscreen()");
    const size_t presenting = end_frame.find("const int64_t presenting = NowNs();");
    const size_t present = end_frame.find("SDL_RenderPresent(renderer_);");
    const size_t presented = end_frame.find("const int64_t presented = NowNs();");
    CHECK(presenting != std::string::npos && presenting < present && present < presented && presented != std::string::npos);
    CHECK(end_frame.find("presented - presenting") != std::string::npos);
    CHECK(host.find("pacer_ = FramePacer(hidden_ ? 0 : kLauncherFrameNs);") != std::string::npos);
    CHECK(host.find("if (pacer_.interval_ns() > 0) {") != std::string::npos);
    const std::string vsync = Between(host, "void LauncherHost::ConfigureVsync() {", "void LauncherHost::Show() {");
    CHECK(vsync.find("SDL_SetRenderVSync(renderer_, 1)") != std::string::npos &&
          vsync.find("SDL_SetRenderVSync(renderer_, 0)") != std::string::npos);
    CHECK(vsync.find("SDL_GetWindowSurfaceVSync(") != std::string::npos);

    const std::string header = ReadAll(source / "launcher" / "host.h");
    const size_t publics = header.find("public:");
    const size_t privates = header.find("private:");
    CHECK(publics != std::string::npos && privates != std::string::npos);
    CHECK(header.find("bool WaitForFrame();") < privates);
    CHECK(header.find("bool PumpEvents();") > privates && header.find("bool Minimized() const;") > privates);

    const std::string app = ReadAll(source / "launcher" / "launcher.cpp");
    const std::string loop = Between(app, "while (outcome == Outcome::kRunning) {", "aln_startup_phase(\"launcher loop ended\");");
    const size_t waited = loop.find("host_.WaitForFrame()");
    CHECK(waited != std::string::npos && waited < loop.find("host_.BeginFrame();"));
    CHECK(app.find("PumpEvents") == std::string::npos && app.find("SDL_Delay(") == std::string::npos);
    CHECK(app.find("Minimized()") == std::string::npos);
}

void TestPortableHeaders(const fs::path& source) {
    for (const char* header : {"frame_pacer.h", "launcher_renderer.h"}) {
        const std::string text = ReadAll(source / "launcher" / header);
        CHECK(!text.empty());
        for (const char* token : {"windows.h", "_WIN32", "SDL_", "<thread>"}) {
            CHECK(text.find(token) == std::string::npos);
        }
    }
}

} // namespace

int main() {
    const fs::path source(ALN_SOURCE_DIR);
    TestRendererPolicy();
    TestRendererSelection();
    TestRendererCycles();
    TestHostSource(source);
    TestLifecycle(source);
    TestFrameCap();
    TestMonitor();
    TestTelemetryLines();
    TestLoopSource(source);
    TestPortableHeaders(source);
    std::printf("%d renderer open/close cycles\n", g_cycles);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
