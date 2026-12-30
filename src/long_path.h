/* Paths past 260 characters on Windows, whatever its LongPathsEnabled setting says; the limits of the port's own. */
#pragma once

/* Bytes of the user and game folders that leave room for every name added below them. */
#define ALN_FOLDER_PATH_MAX 511

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdlib.h>

/* A missing file whose path is too long only without support for long ones. */
static inline int long_paths_work(void) {
    wchar_t missing[MAX_PATH+256];
    UINT length=GetSystemDirectoryW(missing,MAX_PATH);
    if (!length || length>=MAX_PATH) return 0;
    missing[length++]=L'\\';
    for (int i=0;i<250;++i) missing[length++]=L'a';
    missing[length]=0;
    return GetFileAttributesW(missing)==INVALID_FILE_ATTRIBUTES && GetLastError()==ERROR_FILE_NOT_FOUND;
}

/* IsLongPathAwareProcess in the PEB's bit field, which Windows sets from the manifest and the registry together. */
static inline unsigned char *long_path_flags(void) {
    typedef unsigned char *(NTAPI *CurrentPeb)(void);
    const HMODULE ntdll=GetModuleHandleW(L"ntdll.dll");
    const CurrentPeb current=ntdll ? (CurrentPeb)(void *)GetProcAddress(ntdll,"RtlGetCurrentPeb") : NULL;
    unsigned char *const peb=current ? current() : NULL;
    return peb ? peb+3 : NULL;
}
#define LONG_PATH_FLAG 0x80

/* For the whole process, before its first thread. 0: this Windows has only short paths (before 10 1703). */
static inline int long_paths_enable(void) {
    if (long_paths_work()) return 1;
    unsigned char *const flags=long_path_flags();
    if (!flags || (*flags & LONG_PATH_FLAG)) return 0;
    *flags|=LONG_PATH_FLAG;
    if (long_paths_work()) return 1;
    *flags&=(unsigned char)~LONG_PATH_FLAG;
    return 0;
}

/* For the wide system calls: the narrow ones stop at 260 characters in any case. NULL, or to free(). */
static inline wchar_t *long_path_wide(const char *path) {
    const int size=MultiByteToWideChar(CP_ACP,0,path,-1,NULL,0);
    wchar_t *const wide=size>0 ? (wchar_t *)malloc((size_t)size*sizeof(wchar_t)) : NULL;
    if (wide && MultiByteToWideChar(CP_ACP,0,path,-1,wide,size)==size) return wide;
    free(wide);
    SetLastError(size>0 ? ERROR_NOT_ENOUGH_MEMORY : ERROR_INVALID_NAME);
    return NULL;
}

static inline HANDLE long_path_open(const char *path, DWORD access, DWORD share, DWORD disposition, DWORD flags) {
    wchar_t *const wide=long_path_wide(path);
    if (!wide) return INVALID_HANDLE_VALUE;
    const HANDLE file=CreateFileW(wide,access,share,NULL,disposition,flags,NULL);
    const DWORD error=GetLastError();
    free(wide);
    SetLastError(error);
    return file;
}

static inline DWORD long_path_attributes(const char *path) {
    wchar_t *const wide=long_path_wide(path);
    if (!wide) return INVALID_FILE_ATTRIBUTES;
    const DWORD attributes=GetFileAttributesW(wide);
    const DWORD error=GetLastError();
    free(wide);
    SetLastError(error);
    return attributes;
}
#else
static inline int long_paths_enable(void) { return 1; }
#endif
