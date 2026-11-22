// True Ultrawide menu backgrounds: the full-width decorative boxes of menu_layout (the menu backdrop "Background" and
// the "Bar_Background" and "Bottom_Bar" bars, ±1.78 in HUD units) are widened horizontally to the HUD's real half
// width. Foreground boxes and every vertical value keep their retail places. Menu_Title's and Menu_Country_Ranking's
// Background boxes carry the title video and the world-map art and are never changed.
#pragma once

#include <stddef.h>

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

} // namespace aln

extern "C" {
#endif

// Serves the widened menu_layout through the stream.dat overlay for a render target of width x height; registered after
// the controller prompts so it is built on the Xbox layout when `xbox_layout` is set. 1 when registered, 0 when the
// frame is not wider than 16:9, -1 on failure; `detail` says what happened.
int aln_ultrawide_layout_install(const char *app0, const char *build_key, int width, int height, int xbox_layout,
                                 char *detail, size_t detail_size);

#ifdef __cplusplus
}
#endif
