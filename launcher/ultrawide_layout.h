// True Ultrawide menu backgrounds: the full-width decorative boxes of menu_layout (the menu backdrop "Background" and
// the "Bar_Background" and "Bottom_Bar" bars, ±1.78 in HUD units) are widened horizontally to the HUD's real half
// width. Foreground boxes and every vertical value keep their retail places. Menu_Title's and Menu_Country_Ranking's
// Background boxes carry the title video and the world-map art and are never changed.
#pragma once

#include <stddef.h>

enum { ALN_LAYOUT_DIFFICULTIES = 1, ALN_LAYOUT_STATUS = 2 };

#ifdef __cplusplus
#include <string>
#include <vector>

namespace aln {

struct UltrawideLayoutCount {
    int backdrops = 0;
    int bars = 0;
};

// Rewrites the inflated menu_layout payload (its Lua source from `source_offset`) for a HUD of half width `half_width`:
// the left and right of each matching box become ±half_width; top and bottom are never touched. The payload keeps its
// length: line indentation is dropped and the end padded with spaces. False, with the payload unchanged, when no box
// matches or the text would not fit.
bool WidenMenuLayout(std::vector<unsigned char> &payload, size_t source_offset, double half_width,
                     UltrawideLayoutCount &count, std::string &error);

// Gives the difficulty screen the six rows of 1.06 and a place for the icon of each, in a payload of the same length. False,
// with the payload unchanged, when its boxes are not the known ones of CUSA00062 1.00 and CUSA04430.
bool FitSixDifficulties(std::vector<unsigned char> &payload, size_t source_offset, std::string &error);

// Gives the status page of CUSA00062 1.00 the two boxes its counters are written in, below the last line of the right column
// and above the player's name. True, with nothing changed, for a layout with the counters of 1.01.
bool AddStatusCounters(std::vector<unsigned char> &payload, size_t source_offset, std::string &error);

// Both of these, as far as `wanted` (ALN_LAYOUT_*) asks for them: those that found their place, each without need of the
// other. `lost` tells why the rest did not.
int FitMenuBoxes(std::vector<unsigned char> &payload, size_t source_offset, int wanted, std::string &lost);

} // namespace aln

extern "C" {
#endif

// Serves the menu_layout through the stream.dat overlay, widened for a render target of width x height and with the `boxes`
// (ALN_LAYOUT_*, may be null) of the script patches; registered after the controller prompts so it is built on the Xbox layout
// when `xbox_layout` is set. 1 when registered, 0 when nothing changes, -1 on failure; `detail` says what happened. A layout
// that is not widened leaves out the boxes it has no place for: `boxes` comes back with those it has.
int aln_menu_layout_install(const char *app0, const char *build_key, int width, int height, int xbox_layout,
                            int *boxes, char *detail, size_t detail_size);

#ifdef __cplusplus
}
#endif
