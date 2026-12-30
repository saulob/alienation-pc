/* A lock between processes, held on a file of its own: the system gives it back when its process ends. */
#pragma once
#include <errno.h>
#include <stdint.h>

#include "interrupted.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "long_path.h"
typedef HANDLE FileLock;
#define NO_FILE_LOCK INVALID_HANDLE_VALUE
#else
#include <fcntl.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>
typedef int FileLock;
#define NO_FILE_LOCK (-1)
#endif

static inline uint64_t file_lock_clock_ms(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
#endif
}

/* Held; another one has it; or the place takes no lock at all, with the reason in errno: waiting would not change that, and
 * nobody may write as if alone. */
enum { FILE_LOCK_HELD, FILE_LOCK_BUSY, FILE_LOCK_NONE };

static inline int file_lock_try(const char *path, FileLock *held) {
#ifdef _WIN32
    *held=long_path_open(path,GENERIC_WRITE,0,OPEN_ALWAYS,FILE_FLAG_DELETE_ON_CLOSE);
    if (*held!=INVALID_HANDLE_VALUE) return FILE_LOCK_HELD;
    const DWORD e=GetLastError();
    if (e==ERROR_SHARING_VIOLATION) return FILE_LOCK_BUSY;
    if (e==ERROR_ACCESS_DENIED) {
        const DWORD attributes=long_path_attributes(path);
        if (attributes==INVALID_FILE_ATTRIBUTES ? GetLastError()!=ERROR_FILE_NOT_FOUND /* on its way out */
                                                : !(attributes & (FILE_ATTRIBUTE_READONLY|FILE_ATTRIBUTE_DIRECTORY))) return FILE_LOCK_BUSY;
    }
    errno=e==ERROR_DISK_FULL || e==ERROR_HANDLE_DISK_FULL ? ENOSPC : e==ERROR_WRITE_PROTECT ? EROFS :
          e==ERROR_PATH_NOT_FOUND || e==ERROR_FILE_NOT_FOUND ? ENOENT : EACCES;
    return FILE_LOCK_NONE;
#else
    *held=open(path,O_RDWR|O_CREAT|O_CLOEXEC,0644);
    if (*held<0) {
        const int refused=errno;
        if (refused==EACCES || refused==EROFS || refused==EPERM) *held=open(path,O_RDONLY|O_CLOEXEC); /* another user made it */
        errno=refused;
        if (*held<0) return FILE_LOCK_NONE;
    }
    int failed, interruptions=0;
    while ((failed=flock(*held,LOCK_EX|LOCK_NB)) && interrupted_again(&interruptions)) {}
#ifdef F_OFD_SETLK
    if (failed && (errno==EINVAL || errno==ENOSYS || errno==EOPNOTSUPP)) { /* a file system that has only the other kind */
        struct flock whole;
        whole.l_type=F_WRLCK;
        whole.l_whence=SEEK_SET;
        whole.l_start=0;
        whole.l_len=0;
        whole.l_pid=0;
        failed=fcntl(*held,F_OFD_SETLK,&whole);
        if (failed && errno==EACCES) errno=EWOULDBLOCK;
    }
#endif
    if (!failed) return FILE_LOCK_HELD;
    const int error=errno;
    close(*held);
    *held=NO_FILE_LOCK;
    errno=error;
    return error==EWOULDBLOCK || error==EINTR ? FILE_LOCK_BUSY : FILE_LOCK_NONE;
#endif
}

/* Busy: another one still has it after `wait_ms`. */
static inline int file_lock_take(const char *path, uint32_t wait_ms, FileLock *held) {
    const uint64_t start=file_lock_clock_ms();
    int taken;
    while ((taken=file_lock_try(path,held))==FILE_LOCK_BUSY) {
        if (file_lock_clock_ms()-start>=wait_ms) return taken;
#ifdef _WIN32
        Sleep(10);
#else
        usleep(10000);
#endif
    }
    return taken;
}

static inline void file_lock_release(FileLock *held) {
    if (*held==NO_FILE_LOCK) return;
#ifdef _WIN32
    CloseHandle(*held);
#else
    close(*held);
#endif
    *held=NO_FILE_LOCK;
}
