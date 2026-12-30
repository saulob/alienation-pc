#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The scripts hold hundreds of routines more than once, byte for byte. A later copy becomes a jump to the first one, which
 * makes room for the port's own code in the block's fixed place in stream.dat. */
typedef struct {
    uint32_t at, same, length;
} ScriptCopy;

const ScriptCopy *script_copies(const char *build, size_t *count);
/* Shares every copy that is still the same as the first one; returns how many. 0 with the reason when `sdat` is not the
 * build's bytecode. `size` stays what it is. */
size_t script_copies_share(uint8_t *sdat, size_t size, const char *build, const char **why);

#ifdef __cplusplus
}
#endif
