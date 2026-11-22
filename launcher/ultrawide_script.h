/* True Ultrawide: the game places its videos (title, splash, intro, loading, cutscene) and the world map art (Rankings,
 * and the one helper Battles and Select Mission call with "menu_backdrop_map") in Menu_Main's Background layout box, the
 * same box as the menu backdrop. Before the backdrop is widened, the videos are pointed at Menu_Title's box and the map
 * art at Menu_Country_Ranking's; both keep the retail geometry, so neither is stretched.
 *
 * The pause dimmer and the game and menu covers that fade the in-game screens in and out are black HUD
 * boxes spanning x in [-2, 2] of a camera that spans [-aspect, aspect]; beyond 2.0 their outer strips stay uncovered, so
 * the two x operands of each are widened. */
#ifndef ALN_ULTRAWIDE_SCRIPT_H
#define ALN_ULTRAWIDE_SCRIPT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t offset;    /* of the `08 "Menu_Main"` push, from the code base */
    uint8_t before;     /* bytes of `window` before it */
    const char *window; /* hex, unique in the build's code */
} UltrawideVideoSite;

typedef struct {
    uint32_t offset;    /* from the code base, of the window */
    const char *window; /* hex: 6 bytes, the cover's vec3 and vec2 pushes, then the bytes after; unique in the build's code */
} UltrawideCoverSite;

enum { ULTRAWIDE_VIDEO_SITES = 4, ULTRAWIDE_PAGE_SITES = ULTRAWIDE_VIDEO_SITES + 2, ULTRAWIDE_COVER_SITES = 10 };
/* In a cover window: the operand of the `06` that pushes the vec3's x, and the one that pushes the vec2's x. */
enum { ULTRAWIDE_COVER_LEFT = 7, ULTRAWIDE_COVER_RIGHT = 19 };

typedef struct {
    const char *build;
    uint32_t code_base, code_size;  /* bytecode header words 5 and 6 */
    uint16_t menu_main, menu_title, country_ranking; /* constants "Menu_Main", "Menu_Title", "Menu_Country_Ranking" */
    UltrawideVideoSite sites[ULTRAWIDE_PAGE_SITES];                 /* the videos, the Rankings map, the Battles and Select Mission map */
    UltrawideCoverSite covers[ULTRAWIDE_COVER_SITES];               /* the pause dimmer, then the game and menu covers */
} UltrawideScriptBuild;

const UltrawideScriptBuild *ultrawide_script_build(const char *build);

/* Checks every cover of the build in the inflated bytecode, then widens them; nothing
 * is written unless all verify. 1 on success, 0 with `why` set. */
int ultrawide_script_patch(uint8_t *bytecode, size_t size, const char *build, const char **why);

#ifdef __cplusplus
}
#endif

#endif
