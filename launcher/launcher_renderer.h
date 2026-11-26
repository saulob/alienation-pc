#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aln {

inline constexpr std::string_view kLauncherRendererAuto = "auto";
inline constexpr std::string_view kLauncherRendererSoftware = "software";
inline constexpr std::string_view kLauncherRendererDirect3D11 = "direct3d11";
inline constexpr const char* kLauncherRendererVariable = "ALN_LAUNCHER_RENDERER";
inline constexpr const char* kLauncherRendererOption = "--launcher-renderer";

struct RendererRequest {
    std::string_view name = kLauncherRendererAuto;
    bool valid = true;
    std::string_view source = "default";

    bool software_recovery() const { return name == kLauncherRendererSoftware; }
    std::string_view label() const { return valid ? name : std::string_view("invalid"); }
};

// A launcher renderer value: unset, empty or auto is the default; direct3d11 exists on Windows only. Anything else is
// ignored.
inline RendererRequest ParseLauncherRendererRequest(const char* value, bool windows) {
    std::string text = value ? value : "";
    for (char& c : text) {
        c = (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    }
    if (text.empty() || text == kLauncherRendererAuto) {
        return {};
    }
    if (text == kLauncherRendererSoftware) {
        return {kLauncherRendererSoftware, true};
    }
    if (windows && text == kLauncherRendererDirect3D11) {
        return {kLauncherRendererDirect3D11, true};
    }
    return {kLauncherRendererAuto, false};
}

// --launcher-renderer, when given, wins over ALN_LAUNCHER_RENDERER.
inline RendererRequest ChooseLauncherRendererRequest(const char* option, const char* variable, bool windows) {
    RendererRequest request;
    if (option) {
        request = ParseLauncherRendererRequest(option, windows);
        request.source = "option";
    } else if (variable && *variable) {
        request = ParseLauncherRendererRequest(variable, windows);
        request.source = "environment";
    }
    return request;
}

// SDL renderer names to try in order; an empty name lets SDL pick its first working renderer. Direct3D 11 asked for by
// name keeps the software renderer after it.
inline std::vector<std::string_view> LauncherRendererOrder(bool windows, std::string_view request = kLauncherRendererAuto) {
    if (request == kLauncherRendererSoftware) {
        return {kLauncherRendererSoftware};
    }
    if (windows) {
        return {kLauncherRendererDirect3D11, kLauncherRendererSoftware};
    }
    return {"", kLauncherRendererSoftware};
}

// System modules a renderer loads that must stay mapped until the process exits. SDL unloads d3d11.dll right after the
// device's last Release, while an NVIDIA driver thread can still be returning through it (issue #45).
inline std::vector<std::string_view> RendererModulesToPin(std::string_view renderer) {
    if (renderer == kLauncherRendererDirect3D11) {
        return {"d3d11.dll", "dxgi.dll"};
    }
    return {};
}

enum class RendererStage {
    kPin,
    kWindow,
    kRenderer,
    kTexture,
    kUpload,
    kClear,
    kDraw,
    kPresent,
    kImGuiContext,
    kImGuiPlatform,
    kImGuiRenderer,
};

inline const char* RendererStageName(RendererStage stage) {
    switch (stage) {
    case RendererStage::kPin: return "pin";
    case RendererStage::kWindow: return "window";
    case RendererStage::kRenderer: return "renderer";
    case RendererStage::kTexture: return "texture";
    case RendererStage::kUpload: return "upload";
    case RendererStage::kClear: return "clear";
    case RendererStage::kDraw: return "draw";
    case RendererStage::kPresent: return "present";
    case RendererStage::kImGuiContext: return "imgui_context";
    case RendererStage::kImGuiPlatform: return "imgui_platform";
    case RendererStage::kImGuiRenderer: return "imgui_renderer";
    }
    return "unknown";
}

struct RendererFailure {
    RendererStage stage = RendererStage::kRenderer;
    std::string reason;
};

// What one renderer attempt does, in this order. The host implements it with SDL and Dear ImGui, the tests with fakes.
// A step that can fail returns false, with the reason in LastError().
class RendererSteps {
public:
    virtual ~RendererSteps() = default;
    // The first module that could not be kept loaded; empty when all were.
    virtual std::string PinModules(std::string_view renderer) = 0;
    virtual bool OpenWindow() = 0;
    virtual bool OpenRenderer(std::string_view renderer) = 0;
    virtual bool CreateProbeTexture() = 0;
    virtual bool UploadProbeTexture() = 0;
    virtual bool ClearProbe() = 0;
    virtual bool DrawProbe() = 0;
    virtual bool PresentProbe() = 0;
    virtual void DestroyProbeTexture() = 0;
    virtual void ConfigureVsync() = 0;
    virtual bool CreateImGui() = 0;
    virtual bool InitImGuiPlatform() = 0;
    virtual bool InitImGuiRenderer() = 0;
    virtual std::string LastError() = 0;
};

// A renderer counts as opened only once it has uploaded, cleared, drawn and presented a frame and the Dear ImGui backends
// started. A failure leaves whatever the attempt opened for the caller to release.
inline std::optional<RendererFailure> RunRendererAttempt(RendererSteps& steps, std::string_view renderer) {
    const auto fail = [&steps](RendererStage stage) { return RendererFailure{stage, steps.LastError()}; };
    if (const std::string module = steps.PinModules(renderer); !module.empty()) {
        return RendererFailure{RendererStage::kPin, "cannot keep " + module + " loaded"};
    }
    if (!steps.OpenWindow()) {
        return fail(RendererStage::kWindow);
    }
    if (!steps.OpenRenderer(renderer)) {
        return fail(RendererStage::kRenderer);
    }
    if (!steps.CreateProbeTexture()) {
        return fail(RendererStage::kTexture);
    }
    std::optional<RendererFailure> frame;
    if (!steps.UploadProbeTexture()) {
        frame = fail(RendererStage::kUpload);
    } else if (!steps.ClearProbe()) {
        frame = fail(RendererStage::kClear);
    } else if (!steps.DrawProbe()) {
        frame = fail(RendererStage::kDraw);
    } else if (!steps.PresentProbe()) {
        frame = fail(RendererStage::kPresent);
    }
    steps.DestroyProbeTexture();
    if (frame) {
        return frame;
    }
    steps.ConfigureVsync();
    if (!steps.CreateImGui()) {
        return fail(RendererStage::kImGuiContext);
    }
    if (!steps.InitImGuiPlatform()) {
        return fail(RendererStage::kImGuiPlatform);
    }
    if (!steps.InitImGuiRenderer()) {
        return fail(RendererStage::kImGuiRenderer);
    }
    return std::nullopt;
}

struct RendererAttempt {
    std::string name;
    std::optional<RendererFailure> failure;
};

struct RendererSelection {
    std::vector<RendererAttempt> attempts;
    std::string effective;
    bool opened = false;
    bool fallback = false;
};

inline std::string AttemptLabel(std::string_view name) {
    return name.empty() ? "accelerated" : std::string(name);
}

// Tries the renderers of `order` until `attempt` opens one. `release` runs after every failed attempt, so nothing it
// opened is left when the next one starts or when none opens.
inline RendererSelection SelectLauncherRenderer(const std::vector<std::string_view>& order,
                                                const std::function<std::optional<RendererFailure>(std::string_view)>& attempt,
                                                const std::function<void()>& release) {
    RendererSelection selection;
    for (size_t i = 0; i < order.size(); ++i) {
        selection.attempts.push_back({std::string(order[i]), attempt(order[i])});
        if (!selection.attempts.back().failure) {
            selection.effective = AttemptLabel(order[i]);
            selection.opened = true;
            selection.fallback = i > 0;
            return selection;
        }
        release();
    }
    return selection;
}

inline std::string RendererRequestLine(const RendererRequest& request, const std::vector<std::string_view>& order) {
    std::string names;
    for (const std::string_view name : order) {
        names += (names.empty() ? "" : ",") + AttemptLabel(name);
    }
    return "Launcher: startup: renderer requested=" + std::string(request.label()) + " source=" + std::string(request.source) +
           " order=" + names;
}

inline std::string RendererAttemptLine(const RendererAttempt& attempt) {
    std::string line = "Launcher: startup: renderer attempt=" + AttemptLabel(attempt.name);
    if (!attempt.failure) {
        return line + " result=ok";
    }
    return line + " result=failed stage=" + RendererStageName(attempt.failure->stage) + " reason=" + attempt.failure->reason;
}

inline std::string RendererResultLine(const RendererSelection& selection) {
    if (!selection.opened) {
        return "Launcher: startup: renderer effective=none";
    }
    std::string line = "Launcher: startup: renderer effective=" + selection.effective + " fallback=" + (selection.fallback ? "1" : "0");
    if (selection.fallback) {
        const RendererAttempt& first = selection.attempts.front();
        line += " fallback_reason=" + AttemptLabel(first.name) + "_" + RendererStageName(first.failure->stage);
    }
    return line;
}

enum class StartupFailure { kSdlVideo, kNoDisplay, kRenderer };

inline const char* StartupFailureName(StartupFailure failure) {
    switch (failure) {
    case StartupFailure::kSdlVideo: return "sdl_video";
    case StartupFailure::kNoDisplay: return "no_display";
    case StartupFailure::kRenderer: return "renderer";
    }
    return "unknown";
}

inline std::string StartupFailureLine(StartupFailure failure, std::string_view detail) {
    return std::string("Launcher: startup: failed kind=") + StartupFailureName(failure) + " detail=" + std::string(detail);
}

// What the player is told when no renderer opens: each renderer tried and why it failed.
inline std::string RendererFailureText(const RendererSelection& selection) {
    std::string text = "The launcher could not start its window renderer.";
    for (const RendererAttempt& attempt : selection.attempts) {
        if (attempt.failure) {
            text += "\n" + AttemptLabel(attempt.name) + " (" + RendererStageName(attempt.failure->stage) +
                    "): " + attempt.failure->reason;
        }
    }
    return text;
}

} // namespace aln
