/* The Stated custom-value destroy path dereferences the hash lookup result without checking the map end sentinel.
 * A destroy event for a value that is already gone then reads uninitialized sentinel memory as an object pointer. */
#ifndef ALN_CUSTOM_VALUE_GUARD_H
#define ALN_CUSTOM_VALUE_GUARD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ALN_CUSTOM_VALUE_EVENT_KEEP = 0,
    ALN_CUSTOM_VALUE_EVENT_SKIP = 1, /* already absent: the destroy is a no-op */
} AlnCustomValueEventAction;

/* `event` is the custom-value command (2 is destroy), `node` the hash lookup result and `end` the map's end sentinel.
 * The safe getter in the same class treats `node == end` as "no such key"; a destroy has to do the same. */
AlnCustomValueEventAction aln_custom_value_event_action(uint32_t event, uint64_t node, uint64_t end);

size_t aln_custom_value_guard_stub_bytes(void);

/* Installs the guard on a supported build; 0 when the build or the instruction fingerprint differs. */
int aln_custom_value_guard_install(uint8_t *image, uint64_t size, const char *build, uint8_t *stubs, size_t stubs_size);

#ifdef __cplusplus
}
#endif

#endif
