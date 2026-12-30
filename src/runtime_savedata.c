/* libSceSaveData on host directories:
 *   <user>/savedata/<user id>/<title id>/<dir name>/        files the game writes
 *   <user>/savedata/<user id>/<title id>/<dir name>.sce_sys/ param.bin, icon0.png
 *   <user>/savedata/<user id>/<title id>.memory/memory.dat  SaveDataMemory
 * A mounted directory appears to the guest as /savedata0../savedata15.
 * Metadata lives beside the directory so the guest's own files are untouched.
 *
 * As on the console, a writable mount is committed when it is unmounted: the guest works on <dir>.in-use.aln-work, a name
 * version 0.3.0, which takes no lock, never touches. The unmount makes it <dir>.aln-work and swaps it in. <dir>.aln-commit
 * marks that as complete, so an interrupted swap finishes at the next mount, and a copy without it (the game stopped
 * before unmounting) is dropped. A read-only mount whose build needs
 * another view of the characters works on such a copy too. */
#define _GNU_SOURCE
#include "runtime.h"
#include "aln_runtime_perf.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "disk_sync.h"
#include "file_lock.h"
#include "long_path_dir.h"
#ifndef _WIN32
#include <ftw.h>
#endif

#define ERR_PARAMETER ((int32_t)0x809F0000)
#define ERR_NOT_INITIALIZED ((int32_t)0x809F0001)
#define ERR_NOT_MOUNTED ((int32_t)0x809F0004)
#define ERR_EXISTS ((int32_t)0x809F0007)
#define ERR_NOT_FOUND ((int32_t)0x809F0008)
#define ERR_INTERNAL ((int32_t)0x809F000B)
#define ERR_MOUNT_FULL ((int32_t)0x809F000C)
#define ERR_BAD_MOUNTED ((int32_t)0x809F000D)
#define ERR_INVALID_USER ((int32_t)0x809F0011)
#define ERR_MEMORY_NOT_READY ((int32_t)0x809F0012)
#define MODE_RDONLY 1
#define MODE_CREATE 4
#define MODE_COPY_ICON 16
#define MODE_CREATE2 32
#define SLOTS 16
#define WORK_SUFFIX ".aln-work"
#define USE_SUFFIX ".in-use" WORK_SUFFIX
#define OLD_SUFFIX ".aln-old"
#define COMMIT_SUFFIX ".aln-commit"
#define TEMP_SUFFIX ".aln-tmp"
#define KEPT_SUFFIX ".aln-kept"
/* These names are long enough for versions of the port that do not know it: their directory search leaves out names of 32 characters. */
#define BUILD_SUFFIX ".written-by-game-version.aln-build"
#define LOCK_SUFFIX ".one-game-at-a-time-writes.aln-lock"
#define LOCK_WAIT_MS 5000

typedef struct { char data[10]; char pad[6]; } TitleId;
typedef struct { char data[32]; } DirName;
typedef struct { char data[16]; } MountPoint;
typedef struct {
    char title[128], subtitle[128], detail[1024];
    uint32_t user_param; int32_t pad;
    int64_t mtime;
    uint8_t reserved[32];
} Param;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; const void *fingerprint;
                 uint64_t blocks; uint32_t mode; uint8_t reserved[32]; } Mount1;
typedef struct { int32_t user; int32_t pad; const DirName *dir; uint64_t blocks; uint32_t mode;
                 uint8_t reserved[32]; int32_t pad2; } Mount2;
typedef struct { MountPoint point; uint64_t required_blocks; uint32_t unused, status; uint8_t reserved[28]; int32_t pad; } MountResult;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; uint32_t unused;
                 uint8_t reserved[32]; int32_t pad2; } Delete;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; uint32_t key, order;
                 uint8_t reserved[32]; } SearchCond;
typedef struct { uint64_t blocks, free_blocks; uint8_t reserved[32]; } SearchInfo;
typedef struct { uint32_t hits; int32_t pad; DirName *names; uint32_t names_capacity, set_count;
                 Param *params; SearchInfo *infos; uint8_t reserved[12]; int32_t pad2; } SearchResult;
typedef struct { const void *buffer; uint64_t buffer_size, data_size; uint8_t reserved[32]; } Icon;
_Static_assert(sizeof(Param)==1328,"OrbisSaveDataParam layout");
_Static_assert(sizeof(Mount1)==80 && sizeof(Mount2)==64,"OrbisSaveDataMount layouts");
_Static_assert(sizeof(MountResult)==64,"OrbisSaveDataMountResult layout");
_Static_assert(sizeof(SearchCond)==64 && sizeof(SearchResult)==56,"dir name search layouts");

enum { PH_LOCK, PH_RECOVER, PH_COPY, PH_SYNC, PH_MARK, PH_SWAP, PH_CLEANUP, PHASES };
static const char *const phase_names[PHASES]={"lock wait","recovery","work copy","file sync","commit mark","swap","cleanup"};
#define SLOW_MOUNT_MS 250
typedef struct { uint64_t ms[PHASES], files, bytes; } SaveTiming;

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int initialized;
static char title_id[16]="UNKNOWN", game_build[32]="";
/* Save operations in progress, read by the stall watchdog without the save lock (a slow commit holds it). A record is
 * claimed by a compare-and-swap of `seq`; its other fields are atomic on their own. */
#define TRACKED_OPS 4
#define SEQ_UNKNOWN UINT64_MAX
typedef struct { uint64_t seq, since, phase_since; const char *op, *phase; } Activity;
static Activity activity[TRACKED_OPS];
static uint64_t operations, last_seq, last_end, last_total, last_slowest_ms;
static const char *last_slowest;
static int last_failed;

static struct { int used, writable, view; FileLock save_lock; char host[700], work[720], meta[700], name[33]; uint64_t blocks, seq, mounted_at, content;
                SaveTiming timing; Activity *activity; } slots[SLOTS];
static char memory_path[720];
static uint64_t memory_size;
static size_t mounts_done, commits_done, memory_writes;
static unsigned saving; /* unmounts whose save or marks are not written yet */

static uint64_t host_clock_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
static uint64_t (*clock_ms)(void)=host_clock_ms;
static int flushing=1;
void runtime_savedata_set_test_flush(int on) { flushing=on; }
static DiskSyncCall sync_call=disk_sync_call;
void runtime_savedata_set_test_sync(int (*sync)(int fd)) { sync_call=sync ? sync : disk_sync_call; }
static int flush_file(int fd) { return flushing ? disk_sync_with(sync_call,fd) : 0; }
static void (*phase_entered)(const char *phase);
void runtime_savedata_set_test_hooks(uint64_t (*clock)(void), void (*phase)(const char *)) {
    clock_ms=clock ? clock : host_clock_ms;
    phase_entered=phase;
}
static void relabel(Activity *a, const char *op) {
    if (!a) return;
    __atomic_store_n(&a->since,clock_ms(),__ATOMIC_RELAXED);
    __atomic_store_n(&a->phase,(const char *)NULL,__ATOMIC_RELAXED);
    __atomic_store_n(&a->op,op,__ATOMIC_RELEASE);
}
static Activity *claim(uint64_t seq, const char *op) {
    for (int i=0;i<TRACKED_OPS;++i) {
        uint64_t unused=0;
        if (__atomic_compare_exchange_n(&activity[i].seq,&unused,seq,0,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED)) {
            relabel(&activity[i],op);
            return &activity[i];
        }
    }
    return NULL;
}
static void release(Activity *a) {
    if (!a) return;
    __atomic_store_n(&a->op,(const char *)NULL,__ATOMIC_RELAXED);
    __atomic_store_n(&a->seq,0,__ATOMIC_RELEASE);
}
typedef struct { SaveTiming *timing; int phase; uint64_t since; Activity *a; } Stopwatch;
static void enter(Stopwatch *w, int phase) {
    const uint64_t now=clock_ms();
    if (w->phase>=0) w->timing->ms[w->phase]+=now-w->since;
    w->phase=phase; w->since=now;
    if (w->a) {
        __atomic_store_n(&w->a->phase_since,now,__ATOMIC_RELAXED);
        __atomic_store_n(&w->a->phase,phase>=0 ? phase_names[phase] : NULL,__ATOMIC_RELEASE);
    }
    if (phase>=0 && phase_entered) phase_entered(phase_names[phase]);
}
static int slowest_phase(const SaveTiming *t) {
    int slowest=0;
    for (int i=1;i<PHASES;++i) if (t->ms[i]>t->ms[slowest]) slowest=i;
    return slowest;
}
static uint64_t phases_ms(const SaveTiming *t, int from, int to) {
    uint64_t sum=0;
    for (int i=from;i<=to;++i) sum+=t->ms[i];
    return sum;
}

static int (*normalizer)(const char *dir);
void runtime_savedata_set_normalizer(int (*normalize)(const char *dir)) { normalizer=normalize; }
static void (*mounted_listener)(const char *host);
static void (*committed_listener)(const char *host);
void runtime_savedata_set_listener(void (*mounted)(const char *host), void (*committed)(const char *host)) {
    mounted_listener=mounted;
    committed_listener=committed;
}

void runtime_savedata_configure(const char *title) {
    if (title && *title) snprintf(title_id,sizeof(title_id),"%s",title);
    const char *user=runtime_file_user_dir(), *name=user;
    for (const char *p=user;*p;++p) if ((*p=='/' || *p=='\\') && p[1]) name=p+1;
    printf("Save: profile %s, title %s\n",name,title_id);
}

void runtime_savedata_set_build(const char *build) { snprintf(game_build,sizeof(game_build),"%s",build ? build : ""); }

static RuntimeSaveBridge bridge;
void runtime_savedata_set_bridge(RuntimeSaveBridge settle) { bridge=settle; }

static int make_dirs(const char *path) {
    char buffer[1100];
    if (strlen(path)>=sizeof(buffer)) { errno=ENAMETOOLONG; return -1; }
    strcpy(buffer,path);
    for (char *p=buffer+1;*p;++p) if (*p=='/') { *p=0; mkdir(buffer,0755); *p='/'; }
    return mkdir(buffer,0755) && errno!=EEXIST ? -1 : 0;
}
static void root(int32_t user, const char *title, char *out, size_t size) {
    snprintf(out,size,"%s/savedata/%d/%s",runtime_file_user_dir(),user,title && *title ? title : title_id);
}
static int valid_name(const char *name, size_t max) {
    size_t n=strnlen(name,max);
    if (!n || n==max) return 0;
    for (size_t i=0;i<n;++i) if (name[i]=='/' || name[i]=='\\' || (name[i]=='.' && (i==0 || name[i-1]=='.'))) return 0;
    return 1;
}
static int is_dir(const char *path) { struct stat st; return !stat(path,&st) && S_ISDIR(st.st_mode); }
static int is_file(const char *path) { struct stat st; return !stat(path,&st) && S_ISREG(st.st_mode); }
static int ends_with(const char *s, const char *suffix) {
    size_t n=strlen(s), k=strlen(suffix);
    return n>=k && !strcmp(s+n-k,suffix);
}
static int internal_name(const char *name) {
    return ends_with(name,WORK_SUFFIX) || ends_with(name,OLD_SUFFIX) || ends_with(name,COMMIT_SUFFIX) ||
           ends_with(name,TEMP_SUFFIX) || ends_with(name,BUILD_SUFFIX) || ends_with(name,KEPT_SUFFIX) ||
           ends_with(name,LOCK_SUFFIX);
}
/* A virus scanner or a backup has a file of the save open for a moment, and Windows then moves or removes nothing around it. */
#define BUSY_TRIES 25
static int busy_again(int *tries) {
    if (++*tries>=BUSY_TRIES) return 0;
    const struct timespec pause={0,20000000};
    nanosleep(&pause,NULL);
    return 1;
}
#ifdef _WIN32
static void remove_tree(const char *path) { compat_remove_tree(path); }
static int replace_file(const char *from, const char *to) {
    int failed, tries=0;
    while ((failed=compat_replace_file(from,to,flushing)) && errno==EACCES && busy_again(&tries)) {}
    return failed;
}
static int sync_dir(const char *path) { (void)path; return 0; } /* MOVEFILE_WRITE_THROUGH flushes the rename */
#else
static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st; (void)flag; (void)ftw; return remove(path);
}
static void remove_tree(const char *path) { nftw(path,remove_entry,16,FTW_DEPTH|FTW_PHYS); }
static int replace_file(const char *from, const char *to) { return rename(from,to); }
/* File systems refuse folders in ways of their own: only a disk that failed or is full counts. One that turned read-only
 * failed after the folder was written. A name nobody confirms is told once. */
static int sync_dir(const char *path) {
    static int told;
    const int fd=open(path,O_RDONLY|O_CLOEXEC);
    const int error=fd<0 || flush_file(fd) ? errno : 0;
    if (fd>=0) close(fd);
    if (error && !__atomic_exchange_n(&told,1,__ATOMIC_RELAXED)) printf("Save: the disk does not confirm the names in a folder (error %d)\n",error);
    errno=error;
    return error==EIO || error==ENOSPC || error==EDQUOT || error==EROFS || error==EINTR || error==EBADF ? -1 : 0;
}
#endif
static int remove_when_free(const char *path) {
    int tries=0;
    do remove_tree(path); while (is_dir(path) && busy_again(&tries));
    return is_dir(path) ? -1 : 0;
}
static const char *leaf(const char *path) { const char *slash=strrchr(path,'/'); return slash ? slash+1 : path; }
/* -1: a path that does not fit is refused, because a cut one names another file. */
static int child_of(const char *folder, const char *name, char *out, size_t size) {
    const int n=snprintf(out,size,"%s/%s",folder,name);
    if (n>=0 && (size_t)n<size) return 0;
    errno=ENAMETOOLONG;
    return -1;
}
/* The end of a folder is told from an entry that cannot be read, which must not go missing in a copy. */
static struct dirent *next_entry(DIR *d, int *failed) {
    struct dirent *e;
    errno=0;
    while ((e=readdir(d)) && (!strcmp(e->d_name,".") || !strcmp(e->d_name,".."))) {}
    if (!e && errno) *failed=-1;
    return e;
}
static void parent_of(const char *path, char *out, size_t size) {
    snprintf(out,size,"%s",path);
    char *slash=strrchr(out,'/');
    if (slash && slash!=out) *slash=0;
}
static int sync_file(const char *path, SaveTiming *t) {
    int fd=open(path,O_RDWR);
    if (fd<0) return errno==EACCES ? 0 : -1; /* a read-only file was copied, not written */
    struct stat st;
    if (!fstat(fd,&st)) { ++t->files; t->bytes+=(uint64_t)st.st_size; }
    int r=flush_file(fd), error=errno;
    if (close(fd) && !r && errno!=EINTR) { r=-1; error=errno; }
    errno=error;
    return r;
}
/* Temporary file, flushed to disk, then renamed over `path`: a reader sees the old file or the new one. */
static int write_file_atomic(const char *path, const void *data, size_t size) {
    char temp[760], dir[760];
    snprintf(temp,sizeof(temp),"%s" TEMP_SUFFIX,path);
    FILE *f=fopen(temp,"wb");
    if (!f) return -1;
    int ok=fwrite(data,1,size,f)==size && !fflush(f) && !flush_file(fileno(f));
    ok&=!fclose(f);
    if (!ok || replace_file(temp,path)) { remove(temp); return -1; }
    parent_of(path,dir,sizeof(dir));
    if (sync_dir(dir)) printf("Save: the disk did not confirm the new name of '%s'\n",leaf(path));
    return 0;
}
static int copy_file(const char *from, const char *to) {
    FILE *in=fopen(from,"rb");
    if (!in) return -1;
    FILE *out=fopen(to,"wb");
    if (!out) { fclose(in); return -1; }
    char buffer[65536];
    size_t n;
    int ok=1;
    while (ok && (n=fread(buffer,1,sizeof(buffer),in))>0) ok=fwrite(buffer,1,n,out)==n;
    ok&=!ferror(in);
    fclose(in);
    ok&=!fclose(out);
    return ok ? 0 : -1;
}
/* Not flushed: a work copy is before it is swapped in, a kept copy before it gets its name. */
static int copy_tree(const char *from, const char *to) {
    if (make_dirs(to)) return -1;
    DIR *d=opendir(from);
    if (!d) return -1;
    int r=0;
    for (struct dirent *e;!r && (e=next_entry(d,&r));) {
        char a[1100], b[1100];
        if (child_of(from,e->d_name,a,sizeof(a)) || child_of(to,e->d_name,b,sizeof(b))) r=-1;
        else r=is_dir(a) ? copy_tree(a,b) : copy_file(a,b);
    }
    closedir(d);
    return r;
}
static int sync_tree(const char *path, SaveTiming *t) {
    DIR *d=opendir(path);
    if (!d) return -1;
    int r=0;
    for (struct dirent *e;!r && (e=next_entry(d,&r));) {
        char child[1100];
        if (child_of(path,e->d_name,child,sizeof(child))) r=-1;
        else r=is_dir(child) ? sync_tree(child,t) : sync_file(child,t);
    }
    closedir(d);
    return r ? r : sync_dir(path);
}
static void sibling(const char *host, const char *suffix, char *out, size_t size) { snprintf(out,size,"%s%s",host,suffix); }

/* Two games of one profile use a save one after the other: the second waits, then its request fails. A folder that takes
 * no lock file (FILE_LOCK_NONE) is only read. */
static int lock_save(const char *host, FileLock *held) {
    char path[760];
    snprintf(path,sizeof(path),"%s" LOCK_SUFFIX,host);
    return file_lock_take(path,LOCK_WAIT_MS,held);
}

/* A save folder that is a link is used where it leads: every way to it has one lock, and the link stays. -1: the path it
 * leads to does not fit. */
static int follow_link(char *host, size_t size) {
#ifdef _WIN32
    const DWORD attributes=long_path_attributes(host);
    if (attributes==INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
    const HANDLE h=long_path_open(host,0,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS);
    if (h==INVALID_HANDLE_VALUE) return 0;
    wchar_t wide[1024];
    char target[2048];
    const DWORD n=GetFinalPathNameByHandleW(h,wide,1024,FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (!n) return 0;
    if (n>=1024 || !WideCharToMultiByte(CP_ACP,0,wide,-1,target,(int)sizeof(target),NULL,NULL)) return -1;
    if (strncmp(target,"\\\\?\\",4)) return 0;
    const int share=!strncmp(target+4,"UNC\\",4);
    char *path=target+(share ? 6 : 4);
    if (share) *path='\\';
    for (char *p=path;*p;++p) if (*p=='\\') *p='/';
    if (strlen(path)>=size) return -1;
    memcpy(host,path,strlen(path)+1);
    return 0;
#else
    struct stat st;
    if (lstat(host,&st) || !S_ISLNK(st.st_mode)) return 0;
    char *path=realpath(host,NULL);
    const int fits=!path || strlen(path)<size;
    if (path && fits) memcpy(host,path,strlen(path)+1);
    free(path);
    return fits ? 0 : -1;
#endif
}

#define HASH_START 0xcbf29ce484222325ull
static uint64_t hash_bytes(uint64_t h, const void *data, size_t size) {
    const unsigned char *p=data;
    for (size_t i=0;i<size;++i) h=(h^p[i])*0x100000001b3ull;
    return h;
}
/* The names and bytes of a folder's files, in any order. */
static uint64_t content_of(const char *path) {
    DIR *d=opendir(path);
    if (!d) return 0;
    uint64_t sum=1;
    int failed=0;
    for (struct dirent *e;(e=next_entry(d,&failed));) {
        char child[1100], buffer[16384];
        if (child_of(path,e->d_name,child,sizeof(child))) { failed=-1; break; }
        uint64_t h=hash_bytes(HASH_START,e->d_name,strlen(e->d_name)+1);
        if (is_dir(child)) {
            const uint64_t inner=content_of(child);
            h=hash_bytes(h,&inner,sizeof(inner));
        } else {
            FILE *f=fopen(child,"rb");
            if (!f) { closedir(d); return 0; }
            for (size_t n;(n=fread(buffer,1,sizeof(buffer),f))>0;) h=hash_bytes(h,buffer,n);
            fclose(f);
        }
        sum+=h;
    }
    closedir(d);
    return failed ? 0 : sum;
}
static uint64_t content_when_free(const char *path) {
    uint64_t sum;
    int tries=0;
    while (!(sum=content_of(path)) && is_dir(path) && busy_again(&tries)) {}
    return sum;
}

#define OTHER_COPIES 4
/* What a program without the lock wrote while this game had the save, version 0.3.0 for one, stays beside it: the first
 * such state and the latest three. Nonzero: there is no copy, and it must not be written over. */
static int keep_other_save(const char *host) {
    if (!is_dir(host)) return 0;
    char kept[OTHER_COPIES][800], temp[820];
    int count=0;
    for (int i=0;i<OTHER_COPIES;++i) {
        snprintf(kept[i],sizeof(kept[i]),"%s.other-game-%d" KEPT_SUFFIX,host,i+1);
        if (count==i && is_dir(kept[i])) ++count;
    }
    snprintf(temp,sizeof(temp),"%s.other-game" TEMP_SUFFIX,host);
    remove_tree(temp);
    SaveTiming unused={0};
    if (copy_tree(host,temp) || sync_tree(temp,&unused)) { remove_tree(temp); return -1; }
    if (count==OTHER_COPIES) {
        remove_tree(kept[1]);
        for (int i=2;i<OTHER_COPIES;++i) if (rename(kept[i],kept[i-1])) { remove_tree(temp); return -1; }
        --count;
    }
    if (rename(temp,kept[count])) { remove_tree(temp); return -1; }
    printf("Save: another program wrote '%s' while this game used it; what it wrote is kept as %s\n",leaf(host),leaf(kept[count]));
    return 0;
}

/* Finishes a committed swap or drops an uncommitted work copy left by a stopped process. -1: a committed swap is
 * still pending (folder in use) and the save must not be used yet. */
static int recover(const char *host) {
    char work[720], old[720], marker[720], unfinished[720];
    sibling(host,WORK_SUFFIX,work,sizeof(work));
    sibling(host,OLD_SUFFIX,old,sizeof(old));
    sibling(host,COMMIT_SUFFIX,marker,sizeof(marker));
    sibling(host,USE_SUFFIX,unfinished,sizeof(unfinished));
    if (is_dir(unfinished)) {
        remove_tree(unfinished);
        if (!is_file(marker)) printf("Save: dropped unsaved changes of '%s' (the game stopped before saving)\n",leaf(host));
    }
    if (is_file(marker)) {
        if (is_dir(work)) {
            if (is_dir(host)) {
                if (is_dir(old)) remove_tree(old);
                if (rename(host,old)) return -1;
            }
            if (rename(work,host)) { if (!is_dir(host) && is_dir(old)) rename(old,host); return -1; }
            printf("Save: finished the interrupted save of '%s'\n",leaf(host));
        }
        remove(marker);
        if (is_dir(old)) remove_tree(old);
        return 0;
    }
    if (is_dir(work)) {
        remove_tree(work);
        printf("Save: dropped unsaved changes of '%s' (the game stopped before saving)\n",leaf(host));
    }
    if (is_dir(old)) { if (is_dir(host)) remove_tree(old); else rename(old,host); }
    return 0;
}
/* 0: the flushed copy is at `work`, moved there or, where the folder cannot be moved, copied. */
static int place_work(const char *used, const char *work) {
    int tries=0;
    do {
        if (is_dir(work)) remove_tree(work);
        if (!rename(used,work)) return 0;
    } while ((errno==EACCES || errno==EBUSY) && busy_again(&tries));
    SaveTiming unused={0};
    if (is_dir(work) || copy_tree(used,work) || sync_tree(work,&unused)) { remove_tree(work); return -1; }
    remove_tree(used);
    return 0;
}
/* The work copy is flushed, marked complete, then renamed in place of the save. 0: done; 1: complete but not swapped
 * in yet (the next mount finishes it); -1: nothing saved, the previous save stays. */
static int commit(const char *host, const char *used, Stopwatch *w) {
    char work[720], old[720], marker[720], dir[720];
    sibling(host,WORK_SUFFIX,work,sizeof(work));
    sibling(host,OLD_SUFFIX,old,sizeof(old));
    sibling(host,COMMIT_SUFFIX,marker,sizeof(marker));
    parent_of(host,dir,sizeof(dir));
    enter(w,PH_SYNC);
    if (sync_tree(used,w->timing) || place_work(used,work)) { enter(w,PH_CLEANUP); remove_tree(used); return -1; }
    enter(w,PH_MARK);
    if (write_file_atomic(marker,"",0)) { enter(w,PH_CLEANUP); remove(marker); remove_tree(work); return -1; }
    enter(w,PH_SWAP);
    if (is_dir(old)) remove_tree(old);
    if (is_dir(host) && rename(host,old)) return 1;
    if (rename(work,host)) { rename(old,host); return 1; }
    if (sync_dir(dir)) { /* it is in place; the next mount removes the previous one */
        printf("Save: the disk did not confirm the place of '%s'; the previous save stays beside it for now\n",leaf(host));
        return 0;
    }
    enter(w,PH_CLEANUP);
    remove(marker);
    remove_tree(old);
    return 0;
}

/* Before another build writes a save from before its characters were kept in both forms (aln-characters.dat), the save
 * stays beside it as <dir>.from-<build that wrote it last>.aln-kept. */
static void keep_for_other_build(const char *host, int exists) {
    if (!game_build[0]) return;
    char note[760], last[32]="", kept[800], temp[820];
    snprintf(note,sizeof(note),"%s" BUILD_SUFFIX,host);
    FILE *f=fopen(note,"rb");
    if (f) { last[fread(last,1,sizeof(last)-1,f)]=0; fclose(f); }
    if (!strcmp(last,game_build)) return;
    snprintf(kept,sizeof(kept),"%s/aln-characters.dat",host);
    if (exists && !is_file(kept)) {
        const char *from=valid_name(last,sizeof(last)) ? last : "earlier-version";
        snprintf(kept,sizeof(kept),"%s.from-%s" KEPT_SUFFIX,host,from);
        snprintf(temp,sizeof(temp),"%s" TEMP_SUFFIX,kept);
        char earlier[820];
        sibling(kept,OLD_SUFFIX,earlier,sizeof(earlier));
        if (is_dir(earlier)) { if (is_dir(kept)) remove_tree(earlier); else rename(earlier,kept); }
        remove_tree(temp);
        SaveTiming unused={0};
        if (copy_tree(host,temp) || sync_tree(temp,&unused)) {
            remove_tree(temp);
            printf("Save: no copy of '%s' could be kept before another game version writes it\n",leaf(host));
            return;
        }
        const int replaced=is_dir(kept);
        if (replaced && rename(kept,earlier)) { remove_tree(temp); return; }
        if (rename(temp,kept)) {
            remove_tree(temp);
            if (replaced) rename(earlier,kept);
            return;
        }
        if (replaced) remove_tree(earlier);
        printf("Save: kept '%s' as the %s game version left it\n",leaf(host),from);
    }
    if (write_file_atomic(note,game_build,strlen(game_build))) printf("Save: cannot note the game version of '%s'\n",leaf(host));
}

static void write_param(const char *meta, const Param *p) {
    char path[700]; snprintf(path,sizeof(path),"%s/param.bin",meta);
    Param copy=*p; copy.mtime=time(NULL);
    if (write_file_atomic(path,&copy,sizeof(copy))) printf("Save: cannot write %s\n",path);
}
static int read_param(const char *meta, Param *p) {
    char path[700]; snprintf(path,sizeof(path),"%s/param.bin",meta);
    memset(p,0,sizeof(*p));
    FILE *f=fopen(path,"rb");
    if (!f) return -1;
    size_t n=fread(p,sizeof(*p),1,f); fclose(f);
    struct stat st;
    if (!stat(path,&st)) p->mtime=st.st_mtime;
    return n==1 ? 0 : -1;
}

/* A save's param (title, subtitle, date) for the save dialog; 0 when it exists. */
int runtime_savedata_param(int32_t user, const char *dir, void *param) {
    if (!valid_name(dir,32)) return -1;
    char base[600], meta[680];
    root(user,NULL,base,sizeof(base));
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,dir);
    return read_param(meta,(Param *)param);
}
/* Host path of a save's icon0.png (the location picture in the save dialog); 0 when named. */
int runtime_savedata_icon(int32_t user, const char *dir, char *out, size_t size) {
    if (!valid_name(dir,32)) return -1;
    char base[600];
    root(user,NULL,base,sizeof(base));
    snprintf(out,size,"%s/%s.sce_sys/icon0.png",base,dir);
    return 0;
}
static ABI int32_t save_initialize(const void *param) { (void)param; initialized=1; return 0; }
static ABI int32_t save_terminate(void) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    initialized=0; return 0;
}
typedef struct { const char *reason; int host_error; } MountFailure;
static int32_t mount_failed(MountFailure *why, int32_t error, const char *reason, int host_error) {
    why->reason=reason; why->host_error=host_error;
    return error;
}
static int32_t mount(int32_t user, const char *title, const DirName *dir, uint64_t blocks, uint32_t mode, MountResult *result,
                     MountFailure *why, Stopwatch *w, uint64_t seq) {
    if (!initialized) return mount_failed(why,ERR_NOT_INITIALIZED,"save data is not initialized",0);
    if (user<0) return mount_failed(why,ERR_INVALID_USER,"invalid user",0);
    if (!dir || !result || !valid_name(dir->data,sizeof(dir->data)) || internal_name(dir->data))
        return mount_failed(why,ERR_PARAMETER,"invalid request or directory name",0);
    char base[600], host[640], meta[680], work[720];
    root(user,title,base,sizeof(base));
    snprintf(host,sizeof(host),"%s/%s",base,dir->data);
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,dir->data);
    if (follow_link(host,sizeof(host))) return mount_failed(why,ERR_INTERNAL,"its folder is a link to a path that is too long",ENAMETOOLONG);
    sibling(host,USE_SUFFIX,work,sizeof(work));
    const int writable=!(mode & MODE_RDONLY);
    enter(w,PH_LOCK);
    pthread_mutex_lock(&lock);
    enter(w,PH_RECOVER);
    int slot=-1;
    for (int i=0;i<SLOTS;++i) {
        if (slots[i].used && !strcmp(slots[i].host,host)) {
            pthread_mutex_unlock(&lock);
            return mount_failed(why,ERR_BAD_MOUNTED,"already mounted",0);
        }
        if (!slots[i].used && slot<0) slot=i;
    }
    if (slot<0) { pthread_mutex_unlock(&lock); return mount_failed(why,ERR_MOUNT_FULL,"every mount point is in use",0); }
    FileLock held=NO_FILE_LOCK;
    if (mode & (MODE_CREATE|MODE_CREATE2)) make_dirs(base);
    const int turn=is_dir(base) ? lock_save(host,&held) : FILE_LOCK_HELD, lock_error=errno;
    if (turn==FILE_LOCK_BUSY) {
        pthread_mutex_unlock(&lock);
        return mount_failed(why,ERR_INTERNAL,"another game of this profile is using it",0);
    }
    const int alone=turn==FILE_LOCK_HELD;
#define REFUSE(code,reason,error) do { \
        const int refused_errno=(error); \
        file_lock_release(&held); \
        pthread_mutex_unlock(&lock); \
        return mount_failed(why,code,reason,refused_errno); \
    } while (0)
    if (!alone && (writable || (mode & (MODE_CREATE|MODE_CREATE2))))
        REFUSE(ERR_INTERNAL,"its folder takes no lock file, and another game could write it at the same time",lock_error);
    if (!alone) {
        char marker[720];
        sibling(host,COMMIT_SUFFIX,marker,sizeof(marker));
        if (is_file(marker)) REFUSE(ERR_INTERNAL,"an interrupted save cannot be finished: its folder takes no lock file",lock_error);
    }
    if (alone && recover(host)) REFUSE(ERR_INTERNAL,"an interrupted save is still being swapped in (folder in use)",errno);
    const int exists=is_dir(host);
    if ((mode & MODE_CREATE) && exists) REFUSE(ERR_EXISTS,"it already exists",0);
    if (!(mode & (MODE_CREATE|MODE_CREATE2)) && !exists) REFUSE(ERR_NOT_FOUND,"it does not exist",0);
    if (!exists && (make_dirs(host) || make_dirs(meta))) REFUSE(ERR_INTERNAL,"cannot create its folder",errno);
    if (!exists) { Param empty={0}; write_param(meta,&empty); }
    if (writable) { enter(w,PH_COPY); keep_for_other_build(host,exists); }
    const int asked=!writable && bridge ? bridge(host,RUNTIME_SAVE_ASK) : 0;
    if (asked<0) REFUSE(ERR_INTERNAL,"a newer version of Alienation PC wrote it",0);
    const int view=asked>0;
    if (view && !alone) REFUSE(ERR_INTERNAL,"its characters cannot be prepared: its folder takes no lock file",lock_error);
    const uint64_t content=writable ? content_when_free(host) : 0;
    if ((writable || view) && copy_tree(host,work)) {
        const int e=errno;
        remove_tree(work);
        REFUSE(ERR_INTERNAL,"cannot prepare it for writing",e);
    }
    if (normalizer && alone) normalizer(writable || view ? work : host);
    if ((writable || view) && bridge && bridge(work,RUNTIME_SAVE_OPEN)<0) {
        remove_tree(work);
        REFUSE(ERR_INTERNAL,"its characters cannot be prepared for this game version",0);
    }
#undef REFUSE
    enter(w,-1);
    slots[slot].used=1;
    slots[slot].writable=writable;
    slots[slot].view=view;
    slots[slot].save_lock=held;
    slots[slot].blocks=blocks;
    slots[slot].seq=seq;
    slots[slot].content=content;
    slots[slot].timing=*w->timing;
    slots[slot].mounted_at=clock_ms();
    slots[slot].activity=writable ? w->a : NULL;
    snprintf(slots[slot].host,sizeof(slots[slot].host),"%s",host);
    snprintf(slots[slot].work,sizeof(slots[slot].work),"%s",writable || view ? work : host);
    snprintf(slots[slot].meta,sizeof(slots[slot].meta),"%s",meta);
    snprintf(slots[slot].name,sizeof(slots[slot].name),"%s",dir->data);
    memset(result,0,sizeof(*result));
    char point[32];
    snprintf(point,sizeof(point),"/savedata%d",slot&15);
    memcpy(result->point.data,point,strlen(point)+1);
    result->status=exists ? 0 : 1; /* CREATED */
    if (runtime_file_mount(result->point.data,slots[slot].work)) {
        slots[slot].used=0;
        slots[slot].activity=NULL;
        if (writable || view) remove_tree(work);
        file_lock_release(&slots[slot].save_lock);
        pthread_mutex_unlock(&lock);
        return mount_failed(why,ERR_INTERNAL,"cannot map it (path too long or too many mounts)",0);
    }
    ++mounts_done;
    pthread_mutex_unlock(&lock);
    if (mounted_listener) mounted_listener(host);
    char slow[96]="";
    const uint64_t took=phases_ms(w->timing,0,PHASES-1);
    if (took>=SLOW_MOUNT_MS) {
        const int slowest=slowest_phase(w->timing);
        snprintf(slow,sizeof(slow),", %llu ms, slowest %s %llu ms",(unsigned long long)took,phase_names[slowest],
                 (unsigned long long)w->timing->ms[slowest]);
    }
    printf("Runtime: save data '%s' mounted at %s (%s%s%s)\n",dir->data,result->point.data,
           exists ? "existing" : "created",writable ? "" : ", read-only",slow);
    return 0;
}
/* The guest's name goes into the log only when it is a terminated save name, and only as printable ASCII. */
static void loggable_name(const DirName *dir, char out[33]) {
    if (!dir || !valid_name(dir->data,sizeof(dir->data))) { snprintf(out,33,"(invalid name)"); return; }
    size_t i=0;
    for (;i<32 && dir->data[i];++i) out[i]=dir->data[i]>=0x20 && dir->data[i]<0x7f ? dir->data[i] : '?';
    out[i]=0;
}
static int32_t mount_logged(const char *api, int32_t user, const char *title, const DirName *dir, uint64_t blocks,
                            uint32_t mode, MountResult *result) {
    MountFailure why={0};
    SaveTiming timing={0};
    const uint64_t seq=__atomic_add_fetch(&operations,1,__ATOMIC_RELAXED);
    runtime_thread_note_wait("save data mount",(uintptr_t)seq);
    Stopwatch w={&timing,-1,0,claim(seq,"mount")};
    const int32_t r=mount(user,title,dir,blocks,mode,result,&why,&w,seq);
    enter(&w,-1);
    if (!r && !(mode & MODE_RDONLY)) relabel(w.a,"mounted by the game");
    else release(w.a);
    runtime_thread_note_wait(NULL,0);
    if (!r) return 0;
    char name[33], host[128]="";
    loggable_name(dir,name);
    if (why.host_error) snprintf(host,sizeof(host)," (host error %d: %s)",why.host_error,strerror(why.host_error));
    printf("Runtime: save data mount '%s' failed (%s, error=%#x, mode=%#x): %s%s\n",name,api,(unsigned)r,mode,why.reason,host);
    return r;
}
/* Mounts and unmounts (an unmount writes the save) block the game's calling thread. */
static uint64_t save_ops, save_ns;
void runtime_savedata_perf(uint64_t *ops, uint64_t *ns) {
    *ops=__atomic_load_n(&save_ops,__ATOMIC_RELAXED);
    *ns=__atomic_load_n(&save_ns,__ATOMIC_RELAXED);
}
static void count_save_op(uint64_t start) {
    __atomic_add_fetch(&save_ops,1,__ATOMIC_RELAXED);
    __atomic_add_fetch(&save_ns,aln_runtime_perf_now_ns()-start,__ATOMIC_RELAXED);
}
static ABI int32_t save_mount(const Mount1 *m, MountResult *result) {
    if (!m) return ERR_PARAMETER;
    const uint64_t start=aln_runtime_perf_now_ns();
    const int32_t r=mount_logged("sceSaveDataMount",m->user,m->title ? m->title->data : NULL,m->dir,m->blocks,m->mode,result);
    count_save_op(start);
    return r;
}
static ABI int32_t save_mount2(const Mount2 *m, MountResult *result) {
    if (!m) return ERR_PARAMETER;
    const uint64_t start=aln_runtime_perf_now_ns();
    const int32_t r=mount_logged("sceSaveDataMount2",m->user,NULL,m->dir,m->blocks,m->mode,result);
    count_save_op(start);
    return r;
}
static int slot_of(const MountPoint *point) {
    if (!point || strncmp(point->data,"/savedata",9)) return -1;
    int slot=atoi(point->data+9);
    return slot>=0 && slot<SLOTS && slots[slot].used ? slot : -1;
}
static void finish_save(uint64_t seq, const SaveTiming *t, int failed) {
    const int slowest=slowest_phase(t);
    __atomic_store_n(&last_total,phases_ms(t,0,PHASES-1),__ATOMIC_RELAXED);
    __atomic_store_n(&last_slowest,phase_names[slowest],__ATOMIC_RELAXED);
    __atomic_store_n(&last_slowest_ms,t->ms[slowest],__ATOMIC_RELAXED);
    __atomic_store_n(&last_failed,failed,__ATOMIC_RELAXED);
    __atomic_store_n(&last_end,clock_ms(),__ATOMIC_RELAXED);
    __atomic_store_n(&last_seq,seq,__ATOMIC_RELEASE);
}
static void print_save(const char *name, int committed, uint64_t seq, const SaveTiming *t, uint64_t mount_ms, uint64_t game_ms) {
    const int slowest=slowest_phase(t);
    const uint64_t total=phases_ms(t,0,PHASES-1);
    char detail[300];
    snprintf(detail,sizeof(detail),
             " (save data operation %llu: %llu ms, slowest %s %llu ms; mount %llu ms, game %llu ms, commit %llu ms, "
             "lock wait %llu ms; %llu files, %llu bytes)",
             (unsigned long long)seq,(unsigned long long)total,phase_names[slowest],(unsigned long long)t->ms[slowest],
             (unsigned long long)mount_ms,(unsigned long long)game_ms,(unsigned long long)(total-mount_ms),
             (unsigned long long)t->ms[PH_LOCK],(unsigned long long)t->files,(unsigned long long)t->bytes);
    if (committed==0) printf("Save: '%s' written%s\n",name,detail);
    else if (committed>0) printf("Save: '%s' written; its folder is swapped in at the next mount%s\n",name,detail);
    else printf("Save: '%s' could not be written; the previous save is kept%s\n",name,detail);
}
static ABI int32_t save_umount_untimed(const MountPoint *point);
static ABI int32_t save_umount(const MountPoint *point) {
    const uint64_t start=aln_runtime_perf_now_ns();
    const int32_t r=save_umount_untimed(point);
    count_save_op(start);
    return r;
}
static ABI int32_t save_umount_untimed(const MountPoint *point) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    runtime_thread_note_wait("save data unmount",0);
    SaveTiming timing={0};
    Stopwatch w={&timing,-1,0,claim(SEQ_UNKNOWN,"unmount")};
    const uint64_t asked=clock_ms();
    __atomic_add_fetch(&saving,1,__ATOMIC_ACQ_REL);
    enter(&w,PH_LOCK);
    pthread_mutex_lock(&lock);
    enter(&w,-1);
    const int slot=slot_of(point);
    int writable=0, committed=0;
    uint64_t seq=0, mount_ms=0, game_ms=0;
    SaveTiming total={0};
    char name[33]="", saved_host[720]="";
    FileLock held=NO_FILE_LOCK;
    if (slot>=0) {
        seq=slots[slot].seq;
        if (w.a) __atomic_store_n(&w.a->seq,seq,__ATOMIC_RELEASE);
        release(slots[slot].activity);
        slots[slot].activity=NULL;
        total=slots[slot].timing;
        mount_ms=phases_ms(&total,0,PHASES-1);
        game_ms=asked>=slots[slot].mounted_at ? asked-slots[slot].mounted_at : 0;
        runtime_file_unmount(point->data);
        writable=slots[slot].writable;
        if (writable && bridge && bridge(slots[slot].work,RUNTIME_SAVE_REST)<0) { remove_tree(slots[slot].work); committed=-1; }
        else if (writable && content_when_free(slots[slot].host)!=slots[slot].content && keep_other_save(slots[slot].host)) {
            printf("Save: another program wrote '%s' and no copy of that could be kept, so it is not written over\n",slots[slot].name);
            remove_tree(slots[slot].work);
            committed=-1;
        } else if (writable) committed=commit(slots[slot].host,slots[slot].work,&w);
        if (slots[slot].view) remove_tree(slots[slot].work);
        held=slots[slot].save_lock;
        slots[slot].save_lock=NO_FILE_LOCK;
        enter(&w,-1);
        if (writable && committed>=0) ++commits_done;
        snprintf(name,sizeof(name),"%s",slots[slot].name);
        snprintf(saved_host,sizeof(saved_host),"%s",slots[slot].host);
        slots[slot].used=0;
    }
    pthread_mutex_unlock(&lock);
    if (writable && committed>=0 && committed_listener) committed_listener(saved_host); /* it reads the save */
    file_lock_release(&held);
    __atomic_sub_fetch(&saving,1,__ATOMIC_ACQ_REL);
    for (int i=0;i<PHASES;++i) total.ms[i]+=timing.ms[i];
    total.files+=timing.files; total.bytes+=timing.bytes;
    if (writable) finish_save(seq,&total,committed<0);
    release(w.a);
    runtime_thread_note_wait(NULL,0);
    if (slot<0) return ERR_NOT_FOUND;
    printf("Runtime: save data unmounted from %s\n",point->data);
    if (!writable) return 0;
    print_save(name,committed,seq,&total,mount_ms,game_ms);
    return committed<0 ? ERR_INTERNAL : 0;
}
void runtime_savedata_finish(uint32_t wait_ms) {
    const uint64_t start=host_clock_ms();
    const struct timespec pause={0,5000000};
    while (__atomic_load_n(&saving,__ATOMIC_ACQUIRE) && host_clock_ms()-start<wait_ms) nanosleep(&pause,NULL);
}
#define BLOCK_SIZE 32768
static uint64_t used_blocks(const char *dir) {
    uint64_t bytes=0;
    DIR *d=opendir(dir);
    if (!d) return 0;
    for (struct dirent *e;(e=readdir(d));) {
        char path[1100]; struct stat st;
        if (child_of(dir,e->d_name,path,sizeof(path))) continue;
        if (strcmp(e->d_name,".") && strcmp(e->d_name,"..") && strcmp(e->d_name,"aln-characters.dat") && !stat(path,&st) && S_ISREG(st.st_mode)) bytes+=(uint64_t)st.st_size;
    }
    closedir(d);
    return (bytes+BLOCK_SIZE-1)/BLOCK_SIZE;
}
static ABI int32_t save_get_mount_info(const MountPoint *point, SearchInfo *info) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!info) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    if (slot<0) { pthread_mutex_unlock(&lock); return ERR_NOT_MOUNTED; }
    uint64_t used=used_blocks(slots[slot].work), total=slots[slot].blocks>used ? slots[slot].blocks : used;
    pthread_mutex_unlock(&lock);
    memset(info,0,sizeof(*info));
    info->blocks=total; info->free_blocks=total-used;
    return 0;
}
static ABI int32_t save_set_param(const MountPoint *point, uint32_t type, const void *buffer, uint64_t size) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!buffer) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    if (slot<0) { pthread_mutex_unlock(&lock); return ERR_NOT_MOUNTED; }
    Param p; read_param(slots[slot].meta,&p);
    switch (type) {
    case 0: if (size<sizeof(Param)) goto bad; memcpy(&p,buffer,sizeof(p)); break;     /* ALL */
    case 1: snprintf(p.title,sizeof(p.title),"%.*s",(int)size,(const char *)buffer); break;
    case 2: snprintf(p.subtitle,sizeof(p.subtitle),"%.*s",(int)size,(const char *)buffer); break;
    case 3: snprintf(p.detail,sizeof(p.detail),"%.*s",(int)size,(const char *)buffer); break;
    case 4: if (size<4) goto bad; memcpy(&p.user_param,buffer,4); break;
    default: goto bad;
    }
    write_param(slots[slot].meta,&p);
    pthread_mutex_unlock(&lock);
    return 0;
bad:
    pthread_mutex_unlock(&lock);
    return ERR_PARAMETER;
}
static ABI int32_t save_icon(const MountPoint *point, const Icon *icon) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!icon || !icon->buffer) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    int32_t r=ERR_NOT_MOUNTED;
    if (slot>=0) {
        char path[700]; snprintf(path,sizeof(path),"%s/icon0.png",slots[slot].meta);
        r=write_file_atomic(path,icon->buffer,icon->data_size) ? ERR_INTERNAL : 0;
    }
    pthread_mutex_unlock(&lock);
    return r;
}
static ABI int32_t save_delete(const Delete *d) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!d || !d->dir || !valid_name(d->dir->data,sizeof(d->dir->data)) || internal_name(d->dir->data)) return ERR_PARAMETER;
    char base[600], host[640], named[640], meta[680], leftover[720];
    root(d->user,d->title ? d->title->data : NULL,base,sizeof(base));
    snprintf(host,sizeof(host),"%s/%s",base,d->dir->data);
    memcpy(named,host,sizeof(named));
    if (follow_link(host,sizeof(host))) return ERR_INTERNAL;
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,d->dir->data);
    pthread_mutex_lock(&lock);
    for (int i=0;i<SLOTS;++i)
        if (slots[i].used && !strcmp(slots[i].host,host)) { pthread_mutex_unlock(&lock); return ERR_BAD_MOUNTED; }
    FileLock held=NO_FILE_LOCK;
    int32_t failed=0;
    if (is_dir(base) && lock_save(host,&held)!=FILE_LOCK_HELD) failed=ERR_INTERNAL;
    else if (recover(host)) failed=ERR_INTERNAL;
    else if (!is_dir(host)) failed=ERR_NOT_FOUND;
    if (failed) { file_lock_release(&held); pthread_mutex_unlock(&lock); return failed; }
    if (remove_when_free(host)) {
        file_lock_release(&held);
        pthread_mutex_unlock(&lock);
        printf("Save: '%s' could not be deleted: another program has one of its files open\n",d->dir->data);
        return ERR_INTERNAL;
    }
    if (strcmp(named,host)) remove_tree(named);
    remove_tree(meta);
    sibling(host,WORK_SUFFIX,leftover,sizeof(leftover));
    if (is_dir(leftover)) remove_tree(leftover);
    file_lock_release(&held);
    pthread_mutex_unlock(&lock);
    printf("Runtime: save data '%s' deleted\n",d->dir->data);
    return 0;
}
/* SQL-LIKE pattern: % any run, _ one character. */
static int like(const char *s, const char *p) {
    if (!*p) return !*s;
    if (*p=='%') { for (;;++s) { if (like(s,p+1)) return 1; if (!*s) return 0; } }
    return *s && (*p=='_' || *p==*s) && like(s+1,p+1);
}
typedef struct { char name[32]; Param param; } Entry;
static uint32_t sort_key, sort_order;
static int compare(const void *a, const void *b) {
    const Entry *x=a, *y=b;
    int c = sort_key==1 ? (x->param.user_param>y->param.user_param)-(x->param.user_param<y->param.user_param)
          : sort_key==3 ? (x->param.mtime>y->param.mtime)-(x->param.mtime<y->param.mtime)
          : strcmp(x->name,y->name);
    return sort_order ? -c : c;
}
static ABI int32_t save_search(const SearchCond *cond, SearchResult *result) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!cond || !result) return ERR_PARAMETER;
    char base[600];
    root(cond->user,cond->title ? cond->title->data : NULL,base,sizeof(base));
    Entry *entries=NULL; size_t count=0, capacity=0;
    DIR *d=opendir(base);
    for (struct dirent *e; d && (e=readdir(d));) {
        size_t n=strlen(e->d_name);
        if (e->d_name[0]=='.' || n>=32 || ends_with(e->d_name,".sce_sys") || internal_name(e->d_name)) continue;
        if (cond->dir && cond->dir->data[0] && !like(e->d_name,cond->dir->data)) continue;
        if (count==capacity) { capacity=capacity ? capacity*2 : 16; entries=realloc(entries,capacity*sizeof(*entries)); }
        snprintf(entries[count].name,32,"%s",e->d_name);
        char meta[680]; snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,e->d_name);
        read_param(meta,&entries[count].param);
        ++count;
    }
    if (d) closedir(d);
    sort_key=cond->key; sort_order=cond->order;
    if (count) qsort(entries,count,sizeof(*entries),compare);
    result->hits=(uint32_t)count;
    uint32_t set=count<result->names_capacity ? (uint32_t)count : result->names_capacity;
    for (uint32_t i=0;i<set;++i) {
        if (result->names) memcpy(result->names[i].data,entries[i].name,32);
        if (result->params) result->params[i]=entries[i].param;
        if (result->infos) { memset(&result->infos[i],0,sizeof(SearchInfo)); result->infos[i].blocks=32768; result->infos[i].free_blocks=16384; }
    }
    result->set_count=set;
    free(entries);
    return 0;
}
/* SaveDataMemory: one fixed-size blob per user/title. */
static ABI int32_t memory_setup(int32_t user, uint64_t size, const Param *param) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!size) return ERR_PARAMETER;
    char base[600], dir[640];
    root(user,NULL,base,sizeof(base));
    snprintf(dir,sizeof(dir),"%s.memory",base);
    if (make_dirs(dir)) return ERR_INTERNAL;
    pthread_mutex_lock(&lock);
    snprintf(memory_path,sizeof(memory_path),"%s/memory.dat",dir);
    FILE *f=fopen(memory_path,"r+b");
    if (!f) f=fopen(memory_path,"w+b");
    int32_t r=ERR_INTERNAL;
    if (f) {
        fseek(f,0,SEEK_END);
        if ((uint64_t)ftell(f)<size && ftruncate(fileno(f),(off_t)size)) goto done;
        memory_size=size; r=0;
    done:
        fclose(f);
    }
    if (!r && param) write_param(dir,param);
    pthread_mutex_unlock(&lock);
    if (!r) printf("Runtime: save data memory ready (%llu bytes)\n",(unsigned long long)size);
    return r;
}
static int32_t memory_io(void *buffer, uint64_t size, int64_t offset, int write) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!buffer || offset<0) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    if (!memory_size) { pthread_mutex_unlock(&lock); return ERR_MEMORY_NOT_READY; }
    if ((uint64_t)offset+size>memory_size) { pthread_mutex_unlock(&lock); return ERR_PARAMETER; }
    FILE *f=fopen(memory_path,"r+b");
    int32_t r=ERR_INTERNAL;
    if (f && !fseek(f,offset,SEEK_SET) &&
        (write ? fwrite(buffer,1,size,f) : fread(buffer,1,size,f))==size) r=0;
    if (f && fclose(f) && write) r=ERR_INTERNAL;
    if (!r && write) ++memory_writes;
    pthread_mutex_unlock(&lock);
    return r;
}
static ABI int32_t memory_get(int32_t user, void *buffer, uint64_t size, int64_t offset) { (void)user; return memory_io(buffer,size,offset,0); }
static ABI int32_t memory_set(int32_t user, void *buffer, uint64_t size, int64_t offset) { (void)user; return memory_io(buffer,size,offset,1); }

/* These hold the save lock across disk work: a guest thread blocked in one shows in the stall snapshot. */
#define TRACKED(name,params,args) \
    static ABI int32_t tracked_##name params { \
        runtime_thread_note_wait("save data call",0); \
        const int32_t r=name args; \
        runtime_thread_note_wait(NULL,0); \
        return r; \
    }
TRACKED(save_get_mount_info,(const MountPoint *p, SearchInfo *i),(p,i))
TRACKED(save_set_param,(const MountPoint *p, uint32_t t, const void *b, uint64_t s),(p,t,b,s))
TRACKED(save_icon,(const MountPoint *p, const Icon *i),(p,i))
TRACKED(save_delete,(const Delete *d),(d))
TRACKED(memory_setup,(int32_t u, uint64_t s, const Param *p),(u,s,p))
TRACKED(memory_get,(int32_t u, void *b, uint64_t s, int64_t o),(u,b,s,o))
TRACKED(memory_set,(int32_t u, void *b, uint64_t s, int64_t o),(u,b,s,o))

static const RuntimeExport exports[]={
    {"sceSaveDataInitialize",save_initialize}, {"sceSaveDataInitialize2",save_initialize},
    {"sceSaveDataInitialize3",save_initialize}, {"sceSaveDataTerminate",save_terminate},
    {"sceSaveDataMount",save_mount}, {"sceSaveDataMount2",save_mount2}, {"sceSaveDataUmount",save_umount},
    {"sceSaveDataGetMountInfo",tracked_save_get_mount_info}, {"sceSaveDataSetParam",tracked_save_set_param},
    {"sceSaveDataSaveIcon",tracked_save_icon}, {"sceSaveDataDelete",tracked_save_delete},
    {"sceSaveDataDirNameSearch",save_search},
    {"sceSaveDataSetupSaveDataMemory",tracked_memory_setup}, {"sceSaveDataGetSaveDataMemory",tracked_memory_get},
    {"sceSaveDataSetSaveDataMemory",tracked_memory_set},
};
uintptr_t runtime_savedata_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
static void append(char *out, size_t size, size_t *n, const char *format, ...) __attribute__((format(printf,4,5)));
static void append(char *out, size_t size, size_t *n, const char *format, ...) {
    if (*n>=size) return;
    va_list args;
    va_start(args,format);
    const int written=vsnprintf(out+*n,size-*n,format,args);
    va_end(args);
    if (written>0) *n+=(size_t)written;
}
static unsigned long long age(uint64_t now, uint64_t since) { return now>since ? (unsigned long long)(now-since) : 0; }
/* The save operations in progress, then the last finished save: read lock-free for the stall snapshot. */
static void activity_text(char *out, size_t size) {
    const uint64_t now=clock_ms();
    size_t n=0;
    out[0]=0;
    for (int i=0;i<TRACKED_OPS;++i) {
        const Activity *a=&activity[i];
        const uint64_t seq=__atomic_load_n(&a->seq,__ATOMIC_ACQUIRE);
        const char *op=__atomic_load_n(&a->op,__ATOMIC_ACQUIRE), *phase=__atomic_load_n(&a->phase,__ATOMIC_ACQUIRE);
        if (!seq || !op) continue;
        char number[24]="?";
        if (seq!=SEQ_UNKNOWN) snprintf(number,sizeof(number),"%llu",(unsigned long long)seq);
        const uint64_t since=__atomic_load_n(&a->since,__ATOMIC_RELAXED);
        append(out,size,&n,"%ssave data operation %s: %s",n ? "; " : "",number,op);
        if (phase) append(out,size,&n,", %s for %llu ms (operation %llu ms)",phase,
                          age(now,__atomic_load_n(&a->phase_since,__ATOMIC_RELAXED)),age(now,since));
        else append(out,size,&n," for %llu ms",age(now,since));
    }
    if (!n) append(out,size,&n,"no save data operation in progress");
    const uint64_t last=__atomic_load_n(&last_seq,__ATOMIC_ACQUIRE);
    if (!last) return;
    append(out,size,&n,"; last save %llu ended %llu ms ago after %llu ms (slowest %s %llu ms)%s",(unsigned long long)last,
           age(now,__atomic_load_n(&last_end,__ATOMIC_RELAXED)),
           (unsigned long long)__atomic_load_n(&last_total,__ATOMIC_RELAXED),__atomic_load_n(&last_slowest,__ATOMIC_RELAXED),
           (unsigned long long)__atomic_load_n(&last_slowest_ms,__ATOMIC_RELAXED),
           __atomic_load_n(&last_failed,__ATOMIC_RELAXED) ? ", not written" : "");
}
void runtime_savedata_report(void) {
    char activity[640];
    activity_text(activity,sizeof(activity));
    printf("Runtime: save data mounts=%zu, commits=%zu, memory writes=%zu; %s\n",mounts_done,commits_done,memory_writes,activity);
}
