// The one Frame rate the player picks, for the launcher and the in-game Options menu. Each choice stores two
// alienation.ini keys: gameplay_frame_rate (read at game start) and frame_rate (presentation, live).
#pragma once

#include <string>
#include <string_view>

namespace aln::frame_rate {

inline constexpr int kDefaultGameplay = 30;
// frame_rate when the file has none. 60 adds no repeats and drops no flips, so the game's own flip rate decides what is
// shown: 30 in original gameplay (it flips every second vblank) and 60 in menus.
inline constexpr int kDefaultPresented = 60;

struct Choice {
    const char* id;
    int gameplay;  ///< gameplay_frame_rate
    int presented; ///< frame_rate; 0 is Unlimited
    const char* label;
};

inline constexpr Choice kChoices[] = {
    {"30", 30, 60, "30 FPS (Original, Recommended)"},
    {"60", 60, 60, "60 FPS (Enhanced)"},
    {"90", 60, 90, "90 FPS (60 FPS gameplay + repeats)"},
    {"120", 60, 120, "120 FPS (60 FPS gameplay + repeats)"},
    {"144", 60, 144, "144 FPS (60 FPS gameplay + repeats)"},
    {"165", 60, 165, "165 FPS (60 FPS gameplay + repeats)"},
    {"240", 60, 240, "240 FPS (60 FPS gameplay + repeats)"},
    {"0", 60, 0, "Unlimited (60 FPS gameplay + repeats)"},
};

inline constexpr char kHelp[] =
    "30 FPS is the original game speed and is recommended for better stability and fewer slowdowns, higher frame "
    "rates require more performance";

struct Config {
    int gameplay;
    int presented;
};

constexpr const Choice* Find(std::string_view id) {
    for (const Choice& choice : kChoices) {
        if (id == choice.id) {
            return &choice;
        }
    }
    return nullptr;
}

// nullptr for a pair saved by an older version that no choice stores, such as 30 Original presented at 120.
constexpr const Choice* ChoiceOf(Config config) {
    for (const Choice& choice : kChoices) {
        if (choice.gameplay == config.gameplay && choice.presented == config.presented) {
            return &choice;
        }
    }
    return nullptr;
}

constexpr Config ConfigOf(const Choice& choice) {
    return {choice.gameplay, choice.presented};
}

inline std::string Label(Config config) {
    if (const Choice* choice = ChoiceOf(config)) {
        return choice->label;
    }
    const std::string presented = config.presented == 0 ? "Unlimited" : std::to_string(config.presented) + " FPS";
    return "Custom (" + std::to_string(config.gameplay) + " FPS gameplay, " + presented + " shown)";
}

} // namespace aln::frame_rate
