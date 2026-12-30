/* EUR 1.00 calls the nine leagues "TIER0" to "TIER8", in every language by a number, and it and CUSA04430 have no name for
 * the difficulty levels above the third. These are the names of 1.06. EUR 1.00 also gets the port's own words for taking out
 * a core and for making a squad. */
#ifndef ALN_LEAGUE_NAMES_H
#define ALN_LEAGUE_NAMES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ALN_LEAGUE_NAMES 18u

/* One localization block of stream.dat, identified as in AlnTextFix, and its names: nine leagues,
 * then nine divisions, or none where the build has them, and difficulty levels four to six. */
typedef struct {
    const char *build;
    uint64_t block;
    uint32_t zsize, dsize, units, crc;
    const char *text[ALN_LEAGUE_NAMES];
    const char *expert, *master, *legend; /* difficulty levels, not the divisions of the same rank */
    const char *remove_core;              /* this and the next are NULL where the build has them */
    const char *make_squad;
    const char *professional; /* level two where the build's own text means "normal"; else NULL */
} AlnLeagueNames;

/* The blocks of a build, one for each language; none, with *count 0, where the build has all names itself. */
const AlnLeagueNames *aln_league_names(const char *build, size_t *count);

/* Writes the names into an inflated block of `size` bytes; the new size, or 0 when a text is missing or lacks room. */
size_t aln_league_names_apply(uint8_t *data, size_t size, size_t capacity, const AlnLeagueNames *names);

#ifdef __cplusplus
}
#endif

#endif
