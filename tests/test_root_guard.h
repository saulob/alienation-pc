#ifndef ALN_TEST_ROOT_GUARD_H
#define ALN_TEST_ROOT_GUARD_H
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif
#else
#include <unistd.h>
#endif
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static inline void guard_slashes(char *path) {
#ifdef _WIN32
    for (; *path; ++path)
        if (*path == '\\') *path = '/';
#else
    (void)path;
#endif
}
static inline int guard_same_prefix(const char *a, const char *b, size_t n) {
#ifdef _WIN32
    for (size_t i = 0; i < n; ++i)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return 1;
#else
    return !strncmp(a, b, n);
#endif
}
/* `path` is `dir` or below it. */
static inline int guard_within(const char *path, const char *dir) {
    const size_t n = strlen(dir);
    return n && strlen(path) >= n && guard_same_prefix(path, dir, n) &&
           (dir[n - 1] == '/' || path[n] == '/' || !path[n]);
}
static inline int guard_canonical(const char *path, char *out) {
#ifdef _WIN32
    HANDLE handle = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (handle == INVALID_HANDLE_VALUE) return 0;
    const DWORD length = GetFinalPathNameByHandleA(handle, out, PATH_MAX, FILE_NAME_NORMALIZED);
    CloseHandle(handle);
    if (!length || length >= PATH_MAX || strncmp(out, "\\\\?\\", 4)) return 0;
    memmove(out, out + 4, length - 3);
#else
    char *resolved = realpath(path, NULL);
    if (!resolved) return 0;
    const size_t length = strlen(resolved);
    if (length < PATH_MAX) memcpy(out, resolved, length + 1);
    free(resolved);
    if (length >= PATH_MAX) return 0;
#endif
    guard_slashes(out);
    const size_t n = strlen(out);
    if (n > 3 && out[n - 1] == '/') out[n - 1] = 0;
    return 1;
}
static inline int guard_is_link(const char *path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    struct stat st;
    return !lstat(path, &st) && S_ISLNK(st.st_mode);
#endif
}
static inline int guard_refuse(const char *why, const char *path) {
    printf("test root refused (%s): %s\n", why, path && *path ? path : "(empty)");
    return 0;
}
static inline int guard_validate_path(const char *root) {
    if (!root || !*root) return guard_refuse("empty", root);
    char given[PATH_MAX];
    if (strlen(root) >= sizeof(given)) return guard_refuse("too long", root);
    snprintf(given, sizeof(given), "%s", root);
    guard_slashes(given);
#ifdef _WIN32
    const int absolute = strlen(given) > 3 && isalpha((unsigned char)given[0]) &&
                         given[1] == ':' && given[2] == '/';
    char *parts = given + 3;
#else
    const int absolute = given[0] == '/';
    char *parts = given + 1;
#endif
    if (!absolute) return guard_refuse("not absolute", root);
    for (char *part = parts;;) {
        char *slash = strchr(part, '/');
        const size_t n = slash ? (size_t)(slash - part) : strlen(part);
        if (!n || (n == 1 && part[0] == '.') || (n == 2 && part[0] == '.' && part[1] == '.'))
            return guard_refuse("empty, '.' or '..' part", root);
        if ((n == 4 && guard_same_prefix(part, ".git", 4)) || (n == 7 && guard_same_prefix(part, ".claude", 7)))
            return guard_refuse(".git or .claude", root);
#ifdef _WIN32
        if (part[n - 1] == ' ' || part[n - 1] == '.' || memchr(part, ':', n))
            return guard_refuse("ambiguous Windows path part", root);
#endif
        if (slash) *slash = 0;
        if (guard_is_link(given)) return guard_refuse("a link or junction", root);
        if (!slash) break;
        *slash = '/';
        part = slash + 1;
    }
    return 1;
}

static inline int aln_test_root_safe(const char *root, const char *leaf, const char *temp_dir,
                                      const char *source_dir) {
    char canonical[PATH_MAX], temp[PATH_MAX], source[PATH_MAX], expected[PATH_MAX];
    if (!guard_validate_path(root) || !guard_canonical(root, canonical) ||
        !guard_canonical(temp_dir, temp) || !guard_canonical(source_dir, source))
        return 0;
    const int length = snprintf(expected, sizeof(expected), "%s/%s", temp, leaf);
    if (length < 0 || (size_t)length >= sizeof(expected) ||
        !guard_within(canonical, expected) || !guard_within(expected, canonical))
        return guard_refuse("outside the owned test directory", root);
    if (guard_within(source, canonical) || guard_within(canonical, source))
        return guard_refuse("overlaps the checkout", root);
    return 1;
}

typedef struct AlnTestTemp {
    char path[512];
    char parent[PATH_MAX];
} AlnTestTemp;

static inline int guard_temp_parent(char *out, size_t capacity, const char *parent) {
#ifdef _WIN32
    if (!parent) {
        const DWORD length = GetTempPathA((DWORD)capacity, out);
        return length && length < capacity;
    }
#else
    if (!parent) {
        parent = getenv("TMPDIR");
        if (!parent) parent = "/tmp";
    }
#endif
    const int length = snprintf(out, capacity, "%s", parent);
    return length > 0 && (size_t)length < capacity;
}

static inline int aln_test_temp_create_under(AlnTestTemp *temp, const char *prefix,
                                             const char *source_dir, const char *parent) {
    char requested[PATH_MAX], source[PATH_MAX];
    if (!guard_temp_parent(requested, sizeof(requested), parent)) return 0;
    guard_slashes(requested);
    const size_t size = strlen(requested);
    if (size > 3 && requested[size - 1] == '/') requested[size - 1] = 0;
    if (!guard_validate_path(requested) || !guard_canonical(requested, temp->parent) ||
        !guard_canonical(source_dir, source) || guard_within(temp->parent, source))
        return guard_refuse("unsafe temporary parent", requested);
    const int count = snprintf(temp->path, sizeof(temp->path), "%s/%s-XXXXXX", temp->parent, prefix);
    if (count < 0 || (size_t)count >= sizeof(temp->path)) return 0;
#ifdef _WIN32
    return !_mktemp_s(temp->path, sizeof(temp->path)) && !_mkdir(temp->path);
#else
    return mkdtemp(temp->path) != NULL;
#endif
}

static inline int aln_test_temp_create(AlnTestTemp *temp, const char *prefix, const char *source_dir) {
    return aln_test_temp_create_under(temp, prefix, source_dir, NULL);
}

static inline int guard_walk(const char *root, const char *path, int deleting) {
    char resolved[PATH_MAX];
    if (!guard_validate_path(path) || !guard_canonical(path, resolved) || !guard_within(resolved, root))
        return 0;
    struct stat st;
    if (stat(path, &st)) return 0;
    if (!S_ISDIR(st.st_mode))
        return S_ISREG(st.st_mode) && (!deleting || !remove(path));
    DIR *dir = opendir(path);
    if (!dir) return 0;
    int ok = 1;
    for (;;) {
        errno = 0;
        const struct dirent *entry = readdir(dir);
        if (!entry) { ok = !errno; break; }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        char child[PATH_MAX];
        const int count = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (count < 0 || (size_t)count >= sizeof(child) || !guard_walk(root, child, deleting)) {
            ok = 0;
            break;
        }
    }
    closedir(dir);
#ifdef _WIN32
    return ok && (!deleting || !_rmdir(path));
#else
    return ok && (!deleting || !rmdir(path));
#endif
}

static inline int aln_test_temp_remove(const AlnTestTemp *temp, const char *source_dir) {
    const char *leaf = strrchr(temp->path, '/');
    char root[PATH_MAX];
    return leaf && aln_test_root_safe(temp->path, leaf + 1, temp->parent, source_dir) &&
           guard_canonical(temp->path, root) && guard_walk(root, temp->path, 0) &&
           guard_walk(root, temp->path, 1);
}
#endif
