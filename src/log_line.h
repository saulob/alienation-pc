/* Whole-line writes to the run log, usable from C and C++.
 * stdout and stderr share the log file unbuffered, and the C runtime writes an unbuffered formatted line in several
 * pieces (on Windows one per character, or the last odd byte of an fwrite apart), which other threads' output tears.
 * One write to the stream's descriptor keeps each line whole. */
#ifndef ALN_LOG_LINE_H
#define ALN_LOG_LINE_H
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>

#include "interrupted.h"
#endif

/* Longer lines are cut to ALN_LOG_LINE_MAX - 1 bytes, newline included. */
#define ALN_LOG_LINE_MAX 2048

static inline void aln_log_write(FILE *stream, const char *data, size_t size) {
    fflush(stream);
#ifdef _WIN32
    const int fd = _fileno(stream);
#else
    const int fd = fileno(stream);
#endif
    if (fd < 0) return;
#ifndef _WIN32
    int interruptions = 0;
#endif
    while (size > 0) {
#ifdef _WIN32
        const int written = _write(fd, data, (unsigned)size);
#else
        const ssize_t written = write(fd, data, size);
        if (written < 0 && interrupted_again(&interruptions)) continue;
        interruptions = 0;
#endif
        if (written <= 0) return;
        data += written;
        size -= (size_t)written;
    }
}

static inline void aln_log_line(FILE *stream, const char *text) {
    char line[ALN_LOG_LINE_MAX];
    size_t size = strlen(text);
    if (size > sizeof(line) - 2) size = sizeof(line) - 2;
    memcpy(line, text, size);
    line[size] = '\n';
    aln_log_write(stream, line, size + 1);
}

static inline void aln_log_vlinef(FILE *stream, const char *format, va_list args) {
    char line[ALN_LOG_LINE_MAX];
    int size = vsnprintf(line, sizeof(line) - 1, format, args);
    if (size < 0) return;
    if ((size_t)size > sizeof(line) - 2) size = (int)sizeof(line) - 2;
    line[size] = '\n';
    aln_log_write(stream, line, (size_t)size + 1);
}

static inline void aln_log_linef(FILE *stream, const char *format, ...) __attribute__((format(printf, 2, 3)));
static inline void aln_log_linef(FILE *stream, const char *format, ...) {
    va_list args;
    va_start(args, format);
    aln_log_vlinef(stream, format, args);
    va_end(args);
}

#endif
