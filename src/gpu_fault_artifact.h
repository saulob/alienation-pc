#ifndef ALN_GPU_FAULT_ARTIFACT_H
#define ALN_GPU_FAULT_ARTIFACT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ALN_GPU_FAULT_MAX_BYTES (1024u * 1024u)

/* The artifact path for a session log: <stem>.gpufault.bin, then <stem>_N.gpufault.bin
 * when that name exists. attempt is 1-based. */
int aln_gpu_fault_artifact_path(char *out, size_t size, const char *log_path, int attempt);

/* Writes up to ALN_GPU_FAULT_MAX_BYTES beside the log, never replacing an existing file.
 * Returns 1 and the path and byte count written, or 0 when there is nothing to save or the
 * file could not be written (a partial file is removed). */
int aln_gpu_fault_artifact_write(const char *log_path, const void *data, size_t size,
                                 char *out, size_t out_size, size_t *saved);

#ifdef __cplusplus
}
#endif

#endif
