/* A test root is deleted and recreated: only a dedicated folder strictly inside the build tree is accepted, never the
 * repository, its parents, .git or .claude, a link, or a path with empty, '.' or '..' parts. */
#ifndef ALN_TEST_ROOT_GUARD_H
#define ALN_TEST_ROOT_GUARD_H
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif
#endif
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static void guard_slashes(char *path) {
    for (; *path; ++path)
        if (*path == '\\') *path = '/';
}
static int guard_same_prefix(const char *a, const char *b, size_t n) {
#ifdef _WIN32
    for (size_t i = 0; i < n; ++i)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return 1;
#else
    return !strncmp(a, b, n);
#endif
}
/* `path` is `dir` or below it. */
static int guard_within(const char *path, const char *dir) {
    const size_t n = strlen(dir);
    return strlen(path) >= n && guard_same_prefix(path, dir, n) && (path[n] == '/' || !path[n]);
}
static int guard_canonical(const char *path, char *out) {
#ifdef _WIN32
    if (!_fullpath(out, path, PATH_MAX)) return 0;
#else
    if (!realpath(path, out)) return 0;
#endif
    guard_slashes(out);
    const size_t n = strlen(out);
    if (n > 1 && out[n - 1] == '/') out[n - 1] = 0;
    return 1;
}
static int guard_is_link(const char *path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    struct stat st;
    return !lstat(path, &st) && S_ISLNK(st.st_mode);
#endif
}
static int guard_refuse(const char *why, const char *path) {
    printf("test root refused (%s): %s\n", why, path && *path ? path : "(empty)");
    return 0;
}
static int aln_test_root_safe(const char *root, const char *leaf, const char *build_dir, const char *source_dir) {
    if (!root || !*root) return guard_refuse("empty", root);
    char given[PATH_MAX];
    if (strlen(root) >= sizeof(given)) return guard_refuse("too long", root);
    snprintf(given, sizeof(given), "%s", root);
    guard_slashes(given);
#ifdef _WIN32
    const int absolute = isalpha((unsigned char)given[0]) && given[1] == ':' && given[2] == '/';
    char *parts = given + 3;
#else
    const int absolute = given[0] == '/';
    char *parts = given + 1;
#endif
    if (!absolute) return guard_refuse("not absolute", root);
    char *last = parts;
    for (char *part = parts;;) {
        char *slash = strchr(part, '/');
        const size_t n = slash ? (size_t)(slash - part) : strlen(part);
        if (!n || (n == 1 && part[0] == '.') || (n == 2 && part[0] == '.' && part[1] == '.'))
            return guard_refuse("empty, '.' or '..' part", root);
        if ((n == 4 && guard_same_prefix(part, ".git", 4)) || (n == 7 && guard_same_prefix(part, ".claude", 7)))
            return guard_refuse(".git or .claude", root);
        last = part;
        if (!slash) break;
        part = slash + 1;
    }
    if (strcmp(last, leaf)) return guard_refuse("not the test's own folder name", root);
    char parent[PATH_MAX], canonical_parent[PATH_MAX], canonical[PATH_MAX + 64], build[PATH_MAX], source[PATH_MAX];
    snprintf(parent, sizeof(parent), "%.*s", (int)(last - given - 1), given);
    if (!guard_canonical(parent, canonical_parent)) return guard_refuse("parent folder missing", root);
    snprintf(canonical, sizeof(canonical), "%s/%s", canonical_parent, leaf);
    if (!guard_canonical(build_dir, build) || !guard_canonical(source_dir, source))
        return guard_refuse("build or source folder missing", root);
    if (!guard_within(canonical, build) || !strcmp(canonical, build)) return guard_refuse("outside the build folder", root);
    if (guard_within(source, canonical)) return guard_refuse("the repository or a parent of it", root);
    if (guard_is_link(given)) return guard_refuse("a link or junction", root);
    return 1;
}
#endif
