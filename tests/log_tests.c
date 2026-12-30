#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>
#include "long_path.h"
#include "runtime_log.h"
#include "test_root_guard.h"

static int read_all(const char *path, char *out, size_t size) {
    HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    DWORD read = 0;
    const int ok = ReadFile(file, out, (DWORD)(size - 1), &read, NULL) && read < size;
    CloseHandle(file);
    if (!ok) return 0;
    out[read] = 0;
    return 1;
}

static int checks;
/* No output while the log has the standard streams: the exit code names the check. */
#define CHECK(condition, code) do { ++checks; if (!(condition)) return code; } while (0)

int main(void) {
    char log[4200], text[8192];
    AlnTestTemp fixture;
    if (!aln_test_temp_create(&fixture, "aln-log", ALN_SOURCE_DIR)) return 1;
    const char *dir = fixture.path;

    /* ALN-YB9NZA: the dump of a crashed session keeps its number, so the next log is never paired with it. */
    char dump[4200];
    snprintf(dump, sizeof(dump), "%s\\alienation_041.dmp", dir);
    HANDLE stale = CreateFileA(dump, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(stale != INVALID_HANDLE_VALUE, 11);
    CloseHandle(stale);
    char second[4200];
    snprintf(second, sizeof(second), "%s\\alienation_050_2.dmp", dir);
    stale = CreateFileA(second, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(stale != INVALID_HANDLE_VALUE, 11);
    CloseHandle(stale);

    /* A log folder past 260 characters: numbered, continued and written like any other. */
    char deep[1024], first[1024], next[1024];
    void *made = NULL;
    snprintf(deep, sizeof(deep), "%s\\%0200d\\%0120d", dir, 1, 2);
    CHECK(long_paths_enable(), 13);
    CHECK(runtime_log_create(deep, NULL, first, sizeof(first), &made) && strstr(first, "alienation_001.log"), 13);
    CloseHandle((HANDLE)made);
    CHECK(runtime_log_create(deep, NULL, next, sizeof(next), &made) && strstr(next, "alienation_002.log"), 13);
    CloseHandle((HANDLE)made);
    CHECK(!_unlink(first) && !_unlink(next) && !_rmdir(deep), 13);
    *strrchr(deep, '\\') = 0;
    CHECK(!_rmdir(deep), 13);

    const int console = _dup(1); /* the log takes the numbers of the three closed below */
    fflush(NULL);
    _close(0);
    _close(1);
    _close(2);
    CHECK(runtime_log_start(dir, NULL, log, sizeof(log)), 2);
    CHECK(strstr(log, "alienation_051.log"), 12);
    CHECK(_fileno(stdin) >= 0 && _fileno(stdout) >= 0 && _fileno(stderr) >= 0, 3);

    printf("stdout line\n");
    fprintf(stderr, "stderr line\n");
    _write(1, "raw stdout\n", 11);
    _write(2, "raw stderr\n", 11);
    runtime_log_write_direct("direct line\n");
    fflush(NULL);
    runtime_log_flush();

    CHECK(read_all(log, text, sizeof(text)), 4);
    CHECK(strstr(text, "stdout line") && strstr(text, "stderr line") &&
          strstr(text, "raw stdout") && strstr(text, "raw stderr") && strstr(text, "direct line"), 5);

    /* The game process continues the launcher's log once the launcher let go of it. */
    runtime_log_release();
    char continued[4200], missing[4200];
    CHECK(runtime_log_continue(log, continued, sizeof(continued)) && !strcmp(continued, log), 7);
    printf("game line\n");
    fflush(NULL);
    runtime_log_flush();
    CHECK(read_all(log, text, sizeof(text)), 8);
    const char *launcher_line = strstr(text, "stdout line"), *game_line = strstr(text, "game line");
    CHECK(launcher_line && game_line && game_line > launcher_line, 9);
    CHECK(!runtime_log_continue("C:\\aln-missing-folder\\none.log", missing, sizeof(missing)), 10);

    runtime_log_set_detailed(0);
    runtime_log_mark_clean_exit();
    runtime_log_finalize();
    CHECK(GetFileAttributesA(log) == INVALID_FILE_ATTRIBUTES, 6);

    fclose(stdout);
    fclose(stderr);
    CHECK(aln_test_temp_remove(&fixture, ALN_SOURCE_DIR), 1);
    const int length = snprintf(text, sizeof(text), "log tests: %d checks, 0 failures\n", checks);
    return _write(console, text, (unsigned)length) == length ? 0 : 13;
}
