// The launcher's view of user\alienation.ini, the file the video core reads at start.
// The video core reads it the same way (gpu/shim/aln_settings.cpp); booleans are written as 1/0.
#pragma once

#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <cstdint>
#include <string_view>
#include <vector>

#include "aln_frame_rate_choice.h"
#include "aln_visual_diag_key.h"
#include "aln_options_shortcut.h"
#include "controller_prompts.h"
#include "game_profile.h"
#include "trg/settings.h"

struct AlnRunSettings;

namespace aln::cheats {
enum class Cheat : uint8_t;
}

namespace aln {

inline constexpr char kShowLauncherKey[] = "show_launcher";
inline constexpr char kControllerPromptsKey[] = ALN_PROMPTS_KEY;
inline constexpr char kPromptsPlayStation[] = ALN_PROMPTS_PLAYSTATION_KEY;
inline constexpr char kPromptsXbox[] = ALN_PROMPTS_XBOX_KEY;
inline constexpr char kDefaultControllerPrompts[] = ALN_PROMPTS_DEFAULT_KEY;
inline constexpr char kDisplayModeKey[] = "display_mode";
inline constexpr char kWindowWidthKey[] = "window_width";
inline constexpr char kWindowHeightKey[] = "window_height";
inline constexpr char kMonitorKey[] = "monitor";
inline constexpr char kVSyncKey[] = "vsync";
inline constexpr char kPresentationKey[] = "presentation";
inline constexpr char kUpscaleKey[] = "fsr1";
inline constexpr char kSharpenKey[] = "rcas";
inline constexpr char kSharpenStrengthKey[] = "rcas_strength";
inline constexpr char kRenderResolutionKey[] = "render_resolution";
inline constexpr char kNativeResolution[] = "native";
inline constexpr char kAspectRatioKey[] = "aspect_ratio";
inline constexpr char kDefaultAspectRatio[] = "16:9";
inline constexpr char kGraphicsCardKey[] = "graphics_card";
// Written by earlier versions; ignored, and removed from the file on the next save.
inline constexpr char kObsoleteRendererKey[] = "renderer";
inline constexpr char kAntiAliasingKey[] = "smaa";
inline constexpr char kAnisotropyKey[] = "anisotropy";
// Issue #13 experiment, read when the game starts (gpu/shim/aln_settings.h).
inline constexpr char kGpuWriteThroughKey[] = "gpu_write_through";
// The two keys of the one Frame rate setting (src/aln_frame_rate_choice.h): presentation (gpu/shim/aln_frame_pacing.h)
// and the game's own rate in gameplay, read when the game starts (launcher/aln_frame_rate.h).
inline constexpr char kFrameRateKey[] = "frame_rate";
inline constexpr char kGameplayFrameRateKey[] = "gameplay_frame_rate";
inline constexpr char kDefaultGameplayFrameRate[] = "30";
inline constexpr char kShowFpsTitleKey[] = "show_fps_title";
inline constexpr char kShowResolutionTitleKey[] = "show_resolution_title";
inline constexpr char kShowFrameCounterKey[] = "show_fps";
// Skips the intro video; the title screen follows (src/skip_intro.h). Read when the game starts.
inline constexpr char kSkipIntroKey[] = "skip_intro";
// Shows UNX ASSIGNMENTS before World Level 2 (launcher/unx_assignments_script.h). Not a cheat. Read when the game starts.
inline constexpr char kUnlockUnxAssignmentsEarlyKey[] = "unlock_unx_assignments_early";
// On: Circle confirms and Cross cancels in the menus, as in the Asian release (launcher/aln_menu_buttons.h).
inline constexpr char kAsianMenuButtonsKey[] = "asian_menu_buttons";
// The controller shortcut of the in-game Options menu (src/aln_options_shortcut.h). Read when the game starts.
inline constexpr char kControllerOptionsMenuKey[] = ALN_OPTIONS_SHORTCUT_KEY;
// The key that turns Visual Diagnostics On and Off in game (src/aln_visual_diag_key.h). Read when the game starts.
inline constexpr char kVisualDiagKeyKey[] = ALN_VISUAL_DIAG_KEY_KEY;
// Keeps the run log of normal sessions; crash logs are kept whatever it says.
inline constexpr char kDetailedLoggingKey[] = "detailed_logging";
// Windows, on: Play starts the game as a separate process that overlay programs can attach to (game_process.h).
inline constexpr char kAllowOverlayProgramsKey[] = "allow_overlay_programs";
inline constexpr char kLauncherXKey[] = "launcher_x";
inline constexpr char kLauncherYKey[] = "launcher_y";
inline constexpr char kLauncherWidthKey[] = "launcher_width";
inline constexpr char kLauncherHeightKey[] = "launcher_height";
inline constexpr char kLauncherMaximizedKey[] = "launcher_maximized";
inline constexpr char kLauncherFullscreenKey[] = "launcher_fullscreen";

inline constexpr int kDefaultWindowWidth = 1920;
inline constexpr int kDefaultWindowHeight = 1080;

struct PresentationChoice {
    std::string_view key;
    std::string_view name;
};

// How the rendered frame fits the window or display, in launcher order; the first is the default.
inline constexpr PresentationChoice kPresentationChoices[] = {
    {"letterbox", "Letterbox"},
    {"stretch", "Stretch"},
};
inline constexpr char kDefaultPresentation[] = "letterbox";

using Values = std::map<std::string, std::string, std::less<>>;

struct ManagedSetting {
    std::string_view key;
    std::string_view default_value;
};

// Every setting the launcher stores, with the value the game uses when the file does not set it.
std::span<const ManagedSetting> ManagedSettings();

// The launcher window's own placement, kept apart from the game's window settings and from Reset.
bool IsLauncherPlacementSetting(std::string_view key);

// False for a value the game would not accept for the key (it uses the default then, and so does the launcher).
bool IsValidSetting(std::string_view key, std::string_view value);

// Pending launcher edits over the saved values. Nothing is written until Save() or SaveNow(); lines of the file
// the launcher does not manage (other keys, comments) are kept as they are.
class LauncherSettings final : public trg::SettingsStore {
public:
    explicit LauncherSettings(std::filesystem::path file);

    std::string Get(std::string_view key, std::string_view def = {}) const override;
    void Set(std::string_view key, std::string value) override;
    bool Has(std::string_view key) const { return pending_.find(key) != pending_.end(); }
    bool Save() override;
    void ResetToDefaults() override;

    // Writes some settings now and leaves the other pending edits pending.
    bool SaveNow(const Values& values);

    const std::filesystem::path& file() const { return file_; }

private:
    bool WriteFile(const Values& changes);

    std::filesystem::path file_;
    Values saved_;
    Values pending_;
};

// The Frame rate pair the game will use.
frame_rate::Config SavedFrameRate(const LauncherSettings& settings);
// Sets both keys of a Frame rate choice together (pending until Save).
void ChooseFrameRate(LauncherSettings& settings, const frame_rate::Choice& choice);

// The launcher opens when the game files are not ready, or when the setting is On or Shift is held, unless it was
// skipped once. A game that is not ready always shows it: it is where the files are installed.
bool LauncherWanted(bool game_ready, bool show_setting, bool shift_held, bool skip_once);

// Online Play as the game will see it: the saved setting with ALN_ONLINE applied.
bool OnlinePlayRequested(const LauncherSettings& settings);
// Online Play keeps every saved cheat Off. True when a setting changed (pending until Save).
bool TurnCheatsOff(trg::SettingsStore& settings);

// The session-only cheats (No Clip): chosen on the launcher's Cheats page, kept in this process only, given to the game
// when Play starts it. Off at every start of the program.
int SessionCheatValue(cheats::Cheat cheat);
void SetSessionCheatValue(cheats::Cheat cheat, int value);
void ClearSessionCheats();
// The arguments that give a separate game process the session-only cheats that are On; none under Online Play.
std::vector<std::string> SessionCheatArguments(const LauncherSettings& settings);
// A `--aln-session-cheat=<key>` argument turns that session-only cheat On; false for anything else.
bool ApplySessionCheatArgument(std::string_view argument);

// The "Settings:" lines of the run log (aln_log_settings_summary).
std::string SettingsSummary(const LauncherSettings& settings, const GameBuild* build, const AlnRunSettings* run);

} // namespace aln
