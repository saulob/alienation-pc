/* The numbers of aliens and hazards (health, damage, XP, timing) and the rooms of a battleship as the 1.06 update has them,
 * for the builds before it: files of stream.dat, each changed by rules on the build's own text. */
#ifndef ALN_BALANCE_TABLES_H
#define ALN_BALANCE_TABLES_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Reads, checks and packs the tables of `build_key`: 1 when they wait for aln_balance_install, 0 when the build has these
 * numbers itself, -1 when a table is not the known one (`detail` says why). Nothing is registered. */
int aln_balance_prepare(const char *app0, const char *build_key, char *detail, size_t detail_size);

/* Serves the prepared tables through the stream.dat overlay, all or none; 1 when they are in place. */
int aln_balance_install(void);

/* Installs what aln_balance_prepare returned `prepared` for beside corrected scripts, and only there; 0 when those would be
 * left with the released numbers. */
int aln_balance_follow(int prepared, int corrected);

#ifdef __cplusplus
}
#endif

#endif
