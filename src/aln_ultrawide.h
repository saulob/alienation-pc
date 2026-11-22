/* True Ultrawide geometry. The game's HUD camera spans [-aspect, aspect] x [-1, 1] of the render target, while the menus'
 * full-width boxes and the videos placed in them span the retail ±1.78. */
#ifndef ALN_ULTRAWIDE_H
#define ALN_ULTRAWIDE_H

#include <math.h>

#define ALN_ULTRAWIDE_RETAIL_HALF_WIDTH 1.78
/* Half width, in HUD units, the in-game pause and screen-change covers are widened to; the widest launcher shape (32:9)
 * needs 3.56. */
#define ALN_ULTRAWIDE_COVER_HALF_WIDTH 4
/* Above 16:9 by more than the launcher's 8-pixel width rounding (856x480 is 1.783). */
#define ALN_ULTRAWIDE_MIN_ASPECT 1.79

static inline double aln_ultrawide_aspect(int width, int height) {
    return width > 0 && height > 0 ? (double)width / (double)height : 0.0;
}

static inline int aln_ultrawide_active(int width, int height) {
    return aln_ultrawide_aspect(width, height) > ALN_ULTRAWIDE_MIN_ASPECT;
}

/* The HUD half width a full-width box needs, rounded up to the layout's two decimals; 0 when nothing is wider. */
static inline double aln_ultrawide_box_half_width(int width, int height) {
    if (!aln_ultrawide_active(width, height)) return 0.0;
    return ceil(aln_ultrawide_aspect(width, height) * 100.0 - 1e-9) / 100.0;
}

/* tan(fov / 2) factor that keeps the engine's 16:9 vertical projection, m11 = sqrt(1 + aspect) / tan(fov / 2); 1 when the
 * frame is not wider. */
static inline double aln_ultrawide_fov_multiplier(int width, int height) {
    if (!aln_ultrawide_active(width, height)) return 1.0;
    return sqrt((1.0 + aln_ultrawide_aspect(width, height)) / (1.0 + 16.0 / 9.0));
}

/* Half the width, in texture coordinates of the whole frame, of the centred 16:9 video; 0.5 covers everything. */
static inline float aln_ultrawide_video_half_extent(int width, int height) {
    if (!aln_ultrawide_active(width, height)) return 0.5f;
    return (float)(ALN_ULTRAWIDE_RETAIL_HALF_WIDTH / (2.0 * aln_ultrawide_aspect(width, height)));
}

#endif
