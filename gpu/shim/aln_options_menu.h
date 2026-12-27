// SPDX-License-Identifier: GPL-2.0-or-later
// The Options menu (F1, or the controller shortcut): the alienation.ini settings it offers, how each applies and where it saves. Settings the
// launcher alone owns have no row.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_scancode.h>

#include "aln_frame_pacing.h"
#include "aln_frame_rate_choice.h"
#include "aln_graphics.h"
#include "aln_menu_input.h"
#include "aln_options_shortcut.h"
#include "aln_settings.h"

namespace AlnOptions {

inline constexpr int kFrameCounterKey = ALN_FRAME_COUNTER_SCANCODE;
inline constexpr char kMenuKeyName[] = "F1";

// F1 opens and closes the menu, as it always did.
constexpr bool IsMenuKey(int scancode, unsigned) {
    return scancode == ALN_OPTIONS_MENU_SCANCODE;
}

// The configured key cannot toggle Visual Diagnostics: F1 and F2 are the game's, F9 belongs to pad recording while it is on.
constexpr bool VisualDiagKeyBlocked(int configured, bool pad_recording) {
    return configured == ALN_OPTIONS_MENU_SCANCODE || configured == ALN_FRAME_COUNTER_SCANCODE ||
           (pad_recording && configured == ALN_PAD_RECORD_SCANCODE);
}

// The Visual Diagnostics key alone (0: Off). With Ctrl, Alt or the system key held it stays the system's.
constexpr bool IsVisualDiagKey(int scancode, unsigned modifiers, int configured, bool pad_recording) {
    return configured != 0 && !VisualDiagKeyBlocked(configured, pad_recording) && scancode == configured &&
           (modifiers & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) == 0;
}
inline constexpr char kTitle[] = "OPTIONS";

// The Controls page's "Options menu" value: the key, and the controller shortcut the launcher chose.
inline std::string MenuShortcutsText(const std::string& key_name, int shortcut) {
    const char* buttons = aln_options_shortcut(shortcut)->buttons_text;
    return buttons ? key_name + "  /  " + buttons : key_name + "  (Controller shortcut Off)";
}

enum class Page { Display, Graphics, Gameplay, Controls, Cheats };
inline constexpr std::array kPages{Page::Display, Page::Graphics, Page::Gameplay, Page::Controls, Page::Cheats};

struct PageList {
    std::array<Page, kPages.size()> pages{};
    size_t count = 0;
};

// The Cheats page is offered only while Online Play is off.
constexpr PageList VisiblePages(bool online_locked) {
    PageList list;
    for (const Page page : kPages) {
        if (page != Page::Cheats || !online_locked) {
            list.pages[list.count++] = page;
        }
    }
    return list;
}

constexpr int PageIndex(const PageList& list, Page page) {
    for (size_t i = 0; i < list.count; ++i) {
        if (list.pages[i] == page) {
            return int(i);
        }
    }
    return -1;
}

// The index of the selected page, or of Controls when that page is no longer on offer.
constexpr int RecoverPage(const PageList& list, Page selected) {
    const int index = PageIndex(list, selected);
    return index >= 0 ? index : std::max(PageIndex(list, Page::Controls), 0);
}

constexpr const char* PageName(Page page) {
    switch (page) {
    case Page::Display: return "Display";
    case Page::Graphics: return "Graphics";
    case Page::Gameplay: return "Gameplay";
    case Page::Controls: return "Controls";
    case Page::Cheats: return "Cheats";
    }
    return "";
}

constexpr const char* PageNote(Page page) {
    switch (page) {
    case Page::Display:
        return "Window size, Monitor and Graphics card are launcher-only: change them before pressing Play.";
    case Page::Graphics:
        return "Render resolution and texture filtering apply after a restart.";
    case Page::Gameplay:
        return "";
    case Page::Controls:
        return "Keyboard bindings, controller prompts, controller shortcuts and port hotkeys are launcher-only.";
    case Page::Cheats:
        return "Session only: nothing here is saved to the launcher.";
    }
    return "";
}

inline constexpr int kDefaultWindowHeight = 1080;

inline constexpr char kRestartNote[] = "Some changes apply after a restart.";

// Live: the game reads it every frame. Restart: saved now, read once at the start.
enum class Apply { Live, Restart };

struct Choice {
    std::string_view value;
    std::string_view label;
};

inline constexpr Choice kOffOn[] = {{"0", "Off"}, {"1", "On"}};
inline constexpr Choice kHiddenShown[] = {{"0", "Hidden"}, {"1", "Shown"}};
inline constexpr Choice kRenderResolutions[] = {{"native", "Native"}, {"480p", "480p"},   {"720p", "720p"},
                                                {"1440p", "1440p"},           {"1800p", "1800p"}, {"4K", "4K"}};
inline constexpr Choice kAspectRatios[] = {{"16:9", "16:9 Original"},
                                           {"16:10", "16:10"},
                                           {"21:9", "21:9 Ultrawide"},
                                           {"32:9", "32:9 Super Ultrawide"},
                                           {"4:3", "4:3"},
                                           {"5:4", "5:4"}};
inline constexpr Choice kUpscaling[] = {{"0", "Off"}, {"1", "FSR 1"}};
inline constexpr Choice kAntiAliasing[] = {{"0", "Off"}, {"1", "SMAA"}};
inline constexpr Choice kDisplayModes[] = {{"windowed", "Windowed"}, {"borderless", "Borderless Fullscreen"}};
inline constexpr Choice kPresentations[] = {{"letterbox", "Letterbox"}, {"stretch", "Stretch"}};
inline constexpr Choice kAnisotropy[] = {{"0", "Game"}, {"2", "2x"}, {"4", "4x"}, {"8", "8x"}, {"16", "16x"}};
inline constexpr auto kFrameRates = [] {
    std::array<Choice, std::size(aln::frame_rate::kChoices)> choices{};
    for (size_t i = 0; i < choices.size(); ++i) {
        choices[i] = {aln::frame_rate::kChoices[i].id, aln::frame_rate::kChoices[i].label};
    }
    return choices;
}();
inline constexpr Choice kStrengths[] = {
    {"0", "0%"},   {"5", "5%"},   {"10", "10%"}, {"15", "15%"}, {"20", "20%"}, {"25", "25%"}, {"30", "30%"},
    {"35", "35%"}, {"40", "40%"}, {"45", "45%"}, {"50", "50%"}, {"55", "55%"}, {"60", "60%"}, {"65", "65%"},
    {"70", "70%"}, {"75", "75%"}, {"80", "80%"}, {"85", "85%"}, {"90", "90%"}, {"95", "95%"}, {"100", "100%"}};

enum class Id {
    DisplayMode,
    VSync,
    AspectRatio,
    RenderResolution,
    Presentation,
    Upscaling,
    Sharpening,
    SharpeningStrength,
    AntiAliasing,
    TextureFiltering,
    FrameRate,
    FrameRateInTitle,
    ResolutionInTitle,
    FrameCounter,
    SkipIntro,
    MouseAiming,
    MouseLeft,
    MouseRight,
    MouseMiddle,
    MouseSide1,
    MouseSide2,
    MouseWheelUp,
    MouseWheelDown,
};

inline constexpr auto kMouseActions = [] {
    std::array<Choice, ALN_MOUSE_ACTIONS> choices{};
    for (size_t i = 0; i < choices.size(); ++i) {
        choices[i] = {aln_mouse_action_names[i], aln_mouse_action_labels[i]};
    }
    return choices;
}();
inline constexpr char kMouseAimHelp[] = "Aim with the mouse cursor while playing with keyboard and mouse.";
inline constexpr char kMouseBindHelp[] = "The controller button this mouse input presses while Mouse Aiming is on.";

// The mouse input a mapping row binds, or -1.
constexpr int MouseInput(Id id) {
    const int input = int(id) - int(Id::MouseLeft);
    return input >= 0 && input < ALN_MOUSE_INPUTS ? input : -1;
}

struct Setting {
    Id id;
    Page page;
    const char* key; ///< the alienation.ini line the launcher writes
    const char* label;
    const char* help;
    Apply apply;
    std::span<const Choice> choices;
    unsigned feature = 0; ///< AlnSettings::Feature the game build must support; 0: every build
};

inline constexpr Setting kSettings[] = {
    {Id::DisplayMode, Page::Display, "display_mode", "Display mode",
     "Borderless Fullscreen fills the monitor. F11 also switches it.", Apply::Live, kDisplayModes},
    {Id::VSync, Page::Display, "vsync", "VSync",
     "On prevents tearing. Off allows it, for the lowest latency and G-Sync/FreeSync.", Apply::Live, kOffOn},
    {Id::AspectRatio, Page::Display, "aspect_ratio", "Aspect Ratio",
     "The shape the game renders in. The saved window width follows it.", Apply::Restart,
     kAspectRatios, AlnSettings::RenderResolution},
    {Id::RenderResolution, Page::Graphics, "render_resolution", "Render resolution",
     "The resolution the game renders at. It is separate from the window size: the picture is scaled to the window. "
     "1440p and above need a powerful graphics card.",
     Apply::Restart, kRenderResolutions, AlnSettings::RenderResolution},
    {Id::Presentation, Page::Graphics, "presentation", "Presentation",
     "How the picture fits a window or display with a different aspect ratio.", Apply::Live, kPresentations},
    {Id::Upscaling, Page::Graphics, "fsr1", "Upscaling",
     "Enlarges the picture to a bigger window with AMD FidelityFX Super Resolution 1.", Apply::Live, kUpscaling},
    {Id::Sharpening, Page::Graphics, "rcas", "Sharpening",
     "Sharpens the final picture (AMD RCAS), alone or together with FSR 1 in a bigger window.", Apply::Live, kOffOn},
    {Id::SharpeningStrength, Page::Graphics, "rcas_strength", "Sharpening strength", "How strong the sharpening is.",
     Apply::Live, kStrengths},
    {Id::AntiAliasing, Page::Graphics, "smaa", "Anti-aliasing",
     "SMAA smooths jagged edges on the finished picture, at a small cost in speed.", Apply::Live, kAntiAliasing},
    {Id::TextureFiltering, Page::Graphics, "anisotropy", "Texture filtering",
     "Sharper textures seen at an angle. Game uses the game's own filtering.", Apply::Restart, kAnisotropy},
    // Presentation applies live; the gameplay rate it also saves waits for the next start (Options::Choose).
    {Id::FrameRate, Page::Gameplay, "frame_rate", "Frame rate", aln::frame_rate::kHelp, Apply::Live, kFrameRates},
    {Id::FrameRateInTitle, Page::Gameplay, "show_fps_title", "Frame rate in title",
     "Shows the frame rate in the window title.", Apply::Live, kOffOn},
    {Id::ResolutionInTitle, Page::Gameplay, "show_resolution_title", "Render resolution in title",
     "Shows the game's render resolution in the window title.", Apply::Live, kOffOn},
    {Id::FrameCounter, Page::Gameplay, "show_fps", "Frame counter",
     "Shows the game's frame rate and frame time in a corner of the game, and the presented rate when it differs. F2 "
     "also switches it for this session.",
     Apply::Live, kHiddenShown},
    {Id::SkipIntro, Page::Gameplay, "skip_intro", "Skip Intro",
     "Skip startup videos and go directly to the title screen.", Apply::Restart, kOffOn},
    {Id::MouseAiming, Page::Controls, "mouse_enabled", "Mouse Aiming", kMouseAimHelp, Apply::Live, kOffOn},
    {Id::MouseLeft, Page::Controls, aln_mouse_input_keys[0], aln_mouse_input_labels[0], kMouseBindHelp, Apply::Live,
     kMouseActions},
    {Id::MouseRight, Page::Controls, aln_mouse_input_keys[1], aln_mouse_input_labels[1], kMouseBindHelp, Apply::Live,
     kMouseActions},
    {Id::MouseMiddle, Page::Controls, aln_mouse_input_keys[2], aln_mouse_input_labels[2], kMouseBindHelp, Apply::Live,
     kMouseActions},
    {Id::MouseSide1, Page::Controls, aln_mouse_input_keys[3], aln_mouse_input_labels[3], kMouseBindHelp, Apply::Live,
     kMouseActions},
    {Id::MouseSide2, Page::Controls, aln_mouse_input_keys[4], aln_mouse_input_labels[4], kMouseBindHelp, Apply::Live,
     kMouseActions},
    {Id::MouseWheelUp, Page::Controls, aln_mouse_input_keys[5], aln_mouse_input_labels[5], kMouseBindHelp, Apply::Live,
     kMouseActions},
    {Id::MouseWheelDown, Page::Controls, aln_mouse_input_keys[6], aln_mouse_input_labels[6], kMouseBindHelp, Apply::Live,
     kMouseActions},
};

constexpr const Setting& SettingOf(Id id) {
    return kSettings[size_t(id)];
}

constexpr bool SettingsInOrder() {
    for (size_t i = 0; i < std::size(kSettings); ++i) {
        if (size_t(kSettings[i].id) != i) {
            return false;
        }
    }
    return true;
}
static_assert(SettingsInOrder());

inline constexpr char kIndicatorTitle[] = "VISUAL DIAGNOSTICS ON";
inline constexpr char kIndicatorDetail[] = "Recording diagnostic telemetry";

inline int ChoiceIndex(const Setting& setting, std::string_view value) {
    for (size_t i = 0; i < setting.choices.size(); ++i) {
        if (setting.choices[i].value == value) {
            return int(i);
        }
    }
    return -1;
}

inline std::string Current(const AlnSettings::Values& v, Id id) {
    const auto flag = [](bool on) { return std::string(on ? "1" : "0"); };
    if (const int input = MouseInput(id); input >= 0) {
        return aln_mouse_action_names[v.mouse_bind[input].load()];
    }
    switch (id) {
    case Id::DisplayMode:
        return std::string(AlnGraphics::DisplayModeKeys[size_t(std::clamp(v.display_mode.load(), 0,
                                                                          int(AlnGraphics::DisplayModeCount) - 1))]);
    case Id::VSync: return flag(v.vsync);
    case Id::AspectRatio: return std::string(AlnGraphics::ParseAspectRatio(v.aspect_ratio).key);
    case Id::RenderResolution: return std::string(AlnGraphics::ParseRenderResolution(v.render_resolution));
    case Id::Presentation:
        return std::string(AlnGraphics::PresentationKeys[size_t(std::clamp(v.presentation.load(), 0,
                                                                           int(AlnGraphics::PresentationCount) - 1))]);
    case Id::Upscaling: return flag(v.fsr1);
    case Id::Sharpening: return flag(v.rcas);
    case Id::SharpeningStrength: return std::to_string(v.rcas_strength.load());
    case Id::AntiAliasing: return flag(v.smaa);
    case Id::TextureFiltering: return std::to_string(v.anisotropy.load());
    case Id::FrameRate: {
        // A pair no choice stores shows as its own description and is kept until a choice is made.
        const aln::frame_rate::Config running{v.gameplay_frame_rate.load(), v.frame_rate.load()};
        const aln::frame_rate::Choice* choice = aln::frame_rate::ChoiceOf(running);
        return choice ? std::string(choice->id) : aln::frame_rate::Label(running);
    }
    case Id::FrameRateInTitle: return flag(v.show_fps_title);
    case Id::ResolutionInTitle: return flag(v.show_resolution_title);
    case Id::FrameCounter: return flag(v.show_fps);
    case Id::SkipIntro: return flag(v.skip_intro);
    case Id::MouseAiming: return flag(v.mouse_enabled);
    default: break;
    }
    return {};
}

// Whether the running game build supports the setting; the menu shows no row for one it does not.
inline bool Available(const Setting& setting, const AlnSettings::Values& v) {
    if (MouseInput(setting.id) >= 0 && !v.mouse_enabled) {
        return false;
    }
    return setting.feature == 0 || (v.features.load() & setting.feature) != 0;
}

// What the video core and the window read each frame. Only called for Live settings.
inline void ApplyLive(AlnSettings::Values& v, Id id, std::string_view value) {
    const bool on = value == "1";
    if (const int input = MouseInput(id); input >= 0) {
        if (const int action = aln_mouse_action_from_name(std::string(value).c_str()); action >= 0) {
            v.mouse_bind[input] = action;
        }
        return;
    }
    switch (id) {
    case Id::MouseAiming: v.mouse_enabled = on; break;
    case Id::DisplayMode: v.display_mode = AlnGraphics::ParseDisplayMode(value); break;
    case Id::VSync: v.vsync = on; break;
    case Id::Presentation: v.presentation = AlnGraphics::ParsePresentation(value); break;
    case Id::Upscaling: v.fsr1 = on; break;
    case Id::Sharpening: v.rcas = on; break;
    case Id::SharpeningStrength: v.rcas_strength = AlnGraphics::ParseRcasStrength(std::atoi(std::string(value).c_str())); break;
    case Id::AntiAliasing: v.smaa = on; break;
    case Id::FrameRate:
        if (const aln::frame_rate::Choice* choice = aln::frame_rate::Find(value)) {
            v.frame_rate = choice->presented;
        }
        break;
    case Id::FrameRateInTitle: v.show_fps_title = on; break;
    case Id::ResolutionInTitle: v.show_resolution_title = on; break;
    case Id::FrameCounter: v.show_fps = on; break;
    case Id::AspectRatio:
    case Id::RenderResolution:
    case Id::TextureFiltering:
    case Id::SkipIntro:
    default: break;
    }
}

struct Outcome {
    bool changed = false;
    bool saved = true;
};

// The menu's settings over the running session: a Live choice changes the values the game reads and a Restart choice
// waits in pending_, shown as chosen but not applied. Both save to alienation.ini at once.
class Options {
public:
    explicit Options(AlnSettings::Values& values) : values_(values) {}

    std::string Shown(Id id) const {
        const std::string& pending = pending_[size_t(id)];
        return pending.empty() ? Current(values_, id) : pending;
    }

    bool Pending(Id id) const { return !pending_[size_t(id)].empty(); }

    bool RestartPending() const {
        for (const std::string& pending : pending_) {
            if (!pending.empty()) {
                return true;
            }
        }
        return false;
    }

    Outcome Choose(Id id, std::string_view value) {
        const Setting& setting = SettingOf(id);
        if (ChoiceIndex(setting, value) < 0 || Shown(id) == value) {
            return {};
        }
        if (id == Id::FrameRate) {
            ApplyLive(values_, id, value);
            const int gameplay = aln::frame_rate::Find(value)->gameplay;
            pending_[size_t(id)] = gameplay == values_.gameplay_frame_rate ? std::string() : std::string(value);
        } else if (setting.apply == Apply::Live) {
            ApplyLive(values_, id, value);
        } else {
            pending_[size_t(id)] = value == Current(values_, id) ? std::string() : std::string(value);
        }
        return {true, AlnSettings::SaveEntries(EntriesFor(setting, value))};
    }

    Outcome Step(Id id, int step) {
        const Setting& setting = SettingOf(id);
        const int next = aln::menu::StepChoice(ChoiceIndex(setting, Shown(id)), int(setting.choices.size()), step);
        return next < 0 ? Outcome{} : Choose(id, setting.choices[size_t(next)].value);
    }

    Outcome Cycle(Id id) {
        const Setting& setting = SettingOf(id);
        const int next = aln::menu::NextChoiceWrapping(ChoiceIndex(setting, Shown(id)), int(setting.choices.size()));
        return next < 0 ? Outcome{} : Choose(id, setting.choices[size_t(next)].value);
    }

private:
    // A frame rate saves both of its keys in one write. An aspect ratio also saves the window width that keeps the
    // window the same height, as the launcher does.
    AlnSettings::Entries EntriesFor(const Setting& setting, std::string_view value) const {
        if (setting.id == Id::FrameRate) {
            const aln::frame_rate::Choice& choice = *aln::frame_rate::Find(value);
            return {{"gameplay_frame_rate", std::to_string(choice.gameplay)},
                    {"frame_rate", std::to_string(choice.presented)}};
        }
        AlnSettings::Entries entries{{setting.key, std::string(value)}};
        if (setting.id == Id::AspectRatio) {
            const int height = values_.requested_height > 0 ? values_.requested_height.load() : kDefaultWindowHeight;
            entries.emplace_back("window_width",
                                 std::to_string(AlnGraphics::WindowWidthFor(height, AlnGraphics::ParseAspectRatio(value))));
        }
        return entries;
    }

    AlnSettings::Values& values_;
    std::array<std::string, std::size(kSettings)> pending_;
};

} // namespace AlnOptions
