/* The XP of a League row stays in its place. The rows of CUSA00062 1.06 and CUSA04430 shrink the name and the XP to their
 * boxes when they are made, but no build does it again while the XP counts up after a mission, and the rows of CUSA00062
 * 1.00 never do. The patch runs the game's own fitting routine there. A text that fits keeps its size. */
#ifndef ALN_LEAGUE_ROW_SCRIPT_H
#define ALN_LEAGUE_ROW_SCRIPT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The width of Menu_League/Item_Score in 1.06 and CUSA04430; the box of 1.00 is 0.03 wider and reaches into Item_Name. */
#define LEAGUE_ROW_XP_WIDTH 0.3875f

typedef struct {
    const char *build;
    uint32_t code_base, code_size;
    uint32_t count, fit;           /* from the code base: the counting row's set_text; the routine that fits a text to its box */
    uint32_t new_name, new_score;  /* where 1.00 makes the two boxes; 0 where the game fits them */
    const char *count_code, *fit_code, *name_code, *score_code; /* the code there */
} LeagueRowBuild;

const LeagueRowBuild *league_row_script_build(const char *build);

/* Bytes the patch appends at most. */
size_t league_row_script_extra(void);

/* Patches the decompressed block (`size` bytes, already patched by others) and appends the new code; `capacity` must hold
 * size + league_row_script_extra(). Returns the new size, or 0 with *why set and nothing written. */
size_t league_row_script_patch(uint8_t *sdat, size_t size, size_t capacity, const char *build, const char **why);

#ifdef __cplusplus
}
#endif

#endif
