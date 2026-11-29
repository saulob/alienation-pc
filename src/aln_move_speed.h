// Movement Speed's transition log: one line per local player for the first locomotion step after the multiplier
// changes, naming the game's own speed factor and the one the hook leaves on the VM stack.
#pragma once

#include <cmath>
#include <cstdio>
#include <string>

namespace aln::move_speed {

struct Seen {
    int multiplier = 0; ///< 0 before the slot's first step
    float factor = 0.0f; ///< the game's own factor at the last step
};

inline std::string MultiplierText(int multiplier) {
    return multiplier <= 1 ? "Off" : std::to_string(multiplier) + "x";
}

// The hook only scales the value the game computes each step, so the game's factor equal to the last applied one means
// something kept a scaled value: never expected, reported rather than corrected.
inline bool ModifiedBaseline(const Seen& seen, float factor) {
    if (seen.multiplier <= 1 || !(seen.factor > 0.0f)) return false;
    const float applied = seen.factor * float(seen.multiplier);
    return std::fabs(factor - applied) <= 1.0e-4f * applied;
}

// The line owed for one step of a local player, empty when the multiplier did not change since the last step. A first
// step at Off is not a change.
inline std::string Observe(Seen& seen, int slot, int multiplier, float factor, bool noclip) {
    multiplier = multiplier < 1 ? 1 : multiplier;
    if (seen.multiplier == multiplier || (seen.multiplier == 0 && multiplier == 1)) {
        seen = {multiplier, factor};
        return {};
    }
    const int previous = seen.multiplier == 0 ? 1 : seen.multiplier;
    const bool modified = ModifiedBaseline(seen, factor);
    const float applied = factor * float(multiplier);
    char text[320];
    std::snprintf(text, sizeof(text),
                  "Cheats: Movement Speed %s -> %s for Player %d: game speed factor %.3f, applied %.3f%s%s; No Clip %s",
                  MultiplierText(previous).c_str(), MultiplierText(multiplier).c_str(), slot + 1, factor, applied,
                  multiplier == 1 ? " (the game's own speed restored)" : "",
                  modified ? "; the game's factor equals the previous applied speed (a modified baseline)" : "",
                  noclip ? "on" : "off");
    seen = {multiplier, factor};
    return text;
}

} // namespace aln::move_speed
