/* What the scripts of CUSA00062 1.00 and CUSA04430 lack of those of CUSA00062 1.06. Their leagues are switched off by one
 * setting, and 1.00 also misses two steps on the way out of the League screen; some official fixes are single values. Their missions
 * have three difficulty levels, and 1.06 has six. 1.00 has no counters on its status page and makes no squads on the BATTLES
 * screen. Each group goes in, or stays out, by itself. 1.06 itself only learns that their heroes go past level 250. */
#ifndef ALN_BUILD_PARITY_SCRIPT_H
#define ALN_BUILD_PARITY_SCRIPT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { PARITY_LEAGUES, PARITY_OFFICIAL_FIXES, PARITY_DIFFICULTIES, PARITY_STATUS, PARITY_SQUADS, PARITY_GROUPS } ParityGroup;

/* One change of a build's code. `after` replaces `before`; with `appended`, a jump to that new code replaces its start. */
typedef struct {
    const char *name;
    uint32_t at; /* from the code base; the tables of the state machines come after the code */
    const char *before, *after, *appended;
} ParityEdit;

/* The changes of a build; none, with *count 0, where the build has them itself or is not supported. */
const ParityEdit *build_parity_script_edits(const char *build, ParityGroup group, size_t *count);

/* Whether the build lacks what the group brings. */
int build_parity_wants(const char *build, ParityGroup group);

/* Bytes one group appends at most. */
size_t build_parity_script_extra(void);

/* Applies a whole group to the decompressed block (`size` bytes, already patched by others); `capacity` must hold
 * size + build_parity_script_extra(). Returns the new size, `size` itself where the build needs nothing, or 0 with *why set
 * and nothing written. */
size_t build_parity_script_patch(uint8_t *sdat, size_t size, size_t capacity, const char *build, ParityGroup group, const char **why);

/* The native that is an instruction of the interpreter, or NULL; and the instruction of a block's native, or 0. Outside the
 * declared code only the instruction works. */
const char *build_parity_numbered_native(uint8_t instruction);
uint8_t build_parity_native_instruction(const uint8_t *sdat, size_t size, uint32_t native);

#ifdef __cplusplus
}
#endif

#endif
