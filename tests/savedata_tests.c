/* Save data on host folders: a writable mount is committed only at unmount, interrupted commits recover, and two
 * profiles (user folders) never see each other's saves. */
#include "runtime.h"
#include "test_root_guard.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#define make_dir(path) _mkdir(path)
#else
#include <ftw.h>
#define make_dir(path) mkdir(path, 0777)
#endif

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

static _Thread_local const char *wait_point;
void runtime_thread_note_wait(const char *point, uintptr_t object) { (void)object; wait_point = point; }
static int32_t error_slot;
int32_t *runtime_errno(void) { return &error_slot; }
int32_t runtime_guest_errno(int host_errno) { return host_errno; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(table[i].name, nid)) return (uintptr_t)table[i].function;
    return 0;
}

#define ERR_PARAMETER ((int32_t)0x809F0000)
#define ERR_EXISTS ((int32_t)0x809F0007)
#define ERR_NOT_FOUND ((int32_t)0x809F0008)
#define ERR_INTERNAL ((int32_t)0x809F000B)
#define ERR_BAD_MOUNTED ((int32_t)0x809F000D)
#define MODE_RDONLY 1
#define MODE_RDWR 2
#define MODE_CREATE 4
#define GUEST_WRONLY 1
#define GUEST_CREAT 0x200
#define GUEST_TRUNC 0x400

typedef struct { char data[10]; char pad[6]; } TitleId;
typedef struct { char data[32]; } DirName;
typedef struct { char data[16]; } MountPoint;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; const void *fingerprint;
                 uint64_t blocks; uint32_t mode; uint8_t reserved[32]; } Mount1;
typedef struct { int32_t user; int32_t pad; const DirName *dir; uint64_t blocks; uint32_t mode;
                 uint8_t reserved[32]; int32_t pad2; } Mount2;
typedef struct { MountPoint point; uint64_t required_blocks; uint32_t unused, status; uint8_t reserved[28]; int32_t pad; } MountResult;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; uint32_t unused;
                 uint8_t reserved[32]; int32_t pad2; } Delete;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; uint32_t key, order;
                 uint8_t reserved[32]; } SearchCond;
typedef struct { uint32_t hits; int32_t pad; DirName *names; uint32_t names_capacity, set_count;
                 void *params; void *infos; uint8_t reserved[12]; int32_t pad2; } SearchResult;
_Static_assert(sizeof(Mount1) == 80 && sizeof(Mount2) == 64 && sizeof(MountResult) == 64, "save data mount layouts");
_Static_assert(sizeof(SearchCond) == 64 && sizeof(SearchResult) == 56, "dir name search layouts");

typedef int32_t (ABI *InitFn)(const void *);
typedef int32_t (ABI *MountFn)(const Mount1 *, MountResult *);
typedef int32_t (ABI *Mount2Fn)(const Mount2 *, MountResult *);
typedef int32_t (ABI *UmountFn)(const MountPoint *);
typedef int32_t (ABI *SetParamFn)(const MountPoint *, uint32_t, const void *, uint64_t);
typedef int32_t (ABI *DeleteFn)(const Delete *);
typedef int32_t (ABI *SearchFn)(const SearchCond *, SearchResult *);
static MountFn save_mount;
static Mount2Fn save_mount2;
static UmountFn save_umount;
static SetParamFn save_set_param;
static DeleteFn save_delete;
static SearchFn save_search;

static AlnTestTemp fixture;
static char root[512], user_a[600], user_b[600];

static int exists(const char *path) { struct stat st; return !stat(path, &st); }
static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(text, 1, strlen(text), f); fclose(f); }
}
static void read_text(const char *path, char *out, size_t size) {
    out[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t n = fread(out, 1, size - 1, f);
    out[n] = 0;
    fclose(f);
}
static void use_profile(const char *user) {
    runtime_file_configure(root, user);
    runtime_savedata_configure("CUSA00062");
}
static void save_path(const char *user, const char *leaf, char *out, size_t size) {
    snprintf(out, size, "%s/savedata/1/CUSA00062/%s", user, leaf);
}
static int32_t mount_save(const char *name, uint32_t mode, MountResult *result) {
    DirName dir; memset(&dir, 0, sizeof(dir)); snprintf(dir.data, sizeof(dir.data), "%s", name);
    Mount1 m; memset(&m, 0, sizeof(m));
    m.user = 1; m.dir = &dir; m.blocks = 1024; m.mode = mode;
    memset(result, 0, sizeof(*result));
    return save_mount(&m, result);
}
static void guest_write(const char *point, const char *text) {
    char guest[64]; snprintf(guest, sizeof(guest), "%s/savedata.dat", point);
    const int64_t fd = runtime_file_open(guest, GUEST_WRONLY | GUEST_CREAT | GUEST_TRUNC, 0644);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(runtime_file_write((int)fd, text, strlen(text)) == (int64_t)strlen(text));
    runtime_file_close((int)fd);
}
static void guest_read(const char *point, char *out, size_t size) {
    char guest[64]; snprintf(guest, sizeof(guest), "%s/savedata.dat", point);
    out[0] = 0;
    const int64_t fd = runtime_file_open(guest, 0, 0);
    if (fd < 0) return;
    const int64_t n = runtime_file_read((int)fd, out, size - 1);
    out[n > 0 ? n : 0] = 0;
    runtime_file_close((int)fd);
}
static int no_leftovers_of(const char *user, const char *name) {
    char path[700];
    const char *suffixes[] = {".aln-work", ".in-use.aln-work", ".aln-old", ".aln-commit"};
    for (int i = 0; i < 4; ++i) {
        char leaf[64]; snprintf(leaf, sizeof(leaf), "%s%s", name, suffixes[i]);
        save_path(user, leaf, path, sizeof(path));
        if (exists(path)) return 0;
    }
    return 1;
}
static int no_leftovers(const char *user) { return no_leftovers_of(user, "savedata"); }

static void test_create_commit_overwrite(void) {
    char data[700], text[64];
    MountResult r;
    use_profile(user_a);
    save_path(user_a, "savedata/savedata.dat", data, sizeof(data));
    CHECK(mount_save("savedata", MODE_RDWR, &r) == ERR_NOT_FOUND);
    CHECK(mount_save("savedata", MODE_RDWR | MODE_CREATE, &r) == 0 && r.status == 1);
    guest_write(r.point.data, "first");
    CHECK(!exists(data));                       /* nothing is visible before the unmount commits */
    CHECK(save_set_param(&r.point, 1, "ALIENATION", 10) == 0);
    CHECK(save_umount(&r.point) == 0);
    read_text(data, text, sizeof(text));
    CHECK(!strcmp(text, "first"));
    CHECK(no_leftovers(user_a));

    unsigned char param[RUNTIME_SAVE_PARAM_SIZE];
    CHECK(runtime_savedata_param(1, "savedata", param) == 0 && !strcmp((const char *)param, "ALIENATION"));
    char temp[700]; save_path(user_a, "savedata.sce_sys/param.bin.aln-tmp", temp, sizeof(temp));
    CHECK(!exists(temp));

    CHECK(mount_save("savedata", MODE_RDWR | MODE_CREATE, &r) == ERR_EXISTS);
    CHECK(mount_save("savedata", MODE_RDWR, &r) == 0 && r.status == 0);
    MountResult again;
    CHECK(mount_save("savedata", MODE_RDONLY, &again) == ERR_BAD_MOUNTED);
    guest_read(r.point.data, text, sizeof(text));
    CHECK(!strcmp(text, "first"));
    guest_write(r.point.data, "second");
    guest_read(r.point.data, text, sizeof(text));
    CHECK(!strcmp(text, "second"));
    read_text(data, text, sizeof(text));
    CHECK(!strcmp(text, "first"));              /* the committed save is untouched while mounted */
    CHECK(save_umount(&r.point) == 0);
    read_text(data, text, sizeof(text));
    CHECK(!strcmp(text, "second"));
    CHECK(save_umount(&r.point) == ERR_NOT_FOUND);

    CHECK(mount_save("savedata", MODE_RDONLY, &r) == 0);
    guest_read(r.point.data, text, sizeof(text));
    CHECK(!strcmp(text, "second"));
    CHECK(save_umount(&r.point) == 0 && no_leftovers(user_a));
}

/* On-disk states a stopped process can leave behind, as the next mount finds them. */
static void test_recovery(void) {
    char host[700], work[700], old[700], marker[700], file[700], inner[760], text[64];
    MountResult r;
    use_profile(user_a);
    save_path(user_a, "savedata", host, sizeof(host));
    save_path(user_a, "savedata.aln-work", work, sizeof(work));
    save_path(user_a, "savedata.aln-old", old, sizeof(old));
    save_path(user_a, "savedata.aln-commit", marker, sizeof(marker));
    save_path(user_a, "savedata/savedata.dat", file, sizeof(file));

    /* Stopped before unmounting: the half-written work copy is dropped. */
    make_dir(work);
    snprintf(inner, sizeof(inner), "%s/savedata.dat", work);
    write_text(inner, "partial");
    CHECK(mount_save("savedata", MODE_RDONLY, &r) == 0);
    guest_read(r.point.data, text, sizeof(text));
    CHECK(!strcmp(text, "second"));
    CHECK(save_umount(&r.point) == 0 && no_leftovers(user_a));

    /* The same of this version, whose copy has a name of its own; version 0.3.0's stays another game's until then. */
    char mine[700];
    save_path(user_a, "savedata.in-use.aln-work", mine, sizeof(mine));
    make_dir(mine);
    snprintf(inner, sizeof(inner), "%s/savedata.dat", mine);
    write_text(inner, "partial");
    CHECK(mount_save("savedata", MODE_RDWR, &r) == 0);
    CHECK(exists(mine) && !exists(work));
    guest_read(r.point.data, text, sizeof(text));
    CHECK(!strcmp(text, "second"));
    CHECK(save_umount(&r.point) == 0 && no_leftovers(user_a));

    /* Stopped after marking the work copy complete: the swap is finished. */
    make_dir(work);
    snprintf(inner, sizeof(inner), "%s/savedata.dat", work);
    write_text(inner, "third");
    write_text(marker, "");
    CHECK(mount_save("savedata", MODE_RDONLY, &r) == 0);
    guest_read(r.point.data, text, sizeof(text));
    CHECK(!strcmp(text, "third"));
    CHECK(save_umount(&r.point) == 0 && no_leftovers(user_a));

    /* Stopped between the two renames: the save folder is already the old one. */
    CHECK(rename(host, old) == 0);
    make_dir(work);
    snprintf(inner, sizeof(inner), "%s/savedata.dat", work);
    write_text(inner, "fourth");
    write_text(marker, "");
    CHECK(mount_save("savedata", MODE_RDONLY, &r) == 0);
    CHECK(save_umount(&r.point) == 0);
    read_text(file, text, sizeof(text));
    CHECK(!strcmp(text, "fourth") && no_leftovers(user_a));

#ifdef _WIN32
    /* A marked swap that cannot finish (the save folder is in use) blocks the save instead of overwriting the work copy. */
    make_dir(work);
    snprintf(inner, sizeof(inner), "%s/savedata.dat", work);
    write_text(inner, "pending");
    write_text(marker, "");
    FILE *held = fopen(file, "rb");
    CHECK(held != NULL);
    CHECK(mount_save("savedata", MODE_RDWR, &r) != 0);
    snprintf(inner, sizeof(inner), "%s/savedata.dat", work);
    read_text(inner, text, sizeof(text));
    CHECK(!strcmp(text, "pending") && exists(marker));
    if (held) fclose(held);
    CHECK(mount_save("savedata", MODE_RDONLY, &r) == 0);
    guest_read(r.point.data, text, sizeof(text));
    CHECK(!strcmp(text, "pending"));
    CHECK(save_umount(&r.point) == 0 && no_leftovers(user_a));
    /* Back to the content the later checks expect. */
    CHECK(mount_save("savedata", MODE_RDWR, &r) == 0);
    guest_write(r.point.data, "fourth");
    CHECK(save_umount(&r.point) == 0);
#endif

    /* An old folder without a commit mark is the save itself. */
    CHECK(rename(host, old) == 0);
    CHECK(mount_save("savedata", MODE_RDONLY, &r) == 0);
    CHECK(save_umount(&r.point) == 0);
    read_text(file, text, sizeof(text));
    CHECK(!strcmp(text, "fourth") && no_leftovers(user_a));
}

static void test_profiles_and_names(void) {
    char a_file[700], b_file[700], text[64];
    MountResult r;
    use_profile(user_b);
    CHECK(mount_save("savedata", MODE_RDONLY, &r) == ERR_NOT_FOUND);
    CHECK(mount_save("savedata", MODE_RDWR | MODE_CREATE, &r) == 0);
    guest_write(r.point.data, "profile b");
    CHECK(save_umount(&r.point) == 0);
    save_path(user_a, "savedata/savedata.dat", a_file, sizeof(a_file));
    save_path(user_b, "savedata/savedata.dat", b_file, sizeof(b_file));
    read_text(a_file, text, sizeof(text));
    CHECK(!strcmp(text, "fourth"));
    read_text(b_file, text, sizeof(text));
    CHECK(!strcmp(text, "profile b"));

    CHECK(mount_save("../savedata", MODE_RDONLY, &r) == ERR_PARAMETER);
    CHECK(mount_save(".hidden", MODE_RDONLY, &r) == ERR_PARAMETER);
    CHECK(mount_save("savedata.aln-work", MODE_RDWR | MODE_CREATE, &r) == ERR_PARAMETER);
    CHECK(mount_save("a/b", MODE_RDONLY, &r) == ERR_PARAMETER);

    /* An unfinished work copy is not a save of its own. */
    char work[700]; save_path(user_b, "savedata.aln-work", work, sizeof(work));
    make_dir(work);
    DirName names[8]; memset(names, 0, sizeof(names));
    SearchCond cond; memset(&cond, 0, sizeof(cond)); cond.user = 1;
    SearchResult found; memset(&found, 0, sizeof(found));
    found.names = names; found.names_capacity = 8;
    CHECK(save_search(&cond, &found) == 0 && found.hits == 1 && !strcmp(names[0].data, "savedata"));

    DirName dir; memset(&dir, 0, sizeof(dir)); snprintf(dir.data, sizeof(dir.data), "savedata");
    Delete del; memset(&del, 0, sizeof(del)); del.user = 1; del.dir = &dir;
    CHECK(save_delete(&del) == 0);
    CHECK(!exists(b_file) && !exists(work));
    CHECK(save_delete(&del) == ERR_NOT_FOUND);
    read_text(a_file, text, sizeof(text));
    CHECK(!strcmp(text, "fourth"));
}

/* Local co-op: every local user mounts the same directory name at once (the 1.06 game mounts 'savedata' for users 1
 * and 2 at /savedata0 and /savedata1); each gets its own folder, work copy and commit. */
static void test_local_players(void) {
    use_profile(user_a);
    MountResult r[4];
    char text[64], expected[64];
    for (int u = 0; u < 4; ++u) {
        DirName dir; memset(&dir, 0, sizeof(dir)); snprintf(dir.data, sizeof(dir.data), "savedata");
        Mount1 m; memset(&m, 0, sizeof(m));
        m.user = u + 1; m.dir = &dir; m.blocks = 1024; m.mode = MODE_RDWR;
        memset(&r[u], 0, sizeof(r[u]));
        int32_t mounted = save_mount(&m, &r[u]);
        if (mounted == ERR_NOT_FOUND) {
            m.mode = MODE_RDWR | MODE_CREATE;
            mounted = save_mount(&m, &r[u]);
        }
        CHECK(mounted == 0);
        snprintf(expected, sizeof(expected), "/savedata%d", u);
        CHECK(!strcmp(r[u].point.data, expected));
        for (int v = 0; v < u; ++v) CHECK(strcmp(r[u].point.data, r[v].point.data));
    }
    for (int u = 0; u < 4; ++u) {
        snprintf(expected, sizeof(expected), "local player %d", u + 1);
        guest_write(r[u].point.data, expected);
    }
    static const int kOrder[4] = {1, 3, 0, 2};
    for (int i = 0; i < 4; ++i) {
        const int u = kOrder[i];
        snprintf(expected, sizeof(expected), "local player %d", u + 1);
        guest_read(r[u].point.data, text, sizeof(text));
        CHECK(!strcmp(text, expected));
        CHECK(save_umount(&r[u].point) == 0);
    }
    for (int u = 0; u < 4; ++u) {
        char file[700], leaf[700];
        snprintf(file, sizeof(file), "%s/savedata/%d/CUSA00062/savedata/savedata.dat", user_a, u + 1);
        snprintf(expected, sizeof(expected), "local player %d", u + 1);
        read_text(file, text, sizeof(text));
        CHECK(!strcmp(text, expected));
        for (int s = 0; s < 4; ++s) {
            static const char *const kLeftovers[4] = {"aln-work", "in-use.aln-work", "aln-old", "aln-commit"};
            snprintf(leaf, sizeof(leaf), "%s/savedata/%d/CUSA00062/savedata.%s", user_a, u + 1, kLeftovers[s]);
            CHECK(!exists(leaf));
        }
    }
}

/* The runtime's own stdout (the session log a Bug Report collects) is redirected around one call. */
static char log_path[600];
static int saved_stdout = -1;
static void capture_begin(void) {
    fflush(stdout);
    saved_stdout = dup(fileno(stdout));
    CHECK(freopen(log_path, "w", stdout) != NULL);
}
static void capture_end(char *out, size_t size) {
    fflush(stdout);
    dup2(saved_stdout, fileno(stdout));
    close(saved_stdout);
    read_text(log_path, out, size);
    char *to = out;
    for (const char *from = out; *from; ++from)
        if (*from != '\r') *to++ = *from;
    *to = 0;
}
static int count_lines_with(const char *text, const char *needle) {
    int count = 0;
    for (const char *line = text; *line;) {
        const char *end = strchr(line, '\n');
        const size_t length = end ? (size_t)(end - line) : strlen(line);
        char copy[1024];
        snprintf(copy, sizeof(copy), "%.*s", (int)length, line);
        count += strstr(copy, needle) != NULL;
        line += length + (end ? 1 : 0);
    }
    return count;
}
static int32_t logged_mount(int32_t user, const DirName *dir, uint32_t mode, MountResult *result, char *log, size_t size) {
    Mount1 m; memset(&m, 0, sizeof(m));
    m.user = user; m.dir = dir; m.blocks = 1024; m.mode = mode;
    memset(result, 0, sizeof(*result));
    capture_begin();
    const int32_t r = save_mount(&m, result);
    capture_end(log, size);
    return r;
}
static DirName dir_name(const char *name) {
    DirName dir; memset(&dir, 0, sizeof(dir)); snprintf(dir.data, sizeof(dir.data), "%s", name);
    return dir;
}
static int has_failure(const char *log, const char *name, const char *api, int32_t error, uint32_t mode, const char *reason) {
    char line[256];
    snprintf(line, sizeof(line), "Runtime: save data mount '%s' failed (%s, error=%#x, mode=%#x): %s", name, api,
             (unsigned)error, mode, reason);
    return strstr(log, line) != NULL && count_lines_with(log, "failed") == 1;
}

/* A failed mount leaves one log line naming the save, the call, the error the game got, the mode and the reason; the
 * error itself is the one the game always got, and a successful mount logs no failure. */
static void test_mount_failures_are_logged(void) {
    use_profile(user_a);
    snprintf(log_path, sizeof(log_path), "%s/mount-log.txt", root);
    char log[4096];
    MountResult r;

    DirName dir = dir_name("SAVEDATA00");
    CHECK(logged_mount(1, &dir, MODE_RDONLY, &r, log, sizeof(log)) == ERR_NOT_FOUND);
    CHECK(has_failure(log, "SAVEDATA00", "sceSaveDataMount", ERR_NOT_FOUND, MODE_RDONLY, "it does not exist"));
    CHECK(strstr(log, root) == NULL);

    CHECK(logged_mount(1, &dir, MODE_RDWR | MODE_CREATE, &r, log, sizeof(log)) == 0 && r.status == 1);
    CHECK(strstr(log, "failed") == NULL && strstr(log, "'SAVEDATA00' mounted at /savedata") != NULL);
    CHECK(strstr(log, "(created)") != NULL);

    MountResult second;
    CHECK(logged_mount(1, &dir, MODE_RDONLY, &second, log, sizeof(log)) == ERR_BAD_MOUNTED);
    CHECK(has_failure(log, "SAVEDATA00", "sceSaveDataMount", ERR_BAD_MOUNTED, MODE_RDONLY, "already mounted"));
    CHECK(save_umount(&r.point) == 0);

    CHECK(logged_mount(1, &dir, MODE_RDWR | MODE_CREATE, &r, log, sizeof(log)) == ERR_EXISTS);
    CHECK(has_failure(log, "SAVEDATA00", "sceSaveDataMount", ERR_EXISTS, MODE_RDWR | MODE_CREATE, "it already exists"));

    CHECK(logged_mount(1, &dir, MODE_RDONLY, &r, log, sizeof(log)) == 0);
    CHECK(strstr(log, "failed") == NULL && strstr(log, "read-only") != NULL);
    CHECK(save_umount(&r.point) == 0);

    /* 32 bytes without a terminator, a path and a control character never reach the log as given. */
    DirName unterminated; memset(&unterminated, 'A', sizeof(unterminated));
    CHECK(logged_mount(1, &unterminated, MODE_RDONLY, &r, log, sizeof(log)) == ERR_PARAMETER);
    CHECK(has_failure(log, "(invalid name)", "sceSaveDataMount", ERR_PARAMETER, MODE_RDONLY,
                      "invalid request or directory name"));
    CHECK(strstr(log, "AAAA") == NULL);
    DirName escape = dir_name("../SAVEDATA00");
    CHECK(logged_mount(1, &escape, MODE_RDONLY, &r, log, sizeof(log)) == ERR_PARAMETER);
    CHECK(strstr(log, "'(invalid name)'") != NULL && strstr(log, "../") == NULL);
    DirName control = dir_name("BAD\nCRASH: fake");
    CHECK(logged_mount(1, &control, MODE_RDONLY, &r, log, sizeof(log)) == ERR_NOT_FOUND);
    CHECK(strstr(log, "'BAD?CRASH: fake'") != NULL && strstr(log, "\nCRASH") == NULL);
    CHECK(logged_mount(-1, &dir, MODE_RDONLY, &r, log, sizeof(log)) != 0);
    CHECK(strstr(log, "invalid user") != NULL);

    /* sceSaveDataMount2 shares the log line and names itself. */
    Mount2 m2; memset(&m2, 0, sizeof(m2));
    m2.user = 1; m2.dir = &dir; m2.blocks = 1024; m2.mode = MODE_RDWR | MODE_CREATE;
    capture_begin();
    int32_t created = save_mount2(&m2, &r);
    capture_end(log, sizeof(log));
    CHECK(created == ERR_EXISTS);
    CHECK(has_failure(log, "SAVEDATA00", "sceSaveDataMount2", ERR_EXISTS, MODE_RDWR | MODE_CREATE, "it already exists"));

    /* A folder that cannot be created: a file stands where the title folder of user 7 belongs. The game still gets
     * ERR_INTERNAL and the host error reaches the log. */
    char blocker[700];
    snprintf(blocker, sizeof(blocker), "%s/savedata/7", user_a);
    make_dir(blocker);
    snprintf(blocker, sizeof(blocker), "%s/savedata/7/CUSA00062", user_a);
    write_text(blocker, "not a folder");
    CHECK(logged_mount(7, &dir, MODE_RDWR | MODE_CREATE, &r, log, sizeof(log)) == ERR_INTERNAL);
    CHECK(has_failure(log, "SAVEDATA00", "sceSaveDataMount", ERR_INTERNAL, MODE_RDWR | MODE_CREATE,
                      "cannot create its folder (host error "));
    remove(blocker);

#ifndef _WIN32
    /* A title folder without write permission (POSIX; root ignores the mode). */
    if (geteuid() != 0) {
        char locked[700];
        snprintf(locked, sizeof(locked), "%s/savedata/8", user_a);
        make_dir(locked);
        snprintf(locked, sizeof(locked), "%s/savedata/8/CUSA00062", user_a);
        make_dir(locked);
        CHECK(chmod(locked, 0500) == 0);
        CHECK(logged_mount(8, &dir, MODE_RDWR | MODE_CREATE, &r, log, sizeof(log)) == ERR_INTERNAL);
        char expected[64];
        snprintf(expected, sizeof(expected), "it at the same time (host error %d: ", EACCES);
        CHECK(strstr(log, expected) != NULL);
        CHECK(chmod(locked, 0755) == 0);
    }
#endif
    remove(log_path);
}

/* ALN-VECBNJ: save phases on a controlled clock. A phase hook charges each phase its simulated cost (a 5 s fsync takes
 * no real time) and can stand in for the watchdog, block, or break the file system mid-commit. */
static atomic_ullong fake_ms;
static uint64_t fake_clock(void) { return (uint64_t)atomic_load(&fake_ms); }
typedef struct { const char *phase; uint64_t ms; } PhaseCost;
static const PhaseCost *costs;
static void (*on_phase)(const char *phase);
static void phase_hook(const char *phase) {
    for (const PhaseCost *c = costs; c && c->phase; ++c)
        if (!strcmp(c->phase, phase)) atomic_fetch_add(&fake_ms, c->ms);
    if (on_phase) on_phase(phase);
}
static void use_fake_clock(const PhaseCost *table, void (*hook)(const char *)) {
    costs = table;
    on_phase = hook;
    runtime_savedata_set_test_hooks(fake_clock, phase_hook);
}
static int line_count(const char *text) {
    int lines = 0;
    for (; *text; ++text) lines += *text == '\n';
    return lines;
}
static void report_text(char *out, size_t size) {
    capture_begin();
    runtime_savedata_report();
    capture_end(out, size);
}
static size_t commits_in(const char *report) {
    const char *at = strstr(report, "commits=");
    return at ? (size_t)strtoull(at + 8, NULL, 10) : 0;
}
static void pause_ms(int ms) {
    struct timespec t = {0, (long)ms * 1000000L};
    nanosleep(&t, NULL);
}
static int wait_flag(atomic_int *flag, int ms) {
    for (int i = 0; i < ms && !atomic_load(flag); ++i) pause_ms(1);
    return atomic_load(flag);
}

static const char *seen_mount_wait, *seen_unmount_wait;
static void slow_commit_phase(const char *phase) {
    if (!strcmp(phase, "work copy")) seen_mount_wait = wait_point;
    if (!strcmp(phase, "file sync")) {
        seen_unmount_wait = wait_point;
        runtime_savedata_report();   /* the stall watchdog's view, 5 s into the fsync */
    }
}
/* A 5 s fsync during a commit: one summary line with every phase, the watchdog sees the phase it is stuck in, the save
 * is complete afterwards and the guest thread is marked as waiting in the save API only while inside it. */
static void test_slow_commit_summary(void) {
    static const PhaseCost slow_sync[] = {{"work copy", 20}, {"file sync", 5000}, {"commit mark", 3}, {"swap", 2},
                                          {"cleanup", 1}, {NULL, 0}};
    char log[4096], text[64], file[700];
    MountResult r;
    use_profile(user_a);
    snprintf(log_path, sizeof(log_path), "%s/timing-log.txt", root);
    atomic_store(&fake_ms, 100000);
    use_fake_clock(slow_sync, slow_commit_phase);
    CHECK(mount_save("EXPLOSION", MODE_RDWR | MODE_CREATE, &r) == 0);
    CHECK(seen_mount_wait && !strcmp(seen_mount_wait, "save data mount"));
    CHECK(wait_point == NULL);
    guest_write(r.point.data, "explosion");
    atomic_fetch_add(&fake_ms, 1500);
    capture_begin();
    const int32_t unmounted = save_umount(&r.point);
    capture_end(log, sizeof(log));
    CHECK(unmounted == 0);
    CHECK(seen_unmount_wait && !strcmp(seen_unmount_wait, "save data unmount"));
    CHECK(wait_point == NULL);
    CHECK(strstr(log, ": unmount, file sync for 5000 ms (operation 5000 ms)") != NULL);
    CHECK(strstr(log, "Save: 'EXPLOSION' written (save data operation ") != NULL);
    CHECK(strstr(log, ": 5026 ms, slowest file sync 5000 ms; mount 20 ms, game 1500 ms, commit 5006 ms, lock wait 0 ms; "
                      "1 files, 9 bytes)\n") != NULL);
    CHECK(line_count(log) == 3 && count_lines_with(log, "Save:") == 1);
    CHECK(strstr(log, "explosion") == NULL && strstr(log, root) == NULL);
    save_path(user_a, "EXPLOSION/savedata.dat", file, sizeof(file));
    read_text(file, text, sizeof(text));
    CHECK(!strcmp(text, "explosion") && no_leftovers_of(user_a, "EXPLOSION"));
    report_text(log, sizeof(log));
    CHECK(strstr(log, "; no save data operation in progress; last save ") != NULL);
    CHECK(strstr(log, " ended 0 ms ago after 5026 ms (slowest file sync 5000 ms)\n") != NULL);
    on_phase = NULL;
}

/* Twenty autosaves in a row: one summary line each with a new operation number, one commit each, the last content kept. */
static void test_repeated_saves(void) {
    static const PhaseCost quick[] = {{"work copy", 1}, {"file sync", 4}, {NULL, 0}};
    char log[2048], report[1024], text[64], expected[64];
    MountResult r;
    use_profile(user_a);
    use_fake_clock(quick, NULL);
    report_text(report, sizeof(report));
    const size_t commits_before = commits_in(report);
    unsigned long long previous = 0;
    for (int i = 0; i < 20; ++i) {
        snprintf(expected, sizeof(expected), "autosave %d", i);
        CHECK(mount_save("EXPLOSION", MODE_RDWR, &r) == 0);
        guest_write(r.point.data, expected);
        capture_begin();
        CHECK(save_umount(&r.point) == 0);
        capture_end(log, sizeof(log));
        CHECK(count_lines_with(log, "Save: 'EXPLOSION' written (save data operation ") == 1 && line_count(log) == 2);
        const char *at = strstr(log, "save data operation ");
        const unsigned long long operation = at ? strtoull(at + 20, NULL, 10) : 0;
        CHECK(operation > previous);
        previous = operation;
        CHECK(strstr(log, ": 5 ms, slowest file sync 4 ms; mount 1 ms, game 0 ms, commit 4 ms") != NULL);
    }
    report_text(report, sizeof(report));
    CHECK(commits_in(report) == commits_before + 20);
    char file[700];
    save_path(user_a, "EXPLOSION/savedata.dat", file, sizeof(file));
    read_text(file, text, sizeof(text));
    CHECK(!strcmp(text, "autosave 19") && no_leftovers_of(user_a, "EXPLOSION"));
}

/* A mount line names its time only when it reaches 250 ms; a read-only mount never writes a save line. */
static void test_slow_mount_line(void) {
    static const PhaseCost slow_recovery[] = {{"recovery", 300}, {NULL, 0}};
    static const PhaseCost fast[] = {{"recovery", 249}, {NULL, 0}};
    char log[1024];
    MountResult r;
    use_profile(user_a);
    use_fake_clock(slow_recovery, NULL);
    capture_begin();
    int32_t mounted = mount_save("EXPLOSION", MODE_RDONLY, &r);
    capture_end(log, sizeof(log));
    CHECK(mounted == 0 && strstr(log, "(existing, read-only, 300 ms, slowest recovery 300 ms)\n") != NULL);
    capture_begin();
    CHECK(save_umount(&r.point) == 0);
    capture_end(log, sizeof(log));
    CHECK(strstr(log, "Save:") == NULL && line_count(log) == 1);
    use_fake_clock(fast, NULL);
    capture_begin();
    mounted = mount_save("EXPLOSION", MODE_RDONLY, &r);
    capture_end(log, sizeof(log));
    CHECK(mounted == 0 && strstr(log, "(existing, read-only)\n") != NULL);
    CHECK(save_umount(&r.point) == 0);
}

static char sabotage_path[700];
static void break_sync(const char *phase) {
    if (strcmp(phase, "file sync")) return;
    char inner[760];
    snprintf(inner, sizeof(inner), "%s/savedata.dat", sabotage_path);
    remove(inner);
    rmdir(sabotage_path);
}
static void block_swap(const char *phase) {
    if (!strcmp(phase, "swap")) write_text(sabotage_path, "in the way");
}
/* The file sync fails: the game gets the error, the previous save stays, nothing is left behind, the report says so.
 * The swap fails: the complete save waits for the next mount, which refuses until the obstacle is gone, then finishes
 * the swap; the previous save is readable until then. */
static void test_commit_failures(void) {
    char log[2048], text[64], file[700];
    MountResult r;
    use_profile(user_a);
    save_path(user_a, "EXPLOSION/savedata.dat", file, sizeof(file));
    save_path(user_a, "EXPLOSION.in-use.aln-work", sabotage_path, sizeof(sabotage_path));
    use_fake_clock(NULL, break_sync);
    CHECK(mount_save("EXPLOSION", MODE_RDWR, &r) == 0);
    guest_write(r.point.data, "lost");
    capture_begin();
    const int32_t failed = save_umount(&r.point);
    capture_end(log, sizeof(log));
    CHECK(failed == ERR_INTERNAL);
    CHECK(strstr(log, "Save: 'EXPLOSION' could not be written; the previous save is kept (save data operation ") != NULL);
    read_text(file, text, sizeof(text));
    CHECK(!strcmp(text, "autosave 19") && no_leftovers_of(user_a, "EXPLOSION"));
    report_text(log, sizeof(log));
    CHECK(strstr(log, "(slowest ") != NULL && strstr(log, ", not written\n") != NULL);

    save_path(user_a, "EXPLOSION.aln-old", sabotage_path, sizeof(sabotage_path));
    use_fake_clock(NULL, block_swap);
    CHECK(mount_save("EXPLOSION", MODE_RDWR, &r) == 0);
    guest_write(r.point.data, "after the explosion");
    capture_begin();
    const int32_t deferred = save_umount(&r.point);
    capture_end(log, sizeof(log));
    CHECK(deferred == 0);
    CHECK(strstr(log, "Save: 'EXPLOSION' written; its folder is swapped in at the next mount (save data operation ") != NULL);
    read_text(file, text, sizeof(text));
    CHECK(!strcmp(text, "autosave 19"));
    use_fake_clock(NULL, NULL);
    CHECK(mount_save("EXPLOSION", MODE_RDONLY, &r) == ERR_INTERNAL);
    remove(sabotage_path);
    CHECK(mount_save("EXPLOSION", MODE_RDONLY, &r) == 0);
    guest_read(r.point.data, text, sizeof(text));
    CHECK(!strcmp(text, "after the explosion"));
    CHECK(save_umount(&r.point) == 0 && no_leftovers_of(user_a, "EXPLOSION"));
}

#ifdef _WIN32
/* Another program has a file of the save open, as a virus scanner or a backup does: Windows then moves no folder around it. */
static int held_file = -1;
static pthread_t releaser;
static void hold_written_file(const char *phase) {
    if (held_file < 0 && !strcmp(phase, "file sync")) held_file = _sopen(sabotage_path, _O_RDONLY | _O_BINARY, _SH_DENYNO, 0);
}
static void *release_soon(void *unused) {
    (void)unused;
    pause_ms(150);
    _close(held_file);
    return NULL;
}
static void hold_last_save(const char *phase) {
    if (held_file >= 0 || strcmp(phase, "lock wait")) return;
    held_file = _sopen(sabotage_path, _O_RDONLY | _O_BINARY, _SH_DENYRW, 0);
    if (held_file >= 0) CHECK(pthread_create(&releaser, NULL, release_soon, NULL) == 0);
}
static void test_files_in_use(void) {
    char text[64], file[700];
    MountResult r;
    use_profile(user_a);
    save_path(user_a, "SCANNED/savedata.dat", file, sizeof(file));
    use_fake_clock(NULL, NULL);
    CHECK(mount_save("SCANNED", MODE_RDWR | MODE_CREATE, &r) == 0);
    guest_write(r.point.data, "first");
    CHECK(save_umount(&r.point) == 0);

    save_path(user_a, "SCANNED.in-use.aln-work/savedata.dat", sabotage_path, sizeof(sabotage_path));
    CHECK(mount_save("SCANNED", MODE_RDWR, &r) == 0);
    guest_write(r.point.data, "second");
    use_fake_clock(NULL, hold_written_file);
    CHECK(save_umount(&r.point) == 0);
    CHECK(held_file >= 0);
    read_text(file, text, sizeof(text));
    CHECK(!strcmp(text, "second"));
    if (held_file >= 0) _close(held_file);
    held_file = -1;

    snprintf(sabotage_path, sizeof(sabotage_path), "%s", file);
    use_fake_clock(NULL, NULL);
    CHECK(mount_save("SCANNED", MODE_RDWR, &r) == 0);
    guest_write(r.point.data, "third");
    use_fake_clock(NULL, hold_last_save);
    CHECK(save_umount(&r.point) == 0);
    CHECK(held_file >= 0);
    if (held_file >= 0) pthread_join(releaser, NULL);
    held_file = -1;
    use_fake_clock(NULL, NULL);
    read_text(file, text, sizeof(text));
    CHECK(!strcmp(text, "third") && no_leftovers_of(user_a, "SCANNED"));

    const DirName dir = {"SCANNED"};
    Delete del;
    memset(&del, 0, sizeof(del));
    del.user = 1;
    del.dir = &dir;
    held_file = _sopen(file, _O_RDONLY | _O_BINARY, _SH_DENYNO, 0);
    CHECK(held_file >= 0 && save_delete(&del) == ERR_INTERNAL);
    read_text(file, text, sizeof(text));
    CHECK(!strcmp(text, "third"));
    if (held_file >= 0) _close(held_file);
    held_file = -1;
    CHECK(save_delete(&del) == 0 && save_delete(&del) == ERR_NOT_FOUND);
}
#endif

/* Two threads: one commit stuck in a slow fsync holds the save lock while another save waits for it. The watchdog's
 * report never waits for that lock and shows both; the waiter's lock wait is measured; both finish (no deadlock). */
static _Thread_local int contention_role;
static atomic_int holder_in_sync, release_holder, waiter_at_lock, holder_done, waiter_done, report_done;
static const char *holder_wait, *waiter_wait;
static MountResult holder_mount, waiter_mount;
static int32_t holder_result = -1, waiter_result = -1;
static char contention_report[1024];
static void contention_phase(const char *phase) {
    if (contention_role == 1 && !strcmp(phase, "file sync")) {
        holder_wait = wait_point;
        atomic_store(&holder_in_sync, 1);
        wait_flag(&release_holder, 5000);
    }
    if (contention_role == 2 && !strcmp(phase, "lock wait")) {
        waiter_wait = wait_point;
        atomic_store(&waiter_at_lock, 1);
    }
}
static void *holder_thread(void *unused) {
    (void)unused;
    contention_role = 1;
    holder_result = save_umount(&holder_mount.point);
    atomic_store(&holder_done, 1);
    return NULL;
}
static void *waiter_thread(void *unused) {
    (void)unused;
    contention_role = 2;
    waiter_result = mount_save("WAITER", MODE_RDWR | MODE_CREATE, &waiter_mount);
    atomic_store(&waiter_done, 1);
    return NULL;
}
static void *report_thread(void *unused) {
    (void)unused;
    report_text(contention_report, sizeof(contention_report));
    atomic_store(&report_done, 1);
    return NULL;
}
static void test_lock_contention(void) {
    char log[4096];
    use_profile(user_a);
    use_fake_clock(NULL, contention_phase);
    CHECK(mount_save("HOLDER", MODE_RDWR | MODE_CREATE, &holder_mount) == 0);
    guest_write(holder_mount.point.data, "holder");
    pthread_t holder, waiter, reporter;
    snprintf(log_path, sizeof(log_path), "%s/contention-log.txt", root);
    CHECK(pthread_create(&holder, NULL, holder_thread, NULL) == 0);
    CHECK(wait_flag(&holder_in_sync, 5000));
    CHECK(pthread_create(&waiter, NULL, waiter_thread, NULL) == 0);
    CHECK(wait_flag(&waiter_at_lock, 5000));
    pause_ms(20);
    CHECK(!atomic_load(&waiter_done));
    char report_path[600];
    snprintf(report_path, sizeof(report_path), "%s", log_path);
    snprintf(log_path, sizeof(log_path), "%s/contention-report.txt", root);
    CHECK(pthread_create(&reporter, NULL, report_thread, NULL) == 0);
    const int reported = wait_flag(&report_done, 2000);
    CHECK(reported);
    if (!reported) { printf("FAIL: the save report waited for the save lock\n"); fflush(stdout); _exit(1); }
    pthread_join(reporter, NULL);
    CHECK(strstr(contention_report, ": unmount, file sync for ") != NULL);
    CHECK(strstr(contention_report, ": mount, lock wait for ") != NULL);
    snprintf(log_path, sizeof(log_path), "%s", report_path);
    capture_begin();
    atomic_fetch_add(&fake_ms, 2000);
    atomic_store(&release_holder, 1);
    const int finished = wait_flag(&holder_done, 5000) && wait_flag(&waiter_done, 5000);
    if (finished) { pthread_join(holder, NULL); pthread_join(waiter, NULL); }
    capture_end(log, sizeof(log));
    CHECK(finished);
    if (!finished) { printf("FAIL: the contended saves did not finish\n"); fflush(stdout); _exit(1); }
    CHECK(holder_result == 0 && waiter_result == 0);
    CHECK(holder_wait && !strcmp(holder_wait, "save data unmount"));
    CHECK(waiter_wait && !strcmp(waiter_wait, "save data mount"));
    CHECK(strstr(log, "Save: 'HOLDER' written (save data operation ") != NULL);
    CHECK(strstr(log, "'WAITER' mounted at /savedata") != NULL && strstr(log, "(created, 2000 ms, slowest lock wait 2000 ms)") != NULL);
    use_fake_clock(NULL, NULL);
    capture_begin();
    CHECK(save_umount(&waiter_mount.point) == 0);
    capture_end(log, sizeof(log));
    CHECK(strstr(log, "lock wait 2000 ms; 0 files, 0 bytes)") != NULL);
    CHECK(no_leftovers_of(user_a, "HOLDER") && no_leftovers_of(user_a, "WAITER"));
    remove(log_path);
}

#ifdef _WIN32
#include <winioctl.h>
#include <wchar.h>
/* A directory junction needs no privilege, unlike a symbolic link. */
static int make_junction(const char *link, const char *target) {
    char full[MAX_PATH];
    if (!GetFullPathNameA(target, MAX_PATH, full, NULL) || !CreateDirectoryA(link, NULL)) return 0;
    for (char *p = full; *p; ++p) if (*p == '/') *p = '\\';
    WCHAR name[MAX_PATH + 8];
    const int length = swprintf(name, MAX_PATH + 8, L"\\??\\%hs", full);
    union { REPARSE_GUID_DATA_BUFFER align; BYTE bytes[4096]; } buffer;
    memset(&buffer, 0, sizeof(buffer));
    struct { DWORD tag; WORD data_length, reserved, sub_offset, sub_length, print_offset, print_length; WCHAR path[1]; }
        *point = (void *)buffer.bytes;
    point->tag = IO_REPARSE_TAG_MOUNT_POINT;
    point->sub_length = (WORD)(length * sizeof(WCHAR));
    point->print_offset = (WORD)(point->sub_length + sizeof(WCHAR));
    memcpy(point->path, name, (size_t)length * sizeof(WCHAR));
    point->data_length = (WORD)(8 + point->print_offset + sizeof(WCHAR));
    HANDLE h = CreateFileA(link, GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    DWORD returned = 0;
    const int made = h != INVALID_HANDLE_VALUE &&
                     DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, point, 8u + point->data_length, NULL, 0, &returned, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!made) RemoveDirectoryA(link);
    return made;
}
#endif

/* The guard every destructive test step goes through: isolated fixtures for empty, relative, '.', '..', .git, .claude,
 * the repository, its parent, the build folder itself, a foreign leaf and a link pointing at the repository. */
static void test_root_guard(void) {
    char path[1200];
    CHECK(aln_test_root_safe(root, strrchr(root, '/') + 1, fixture.parent, ALN_SOURCE_DIR));
    CHECK(!aln_test_root_safe("", "savedata-tests", fixture.parent, ALN_SOURCE_DIR));
    CHECK(!aln_test_root_safe(NULL, "savedata-tests", fixture.parent, ALN_SOURCE_DIR));
    CHECK(!aln_test_root_safe(".", ".", fixture.parent, ALN_SOURCE_DIR));
    CHECK(!aln_test_root_safe("..", "..", fixture.parent, ALN_SOURCE_DIR));
    CHECK(!aln_test_root_safe("savedata-tests", "savedata-tests", fixture.parent, ALN_SOURCE_DIR));
    CHECK(!aln_test_root_safe(ALN_SOURCE_DIR, "alienation-pc", fixture.parent, ALN_SOURCE_DIR));
    snprintf(path, sizeof(path), "%s/..", ALN_SOURCE_DIR);
    CHECK(!aln_test_root_safe(path, "..", fixture.parent, ALN_SOURCE_DIR));
    snprintf(path, sizeof(path), "%s/.git", ALN_SOURCE_DIR);
    CHECK(!aln_test_root_safe(path, ".git", fixture.parent, ALN_SOURCE_DIR));
    snprintf(path, sizeof(path), "%s/.claude", ALN_SOURCE_DIR);
    CHECK(!aln_test_root_safe(path, ".claude", fixture.parent, ALN_SOURCE_DIR));
    snprintf(path, sizeof(path), "%s/.git/savedata-tests", fixture.parent);
    CHECK(!aln_test_root_safe(path, "savedata-tests", fixture.parent, ALN_SOURCE_DIR));
    snprintf(path, sizeof(path), "%s/x/../savedata-tests", fixture.parent);
    CHECK(!aln_test_root_safe(path, "savedata-tests", fixture.parent, ALN_SOURCE_DIR));
    snprintf(path, sizeof(path), "%s//savedata-tests", fixture.parent);
    CHECK(!aln_test_root_safe(path, "savedata-tests", fixture.parent, ALN_SOURCE_DIR));
    CHECK(!aln_test_root_safe(fixture.parent, "clang64", fixture.parent, ALN_SOURCE_DIR));
    snprintf(path, sizeof(path), "%s/other-tests", fixture.parent);
    CHECK(!aln_test_root_safe(path, "savedata-tests", fixture.parent, ALN_SOURCE_DIR));
    snprintf(path, sizeof(path), "%s/src/savedata-tests", ALN_SOURCE_DIR);
    CHECK(!aln_test_root_safe(path, "savedata-tests", fixture.parent, ALN_SOURCE_DIR));
    char link[700];
    snprintf(link, sizeof(link), "%s/link-to-repository", root);
#ifdef _WIN32
    const int linked = CreateSymbolicLinkA(link, ALN_SOURCE_DIR, SYMBOLIC_LINK_FLAG_DIRECTORY |
                                           SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != 0 ||
                       make_junction(link, ALN_SOURCE_DIR);
#else
    const int linked = symlink(ALN_SOURCE_DIR, link) == 0;
#endif
    if (linked) {
        CHECK(!aln_test_root_safe(link, "link-to-repository", fixture.parent, ALN_SOURCE_DIR));
#ifdef _WIN32
        RemoveDirectoryA(link);
#else
        remove(link);
#endif
        CHECK(!exists(link) && exists(ALN_SOURCE_DIR "/CMakeLists.txt"));
    } else {
        printf("root guard: link fixture skipped (creating a symbolic link needs Developer Mode or a privilege here)\n");
    }
}

static void save_as(const char *build, const char *text) {
    MountResult r;
    runtime_savedata_set_build(build);
    CHECK(mount_save("savedata", MODE_RDWR, &r) == 0 || mount_save("savedata", MODE_RDWR | MODE_CREATE, &r) == 0);
    if (text) guest_write(r.point.data, text);
    CHECK(save_umount(&r.point) == 0);
}
static int kept_is(const char *user, const char *from, const char *text) {
    char leaf[96], path[800], found[64];
    snprintf(leaf, sizeof(leaf), "savedata.from-%s.aln-kept/savedata.dat", from);
    save_path(user, leaf, path, sizeof(path));
    read_text(path, found, sizeof(found));
    return !strcmp(found, text);
}

/* EUR 1.00 shows characters saved by EUR 1.06 as empty slots, in the same save folder. */
static void test_saves_of_other_builds(void) {
    char user[600], path[800], text[64];
    MountResult r;
    snprintf(user, sizeof(user), "%s/user/builds", root);
    use_profile(user);
    save_as(NULL, "before the note");
    save_path(user, "savedata.written-by-game-version.aln-build", path, sizeof(path));
    CHECK(!exists(path));

    runtime_savedata_set_build("CUSA00062-1.06");
    CHECK(mount_save("savedata", MODE_RDONLY, &r) == 0 && save_umount(&r.point) == 0);
    CHECK(!exists(path) && kept_is(user, "earlier-version", ""));

    save_as("CUSA00062-1.06", "level 60 of 1.06");
    CHECK(kept_is(user, "earlier-version", "before the note"));
    save_as("CUSA00062-1.06", "level 61 of 1.06");
    CHECK(kept_is(user, "earlier-version", "before the note") && kept_is(user, "CUSA00062-1.06", ""));
    read_text(path, text, sizeof(text));
    CHECK(!strcmp(text, "CUSA00062-1.06"));

    save_as("CUSA00062-1.00", "a new character of 1.00");
    CHECK(kept_is(user, "CUSA00062-1.06", "level 61 of 1.06"));
    save_as("CUSA00062-1.00", "level 2 of 1.00");
    CHECK(kept_is(user, "CUSA00062-1.06", "level 61 of 1.06"));
    save_as("CUSA00062-1.06", NULL);
    CHECK(kept_is(user, "CUSA00062-1.00", "level 2 of 1.00") && kept_is(user, "CUSA00062-1.06", "level 61 of 1.06"));
    save_path(user, "savedata/savedata.dat", path, sizeof(path));
    read_text(path, text, sizeof(text));
    CHECK(!strcmp(text, "level 2 of 1.00"));
    CHECK(no_leftovers(user));

    /* Stopped while a kept copy was replaced: before the new one had its name, and before the earlier one was removed. */
    for (int named = 0; named < 2; ++named) {
        const char *latest = named ? "level 63 of 1.06" : "level 62 of 1.06";
        char kept[800], earlier[800];
        save_path(user, "savedata.from-CUSA00062-1.06.aln-kept", kept, sizeof(kept));
        save_path(user, "savedata.from-CUSA00062-1.06.aln-kept.aln-old", earlier, sizeof(earlier));
        save_as("CUSA00062-1.06", latest);
        if (named) {
            char inner[860];
            make_dir(earlier);
            snprintf(inner, sizeof(inner), "%s/savedata.dat", earlier);
            write_text(inner, "level 61 of 1.06");
        } else {
            CHECK(rename(kept, earlier) == 0);
        }
        save_as("CUSA00062-1.00", "level 3 of 1.00");
        CHECK(!exists(earlier) && kept_is(user, "CUSA00062-1.06", latest));
    }

    CHECK(mount_save("savedata.from-x.aln-kept", MODE_RDONLY, &r) == ERR_PARAMETER);
    CHECK(mount_save("savedata.aln-work", MODE_RDONLY, &r) == ERR_PARAMETER);
    DirName names[8]; memset(names, 0, sizeof(names));
    SearchCond cond; memset(&cond, 0, sizeof(cond)); cond.user = 1;
    SearchResult found; memset(&found, 0, sizeof(found));
    found.names = names; found.names_capacity = 8;
    CHECK(save_search(&cond, &found) == 0 && found.hits == 1 && !strcmp(names[0].data, "savedata"));

    snprintf(user, sizeof(user), "%s/user/new-build", root);
    use_profile(user);
    save_as("CUSA04430-1.00", "a first save");
    CHECK(kept_is(user, "earlier-version", "") && kept_is(user, "CUSA04430-1.00", ""));
    save_path(user, "savedata.written-by-game-version.aln-build", path, sizeof(path));
    CHECK(exists(path));
    runtime_savedata_set_build(NULL);
    use_profile(user_a);
}

int main(void) {
    if (!aln_test_temp_create(&fixture, "aln-savedata", ALN_SOURCE_DIR)) {
        puts("FAIL: could not create temporary fixture");
        return 2;
    }
    snprintf(root, sizeof(root), "%s", fixture.path);
    snprintf(user_a, sizeof(user_a), "%s/user", root);
    snprintf(user_b, sizeof(user_b), "%s/user/test-client-b", root);
    use_profile(user_a);
    InitFn init = (InitFn)runtime_savedata_resolve("sceSaveDataInitialize3");
    save_mount = (MountFn)runtime_savedata_resolve("sceSaveDataMount");
    save_mount2 = (Mount2Fn)runtime_savedata_resolve("sceSaveDataMount2");
    save_umount = (UmountFn)runtime_savedata_resolve("sceSaveDataUmount");
    save_set_param = (SetParamFn)runtime_savedata_resolve("sceSaveDataSetParam");
    save_delete = (DeleteFn)runtime_savedata_resolve("sceSaveDataDelete");
    save_search = (SearchFn)runtime_savedata_resolve("sceSaveDataDirNameSearch");
    if (!init || !save_mount || !save_mount2 || !save_umount || !save_set_param || !save_delete || !save_search) {
        printf("FAIL: save data exports missing\n");
        CHECK(aln_test_temp_remove(&fixture, ALN_SOURCE_DIR));
        return 1;
    }
    CHECK(init(NULL) == 0);
    test_create_commit_overwrite();
    test_recovery();
    test_profiles_and_names();
    test_local_players();
    test_saves_of_other_builds();
    test_mount_failures_are_logged();
    test_slow_commit_summary();
    test_repeated_saves();
    test_slow_mount_line();
    test_commit_failures();
#ifdef _WIN32
    test_files_in_use();
#endif
    test_lock_contention();
    runtime_savedata_set_test_hooks(NULL, NULL);
    test_root_guard();
    CHECK(aln_test_temp_remove(&fixture, ALN_SOURCE_DIR));
    printf("savedata tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
