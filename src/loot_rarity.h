/* How rare a piece of gear is: CUSA00062 1.00 and CUSA04430 have chances for three difficulties and use the last for any above.
 * 1.06 has six; its block of the archive is larger, so the added chances are given where the game picks one. */
#ifndef ALN_LOOT_RARITY_H
#define ALN_LOOT_RARITY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LOOT_RARITIES 6

/* The chances of 1.06 for one of the difficulties 3 to 5, the last of them for any above; NULL below 3. */
const float *loot_rarity_chances(int32_t group, int32_t kind, int32_t difficulty);

/* 0 for a build that does not need the hook. */
size_t loot_rarity_stub_bytes(const char *build);

/* 1 when installed; 0 when the build does not need it (1.06, `*why` empty) or its code differs. */
int loot_rarity_install(uint8_t *image, uint64_t size, const char *build, uint8_t *stubs, size_t stubs_size, const char **why);

#ifdef __cplusplus
}
#endif

#endif
