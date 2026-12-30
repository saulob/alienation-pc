/* The first lines of a session log. */
#pragma once
#include <stdio.h>
#include "aln_version.h"

static inline void aln_write_run_header(FILE *out, const char *stamp, const char *command, const char *log_path,
                                        const char *app0) {
    fprintf(out, "[run] %s\n[run] Alienation PC v" ALN_VERSION_STRING "\n[run] %s\n[run] log %s\n[run] prepared root %s\n",
            stamp, command, log_path, app0);
}
