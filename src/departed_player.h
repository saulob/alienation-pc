/* CUSA00062 1.00 and CUSA04430 keep the entries of a player who left in the replication's list of remote objects; 1.06
 * takes them out at the end of the same function. The list, its entries and that function are the same in all three. */
#ifndef ALN_DEPARTED_PLAYER_H
#define ALN_DEPARTED_PLAYER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DEPARTED_ENTRY_BYTES 0x38u

/* The game's std::vector of entries; each begins with the object's id. */
typedef struct {
    uint8_t *begin, *end, *room;
} DepartedList;

/* Takes out every entry of `player`, the others in their order. Returns how many went. */
size_t departed_player_clear(DepartedList *list, int32_t player);

/* 0 for a build that does not need the hook. */
size_t departed_player_stub_bytes(const char *build);

/* 1 when installed; 0 when the build does not need it (1.06, `*why` empty) or its code differs. */
int departed_player_install(uint8_t *image, uint64_t size, const char *build, uint8_t *stubs, size_t stubs_size, const char **why);

#ifdef __cplusplus
}
#endif

#endif
