/* Guest threads on host pthreads. Each guest thread owns a FreeBSD-style TCB
 * (variant II: static TLS below the TCB). The loader rewrites the eboot's
 * `mov rax, fs:[0]` into `mov rax, gs:[0]`, so GS base = guest TCB while glibc
 * keeps FS. Priorities/affinity are recorded, not enforced by a PS4 scheduler.
 * Windows: GS is the TEB and cannot be moved. The guest TCB lives in a TLS slot of the TEB
 * instead, and the loader rewrites the load to `mov rax, gs:[0x1480+8*slot]` (TlsSlots),
 * the same 9-byte instruction with another displacement. */
#define _GNU_SOURCE
#include "runtime.h"
#include "startup_phase.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <setjmp.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/syscall.h>
#include <sys/mman.h>
#include <asm/prctl.h>
#endif
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define ATTR_MAGIC UINT32_C(0x41545452)
#define STACK_MARGIN (256*1024)
#define CANCELED_RESULT ((void *)1)
#define WAKE_ATTEMPTS 64
#define SLEEP_SLICE_NS UINT64_C(20000000)
#define MIN_STACK (64*1024)
#define DEFAULT_STACK (1024*1024)
#define DEFAULT_PRIO 700

typedef void *(ABI *GuestEntry)(void *);
typedef struct ThreadAttr {
    uint32_t magic;
    int detached, policy, prio, inherit;
    uint64_t stack, guard, affinity;
    struct ThreadAttr *next;
} ThreadAttr;
typedef struct GuestThread {
    /* Guest-visible TCB is allocated separately; this is the ScePthread handle. */
    uint64_t *tcb;
    unsigned char *tls_block;
    pthread_t host;
    GuestEntry entry;
    void *argument, *result;
    ThreadAttr attr;
    char name[32];
    int32_t unique_id;
    int detached, finished, joined, host_owned;
    int cancel_pending;
    pthread_mutex_t wait_lock;
    void (*wake)(void *, void *);
    void *wake_first, *wake_second;
    const char *wait_point;
    uintptr_t wait_object;
    uint64_t wait_since_ms, running_since_ms;
    uintptr_t fault_address;
    uint64_t fault_since_ms;
    int fault_write, fault_depth;
#ifdef _WIN32
    aln_jmp_buf exit_jump; /* no SEH unwinding through guest frames */
#else
    jmp_buf exit_jump;
    void *stack;
    size_t stack_size;
    int queued;
    struct GuestThread *next_to_reap;
#endif
    struct GuestThread *next;
} GuestThread;

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed=PTHREAD_COND_INITIALIZER; /* with `lock`: a thread finished or a cancellation was requested */
static ThreadAttr *attributes;
static GuestThread *threads;
static _Thread_local GuestThread *current;
static _Thread_local int32_t guest_errno;
static const unsigned char *tls_template;
static uint64_t tls_filesz, tls_memsz, tls_align=16;
static size_t created, joined_count, exited;
static int track_waits;
#ifndef _WIN32
/* Detached threads whose stacks can be reused once they have exited; the host threads stay joinable for that. */
static GuestThread *to_reap;
static void queue_for_reap_locked(GuestThread *t) {
    if (!t->detached || !t->finished || t->queued) return;
    t->queued=1; t->next_to_reap=to_reap; to_reap=t;
}
static void release_stack(GuestThread *t) {
    runtime_stack_release(t->stack,t->stack_size);
    t->stack=NULL;
}
static void reap_detached(void) {
    pthread_mutex_lock(&lock);
    GuestThread *list=to_reap;
    to_reap=NULL;
    pthread_mutex_unlock(&lock);
    for (GuestThread *t=list,*next;t;t=next) {
        next=t->next_to_reap;
        pthread_join(t->host,NULL);
        release_stack(t);
    }
}
#endif

void runtime_set_main_tls(const void *data,uint64_t filesz,uint64_t memsz,uint64_t align) {
    tls_template=data; tls_filesz=filesz; tls_memsz=memsz; tls_align=align ? align : 16;
}
static uint64_t tls_offset(void) { return (tls_memsz+tls_align-1)&~(tls_align-1); }
#ifdef _WIN32
/* TEB TlsSlots[64] start at gs:0x1480; slots 64+ live elsewhere and cannot be used. */
static DWORD tls_slot=TLS_OUT_OF_INDEXES;
uint32_t runtime_thread_tcb_offset(void) {
    if (tls_slot==TLS_OUT_OF_INDEXES) {
        tls_slot=TlsAlloc();
        if (tls_slot>=64) { fprintf(stderr,"STOP: no TEB TLS slot below 64 (got %lu)\n",tls_slot); runtime_stop(21); }
    }
    return 0x1480+8*(uint32_t)tls_slot;
}
static void set_gs(void *base) {
    runtime_thread_tcb_offset();
    if (!TlsSetValue(tls_slot,base)) { fprintf(stderr,"STOP: TlsSetValue failed (%lu)\n",GetLastError()); runtime_stop(21); }
}
#define tls_block_alloc(size) _aligned_malloc(size,64)
#else
static void set_gs(void *base) {
    if (syscall(SYS_arch_prctl,ARCH_SET_GS,(unsigned long)base)) { perror("STOP: arch_prctl(ARCH_SET_GS)"); runtime_stop(21); }
}
#define tls_block_alloc(size) aligned_alloc(64,size)
#endif
/* Build TCB/static TLS for the calling host thread and point GS at it. */
static void attach(GuestThread *t) {
    uint64_t offset=tls_offset();
    size_t total=offset+256;
    unsigned char *block=tls_block_alloc((total+63)&~(size_t)63);
    if (!block) { fputs("Cannot allocate guest TLS\n",stderr); runtime_exit(1); }
    memset(block,0,total);
    if (tls_filesz) memcpy(block,tls_template,tls_filesz);
    uint64_t *tcb=(uint64_t *)(block+offset);
    static uint64_t dtv[3];
    tcb[0]=(uint64_t)(uintptr_t)tcb;         /* tcb_self */
    tcb[1]=(uint64_t)(uintptr_t)dtv;         /* tcb_dtv (static module only) */
    tcb[2]=(uint64_t)(uintptr_t)t;           /* tcb_thread */
    t->tls_block=block; t->tcb=tcb;
    set_gs(tcb);
    current=t;
}
static GuestThread *new_thread(void) {
    static _Atomic int32_t next_unique_id=1;
    GuestThread *t=calloc(1,sizeof(*t));
    if (!t) return NULL;
    t->unique_id=atomic_fetch_add(&next_unique_id,1);
    pthread_mutex_init(&t->wait_lock,NULL);
    t->attr=(ThreadAttr){.magic=ATTR_MAGIC,.policy=1,.prio=DEFAULT_PRIO,.stack=DEFAULT_STACK,.affinity=0x7f};
    return t;
}
static void publish(GuestThread *t) {
    pthread_mutex_lock(&lock); t->next=threads; threads=t; pthread_mutex_unlock(&lock);
}
/* Host threads that call into guest code without being created by the guest
 * (the main thread, test threads) get a record on first use. */
GuestThread *runtime_thread_current(void) {
    if (current) return current;
    GuestThread *t=new_thread();
    if (!t) { fputs("Cannot allocate guest thread\n",stderr); runtime_exit(1); }
    t->host=pthread_self(); t->host_owned=1;
    snprintf(t->name,sizeof(t->name),"host");
    attach(t); publish(t);
    return t;
}
/* Host threads that call guest code (HLE decoders invoking guest callbacks) need
 * a TCB/TLS like guest threads; the record lives until process exit. */
void runtime_thread_attach_host(const char *name) {
    GuestThread *t=runtime_thread_current();
    snprintf(t->name,sizeof(t->name),"%s",name ? name : "host");
}
void runtime_thread_attach_main(void) {
    GuestThread *t=runtime_thread_current();
    snprintf(t->name,sizeof(t->name),"main");
}
static GuestThread *find_thread(void *handle) {
    GuestThread *found=NULL;
    pthread_mutex_lock(&lock);
    for (GuestThread *t=threads;t;t=t->next) if (t==handle) { found=t; break; }
    pthread_mutex_unlock(&lock);
    return found;
}
static ThreadAttr *find_attr(ThreadAttr **slot) {
    if (!slot || !*slot) return NULL;
    ThreadAttr *found=NULL;
    pthread_mutex_lock(&lock);
    for (ThreadAttr *a=attributes;a;a=a->next) if (a==*slot && a->magic==ATTR_MAGIC) { found=a; break; }
    pthread_mutex_unlock(&lock);
    return found;
}

static ABI void *thread_self(void) { return runtime_thread_current(); }
const char *runtime_thread_name(void *handle) {
    GuestThread *t=find_thread(handle);
    return t ? t->name : NULL;
}
static ABI int32_t *guest_error(void) { return &guest_errno; }
int32_t *runtime_errno(void) { return &guest_errno; }

static ABI int32_t attr_init(ThreadAttr **out) {
    if (!out) return ERR(22);
    ThreadAttr *a=calloc(1,sizeof(*a));
    if (!a) return ERR(12);
    *a=(ThreadAttr){.magic=ATTR_MAGIC,.policy=1,.prio=DEFAULT_PRIO,.inherit=4,.stack=DEFAULT_STACK,.guard=4096,.affinity=0x7f};
    pthread_mutex_lock(&lock); a->next=attributes; attributes=a; pthread_mutex_unlock(&lock);
    *out=a; return 0;
}
static ABI int32_t attr_destroy(ThreadAttr **slot) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    pthread_mutex_lock(&lock);
    ThreadAttr **link=&attributes;
    while (*link!=a) link=&(*link)->next;
    *link=a->next; a->magic=0;
    pthread_mutex_unlock(&lock);
    free(a); *slot=NULL; return 0;
}
static ABI int32_t attr_get(void *thread,ThreadAttr **out) {
    ThreadAttr *a=find_attr(out);
    if (!a || !thread) return ERR(22);
    GuestThread *t=find_thread(thread);
    if (!t) return ERR(3);
    ThreadAttr *next=a->next;
    *a=t->attr; a->magic=ATTR_MAGIC; a->next=next;
    a->detached=t->detached;
    return 0;
}
static ABI int32_t attr_set_stack(ThreadAttr **slot,uint64_t size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || size<16384) return ERR(22);
    a->stack=size; return 0;
}
static ABI int32_t attr_get_stack(ThreadAttr **slot,uint64_t *size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !size) return ERR(22);
    *size=a->stack; return 0;
}
/* scePthreadAttrGetstack: the host allocates guest stacks, so the address is the calling
 * thread's own stack base (callers query the attributes of the thread they run on). */
static ABI int32_t attr_get_stack_full(ThreadAttr **slot,void **address,uint64_t *size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !address || !size) return ERR(22);
#ifdef _WIN32
    ULONG_PTR low=0,high=0;
    GetCurrentThreadStackLimits(&low,&high);
    *address=(void *)low;
#else
    *address=NULL;
#endif
    *size=a->stack; return 0;
}
static ABI int32_t attr_set_detach(ThreadAttr **slot,int state) {
    ThreadAttr *a=find_attr(slot);
    if (!a || (state!=0 && state!=1)) return ERR(22);
    a->detached=state; return 0;
}
static ABI int32_t attr_get_detach(ThreadAttr **slot,int *state) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !state) return ERR(22);
    *state=a->detached; return 0;
}
static ABI int32_t attr_set_policy(ThreadAttr **slot,int policy) {
    ThreadAttr *a=find_attr(slot);
    if (!a || policy<1 || policy>3) return ERR(22);
    a->policy=policy; return 0;
}
static ABI int32_t attr_set_inherit(ThreadAttr **slot,int inherit) {
    ThreadAttr *a=find_attr(slot);
    if (!a || (inherit!=0 && inherit!=4)) return ERR(22);
    a->inherit=inherit; return 0;
}
static ABI int32_t attr_set_param(ThreadAttr **slot,const int *param) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !param) return ERR(22);
    a->prio=*param; return 0;
}
static ABI int32_t attr_get_param(ThreadAttr **slot,int *param) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !param) return ERR(22);
    *param=a->prio; return 0;
}
static ABI int32_t attr_set_affinity(ThreadAttr **slot,uint64_t mask) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    a->affinity=mask; return 0;
}
static ABI int32_t attr_affinity(ThreadAttr **slot,uint64_t *mask) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !mask) return ERR(22);
    *mask=a->affinity; return 0;
}
static ABI int32_t attr_set_guard(ThreadAttr **slot,uint64_t size) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    a->guard=size; return 0;
}

/* Linux thread names hold 15 characters; longer ones would be rejected. */
static void set_host_name(const char *name) {
    aln_thread_label_set(name);
    char host[16]={0};
    memcpy(host,name,strnlen(name,sizeof(host)-1));
    pthread_setname_np(pthread_self(),host);
#ifdef _WIN32
    wchar_t wide[64]={0};
    MultiByteToWideChar(CP_UTF8,0,name,-1,wide,63);
    SetThreadDescription(GetCurrentThread(),wide);
#endif
}
#ifdef _WIN32
#define exit_setjmp(t) aln_setjmp((t)->exit_jump)
#define exit_longjmp(t) aln_longjmp((t)->exit_jump,1)
#else
#define exit_setjmp(t) setjmp((t)->exit_jump)
#define exit_longjmp(t) longjmp((t)->exit_jump,1)
#endif
static int cancel_requested(const GuestThread *t) {
    return __atomic_load_n(&t->cancel_pending,__ATOMIC_ACQUIRE);
}
static __attribute__((noreturn)) void cancel_exit(GuestThread *t,const char *point) {
    printf("Runtime: thread '%s' exited by cancellation at %s\n",t->name,point);
    __atomic_store_n(&t->wait_point,NULL,__ATOMIC_RELEASE);
    t->result=CANCELED_RESULT;
    exit_longjmp(t);
}
/* Wakes a waiter blocked on `cond` with `mutex` held, so it is already waiting rather than on its way in. */
void runtime_thread_wake_condition(void *cond,void *mutex) {
    for (int attempt=0;attempt<WAKE_ATTEMPTS;++attempt) {
        if (!pthread_mutex_trylock(mutex)) {
            pthread_cond_broadcast(cond);
            pthread_mutex_unlock(mutex);
            return;
        }
        sched_yield();
    }
    pthread_cond_broadcast(cond);
}
int runtime_thread_cancel_pending(void) {
    GuestThread *t=current;
    return t && !t->host_owned && cancel_requested(t);
}
void runtime_thread_test_cancel(const char *point) {
    if (runtime_thread_cancel_pending()) cancel_exit(current,point);
}
static uint64_t monotonic_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC,&now);
    return (uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
}
void runtime_thread_track_waits(int enabled) { __atomic_store_n(&track_waits,enabled,__ATOMIC_RELEASE); }
int runtime_thread_tracking_waits(void) { return __atomic_load_n(&track_waits,__ATOMIC_RELAXED); }
void runtime_thread_note_wait(const char *point,uintptr_t object) {
    GuestThread *t=current;
    if (!t || !__atomic_load_n(&track_waits,__ATOMIC_ACQUIRE)) return;
    if (point) {
        __atomic_store_n(&t->wait_object,object,__ATOMIC_RELAXED);
        __atomic_store_n(&t->wait_since_ms,monotonic_ms(),__ATOMIC_RELAXED);
    } else {
        __atomic_store_n(&t->running_since_ms,monotonic_ms(),__ATOMIC_RELAXED);
    }
    __atomic_store_n(&t->wait_point,point,__ATOMIC_RELEASE);
}
/* Runs inside the fault handler: atomics and the clock only. Nested faults keep the outer one. */
void runtime_thread_fault_enter(uintptr_t address,int write) {
    GuestThread *t=current;
    if (!t || !__atomic_load_n(&track_waits,__ATOMIC_ACQUIRE) || t->fault_depth++) return;
    __atomic_store_n(&t->fault_address,address,__ATOMIC_RELAXED);
    __atomic_store_n(&t->fault_write,write,__ATOMIC_RELAXED);
    __atomic_store_n(&t->fault_since_ms,monotonic_ms(),__ATOMIC_RELEASE);
}
void runtime_thread_fault_leave(void) {
    GuestThread *t=current;
    if (!t || !t->fault_depth || --t->fault_depth) return;
    __atomic_store_n(&t->fault_since_ms,0,__ATOMIC_RELEASE);
}
/* sceKernelWaitEqueue is served by the GPU library, which cannot record waits itself: the stall snapshot names a guest
 * thread blocked in it (flip, vblank and GPU end-of-pipe events). */
typedef int32_t (ABI *WaitEqueueFn)(void *queue, void *events, int32_t count, int32_t *out, const uint32_t *timeout);
static WaitEqueueFn wait_equeue;
#define ORBIS_KERNEL_ETIMEDOUT ((int32_t)0x8002003c)
static uint64_t (*equeue_wait_begin)(void);
static void (*equeue_wait_timed_out)(int64_t queue, uint32_t timeout_us, uint64_t token);
void runtime_thread_set_equeue_timeout_hook(uint64_t (*begin)(void),
                                            void (*timed_out)(int64_t queue, uint32_t timeout_us, uint64_t token)) {
    __atomic_store_n(&equeue_wait_begin,begin,__ATOMIC_RELAXED);
    __atomic_store_n(&equeue_wait_timed_out,timed_out,__ATOMIC_RELEASE);
}
static ABI int32_t wait_equeue_tracked(void *queue, void *events, int32_t count, int32_t *out, const uint32_t *timeout) {
    runtime_thread_note_wait("event queue wait",(uintptr_t)queue);
    void (*timed_out)(int64_t,uint32_t,uint64_t)=__atomic_load_n(&equeue_wait_timed_out,__ATOMIC_ACQUIRE);
    uint64_t (*begin)(void)=__atomic_load_n(&equeue_wait_begin,__ATOMIC_RELAXED);
    const uint64_t token=timed_out && begin ? begin() : 0;
    const int32_t r=__atomic_load_n(&wait_equeue,__ATOMIC_ACQUIRE)(queue,events,count,out,timeout);
    runtime_thread_note_wait(NULL,0);
    if (r==ORBIS_KERNEL_ETIMEDOUT && timed_out && timeout && *timeout) timed_out((int64_t)(intptr_t)queue,*timeout,token);
    return r;
}
uintptr_t runtime_thread_track_import(const char *name, uintptr_t target) {
    if (!target || strncmp(name,"fzyMKs9kim0#",12)) return target;
    __atomic_store_n(&wait_equeue,(WaitEqueueFn)target,__ATOMIC_RELEASE);
    return (uintptr_t)wait_equeue_tracked;
}
/* The wake callback must make the blocked wait return. It runs with the thread's wait lock held, so the waiter's
 * storage outlives it, and it must not block. Returns nonzero when a cancellation is already pending. */
int runtime_thread_wait_enter(void (*wake)(void *,void *),void *first,void *second) {
    GuestThread *t=current;
    if (!t || t->host_owned) return 0;
    pthread_mutex_lock(&t->wait_lock);
    t->wake=wake; t->wake_first=first; t->wake_second=second;
    pthread_mutex_unlock(&t->wait_lock);
    return cancel_requested(t);
}
void runtime_thread_wait_end(void) {
    GuestThread *t=current;
    if (!t || t->host_owned) return;
    pthread_mutex_lock(&t->wait_lock);
    t->wake=NULL;
    pthread_mutex_unlock(&t->wait_lock);
}
void runtime_thread_wait_begin(const char *point,void (*wake)(void *,void *),void *first,void *second) {
    if (!runtime_thread_wait_enter(wake,first,second)) return;
    runtime_thread_wait_end();
    cancel_exit(current,point);
}
static void wake_waiter(GuestThread *t) {
    pthread_mutex_lock(&t->wait_lock);
    if (t->wake) t->wake(t->wake_first,t->wake_second);
    pthread_mutex_unlock(&t->wait_lock);
}
static void host_sleep(uint64_t ns) {
#ifdef _WIN32
    compat_sleep_ns(ns);
#else
    struct timespec t={.tv_sec=(time_t)(ns/1000000000),.tv_nsec=(long)(ns%1000000000)};
    while (nanosleep(&t,&t) && errno==EINTR) {}
#endif
}
/* Sleeps in slices so a cancellation request is seen within one slice. */
void runtime_thread_sleep_ns(uint64_t ns) {
    runtime_thread_test_cancel("sleep");
    runtime_thread_note_wait("sleep",(uintptr_t)(ns/1000));
    while (ns>SLEEP_SLICE_NS) {
        host_sleep(SLEEP_SLICE_NS);
        ns-=SLEEP_SLICE_NS;
        runtime_thread_test_cancel("sleep");
    }
    host_sleep(ns);
    runtime_thread_note_wait(NULL,0);
    runtime_thread_test_cancel("sleep");
}
static void *host_start(void *p) {
    GuestThread *t=p;
    attach(t);
    set_host_name(t->name);
    if (__atomic_load_n(&track_waits,__ATOMIC_ACQUIRE)) __atomic_store_n(&t->running_since_ms,monotonic_ms(),__ATOMIC_RELAXED);
    if (!exit_setjmp(t)) t->result=t->entry(t->argument);
    runtime_thread_keys_cleanup();
    pthread_mutex_lock(&lock); t->finished=1; ++exited;
#ifndef _WIN32
    queue_for_reap_locked(t);
#endif
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    return t->result;
}
static int32_t create(GuestThread **out,ThreadAttr **attr_slot,GuestEntry entry,void *argument,const char *name) {
    if (!out || !entry) return ERR(22);
    ThreadAttr *a=NULL;
    if (attr_slot && !(a=find_attr(attr_slot))) return ERR(22);
    GuestThread *t=new_thread();
    if (!t) return ERR(12);
    if (a) { t->attr=*a; t->attr.next=NULL; }
    t->entry=entry; t->argument=argument; t->detached=t->attr.detached;
    snprintf(t->name,sizeof(t->name),"%s",name ? name : "guest");
    pthread_attr_t host;
    pthread_attr_init(&host);
    uint64_t stack=t->attr.stack<MIN_STACK ? MIN_STACK : t->attr.stack;
    /* Stacks below 1 TiB as on PS4; guest code may pack stack addresses. */
    size_t stack_bytes=(size_t)stack+STACK_MARGIN;
#ifdef _WIN32
    /* Windows places the stack itself (low: no high-entropy ASLR) and commits all of it:
     * guest code has no stack probes and would step over the guard page. */
    pthread_attr_setstacksize(&host,stack_bytes);
#else
    reap_detached();
    stack_bytes=(stack_bytes+16383)&~(size_t)16383;
    t->stack=runtime_stack_acquire(stack_bytes);
    if (t->stack) { t->stack_size=stack_bytes; pthread_attr_setstack(&host,t->stack,stack_bytes); }
    else pthread_attr_setstacksize(&host,stack_bytes);
#endif
    publish(t);
    /* Publish the handle before the thread can run and inspect itself. */
    *out=t;
    int e=pthread_create(&t->host,&host,host_start,t);
    pthread_attr_destroy(&host);
    if (e) { fprintf(stderr,"STOP: host pthread_create failed: %d\n",e); runtime_stop(21); }
#ifdef _WIN32
    if (t->detached) pthread_detach(t->host);
#endif
    pthread_mutex_lock(&lock); ++created; pthread_mutex_unlock(&lock);
    printf("Runtime: guest thread '%s' created (stack=%llu, prio=%d)\n",t->name,(unsigned long long)stack,t->attr.prio);
    return 0;
}
static ABI int32_t thread_create(GuestThread **out,ThreadAttr **attr,GuestEntry entry,void *argument,const char *name) {
    return create(out,attr,entry,argument,name);
}
static ABI int32_t thread_join(GuestThread *t,void **result) {
    if (!find_thread(t) || t->host_owned) return ERR(3);
    GuestThread *self=current;
    if (t==self) return ERR(11);
    runtime_thread_test_cancel("join");
    pthread_mutex_lock(&lock);
    if (t->detached || t->joined) { pthread_mutex_unlock(&lock); return ERR(22); }
    t->joined=1;
    runtime_thread_note_wait("join",(uintptr_t)t->unique_id);
    while (!t->finished && !(self && cancel_requested(self))) pthread_cond_wait(&changed,&lock);
    if (!t->finished) {
        t->joined=0;
        pthread_mutex_unlock(&lock);
        cancel_exit(self,"join");
    }
    pthread_mutex_unlock(&lock);
    runtime_thread_note_wait(NULL,0);
    void *value=NULL;
    int e=pthread_join(t->host,&value);
    if (e) { fprintf(stderr,"STOP: host pthread_join failed: %d\n",e); runtime_stop(21); }
    if (result) *result=t->result;
#ifndef _WIN32
    if (t->stack) release_stack(t);
#endif
    pthread_mutex_lock(&lock); ++joined_count; pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t thread_detach(GuestThread *t) {
    if (!find_thread(t)) return ERR(3);
    pthread_mutex_lock(&lock);
    /* A joined or joining host thread is released by its join: detaching it too (or, on Linux, reaping it) would
     * release it twice. */
    const int refused=t->detached || t->joined;
    if (!refused) {
        t->detached=1;
#ifdef _WIN32
        if (!t->host_owned) pthread_detach(t->host);
#else
        queue_for_reap_locked(t);
#endif
    }
    pthread_mutex_unlock(&lock);
    return refused ? ERR(22) : 0;
}
/* Deferred cancellation: the target exits at its next cancellation point (join, condition, semaphore or event flag
 * wait, sleep). */
static ABI int32_t thread_cancel(GuestThread *t) {
    if (!find_thread(t)) return ERR(3);
    if (t->host_owned) return ERR(1);
    int32_t result=0, newly=0;
    pthread_mutex_lock(&lock);
    if (t->finished) result=ERR(3);
    else if (!t->cancel_pending) {
        __atomic_store_n(&t->cancel_pending,1,__ATOMIC_RELEASE);
        newly=1;
        pthread_cond_broadcast(&changed);
    }
    pthread_mutex_unlock(&lock);
    if (newly) {
        printf("Runtime: thread '%s' cancellation requested\n",t->name);
        wake_waiter(t);
    }
    return result;
}
static ABI __attribute__((noreturn)) void thread_exit(void *value) {
    GuestThread *t=runtime_thread_current();
    if (t->host_owned) { fputs("STOP: pthread_exit on host-owned/main thread\n",stderr); runtime_stop(21); }
    t->result=value;
    /* No host unwinder: guest frames have no registered FDEs. */
    exit_longjmp(t);
}
static ABI int32_t thread_yield(void) { sched_yield(); return 0; }
static ABI int32_t thread_get_prio(GuestThread *t,int *prio) {
    if (!find_thread(t)) return ERR(3);
    if (!prio) return ERR(22);
    *prio=t->attr.prio; return 0;
}
static ABI int32_t thread_set_prio(GuestThread *t,int prio) {
    if (!find_thread(t)) return ERR(3);
    t->attr.prio=prio; return 0;
}
static ABI int32_t thread_set_schedparam(GuestThread *t,int policy,const int *param) {
    if (!find_thread(t)) return ERR(3);
    if (!param) return ERR(22);
    t->attr.policy=policy; t->attr.prio=*param; return 0;
}
static ABI int32_t thread_get_id(void) { return current ? current->unique_id : 0; }
static ABI int32_t thread_set_affinity(GuestThread *t,uint64_t mask) {
    if (!find_thread(t)) return ERR(3);
    t->attr.affinity=mask; return 0;
}
static ABI int32_t thread_get_affinity(GuestThread *t,uint64_t *mask) {
    if (!find_thread(t)) return ERR(3);
    if (!mask) return ERR(22);
    *mask=t->attr.affinity; return 0;
}
static ABI int32_t thread_rename(GuestThread *t,const char *name) {
    if (!find_thread(t)) return ERR(3);
    if (!name) return ERR(22);
    snprintf(t->name,sizeof(t->name),"%s",name);
    if (t==current) set_host_name(t->name);
    return 0;
}
static ABI int32_t thread_equal(GuestThread *a,GuestThread *b) { return a==b; }

/* POSIX (libScePosix) variants return positive errno values. */
static int32_t posix(int32_t r) { return r ? (int32_t)((uint32_t)r&0xffff) : 0; }
static ABI int32_t posix_attr_init(ThreadAttr **a) { return posix(attr_init(a)); }
static ABI int32_t posix_attr_destroy(ThreadAttr **a) { return posix(attr_destroy(a)); }
static ABI int32_t posix_attr_set_detach(ThreadAttr **a,int s) { return posix(attr_set_detach(a,s)); }
static ABI int32_t posix_attr_set_stack(ThreadAttr **a,uint64_t s) { return posix(attr_set_stack(a,s)); }
static ABI int32_t posix_attr_set_param(ThreadAttr **a,const int *p) { return posix(attr_set_param(a,p)); }
static ABI int32_t posix_create(GuestThread **t,ThreadAttr **a,GuestEntry e,void *arg) { return posix(create(t,a,e,arg,"posix")); }
static ABI int32_t posix_create_name(GuestThread **t,ThreadAttr **a,GuestEntry e,void *arg,const char *name) { return posix(create(t,a,e,arg,name)); }
static ABI int32_t posix_join(GuestThread *t,void **r) { return posix(thread_join(t,r)); }

uintptr_t runtime_thread_resolve(const char *name) {
    static const struct { const char *nid; void *fn; } table[]={
        {"aI+OeCz8xrQ#libkernel",thread_self}, {"EotR8a3ASf4#libkernel",thread_self},
        {"9BcDykPmo1I#libkernel",guest_error},
        {"nsYoNRywwNg#libkernel",attr_init}, {"62KCwEMmzcM#libkernel",attr_destroy},
        {"x1X76arYMxU#libkernel",attr_get}, {"8+s5BzZjxSg#libkernel",attr_affinity},
        {"UTXzJbWhhTE#libkernel",attr_set_stack}, {"-Wreprtu0Qs#libkernel",attr_set_detach},
        {"4+h9EzwKF4I#libkernel",attr_set_policy}, {"DzES9hQF4f4#libkernel",attr_set_param},
        {"3qxgM4ezETA#libkernel",attr_set_affinity}, {"eXbUSpEaTsA#libkernel",attr_set_inherit},
        {"JaRMy+QcpeU#libkernel",attr_get_detach}, {"-fA+7ZlGDQs#libkernel",attr_get_stack},
        {"-quPa4SEJUw#libkernel",attr_get_stack_full},
        {"FXPWHNk8Of0#libkernel",attr_get_param}, {"El+cQ20DynU#libkernel",attr_set_guard},
        {"6UgtwV+0zb4#libkernel",thread_create}, {"onNY9Byn-W8#libkernel",thread_join},
        {"4qGrR6eoP9Y#libkernel",thread_detach}, {"qBDmpCyGssE#libkernel",thread_cancel}, {"3kg7rT0NQIs#libkernel",thread_exit},
        {"T72hz6ffq08#libkernel",thread_yield}, {"1tKyG7RlMJo#libkernel",thread_get_prio},
        {"oIRFTjoILbg#libkernel",thread_set_schedparam}, {"EI-5-jlq2dE#libkernel",thread_get_id},
        {"W0Hpm2X0uPE#libkernel",thread_set_prio}, {"bt3CTBKmGyI#libkernel",thread_set_affinity}, {"rcrVFJsQWRY#libkernel",thread_get_affinity},
        {"GBUY7ywdULE#libkernel",thread_rename}, {"3PtV6p3QNX4#libkernel",thread_equal},
        {"wtkt-teR1so#libkernel",posix_attr_init}, {"zHchY8ft5pk#libkernel",posix_attr_destroy},
        {"E+tyo3lp5Lw#libkernel",posix_attr_set_detach}, {"2Q0z6rnBrTE#libkernel",posix_attr_set_stack},
        {"euKRgm0Vn2M#libkernel",posix_attr_set_param}, {"OxhIB8LB-PQ#libkernel",posix_create},
        {"Jmi+9w9u0E4#libkernel",posix_create_name}, {"h9CcP3J0oVM#libkernel",posix_join},
        {"FJrT5LuUBAU#libkernel",thread_exit},
    };
    for (size_t i=0;i<sizeof(table)/sizeof(*table);++i)
        if (!strcmp(name,table[i].nid)) return (uintptr_t)table[i].fn;
    return 0;
}
void runtime_thread_report(void) {
    pthread_mutex_lock(&lock);
    printf("Runtime: guest threads created=%zu, exited=%zu, joined=%zu\n",created,exited,joined_count);
    pthread_mutex_unlock(&lock);
}
#define DIAG_THREADS 192
#define DIAG_FINISHED_NAMES 8
typedef struct {
    char name[32];
    const char *point;
    uintptr_t object, fault_address;
    uint64_t since, running_since, fault_since;
    int host, fault_write;
} DiagRow;
static unsigned long long age_ms(uint64_t now,uint64_t since) { return now>=since ? now-since : 0; }
static void print_row(const DiagRow *r,uint64_t now) {
    char fault[96]="";
    if (r->fault_since)
        snprintf(fault,sizeof(fault),"%s GPU memory %s fault (0x%llx) for %llu ms",r->point ? ", in a" : " in a",
                 r->fault_write ? "write" : "read",(unsigned long long)r->fault_address,age_ms(now,r->fault_since));
    printf("BootDiag:   '%s'%s",r->name,r->host ? " (host)" : "");
    if (r->point) printf(" in %s (0x%llx) for %llu ms%s\n",r->point,(unsigned long long)r->object,age_ms(now,r->since),fault);
    else if (r->fault_since) printf("%s\n",fault);
    else if (r->running_since) printf(" running or in an untracked call for %llu ms since its last recorded wait\n",age_ms(now,r->running_since));
    else puts(" running or in an untracked call");
}
/* Copies under the registry lock and prints after it; gives up rather than wait on a lock a stuck thread may hold.
 * Finished threads are summed up by name: a long session's save threads would otherwise push the oldest live
 * threads (main, the job workers) out of the list. */
void runtime_thread_diag_dump(void) {
    static DiagRow rows[DIAG_THREADS];
    static struct { char name[32]; size_t count; } names[DIAG_FINISHED_NAMES];
    static pthread_mutex_t rows_lock=PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&rows_lock);
    int locked=0;
    for (int attempt=0;attempt<50 && !(locked=!pthread_mutex_trylock(&lock));++attempt) host_sleep(2000000);
    if (!locked) { pthread_mutex_unlock(&rows_lock); puts("BootDiag: thread registry busy, no thread list"); return; }
    size_t live=0, listed=0, finished=0, released=0, named=0, unnamed=0;
    for (GuestThread *t=threads;t;t=t->next) {
        if (t->finished) {
            ++finished;
            if (t->joined || t->detached) ++released;
            size_t i=0;
            while (i<named && strncmp(names[i].name,t->name,sizeof(names[i].name)-1)) ++i;
            if (i==named && named<DIAG_FINISHED_NAMES) {
                memcpy(names[i].name,t->name,sizeof(names[i].name)-1);
                names[i].name[sizeof(names[i].name)-1]=0;
                names[named++].count=0;
            }
            if (i<named) ++names[i].count; else ++unnamed;
            continue;
        }
        ++live;
        if (listed==DIAG_THREADS) continue;
        DiagRow *r=&rows[listed++];
        memcpy(r->name,t->name,sizeof(r->name));
        r->name[sizeof(r->name)-1]=0;
        r->point=__atomic_load_n(&t->wait_point,__ATOMIC_ACQUIRE);
        r->object=__atomic_load_n(&t->wait_object,__ATOMIC_RELAXED);
        r->since=__atomic_load_n(&t->wait_since_ms,__ATOMIC_RELAXED);
        r->running_since=__atomic_load_n(&t->running_since_ms,__ATOMIC_RELAXED);
        r->fault_since=__atomic_load_n(&t->fault_since_ms,__ATOMIC_ACQUIRE);
        r->fault_address=__atomic_load_n(&t->fault_address,__ATOMIC_RELAXED);
        r->fault_write=__atomic_load_n(&t->fault_write,__ATOMIC_RELAXED);
        r->host=t->host_owned;
    }
    pthread_mutex_unlock(&lock);
    const uint64_t now=monotonic_ms();
    printf("BootDiag: %zu threads: %zu live (%zu listed), %zu finished; a wait is shown only where the runtime records it\n",
           live+finished,live,listed,finished);
    for (size_t i=0;i<listed;++i) print_row(&rows[i],now);
    if (finished) {
        char line[640];
        size_t used=(size_t)snprintf(line,sizeof(line),"BootDiag:   finished:");
        for (size_t i=0;i<named && used<sizeof(line);++i)
            used+=(size_t)snprintf(line+used,sizeof(line)-used," %zu '%s',",names[i].count,names[i].name);
        if (unnamed && used<sizeof(line)) used+=(size_t)snprintf(line+used,sizeof(line)-used," %zu under other names,",unnamed);
        if (used<sizeof(line))
            snprintf(line+used,sizeof(line)-used," %zu joined or detached, %zu neither",released,finished-released);
        puts(line);
    }
    pthread_mutex_unlock(&rows_lock);
}
