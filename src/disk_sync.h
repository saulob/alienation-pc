/* Flushing a file or folder to its disk, in C and C++: one reading of what the system answers. */
#pragma once
#include <errno.h>

#include "interrupted.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

typedef int (*DiskSyncCall)(int fd);

/* 0, or -1 with errno. _commit would call every failure EBADF. */
static inline int disk_sync_call(int fd) {
#ifdef _WIN32
    const HANDLE file=(HANDLE)_get_osfhandle(fd);
    if (file==INVALID_HANDLE_VALUE) { errno=EBADF; return -1; }
    if (FlushFileBuffers(file)) return 0;
    switch (GetLastError()) {
    case ERROR_INVALID_FUNCTION: case ERROR_NOT_SUPPORTED: case ERROR_CALL_NOT_IMPLEMENTED: errno=ENOTSUP; break;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: errno=ENOSPC; break;
    case ERROR_WRITE_PROTECT: errno=EROFS; break;
    case ERROR_ACCESS_DENIED: errno=EACCES; break;
    case ERROR_INVALID_HANDLE: errno=EBADF; break;
    default: errno=EIO; break;
    }
    return -1;
#else
    return fsync(fd);
#endif
}

/* The file system has no such operation: nothing written was lost. */
static inline int disk_sync_unsupported(int error) {
#if EOPNOTSUPP != ENOTSUP
    if (error==EOPNOTSUPP) return 1;
#endif
    return error==EINVAL || error==ENOSYS || error==ENOTSUP;
}

/* 0 when the disk has it or its file system cannot say; -1 with errno when the write itself failed. */
static inline int disk_sync_with(DiskSyncCall call, int fd) {
    int failed, interruptions=0;
    while ((failed=call(fd)) && interrupted_again(&interruptions)) {}
    return failed && !disk_sync_unsupported(errno) ? -1 : 0;
}
static inline int disk_sync(int fd) { return disk_sync_with(disk_sync_call,fd); }
