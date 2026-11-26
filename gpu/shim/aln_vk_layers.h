// aln: the Vulkan layers in effect and the modules the device entry points resolve to. The loader enables
// implicit layers without the game requesting them.
#pragma once
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <string>

namespace AlnVkLayers {

// One line, e.g. "VK_LAYER_RTSS (RTSSVkLayer64.dll, loaded); VK_LAYER_X (x.dll, not loaded)".
std::string DescribeImplicitLayers();

// ModuleLabel of the module holding `address`, e.g. "nvoglv64.dll", or "unknown".
std::string ModuleOf(const void* address);

// Layers and drivers a launcher or the user selects through the loader's environment: explicit layers from
// VK_INSTANCE_LAYERS never appear among the registered implicit ones. Values that look like paths are not shown.
template <typename GetEnv>
std::string DescribeEnvironmentLayers(GetEnv get_env) {
    static constexpr const char* names[] = {
        "VK_INSTANCE_LAYERS",    "VK_LOADER_LAYERS_ENABLE",    "VK_LOADER_LAYERS_DISABLE", "VK_LAYER_PATH",
        "VK_ADD_LAYER_PATH",     "VK_IMPLICIT_LAYER_PATH",     "VK_ADD_IMPLICIT_LAYER_PATH", "VK_ICD_FILENAMES",
        "VK_DRIVER_FILES",       "VK_ADD_DRIVER_FILES",        "VK_LOADER_DRIVERS_SELECT", "VK_LOADER_DRIVERS_DISABLE",
    };
    std::string text;
    for (const char* name : names) {
        const char* value = get_env(name);
        if (!value || !value[0]) {
            continue;
        }
        const bool hidden = std::strpbrk(value, "/\\") || std::strlen(value) > 160;
        text += std::string(text.empty() ? "" : ", ") + name + "=" + (hidden ? "(set)" : value);
    }
    return text.empty() ? "none" : text;
}

// A module's file name, marked when it was loaded from the game's folder instead of the system: a proxy DLL there
// (dxgi.dll, for one) shares its name with the system library it stands in for.
inline std::string ModuleLabel(const std::filesystem::path& module, const std::filesystem::path& executable) {
    const auto lower = [](const std::filesystem::path& path) {
        std::wstring text = path.lexically_normal().wstring();
        for (wchar_t& c : text) {
            c = wchar_t(std::towlower(wint_t(c)));
        }
        return text;
    };
    const std::string name = module.filename().string();
    const bool game_folder = !executable.empty() && lower(module) != lower(executable) &&
                             lower(module.parent_path()) == lower(executable.parent_path());
    return game_folder ? name + " (game folder)" : name;
}

} // namespace AlnVkLayers
