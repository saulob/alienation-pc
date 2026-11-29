#include "options.h"

#include <cstdlib>

#include <SDL3/SDL_keyboard.h>

#include "aln_options_shortcut.h"
#include "localization/ui_text.h"

namespace aln {
namespace {

constexpr char kTimes[] = " \xC3\x97 ";

std::string Dimensions(int width, int height) {
    return std::to_string(width) + kTimes + std::to_string(height);
}

} // namespace

WindowSize WindowSizeOf(int height, const AlnAspectRatio& aspect) {
    const long width = (static_cast<long>(height) * aspect.width * 2 + aspect.height) / (2 * aspect.height);
    return {static_cast<int>(width), height};
}

std::vector<WindowSize> WindowSizesFor(const AlnAspectRatio& aspect) {
    std::vector<WindowSize> sizes;
    for (const int height : kWindowHeights) {
        sizes.push_back(WindowSizeOf(height, aspect));
    }
    return sizes;
}

const char* PageName(PageId page) {
    switch (page) {
    case PageId::kPlay: return "Play";
    case PageId::kDlc: return "DLC";
    case PageId::kDisplay: return "Display";
    case PageId::kGraphics: return "Graphics";
    case PageId::kGameplay: return "Gameplay";
    case PageId::kCheats: return "Cheats";
    case PageId::kControls: return "Controls";
    case PageId::kOnline: return "Online";
    case PageId::kTrophies: return "Trophies";
    case PageId::kBugReport: return "Bug Report";
    case PageId::kAbout: return "About";
    }
    return "";
}

std::string ResolutionLabel(const AlnResolution& resolution) {
    return std::string(Tr(resolution.name)) + " \xE2\x80\x94 " + Dimensions(resolution.width, resolution.height);
}

std::string WindowSizeLabel(WindowSize size) {
    std::string label = Dimensions(size.width, size.height);
    if (size == kGamePictureSize) {
        label += "   ";
        label += Tr("(the game's own size)");
    }
    return label;
}

std::string MonitorLabel(int monitor, const std::vector<Display>& displays) {
    const std::string number = std::to_string(monitor);
    if (monitor < 1 || monitor > static_cast<int>(displays.size())) {
        return Tr("Display ") + number + Tr(" (not connected)");
    }
    const Display& display = displays[static_cast<size_t>(monitor - 1)];
    std::string label = Tr("Display ") + number + (display.primary ? Tr(" (primary)") : "") + "   " +
                        Dimensions(display.bounds.w, display.bounds.h);
    if (!display.name.empty() && display.name != "Generic PnP Monitor") {
        label += "   " + display.name;
    }
    return label;
}

std::string KeyDisplayName(int scancode) {
    if (scancode == SDL_SCANCODE_RETURN) {
        return "Enter";
    }
    return aln_key_bindable(scancode) ? SDL_GetScancodeName(static_cast<SDL_Scancode>(scancode)) : std::string();
}

namespace {

std::string DefaultKeyName(AlnKeyAction action) {
    char name[32];
    return aln_key_name(aln_key_actions[action].default_scancode, name, sizeof(name));
}

} // namespace

int SavedKey(const trg::SettingsStore& settings, AlnKeyAction action) {
    const int saved = aln_key_from_name(settings.Get(aln_key_actions[action].ini_key).c_str());
    return saved ? saved : aln_key_actions[action].default_scancode;
}

void SetKey(trg::SettingsStore& settings, AlnKeyAction action, int scancode) {
    char name[32];
    if (aln_key_name(scancode, name, sizeof(name))[0]) {
        settings.Set(aln_key_actions[action].ini_key, name);
    }
}

void ResetKeys(trg::SettingsStore& settings) {
    for (int action = 0; action < ALN_KEY_COUNT; ++action) {
        settings.Set(aln_key_actions[action].ini_key, DefaultKeyName(static_cast<AlnKeyAction>(action)));
    }
}

bool PadRecordingActive() {
    return aln_pad_record_active() != 0;
}

int SavedVisualDiagKey(const trg::SettingsStore& settings) {
    return aln_visual_diag_key_scancode(settings.Get(ALN_VISUAL_DIAG_KEY_KEY, ALN_VISUAL_DIAG_KEY_DEFAULT).c_str());
}

std::string VisualDiagKeyConflict(const trg::SettingsStore& settings, int scancode) {
    if (scancode == 0) {
        return {};
    }
    if (scancode == ALN_OPTIONS_MENU_SCANCODE) {
        return Tr("Options menu");
    }
    if (scancode == ALN_FRAME_COUNTER_SCANCODE) {
        return Tr("Frame counter");
    }
    if (scancode == ALN_PAD_RECORD_SCANCODE && PadRecordingActive()) {
        return Tr("Pad recording (developer)");
    }
    for (int action = 0; action < ALN_KEY_COUNT; ++action) {
        if (SavedKey(settings, static_cast<AlnKeyAction>(action)) == scancode) {
            return Tr(aln_key_actions[action].label);
        }
    }
    return {};
}

std::vector<VisualDiagKeyChoice> VisualDiagKeyChoices(const trg::SettingsStore& settings) {
    std::vector<VisualDiagKeyChoice> choices;
    for (int i = 0; i < ALN_VISUAL_DIAG_KEY_COUNT; ++i) {
        const AlnVisualDiagKey& key = aln_visual_diag_keys()[i];
        if (VisualDiagKeyConflict(settings, key.scancode).empty()) {
            choices.push_back({key.key, Tr(key.label)});
        }
    }
    return choices;
}

std::string VisualDiagnosticsHelp(const trg::SettingsStore& settings) {
    const int key = SavedVisualDiagKey(settings);
    if (key == 0) {
        return Tr("The Visual Diagnostics keyboard shortcut is disabled. Visual Diagnostics can still be turned On on the "
                  "Graphics page of the in-game Options menu (F1). While it is On, additional rendering information is "
                  "recorded continuously until you turn it Off or close the game, to help investigate graphical "
                  "artifacts, flickering and missing effects. You can submit it through Bug Report; nothing is sent "
                  "automatically.");
    }
    return std::string(Tr("Press ")) + KeyDisplayName(key) +
           Tr(" during gameplay to enable or disable Visual Diagnostics. While it is On, additional rendering "
              "information is recorded continuously until you turn it Off or close the game, to help investigate "
              "graphical artifacts, flickering and missing effects. You can submit it through Bug Report; nothing is "
              "sent automatically.");
}

} // namespace aln
