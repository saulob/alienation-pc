#include "gpu_fault_artifact.h"

#include "disk_sync.h"
#include "interrupted.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

static int OpenExclusive(const char *path) {
#ifdef _WIN32
    return _open(path, _O_BINARY | _O_CREAT | _O_EXCL | _O_WRONLY, _S_IREAD | _S_IWRITE);
#else
    return open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
#endif
}

static int WriteAll(int fd, const unsigned char *data, size_t size) {
    int interruptions = 0;
    while (size != 0) {
#ifdef _WIN32
        const int written = _write(fd, data, (unsigned)size);
#else
        const ssize_t written = write(fd, data, size);
#endif
        if (written < 0 && interrupted_again(&interruptions)) {
            continue;
        }
        if (written <= 0) {
            return 0;
        }
        interruptions = 0;
        data += written;
        size -= (size_t)written;
    }
    return 1;
}

static int Sync(int fd) {
    return disk_sync(fd) == 0;
}

static void Close(int fd) {
#ifdef _WIN32
    _close(fd);
#else
    close(fd);
#endif
}

static void Remove(const char *path) {
#ifdef _WIN32
    _unlink(path);
#else
    unlink(path);
#endif
}

static int Exists(const char *path) {
#ifdef _WIN32
    return _access(path, 0) == 0;
#else
    return access(path, F_OK) == 0;
#endif
}

int aln_gpu_fault_artifact_path(char *out, size_t size, const char *log_path, int attempt) {
    if (!out || size == 0 || !log_path || !log_path[0] || attempt < 1) {
        return 0;
    }
    const char *slash = strrchr(log_path, '/');
    const char *backslash = strrchr(log_path, '\\');
    const char *separator = slash > backslash ? slash : backslash;
    const char *dot = strrchr(log_path, '.');
    if (!dot || (separator && dot < separator)) {
        return 0;
    }
    const int stem = (int)(dot - log_path);
    const int written = attempt > 1
                            ? snprintf(out, size, "%.*s_%d.gpufault.bin", stem, log_path, attempt)
                            : snprintf(out, size, "%.*s.gpufault.bin", stem, log_path);
    return written > 0 && (size_t)written < size;
}

int aln_gpu_fault_artifact_write(const char *log_path, const void *data, size_t size, char *out,
                                 size_t out_size, size_t *saved) {
    if (saved) {
        *saved = 0;
    }
    if (!log_path || !data || size == 0 || !out || out_size == 0) {
        return 0;
    }
    const size_t limit = size < ALN_GPU_FAULT_MAX_BYTES ? size : ALN_GPU_FAULT_MAX_BYTES;
    char path[4300];
    int attempt;
    for (attempt = 1; attempt <= 20; ++attempt) {
        int fd, ok;
        if (!aln_gpu_fault_artifact_path(path, sizeof(path), log_path, attempt)) {
            return 0;
        }
        if (Exists(path)) {
            continue;
        }
        fd = OpenExclusive(path);
        if (fd < 0) {
            if (errno == EEXIST) {
                continue;
            }
            return 0;
        }
        ok = WriteAll(fd, (const unsigned char *)data, limit) && Sync(fd);
        Close(fd);
        if (!ok) {
            Remove(path);
            return 0;
        }
        const int written = snprintf(out, out_size, "%s", path);
        if (written < 0 || (size_t)written >= out_size) {
            Remove(path);
            return 0;
        }
        if (saved) {
            *saved = limit;
        }
        return 1;
    }
    return 0;
}
