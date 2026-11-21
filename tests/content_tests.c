#define _GNU_SOURCE
#include "runtime.h"
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#include <winioctl.h>
#define make_dir(p) _mkdir(p)
#define change_dir(p) _chdir(p)
#define current_dir(p, n) _getcwd(p, n)
#define remove_dir(p) _rmdir(p)
#define dup_fd _dup
#define dup2_fd _dup2
#define close_fd _close
#define fileno_fd _fileno
#else
#include <unistd.h>
#define make_dir(p) mkdir(p, 0700)
#define change_dir(p) chdir(p)
#define current_dir(p, n) getcwd(p, n)
#define remove_dir(p) rmdir(p)
#define dup_fd dup
#define dup2_fd dup2
#define close_fd close
#define fileno_fd fileno
#endif

static char test_directory[512], original_directory[4096];
static int event_queue_full;

void runtime_log_fatal(const char *what, int status) {
    fprintf(stderr, "%s\n", what ? what : "fatal");
    fflush(NULL);
    _Exit(status);
}

static void cleanup(void) {
#ifdef _WIN32
    RemoveDirectoryA("content-test-data/escape-link");
#else
    unlink("content-test-data/escape-link");
#endif
    remove("content-quiet.log");
    remove("content-test-outside/secret.txt");
    remove_dir("content-test-outside");
    remove("content-test-data/probe.txt");
    remove_dir("content-test-data");
    remove("content-test-user/data/rename-source.txt");
    remove("content-test-user/data/save.bin");
    remove_dir("content-test-user/temp0");
    remove_dir("content-test-user/download0");
    remove_dir("content-test-user/data");
    remove_dir("content-test-user");
    change_dir(original_directory);
    remove_dir(test_directory);
}

static int checks, failures;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            ++failures;                                                                                                \
            printf("FAIL %d: %s\n", __LINE__, #c);                                                                     \
        }                                                                                                              \
    } while (0)

static int32_t error_slot;
static int entitlement_events;
int32_t runtime_user_initial_id(void) { return 1; }
int runtime_system_event_push(const void *event, size_t size) {
    uint32_t type, user, service;
    CHECK(size == 0xc0);
    memcpy(&type, event, 4);
    memcpy(&user, (const char *)event + 4, 4);
    memcpy(&service, (const char *)event + 8, 4);
    CHECK(type == 0x10000003 && user == 1 && service == 0);
    ++entitlement_events;
    return !event_queue_full;
}
int32_t *runtime_errno(void) { return &error_slot; }
int32_t runtime_guest_errno(int host) { return host; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(table[i].name, name))
            return (uintptr_t)table[i].function;
    return 0;
}

#ifdef _WIN32
static int create_junction(const char *link_path, const char *target_rel) {
    char target_abs[MAX_PATH];
    if (!_fullpath(target_abs, target_rel, sizeof(target_abs)))
        return 0;
    wchar_t wlink[MAX_PATH], wtarget[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, link_path, -1, wlink, MAX_PATH) ||
        !MultiByteToWideChar(CP_UTF8, 0, target_abs, -1, wtarget, MAX_PATH))
        return 0;
    CreateDirectoryW(wlink, NULL);
    HANDLE handle = CreateFileW(wlink, GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (handle == INVALID_HANDLE_VALUE)
        return 0;
    struct {
        DWORD tag;
        WORD length, reserved, sub_offset, sub_length, print_offset, print_length;
        wchar_t text[1024];
    } data;
    memset(&data, 0, sizeof(data));
    wchar_t sub[MAX_PATH + 8];
    swprintf(sub, sizeof(sub) / sizeof(sub[0]), L"\\??\\%ls", wtarget);
    size_t sub_chars = wcslen(sub), print_chars = wcslen(wtarget);
    data.tag = IO_REPARSE_TAG_MOUNT_POINT;
    data.sub_length = (WORD)(sub_chars * 2);
    data.print_offset = (WORD)((sub_chars + 1) * 2);
    data.print_length = (WORD)(print_chars * 2);
    memcpy(data.text, sub, (sub_chars + 1) * 2);
    memcpy((char *)data.text + data.print_offset, wtarget, (print_chars + 1) * 2);
    data.length = (WORD)(8 + data.print_offset + data.print_length + 2);
    DWORD done = 0;
    BOOL ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, (DWORD)(8 + data.length), NULL, 0, &done, NULL);
    CloseHandle(handle);
    return ok ? 1 : 0;
}
#endif

typedef struct {
    char label[17], padding[3];
    uint32_t status;
} Info;
typedef int32_t(ABI *Load)(uint16_t);
typedef int32_t(ABI *Init)(const void *, void *);
typedef int32_t(ABI *List)(uint32_t, void *, uint32_t, uint32_t *);
typedef int32_t(ABI *Get)(uint32_t, const void *, void *);
typedef int32_t(ABI *Mount)(uint32_t, const void *, void *);
typedef int32_t(ABI *Enqueue)(uint32_t, const void *);

static const char *const kCatalogLabels[19] = {
    "ANALLWEAPONS0001", "ANBULLETCOLOR001", "ANBULLETCOLOR002", "ANBULLETCOLOR003", "ANBULLETCOLORPKG",
    "CONQUERORSPACK00", "ANLASERGUN000001", "ANLEVEL15HEALER1", "ANLEVEL15NINJA01", "ANLEVEL15TANK001",
    "ANSPHEREGUN00001", "ANSTARTLEVEL0015", "ANSUITPAINT00001", "ANSUITPAINT00002", "ANSUITPAINT00003",
    "ANSUITPAINTPKG01", "SURVIVORSPACK000", "ANVORTEXGRENADE1", "ANWEAPONHACK0001",
};

int main(int argc, char **argv) {
    const int empty = argc == 2 && !strcmp(argv[1], "--empty");
    const int one = argc == 2 && !strcmp(argv[1], "--one");
    const int limit = argc == 2 && !strcmp(argv[1], "--limit");
    event_queue_full = argc == 2 && !strcmp(argv[1], "--queue-full");
    if (!current_dir(original_directory, sizeof(original_directory)))
        return 1;
#ifdef _WIN32
    char temporary[512];
    if (!GetTempPathA(sizeof(temporary), temporary) || !GetTempFileNameA(temporary, "aln", 0, test_directory))
        return 1;
    if (remove(test_directory) || make_dir(test_directory))
        return 1;
#else
    strcpy(test_directory, "/tmp/aln-content-XXXXXX");
    if (!mkdtemp(test_directory))
        return 1;
#endif
    if (change_dir(test_directory))
        return 1;
    atexit(cleanup);

    make_dir("content-test-data");
    make_dir("content-test-outside");
    FILE *f = fopen("content-test-data/probe.txt", "wb");
    CHECK(f != NULL);
    if (f) {
        fputs("DLC payload", f);
        fclose(f);
    }
    f = fopen("content-test-outside/secret.txt", "wb");
    CHECK(f != NULL);
    if (f) {
        fputs("outside", f);
        fclose(f);
    }

    runtime_file_configure("content-test-data", "content-test-user");
    uint32_t parameters[5] = {3, 0, 0, 0, 0};
    runtime_content_configure(parameters);
    CHECK(runtime_content_addon("../INVALIDLABEL00", "content-test-data") != 0);
    CHECK(runtime_content_addon("short", "content-test-data") != 0);
    CHECK(runtime_content_addon("lowercase0000001", "content-test-data") != 0);
    CHECK(runtime_content_addon("ANALLWEAPONS0001", "") != 0);

    if (one) {
        CHECK(!runtime_content_addon(kCatalogLabels[0], "content-test-data"));
        CHECK(runtime_content_addon(kCatalogLabels[0], "content-test-data") != 0);
    } else if (limit) {
        for (unsigned i = 0; i < 256u; ++i) {
            char label[17];
            snprintf(label, sizeof(label), "TESTDLC%09u", i);
            CHECK(!runtime_content_addon(label, "content-test-data"));
        }
        CHECK(runtime_content_addon("TESTDLC000000256", "content-test-data") != 0);
    } else if (!empty) {
        for (unsigned i = 0; i < 19u; ++i) {
            CHECK(!runtime_content_addon(kCatalogLabels[i], "content-test-data"));
        }
        CHECK(runtime_content_addon(kCatalogLabels[0], "content-test-data") != 0);
    }

    Load load = (Load)runtime_content_resolve("g8cM39EUZ6o#libSceSysmodule");
    Init init = (Init)runtime_content_resolve("R9lA82OraNs#libSceAppContent");
    List list = (List)runtime_content_resolve("xnd8BJzAxmk#libSceAppContent");
    Get get = (Get)runtime_content_resolve("m47juOmH0VE#libSceAppContent");
    Mount mount = (Mount)runtime_content_resolve("VANhIWcqYak#libSceAppContent");
    Enqueue enqueue = (Enqueue)runtime_content_resolve("7gxh+5QubhY#libSceAppContent");
    CHECK(load && init && list && get && mount && enqueue);

    unsigned char reserved[40] = {0}, boot[40];
    CHECK(!load(0xb4));
    CHECK(!init(reserved, boot));
    CHECK(entitlement_events == (empty ? 0 : 1));

    if (empty) {
        uint32_t hits = 999;
        Info info;
        char point[16];
        CHECK(!list(0, NULL, 0, &hits) && hits == 0);
        CHECK(get(0, kCatalogLabels[0], &info) != 0);
        CHECK(mount(0, kCatalogLabels[0], point) != 0);
        printf("%d checks, %d failures (no DLC installed)\n", checks, failures);
        return failures ? 1 : 0;
    }

    if (one) {
        uint32_t hits = 999;
        Info entries[4];
        memset(entries, 0xaa, sizeof(entries));
        CHECK(!list(0, NULL, 0, &hits) && hits == 1);
        CHECK(!list(0, entries, 4, &hits) && hits == 1);
        CHECK(!strcmp(entries[0].label, kCatalogLabels[0]) && entries[0].status == 4);
        CHECK((unsigned char)entries[1].label[0] == 0xaa);
        Info info;
        CHECK(!get(0, kCatalogLabels[0], &info) && info.status == 4);
        CHECK(get(0, kCatalogLabels[1], &info) != 0);
        char point[16];
        CHECK(!mount(0, kCatalogLabels[0], point) && !strcmp(point, "/addcont0"));
        printf("%d checks, %d failures (1 DLC installed)\n", checks, failures);
        return failures ? 1 : 0;
    }

    if (limit) {
        uint32_t hits = 0;
        char point[16];
        CHECK(!list(0, NULL, 0, &hits) && hits == 256);
        for (unsigned i = 0; i < 256; ++i) {
            char label[17];
            snprintf(label, sizeof(label), "TESTDLC%09u", i);
            CHECK(!mount(0, label, point));
        }
        CHECK(!strcmp(point, "/addcont255"));
        printf("%d checks, %d failures (256 DLC limit)\n", checks, failures);
        return failures ? 1 : 0;
    }

    CHECK(runtime_content_addon("TESTDLC999999999", "content-test-data") != 0);
    uint32_t hits = 999;
    CHECK(!list(0, NULL, 0, &hits) && hits == 19);
    CHECK(!list(1, NULL, 0, &hits) && hits == 0);
    CHECK(list(8, NULL, 0, &hits) != 0);
    CHECK(list(0, NULL, 0, NULL) != 0);

    struct {
        Info entries[2];
        unsigned char guard[24];
    } bounded;
    memset(&bounded, 0xaa, sizeof(bounded));
    CHECK(!list(0, bounded.entries, 2, &hits) && hits == 2);
    CHECK(!strcmp(bounded.entries[0].label, kCatalogLabels[0]) && bounded.entries[0].status == 4);
    for (unsigned i = 0; i < sizeof(bounded.guard); ++i)
        CHECK(bounded.guard[i] == 0xaa);

    Info many[24];
    memset(many, 0xaa, sizeof(many));
    CHECK(!list(0, many, 24, &hits) && hits == 19);
    CHECK((unsigned char)many[19].label[0] == 0xaa);

    Info info;
    CHECK(!get(0, kCatalogLabels[18], &info) && info.status == 4);
    CHECK(get(1, kCatalogLabels[18], &info) != 0);
    CHECK(get(0, "UNKNOWN000000000", &info) != 0);
    CHECK(!enqueue(0, kCatalogLabels[18]));
    CHECK(enqueue(0, "UNKNOWN000000000") != 0);

    for (unsigned i = 0; i < 19; ++i) {
        char point[16], guest[80], expected[16], host[512];
        CHECK(!mount(0, kCatalogLabels[i], point));
        snprintf(expected, sizeof(expected), "/addcont%u", i);
        CHECK(!strcmp(point, expected));
        snprintf(guest, sizeof(guest), "%s/probe.txt", point);
        CHECK(!runtime_file_translate(guest, host, sizeof(host)));
        int fd = (int)runtime_file_open(guest, 0, 0);
        CHECK(fd >= 0);
        if (fd >= 0) {
            char data[12] = {0};
            CHECK(runtime_file_read(fd, data, 11) == 11);
            CHECK(!strcmp(data, "DLC payload"));
            runtime_file_close(fd);
        }
        CHECK(runtime_file_open(guest, 1, 0) == -EROFS);
    }

    char point[16];
    CHECK(mount(0, "UNKNOWN000000000", point) != 0);
    CHECK(!mount(0, kCatalogLabels[18], point)); /* remount is idempotent */

    /* Repeated AppContent queries/mounts/enqueues must stay silent (no per-call log spam). */
    fflush(stdout);
    int saved_stdout = dup_fd(fileno_fd(stdout));
    FILE *quiet_log = fopen("content-quiet.log", "wb+");
    CHECK(saved_stdout >= 0 && quiet_log != NULL);
    if (saved_stdout >= 0 && quiet_log) {
        dup2_fd(fileno_fd(quiet_log), fileno_fd(stdout));
        for (unsigned round = 0; round < 5; ++round) {
            for (unsigned i = 0; i < 19; ++i) {
                uint32_t quiet_hits = 0;
                Info quiet_info;
                char quiet_point[16];
                CHECK(!list(0, NULL, 0, &quiet_hits) && quiet_hits == 19);
                CHECK(!get(0, kCatalogLabels[i], &quiet_info) && quiet_info.status == 4);
                CHECK(!mount(0, kCatalogLabels[i], quiet_point));
                CHECK(!enqueue(0, kCatalogLabels[i]));
            }
        }
        fflush(stdout);
        dup2_fd(saved_stdout, fileno_fd(stdout));
        close_fd(saved_stdout);
        fseek(quiet_log, 0, SEEK_END);
        const long quiet_bytes = ftell(quiet_log);
        fclose(quiet_log);
        remove("content-quiet.log");
        CHECK(quiet_bytes == 0);
    } else {
        if (saved_stdout >= 0)
            close_fd(saved_stdout);
        if (quiet_log)
            fclose(quiet_log);
    }

    char host[512];
    CHECK(runtime_file_translate("/addcont0/../probe.txt", host, sizeof(host)) != 0);
    CHECK(runtime_file_translate("/addcont0/..\\outside.txt", host, sizeof(host)) != 0);
    CHECK(runtime_file_translate("/addcont0/probe.txt:stream", host, sizeof(host)) != 0);

#ifdef _WIN32
    if (create_junction("content-test-data/escape-link", "content-test-outside")) {
        CHECK(runtime_file_translate("/addcont0/escape-link/secret.txt", host, sizeof(host)) == EACCES);
        CHECK(runtime_file_open("/addcont0/escape-link/secret.txt", 0, 0) == -EACCES);
    }
#else
    if (symlink("../content-test-outside", "content-test-data/escape-link") == 0) {
        CHECK(runtime_file_translate("/addcont0/escape-link/secret.txt", host, sizeof(host)) == EACCES);
        CHECK(runtime_file_open("/addcont0/escape-link/secret.txt", 0, 0) == -EACCES);
    }
#endif

    typedef int64_t(ABI * PathOp)(const char *);
    typedef int64_t(ABI * Make)(const char *, int);
    typedef int64_t(ABI * Rename)(const char *, const char *);
    typedef int64_t(ABI * Truncate)(const char *, int64_t);
    CHECK(((PathOp)runtime_file_resolve("unlink"))("/addcont0/probe.txt") == -1 && error_slot == EROFS);
    CHECK(((PathOp)runtime_file_resolve("rmdir"))("/addcont0") == -1 && error_slot == EROFS);
    CHECK(((Make)runtime_file_resolve("mkdir"))("/addcont0/new", 0700) == -1 && error_slot == EROFS);
    CHECK(((Rename)runtime_file_resolve("rename"))("/addcont0/probe.txt", "/data/stolen.txt") == -1 &&
          error_slot == EROFS);
    f = fopen("content-test-user/data/rename-source.txt", "wb");
    CHECK(f != NULL);
    if (f) {
        fputs("preserve", f);
        fclose(f);
    }
    CHECK(((Rename)runtime_file_resolve("rename"))("/data/rename-source.txt", "/addcont0/probe.txt") == -1 &&
          error_slot == EROFS);
    CHECK(((Truncate)runtime_file_resolve("truncate"))("/addcont0/probe.txt", 0) == -1 && error_slot == EROFS);
    CHECK(runtime_file_open("/addcont0/new.txt", 0x200, 0600) == -EROFS);

    /* User/save data mount remains writable and unaffected by read-only DLC mounts. */
    int save_fd = (int)runtime_file_open("/data/save.bin", 0x202, 0644);
    CHECK(save_fd >= 0);
    if (save_fd >= 0) {
        CHECK(runtime_file_write(save_fd, "save", 4) == 4);
        runtime_file_close(save_fd);
    }

    Load unload = (Load)runtime_content_resolve("eR2bZFAAU0Q#libSceSysmodule");
    CHECK(!unload(0xb4));
    CHECK(!load(0xb4));
    CHECK(!init(reserved, boot));
    CHECK(entitlement_events == 1);

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
