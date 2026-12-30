#ifndef ALN_RUNTIME_H
#define ALN_RUNTIME_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include "runtime_log.h"
#ifdef _WIN32
#include "compat_win.h"
/* No signals on Windows: the exception handler resumes the thread in aln_longjmp
 * (gpu/shim/aln_toggles.h uses the same buffer type). */
typedef aln_jmp_buf sigjmp_buf;
#define sigsetjmp(buffer, save) aln_setjmp(buffer)
#else
#include <setjmp.h>
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* Recovery point for speculative guest memory reads on this thread (probe.c fault handler). */
extern __thread sigjmp_buf *runtime_fault_recover;
#define ABI __attribute__((sysv_abi))
typedef void (ABI *GuestCallback)(void);
/* Ends the process without atexit handlers or C++ static destructors: those would tear down the video core under the
 * window, GPU, audio and guest threads, which keep running. */
static inline __attribute__((noreturn)) void runtime_exit(int status) {
    fprintf(stderr,"Runtime: process ends with status %d\n",status);
    fflush(NULL);
    _Exit(status);
}
/* A STOP: printed above by the caller; the crash report and, on Windows, a minidump follow. */
static inline __attribute__((noreturn)) void runtime_stop(int status) {
    runtime_log_fatal("the runtime stopped the game (see the STOP line above)", status);
}
void runtime_start(uint64_t capabilities);
uintptr_t runtime_resolve(const char *name, int is_data);
void runtime_report(void);
void runtime_finalize(void *dso);
uintptr_t runtime_mutex_resolve(const char *name);
void runtime_mutex_report(void);
uintptr_t runtime_memory_resolve(const char *name);
void runtime_memory_report(void);
int runtime_memory_is_mapped(uintptr_t address, uint64_t size);
/* Windows: commits the guest page holding `address` on its first use; 1 when the access (0 read, 1 write, 8 execute,
 * as the access violation reports it) can be retried. */
int runtime_memory_commit_fault(uintptr_t address, int access);
const char *runtime_import_name(const char *name);
uintptr_t runtime_rwlock_resolve(const char *name);
void runtime_rwlock_report(void);
void runtime_set_libc_tls(const void *data, uint64_t filesz, uint64_t memsz);
void runtime_set_module_tls(uint64_t module, const void *data, uint64_t filesz, uint64_t memsz);
void runtime_set_procparam(void *param);
/* Guest memset (src NULL) / memcpy / memmove ask it first: non-zero when it wrote the bytes itself. */
typedef int (*RuntimeGuestWrite)(void *dst, const void *src, int value, uint64_t size);
void runtime_set_guest_write_hook(RuntimeGuestWrite hook);
void **runtime_application_heap_api(void);
uintptr_t runtime_thread_resolve(const char *name);
void runtime_thread_report(void);
void runtime_set_main_tls(const void *data, uint64_t filesz, uint64_t memsz, uint64_t align);
void runtime_thread_attach_main(void);
int32_t *runtime_errno(void);
int runtime_thread_cancel_pending(void);
void runtime_thread_test_cancel(const char *point);
int runtime_thread_wait_enter(void (*wake)(void *, void *), void *first, void *second);
void runtime_thread_wait_begin(const char *point, void (*wake)(void *, void *), void *first, void *second);
void runtime_thread_wait_end(void);
void runtime_thread_sleep_ns(uint64_t ns);
void runtime_thread_wake_condition(void *cond, void *mutex);
/* ALN_BOOT_DIAGNOSTIC: the calling thread's current blocking wait (NULL ends it); `point` must be a literal. */
void runtime_thread_track_waits(int enabled);
int runtime_thread_tracking_waits(void);
void runtime_thread_note_wait(const char *point, uintptr_t object);
/* The calling guest thread is inside the GPU cache's handler for a fault on GPU memory (async-signal-safe). */
void runtime_thread_fault_enter(uintptr_t address, int write);
void runtime_thread_fault_leave(void);
/* `target`, or a wrapper that records the wait for a blocking import the GPU library serves. */
uintptr_t runtime_thread_track_import(const char *name, uintptr_t target);
/* `begin` before each tracked sceKernelWaitEqueue; `timed_out` with its token when the wait ends in
 * ETIMEDOUT with a timeout. */
void runtime_thread_set_equeue_timeout_hook(uint64_t (*begin)(void),
                                            void (*timed_out)(int64_t queue, uint32_t timeout_us, uint64_t token));
void runtime_thread_diag_dump(void);
void runtime_sema_diag_dump(void);
uintptr_t runtime_sema_resolve(const char *name);
uintptr_t runtime_fiber_resolve(const char *name);
void runtime_fiber_report(void);
uintptr_t runtime_audio_resolve(const char *name);
void runtime_audio_report(void);
/* AudioOut for the runtime's other audio libraries: the paced SDL3 path the game's own ports use, at 48 kHz. */
int32_t runtime_audio_out_init(void);
int32_t runtime_audio_out_open(int32_t type, uint32_t frames, uint32_t param);
int32_t runtime_audio_out_output(int32_t handle, const void *data);
int32_t runtime_audio_out_close(int32_t handle);
uintptr_t runtime_audio3d_resolve(const char *name);
void runtime_audio3d_report(void);
uintptr_t runtime_ajm_resolve(const char *name);
void runtime_ajm_report(void);
uintptr_t runtime_json_resolve(const char *name);
void runtime_json_report(void);
uintptr_t runtime_aln_resolve(const char *name);
void runtime_aln_set_neo_mode(int on);
/* Direct memory on top of the retail pool, for the larger GPU heap of a larger render target; before the first query. */
void runtime_memory_set_direct_extra(uint64_t bytes);
/* The last guest memory maps and unmaps as "Runtime: memory op" lines; a range holding `focus` is marked. */
size_t runtime_memory_recent(char *out, size_t size, uintptr_t focus);
void runtime_set_language(int ps4_language);
void runtime_user_login(int player);
int runtime_user_player(int32_t user);
uintptr_t runtime_font_resolve(const char *name);
/* The accented letters composed into the font atlas, `cell` pixels square; the data must outlive the process's fonts. */
uintptr_t runtime_eventflag_resolve(const char *name);
/* The alienation.ini whose keyboard bindings the pad reads, once, at the first sample. */
void runtime_pad_set_settings(const char *settings_file);
/* 1 when the slot is Player 1 or has a live gamepad; 0 for a slot the game may drive with AI. */
int runtime_pad_slot_human(int slot);
uintptr_t runtime_pad_resolve(const char *name);
void runtime_pad_report(void);
void runtime_pad_set_diag_sink(void (*sink)(const char *line));
void runtime_sema_report(void);
unsigned runtime_sema_waiters(uint32_t id);
uintptr_t runtime_time_resolve(const char *name);
void runtime_content_configure(const uint32_t values[5]);
int runtime_content_addon(const char *label, const char *host);
void runtime_content_load_addons(const char *app0);
uintptr_t runtime_content_resolve(const char *name);
void runtime_content_report(void);
typedef struct { const char *name; void *function; } RuntimeExport;
#define RUNTIME_LOOKUP(table, nid) runtime_lookup(table, sizeof(table)/sizeof(*(table)), nid)
const char *runtime_symbol(const char *nid);
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid);
uintptr_t runtime_kernel_resolve(const char *name);
uintptr_t runtime_file_resolve(const char *name);
uintptr_t runtime_services_resolve(const char *name);
uintptr_t runtime_users_resolve(const char *name);
/* 1 once the game polled sceUserServiceGetEvent: its user manager knows the initial user. */
int runtime_user_events_polled(void);
int32_t runtime_user_initial_id(void);
enum { RUNTIME_SYSTEM_EVENT_BYTES = 0xc0 };
typedef struct {
    uint32_t type;
    int32_t user;
    uint32_t service;
    unsigned char reserved[RUNTIME_SYSTEM_EVENT_BYTES - 12];
} RuntimeEntitlementEvent;
/* Queues one SceSystemServiceEvent (eventType @0, data @4; at most 0xc0 bytes) for sceSystemServiceReceiveEvent; 0 when
 * the queue is full. */
int runtime_system_event_push(const void *event, size_t size);
/* Online play for this process (runtime_online.cpp): reads the settings, the profile's online identity and the game
 * build ("CUSA00062-1.00"; NULL for an unknown build, which stays offline), then configures the NP layer. Before the
 * imports are bound. */
void runtime_online_configure(const char *settings_file, const char *user_dir, const char *build);
/* Once the scripts are patched: which of the changes to the simulation they have. The lobby is told, so the link to it
 * starts here. */
void runtime_online_scripts_ready(int corrections, int levels);
int runtime_online_active(void);
/* Online Play as the settings and ALN_ONLINE ask for it, even when the game stays offline (no identity, unknown build). */
int runtime_online_requested(void);
/* The process is ending: the room and the lobby link are left cleanly (a second at most), so the squad and the friends see
 * the player go at once instead of after the lobby's grace period. */
void runtime_online_leave(void);
/* What the network status box shows: ONLINE_STATUS_* (online_status.h); logs each change. */
int runtime_online_status(void);
/* Matching2 and the game's P2P socket while online play is on; 0 otherwise or for another import. */
uintptr_t runtime_online_resolve(const char *name);
/* Lobby messages, the endpoint exchange and the queued Matching2 callbacks, on the thread calling sceNpCheckCallback. */
void runtime_online_pump(void);
/* The initial user signed in as `online_id` (16 characters at most), the network connected at `ip` (host byte
 * order). Off: runtime_np_resolve answers nothing and runtime_services.c keeps the offline behaviour. */
void runtime_np_configure(int enabled, uint64_t account, const char *online_id, uint32_t ip);
int runtime_np_enabled(void);
/* Called at the end of every sceNpCheckCallback while online play is on. */
void runtime_np_set_pump(void (*pump)(void));
/* Asked by sceNpAuthPollAsync: nonzero once the UNX service may start (docs/UNX.md). */
void runtime_np_set_unx_ready(int (*ready)(void));
/* 1 when the online id is the signed-in user's. */
int runtime_np_is_local_online_id(const char *online_id);

/* The NpScore calls of the game, served by the host (runtime_score.cpp). Null hooks answer "signed out". */
typedef struct NpScoreHooks {
    int32_t (*create_request)(void);
    int32_t (*delete_request)(int32_t request);
    int32_t (*abort_request)(int32_t request);
    int32_t (*poll)(int32_t request, int32_t *result);
    int32_t (*record_score)(int32_t request, int32_t board, int64_t score, const void *game_info, uint32_t *tmp_rank);
    int32_t (*get_range)(int32_t request, int32_t board, int32_t start, void *ranks, uint64_t ranks_size, void *infos,
                         uint64_t infos_size, uint64_t count, uint64_t *last_sort, uint32_t *total);
    int32_t (*get_friends)(int32_t request, int32_t board, void *ranks, uint64_t ranks_size, void *infos, uint64_t infos_size,
                           uint64_t count, uint64_t *last_sort, uint32_t *total, const void *option);
    int32_t (*get_by_np_id)(int32_t request, int32_t board, const void *np_ids, uint64_t np_ids_size, void *ranks,
                            uint64_t ranks_size, void *infos, uint64_t infos_size, uint64_t count, uint64_t *last_sort,
                            uint32_t *total);
    int32_t (*get_board_info)(int32_t request, int32_t board, void *info);
} NpScoreHooks;
void runtime_services_set_score_hooks(const NpScoreHooks *hooks);
/* The game was told its user signed in. */
int runtime_np_signed_in(void);
uintptr_t runtime_np_resolve(const char *name);
void runtime_file_report(void);
/* -1 with nothing changed when a folder is longer than ALN_FOLDER_PATH_MAX (long_path.h). */
int runtime_file_configure(const char *app0, const char *user);
int runtime_file_mount(const char *guest, const char *host);
void runtime_file_unmount(const char *guest);
typedef struct {
    uint64_t offset, size;
    const void *data;
} RuntimeFilePatch;
/* The guest sees `guest` as `length` bytes: the host file, zeros past its end, and the patches on top. The patches'
 * data is borrowed and must outlive the process. Before the guest starts only. A path registered again with the same
 * length gets the new patches on top of the earlier ones. -1 with nothing registered when the table is full, the path
 * already has an overlay of another length or a patch falls outside `length`. */
int runtime_file_overlay(const char *guest, uint64_t length, const RuntimeFilePatch *patches, size_t count);
int runtime_file_translate(const char *guest, char *out, size_t size);
int64_t runtime_file_open(const char *path, int flags, int mode);
int64_t runtime_file_close(int fd);
int64_t runtime_file_read(int fd, void *buffer, uint64_t size);
int64_t runtime_file_pread(int fd, void *buffer, uint64_t size, int64_t offset);
/* Called after every successful read with the guest path, the file offset and the size (Discord presence). It runs on
 * the reading thread and must not block. */
void runtime_file_set_read_observer(void (*observe)(const char *guest, uint64_t offset, uint64_t size));
int64_t runtime_file_write(int fd, const void *buffer, uint64_t size);
int64_t runtime_file_lseek(int fd, int64_t offset, int whence);
int64_t runtime_file_stat(const char *path, void *guest_stat);
int64_t runtime_file_fstat(int fd, void *guest_stat);
int64_t runtime_file_getdents(int fd, char *buffer, uint64_t size, int64_t *base);
void runtime_thread_keys_cleanup(void);
/* Guest-visible errno values are FreeBSD's. */
int32_t runtime_guest_errno(int host_errno);
void *runtime_low_map(size_t size, int prot);
#ifndef _WIN32
/* Stacks below 1 TiB with a guard page at the bottom; released stacks are reused. */
void *runtime_stack_acquire(size_t size);
void runtime_stack_release(void *stack, size_t size);
#endif
/* Windows: reserves the PS4 user address range as a placeholder (no-op elsewhere). */
void runtime_memory_reserve(void);
/* Creates the guest memory pool and commits a first page; nonzero when that fails. */
int runtime_memory_prepare(void);
uintptr_t runtime_rtc_resolve(const char *name);
const char *runtime_file_user_dir(void);
void runtime_savedata_configure(const char *title);
/* The game build about to write saves: a save another build wrote last is copied before this one writes it. */
void runtime_savedata_set_build(const char *build);
/* Turns a save folder into what the running build can read (OPEN) and back into its form at rest (REST). ASK: 1 when OPEN
 * would change it. 0: nothing changed; negative: the folder must not be used. */
enum { RUNTIME_SAVE_ASK, RUNTIME_SAVE_OPEN, RUNTIME_SAVE_REST };
typedef int (*RuntimeSaveBridge)(const char *dir, int step);
void runtime_savedata_set_bridge(RuntimeSaveBridge settle);
/* Installs the bridge that keeps the characters of game builds apart which cannot read each other's (docs/BUILD_PARITY.md). */
void runtime_save_builds_configure(const char *build);
/* The profile's per-character integrity marks (unx_integrity.json), kept from here on (docs/UNX.md). */
void runtime_integrity_configure(const char *user_dir);
/* Whether each write of those marks reaches the disk before it takes the place of the last one. */
void runtime_integrity_flush(int on);
/* The process ends: what no file has yet gets one more try, which takes a second at most. */
void runtime_integrity_finish(void);
/* Called with the host directory of a save after it was mounted and after the game's commit of it succeeded. The second also
 * comes when the finished save waits as <host>.aln-work, marked by <host>.aln-commit, to take the place of the last one. */
void runtime_savedata_set_listener(void (*mounted)(const char *host), void (*committed)(const char *host));
/* Called with a save folder when it is mounted, before the game reads it; nonzero means the folder was changed. */
void runtime_savedata_set_normalizer(int (*normalize)(const char *dir));
/* The process ends: a save another thread is writing, and its marks, get up to `wait_ms` to be complete. */
void runtime_savedata_finish(uint32_t wait_ms);
uintptr_t runtime_savedata_resolve(const char *name);
void runtime_savedata_report(void);
/* Tests only: a controlled clock (NULL restores the host clock) and a callback as each save phase begins. */
void runtime_savedata_set_test_hooks(uint64_t (*clock)(void), void (*phase)(const char *));
/* Tests only: what the system answers to a flush (0, or -1 with errno). NULL restores the system. */
void runtime_savedata_set_test_sync(int (*sync)(int fd));
/* OrbisSaveDataParam (1328 bytes) of a save directory of the current title. */
#define RUNTIME_SAVE_PARAM_SIZE 1328
int runtime_savedata_param(int32_t user, const char *dir, void *param);
int runtime_savedata_icon(int32_t user, const char *dir, char *out, size_t size);
void runtime_thread_attach_host(const char *name);
/* Name of a guest thread handle, or NULL when it is not a live thread. */
const char *runtime_thread_name(void *handle);
uint64_t runtime_memory_flexible_available(void);
#ifdef __cplusplus
}
#endif
#endif
