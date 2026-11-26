#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace aln {

inline constexpr std::string_view kLauncherRendererAuto = "auto";
inline constexpr std::string_view kLauncherRendererSoftware = "software";
inline constexpr std::string_view kLauncherRendererDirect3D11 = "direct3d11";
inline constexpr const char* kLauncherRendererVariable = "ALN_LAUNCHER_RENDERER";

struct RendererRequest {
    std::string_view name = kLauncherRendererAuto;
    bool valid = true;

    bool experimental() const { return name == kLauncherRendererDirect3D11; }
    std::string_view label() const { return valid ? name : std::string_view("invalid"); }
};

// The ALN_LAUNCHER_RENDERER value: unset, empty or auto is the default; direct3d11 exists on Windows only. Anything else
// is ignored.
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

// SDL renderer names to try in order; an empty name lets SDL pick its first working renderer. Windows uses software
// unless Direct3D 11 is asked for: a launcher Direct3D 11 device can crash in the NVIDIA driver at teardown (issue #45).
inline std::vector<std::string_view> LauncherRendererOrder(bool windows, std::string_view request = kLauncherRendererAuto) {
    if (request == kLauncherRendererSoftware) {
        return {kLauncherRendererSoftware};
    }
    if (windows) {
        if (request == kLauncherRendererDirect3D11) {
            return {kLauncherRendererDirect3D11, kLauncherRendererSoftware};
        }
        return {kLauncherRendererSoftware};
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

// The first renderer of the order that `create` makes. A renderer is not created when `pin` cannot keep its modules.
template <typename Renderer, typename Pin, typename Create>
Renderer* CreateFirstRenderer(const std::vector<std::string_view>& order, Pin&& pin, Create&& create, bool& fallback) {
    for (size_t i = 0; i < order.size(); ++i) {
        if (!pin(order[i])) {
            continue;
        }
        if (Renderer* renderer = create(order[i])) {
            fallback = i > 0;
            return renderer;
        }
    }
    return nullptr;
}

} // namespace aln
