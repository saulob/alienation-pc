// True Ultrawide menu screen: every menu is drawn into a render target that the game shows on a curved 3D "bended menu"
// screen (scenes menu.bended_menu.bended_background_top/mid/bot), seen through a camera that already uses the real
// aspect. The screen is modelled for 16:9, so a wider frame shows the clear colour beside it; its two child nodes are
// scaled in the guest's view of stream.dat by the engine's projection compensation z = sqrt((1 + 16/9) / (1 + aspect)): x by
// z * aspect / (16/9), y by z.
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <vector>

namespace aln {

inline constexpr size_t kMenuScreenSize = 568;
inline constexpr size_t kMenuScreenNodeScalesX[] = {0xf8, 0x170};
inline constexpr size_t kMenuScreenNodeScalesY[] = {0x10c, 0x184};
inline constexpr size_t kMenuScreenBoundsX[] = {0x08, 0x14};
inline constexpr size_t kMenuScreenBoundsY[] = {0x0c, 0x18};

// Scales the inflated scene's child nodes and bounds along x and y; z stays. False, with the scene unchanged, when it is
// not the expected one or the scales are not a wider, shorter screen.
bool ScaleMenuScreen(std::vector<unsigned char> &scene, double scale_x, double scale_y);

} // namespace aln

extern "C" {
#endif

typedef struct {
    const char *build;
    uint64_t offset;                       /* SCNE block in stream.dat */
    uint32_t zsize, dsize, units, crc;     /* the original block; CRC-32 of its compressed payload */
    uint32_t payload_offset;
} AlnMenuScreenPiece;

enum { ALN_MENU_SCREEN_PIECES = 3 };

/* The build's top, mid and bottom pieces, or NULL. */
const AlnMenuScreenPiece *aln_menu_screen_pieces(const char *build);

typedef struct {
    double x, y;
} AlnMenuScreenScale;

/* The scales of the 16:9 screen for a width x height frame; 1 and 1 when the frame is not wider. */
AlnMenuScreenScale aln_menu_screen_scale(int width, int height);

/* Serves the widened pieces through the stream.dat overlay. 1 when registered, 0 when the frame is not wider than
 * 16:9, -1 on failure; `detail` says what happened. */
int aln_ultrawide_menu_screen_install(const char *app0, const char *build_key, int width, int height, char *detail,
                                      size_t detail_size);

#ifdef __cplusplus
}
#endif
