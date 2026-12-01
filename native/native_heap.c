/* SPDX-License-Identifier: LGPL-2.1-or-later
 * W100: serialize the SDK allocator when threads come from libkernel.
 *
 * The linked musl malloc checks an internal libc thread counter before taking
 * its bin locks. Libkernel pthread_create does not maintain musl's thread list.
 * Do not enable arbitrary musl pthread paths by writing its private state.
 * Keep its allocator and pointer ABI; guard all of its public allocation entries.
 * No allocation, stdio or musl pthread primitive is used while acquiring this lock.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef PW_HK_IRP_TRACE
#include <pthread.h>
#include <signal.h>
#include "pw_wine_context.h"
#endif

extern void *scePthreadSelf(void);
extern int sceKernelUsleep(unsigned int usec);
extern void *__real_malloc(size_t);
extern void *__real_calloc(size_t, size_t);
extern void *__real_realloc(void *, size_t);
extern void __real_free(void *);
extern void *__real_memalign(size_t, size_t);
extern void *__real___memalign(size_t, size_t);
extern void *__real_aligned_alloc(size_t, size_t);
extern int __real_posix_memalign(void **, size_t, size_t);

static uintptr_t owner;
static unsigned int depth;
static unsigned long long operations, nested, waits;
#ifdef PW_HK_IRP_TRACE
static uintptr_t heap_owner_caller;
static unsigned heap_owner_kind, heap_owner_epoch, heap_wait_reports, heap_owner_path;
static size_t heap_owner_size;
static int heap_owner_tid;
static unsigned heap_allocator_waits;
static uintptr_t heap_allocator_wait_addr;
static unsigned heap_allocator_wait_lock, heap_allocator_wait_word, heap_allocator_wait_tid;
static struct sigaction heap_owner_pc_previous;
static unsigned heap_owner_pc_installed;
static unsigned heap_owner_pc_requests;
static unsigned heap_owner_pc_sequence;
static uintptr_t heap_owner_pc_target;
static unsigned heap_owner_pc_setup_status, heap_owner_pc_setup_signal, heap_owner_pc_setup_flags;
static unsigned heap_owner_pc_setup_reported;
extern int pthread_getthreadid_np(void);
static void heap_path(unsigned path) {
    if (__atomic_load_n(&owner,__ATOMIC_ACQUIRE)==(uintptr_t)scePthreadSelf())
        __atomic_store_n(&heap_owner_path,path,__ATOMIC_RELAXED);
}
#endif

#ifdef PW_HK_IRP_TRACE
extern volatile int pw_irp_stage;
volatile uintptr_t pw_irp_heap_target_thread;

uintptr_t pw_irp_heap_current_thread(void)
{
    return (uintptr_t)scePthreadSelf();
}

static int pw_irp_heap_trace(int expected_stage)
{
    int stage = __atomic_load_n(&pw_irp_stage, __ATOMIC_RELAXED);
    if (stage != expected_stage) return 0;
    return __atomic_load_n(&pw_irp_heap_target_thread, __ATOMIC_RELAXED) ==
           (uintptr_t)scePthreadSelf();
}
#endif

/* Alice 04.87: std::bad_alloc precedes an abort, but says neither how much was
 * requested nor who requested it. Record failed allocations after releasing the
 * allocator lock, using only the raw logger (no allocation/stdio/TLS unwinding).
 * A caller address can be symbolized against this build's exact ELF. */
extern int pw_native_log_fd;
extern uintptr_t pw_native_raw_syscall;
extern long pw_native_syscall_at(uintptr_t,long,long,long,long);
static unsigned allocation_failures;
static void heap_line(const char *prefix,const char *const *names,const uint64_t *values,unsigned count)
{
    /* The launcher calls pw_native_heap_report() before Wine's native-signal
     * bring-up discovers and stores pw_native_raw_syscall. Early setup records
     * therefore have no raw write entry yet. pw_native_syscall_at() calls that
     * entry directly, so passing zero faults at RIP=0 (the W303 04.59 startup
     * crash, immediately after the Vulkan probe). Drop only the premature
     * diagnostic; later stall records run after the syscall entry is proven. */
    if(pw_native_log_fd<0 || !pw_native_raw_syscall) return;
    static const char digits[]="0123456789abcdef";
    char line[768];unsigned n=0;
    for(unsigned i=0;prefix[i];i++)line[n++]=prefix[i];
    for(unsigned i=0;i<count;i++) {
        line[n++]=' ';
        for(unsigned j=0;names[i][j];j++)line[n++]=names[i][j];
        line[n++]='=';line[n++]='0';line[n++]='x';
        for(unsigned j=0;j<16;j++)line[n++]=digits[(values[i]>>(60-4*j))&15];
    }
    line[n++]='\n';
    pw_native_syscall_at(pw_native_raw_syscall,4,pw_native_log_fd,(long)line,(long)n);
}
#ifdef PW_HK_IRP_TRACE
/* SIGURG is not used by Wine's PS4 signal adapter. Install only if no other
 * component owns it, then signal the stalled allocator owner directly. The
 * handler logs the interrupted context with a raw write and resumes the owner. */
static void heap_owner_pc_handler(int signal,siginfo_t *info,void *raw)
{
    int saved_errno=errno;
    uintptr_t target=__atomic_load_n(&heap_owner_pc_target,__ATOMIC_RELAXED);
    unsigned sequence=__atomic_load_n(&heap_owner_pc_sequence,__ATOMIC_RELAXED);
    if(sequence && target==(uintptr_t)scePthreadSelf()) {
        const PwOrbisMcontext *mc=&((const PwOrbisUcontext *)raw)->uc_mcontext;
        static const char *const names[]={"n","owner","epoch","tid","rip","rsp","rbp","rax","rbx","rcx","rdx","rsi","rdi","r8","r9","r10","r11","r12","r13","r14","r15","signal","code"};
        const uint64_t values[]={sequence,target,__atomic_load_n(&heap_owner_epoch,__ATOMIC_RELAXED),
            (unsigned)__atomic_load_n(&heap_owner_tid,__ATOMIC_RELAXED),mc->mc_rip,mc->mc_rsp,mc->mc_rbp,
            mc->mc_rax,mc->mc_rbx,mc->mc_rcx,mc->mc_rdx,mc->mc_rsi,mc->mc_rdi,mc->mc_r8,mc->mc_r9,
            mc->mc_r10,mc->mc_r11,mc->mc_r12,mc->mc_r13,mc->mc_r14,mc->mc_r15,(unsigned)signal,
            info?(unsigned)info->si_code:0};
        heap_line("PWHEAP owner_pc v=1",names,values,sizeof(values)/sizeof(values[0]));
        __atomic_store_n(&heap_owner_pc_sequence,0,__ATOMIC_RELAXED);
        errno=saved_errno;
        return;
    }
    if(heap_owner_pc_previous.sa_handler==SIG_DFL || heap_owner_pc_previous.sa_handler==SIG_IGN) {
        errno=saved_errno;
        return;
    }
    if(heap_owner_pc_previous.sa_flags&SA_SIGINFO) {
        if(heap_owner_pc_previous.sa_sigaction) heap_owner_pc_previous.sa_sigaction(signal,info,raw);
    } else if(heap_owner_pc_previous.sa_handler!=SIG_DFL &&
              heap_owner_pc_previous.sa_handler!=SIG_IGN && heap_owner_pc_previous.sa_handler) {
        heap_owner_pc_previous.sa_handler(signal);
    }
}

static void heap_owner_pc_report_setup(void)
{
    static const char *const names[]={"signal","status","previous_flags"};
    if(pw_native_log_fd<0 || !pw_native_raw_syscall ||
       __atomic_exchange_n(&heap_owner_pc_setup_reported,1,__ATOMIC_RELAXED)) return;
    const uint64_t values[]={heap_owner_pc_setup_signal,heap_owner_pc_setup_status,heap_owner_pc_setup_flags};
    heap_line("PWHEAP owner_pc_setup v=1",names,values,sizeof(values)/sizeof(values[0]));
}

static void heap_owner_pc_setup(void)
{
    struct sigaction action;
    unsigned status=0;
    memset(&action,0,sizeof(action));
    if(sigaction(SIGURG,NULL,&heap_owner_pc_previous)) status=1;
    else if(heap_owner_pc_previous.sa_handler!=SIG_DFL && heap_owner_pc_previous.sa_handler!=SIG_IGN) status=2;
    else {
        action.sa_sigaction=heap_owner_pc_handler;
        action.sa_flags=SA_SIGINFO|SA_RESTART;
        sigemptyset(&action.sa_mask);
        if(sigaction(SIGURG,&action,NULL)) status=3;
        else heap_owner_pc_installed=1;
    }
    heap_owner_pc_setup_signal=SIGURG;
    heap_owner_pc_setup_status=status;
    heap_owner_pc_setup_flags=(unsigned)heap_owner_pc_previous.sa_flags;
    heap_owner_pc_report_setup();
}

static void heap_owner_pc_request(void)
{
    static const char *const names[]={"n","owner","epoch","tid","signal","rc"};
    if(pw_native_log_fd<0 || !pw_native_raw_syscall) return;
    heap_owner_pc_report_setup();
    uintptr_t target=__atomic_load_n(&owner,__ATOMIC_ACQUIRE);
    if(!heap_owner_pc_installed || !target) return;
    unsigned sequence=__atomic_add_fetch(&heap_owner_pc_requests,1,__ATOMIC_RELAXED);
    if(sequence>3) return;
    __atomic_store_n(&heap_owner_pc_target,target,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_owner_pc_sequence,sequence,__ATOMIC_RELAXED);
    int rc=pthread_kill((pthread_t)target,SIGURG);
    const uint64_t values[]={sequence,target,__atomic_load_n(&heap_owner_epoch,__ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&heap_owner_tid,__ATOMIC_RELAXED),SIGURG,(unsigned)rc};
    heap_line("PWHEAP owner_pc_request v=1",names,values,sizeof(values)/sizeof(values[0]));
}
#endif
static void heap_failure(uint64_t kind,size_t size,size_t count,int error,uintptr_t caller)
{
    static const char *const names[]={"n","kind","size","count","errno","caller"};
    if(pw_native_log_fd<0 || !pw_native_raw_syscall ||
       __atomic_load_n(&allocation_failures,__ATOMIC_RELAXED)>=16) return;
    unsigned sequence=__atomic_add_fetch(&allocation_failures,1,__ATOMIC_RELAXED);
    if(sequence>16)return;
    const uint64_t values[]={sequence,kind,size,count,(unsigned)error,caller};
    heap_line("PWHEAP allocation_failed v=1",names,values,sizeof(values)/sizeof(values[0]));
}

static void heap_enter(unsigned kind, uintptr_t caller, size_t requested)
{
    uintptr_t self = (uintptr_t)scePthreadSelf();
    uintptr_t expected;
#ifdef PW_HK_IRP_TRACE
    unsigned spins = 0;
#else
    (void)kind; (void)caller; (void)requested;
#endif

    /* Allocation-family functions may call each other through wrapped symbols.
     * Owner identity comes from libkernel, independently of Wine's GS/TEB.
     * scePthreadSelf returns the current kernel thread's non-null handle. */
    if (__atomic_load_n(&owner, __ATOMIC_ACQUIRE) == self)
    {
        ++depth;
        ++nested;
        ++operations;
        return;
    }
    for (;;)
    {
        expected = 0;
        if (__atomic_compare_exchange_n(&owner, &expected, self, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
        __atomic_add_fetch(&waits, 1, __ATOMIC_RELAXED);
#ifdef PW_HK_IRP_TRACE
        /* Raw bounded records only; never allocate or use stdio while waiting.
         * Metadata is sampled, so include owner/epoch twice to detect turnover. */
        if (++spins == 65536) {
            spins = 0;
            if (pw_native_log_fd >= 0 && pw_native_raw_syscall &&
                __atomic_load_n(&heap_wait_reports, __ATOMIC_RELAXED) < 16) {
                unsigned n = __atomic_add_fetch(&heap_wait_reports, 1, __ATOMIC_RELAXED);
                if (n <= 16) {
                    static const char *const names[]={"n","waiter","owner","epoch","kind","caller","wait_kind","wait_caller","owner2","epoch2","path","size","tid","alloc_waits","alloc_addr","alloc_lock","alloc_word","alloc_tid"};
                    const uint64_t values[]={n,self,__atomic_load_n(&owner,__ATOMIC_ACQUIRE),
                        __atomic_load_n(&heap_owner_epoch,__ATOMIC_RELAXED),
                        __atomic_load_n(&heap_owner_kind,__ATOMIC_RELAXED),
                        __atomic_load_n(&heap_owner_caller,__ATOMIC_RELAXED),kind,caller,
                        __atomic_load_n(&owner,__ATOMIC_ACQUIRE),
                        __atomic_load_n(&heap_owner_epoch,__ATOMIC_RELAXED),
                        __atomic_load_n(&heap_owner_path,__ATOMIC_RELAXED),
                        __atomic_load_n(&heap_owner_size,__ATOMIC_RELAXED),
                        (unsigned)__atomic_load_n(&heap_owner_tid,__ATOMIC_RELAXED),
                        __atomic_load_n(&heap_allocator_waits,__ATOMIC_RELAXED),
                        __atomic_load_n(&heap_allocator_wait_addr,__ATOMIC_RELAXED),
                        __atomic_load_n(&heap_allocator_wait_lock,__ATOMIC_RELAXED),
                        __atomic_load_n(&heap_allocator_wait_word,__ATOMIC_RELAXED),
                        __atomic_load_n(&heap_allocator_wait_tid,__ATOMIC_RELAXED)};
                    heap_line("PWHEAP lock_wait v=1",names,values,sizeof(values)/sizeof(values[0]));
                    if(n<=3) heap_owner_pc_request();
                }
            }
        }
#endif
        sceKernelUsleep(1);
    }
#ifdef PW_HK_IRP_TRACE
    __atomic_store_n(&heap_owner_caller,caller,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_owner_kind,kind,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_owner_size,requested,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_owner_tid,pthread_getthreadid_np(),__ATOMIC_RELAXED);
    __atomic_store_n(&heap_allocator_wait_addr,0,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_allocator_wait_lock,0,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_allocator_wait_word,0,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_allocator_wait_tid,0,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_allocator_waits,0,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_owner_path,1,__ATOMIC_RELAXED);
    __atomic_add_fetch(&heap_owner_epoch,1,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_owner_pc_sequence,0,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_owner_pc_target,0,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_owner_pc_requests,0,__ATOMIC_RELAXED);
#endif
    depth = 1;
    ++operations;
}

static void heap_leave(void)
{
    if (--depth) return;
    __atomic_store_n(&owner, 0, __ATOMIC_RELEASE);
}

#define HEAP_RETURN(type, expression, failure, kind, size, count, block) do { \
    int heap_errno = errno; \
    heap_enter(kind,(uintptr_t)__builtin_return_address(0),size); \
    errno = heap_errno; \
    type result = (expression); \
    heap_errno = errno; \
    heap_leave(); \
    if (failure) heap_failure(kind,size,count,heap_errno,(uintptr_t)__builtin_return_address(0)); \
    (void)(block); \
    errno = heap_errno; \
    return result; \
} while (0)

/* kind: 1 malloc, 2 calloc, 3 realloc, 4 memalign, 5 __memalign,
 *       6 aligned_alloc, 7 posix_memalign. count is never multiplied here. */
void *__wrap_malloc(size_t size) { HEAP_RETURN(void *, __real_malloc(size),!result&&size,1,size,1,result); }
void *__wrap_calloc(size_t count, size_t size) { HEAP_RETURN(void *, __real_calloc(count, size),!result&&size&&count,2,size,count,result); }
void *__wrap_realloc(void *ptr, size_t size) { HEAP_RETURN(void *, __real_realloc(ptr, size),!result&&size,3,size,1,result); }
void *__wrap_memalign(size_t alignment, size_t size) { HEAP_RETURN(void *, __real_memalign(alignment, size),!result&&size,4,size,alignment,result); }
void *__wrap___memalign(size_t alignment, size_t size) { HEAP_RETURN(void *, __real___memalign(alignment, size),!result&&size,5,size,alignment,result); }
void *__wrap_aligned_alloc(size_t alignment, size_t size) { HEAP_RETURN(void *, __real_aligned_alloc(alignment, size),!result&&size,6,size,alignment,result); }
int __wrap_posix_memalign(void **ptr, size_t alignment, size_t size)
{
    HEAP_RETURN(int, __real_posix_memalign(ptr, alignment, size),result==ENOMEM,7,size,alignment,result?NULL:*ptr);
}

/* W303 HK follow-up: musl's SDK __wait is a one-instruction return. Its small-bin
 * lock retry loop can therefore spin without yielding. Keep the real call and
 * sample the lock operands only in the diagnostic build. The outer heap owner
 * and path identify whether the stuck allocation reached this wait point; these
 * fields are read later by a blocked allocator thread using raw logging. */
#ifdef PW_HEAP_WAIT_TRACE
extern void __real___wait(volatile int *, volatile int *, int, int);
void __wrap___wait(volatile int *lock, volatile int *waiters, int value, int priv)
{
#ifdef PW_HK_IRP_TRACE
    heap_path(30);
    __atomic_store_n(&heap_allocator_wait_addr,(uintptr_t)lock,__ATOMIC_RELAXED);
    __atomic_store_n(&heap_allocator_wait_lock,(unsigned)__atomic_load_n(lock,__ATOMIC_RELAXED),__ATOMIC_RELAXED);
    __atomic_store_n(&heap_allocator_wait_word,(unsigned)__atomic_load_n(waiters,__ATOMIC_RELAXED),__ATOMIC_RELAXED);
    __atomic_store_n(&heap_allocator_wait_tid,(unsigned)pthread_getthreadid_np(),__ATOMIC_RELAXED);
    __atomic_add_fetch(&heap_allocator_waits,1,__ATOMIC_RELAXED);
#endif
    __real___wait(lock,waiters,value,priv);
#ifdef PW_HK_IRP_TRACE
    heap_path(31);
#endif
}
#endif

void __wrap_free(void *ptr)
{
    int heap_errno = errno;
#ifdef PW_HK_IRP_TRACE
    int trace_stage = pw_irp_heap_trace(111) ? 112 : pw_irp_heap_trace(130) ? 131 : 0;
    if (trace_stage) __atomic_store_n(&pw_irp_stage, trace_stage, __ATOMIC_RELAXED);
#endif
    heap_enter(8,(uintptr_t)__builtin_return_address(0),0);
#ifdef PW_HK_IRP_TRACE
    if (trace_stage) __atomic_store_n(&pw_irp_stage, trace_stage + 1, __ATOMIC_RELAXED);
#endif
    errno = heap_errno;
    __real_free(ptr);
#ifdef PW_HK_IRP_TRACE
    if (trace_stage) __atomic_store_n(&pw_irp_stage, trace_stage + 2, __ATOMIC_RELAXED);
#endif
    heap_errno = errno;
    heap_leave();
#ifdef PW_HK_IRP_TRACE
    if (trace_stage) __atomic_store_n(&pw_irp_stage, trace_stage + 3, __ATOMIC_RELAXED);
#endif
    errno = heap_errno;
}

/* Alice 04.91 (W303 run-0243 of 20261126T160943Z): Mesa's shader compiler asked for 140 and 160 KiB
 * (rzalloc_array_size, operator new), malloc failed with errno EINVAL, libc++ threw bad_alloc and the
 * title ended. musl serves those sizes with an anonymous mmap (and grows its heap with one); the title
 * has ~390 MB of flexible memory, and when that pool is empty the kernel refuses the map with EINVAL,
 * not ENOMEM (docs/SEAMONKEY_FLEXIBLE_MEMORY.md). Wine's views stop using the pool below 64 MiB (flexible
 * reserve), but the native heap had nothing else. musl's own mmap and munmap (malloc.lo and
 * expand_heap.lo reference __mmap and __munmap) are wrapped in the title's link
 * (tools/build-wine-hardware.py): an anonymous map that the flexible pool refuses takes direct memory
 * (~4.6 GB) instead, zeroed as anonymous memory is, and its munmap gives the direct memory back. musl's
 * chunk headers are its own as before; its mremap never succeeds here, so realloc copies. If direct
 * memory fails too, the map fails as before and PWHEAP allocation_failed still says so. */
extern void *__real___mmap(void *, size_t, int, int, int, long);
extern int __real___munmap(void *, size_t);
extern int sceKernelAllocateDirectMemory(long, long, size_t, size_t, int, long *);
extern int sceKernelMapDirectMemory(void **, size_t, int, int, long, size_t);
extern int sceKernelReleaseDirectMemory(long, size_t);
extern size_t sceKernelGetDirectMemorySize(void);
#define HEAP_DIRECT_PAGE 0x4000u   /* the kernel's page */
#define HEAP_DIRECT_MAX 4096u
#define HEAP_MAP_ANONYMOUS 0x1000  /* FreeBSD MAP_ANON, as the SDK passes it */
static struct heap_direct { uintptr_t base; size_t size; long offset; } heap_directs[HEAP_DIRECT_MAX];
static unsigned heap_direct_count, heap_direct_lines;
static int heap_direct_lock;
static uint64_t heap_direct_bytes;
static void heap_direct_enter(void)
{
    while (__atomic_exchange_n(&heap_direct_lock, 1, __ATOMIC_ACQUIRE)) sceKernelUsleep(1);
}
static void heap_direct_leave(void)
{
    __atomic_store_n(&heap_direct_lock, 0, __ATOMIC_RELEASE);
}
static void heap_direct_line(size_t size, int error, int rc, uintptr_t ptr, uint64_t total, unsigned count)
{
    static const char *const names[]={"n","size","errno","rc","ptr","total","blocks"};
    if (pw_native_log_fd < 0 || !pw_native_raw_syscall ||
        __atomic_load_n(&heap_direct_lines, __ATOMIC_RELAXED) >= 16) return;
    unsigned sequence = __atomic_add_fetch(&heap_direct_lines, 1, __ATOMIC_RELAXED);
    if (sequence > 16) return;
    const uint64_t values[]={sequence,size,(unsigned)error,(uint32_t)rc,ptr,total,count};
    heap_line("PWHEAP direct v=1", names, values, sizeof(values)/sizeof(values[0]));
}
void *__wrap___mmap(void *addr, size_t len, int prot, int flags, int fd, long off)
{
#ifdef PW_HK_IRP_TRACE
    heap_path(10);
#endif
    void *result = __real___mmap(addr, len, prot, flags, fd, off);
#ifdef PW_HK_IRP_TRACE
    heap_path(11);
#endif
    int error = errno;
    size_t size = (len + HEAP_DIRECT_PAGE - 1) & ~(size_t)(HEAP_DIRECT_PAGE - 1);
    long offset = 0;
    void *at = NULL;
    int rc;

    if (result != (void *)-1 || addr || fd != -1 || !(flags & HEAP_MAP_ANONYMOUS) ||
        (error != EINVAL && error != ENOMEM) || !len || size < len) return result;
#ifdef PW_HK_IRP_TRACE
    heap_path(12);
#endif
    heap_direct_enter();
#ifdef PW_HK_IRP_TRACE
    heap_path(13);
#endif
    if (heap_direct_count == HEAP_DIRECT_MAX) rc = -1;
    else if (!(rc = sceKernelAllocateDirectMemory(0, (long)sceKernelGetDirectMemorySize(), size, HEAP_DIRECT_PAGE,
                                                  0 /* WB_ONION */, &offset)))
    {
#ifdef PW_HK_IRP_TRACE
        heap_path(16);
#endif
        rc = sceKernelMapDirectMemory(&at, size, prot, 0, offset, HEAP_DIRECT_PAGE);
        if (rc) sceKernelReleaseDirectMemory(offset, size);
    }
    if (!rc)
    {
        heap_directs[heap_direct_count++] = (struct heap_direct){(uintptr_t)at, size, offset};
        heap_direct_bytes += size;
    }
    uint64_t total = heap_direct_bytes;
    unsigned count = heap_direct_count;
    heap_direct_leave();
    heap_direct_line(size, error, rc, rc ? 0 : (uintptr_t)at, total, count);
    if (rc)
    {
        errno = error;
        return result;
    }
#ifdef PW_HK_IRP_TRACE
    heap_path(14);
#endif
    memset(at, 0, size);  /* an anonymous map is zeroed; musl's calloc relies on it */
#ifdef PW_HK_IRP_TRACE
    heap_path(15);
#endif
    errno = error;
    return at;
}
int __wrap___munmap(void *addr, size_t len)
{
#ifdef PW_HK_IRP_TRACE
    heap_path(20);
#endif
    struct heap_direct found = {0, 0, 0};

    if (__atomic_load_n(&heap_direct_count, __ATOMIC_RELAXED))
    {
#ifdef PW_HK_IRP_TRACE
        heap_path(21);
#endif
        heap_direct_enter();
#ifdef PW_HK_IRP_TRACE
        heap_path(22);
#endif
        for (unsigned i = 0; i < heap_direct_count; i++)
            if (heap_directs[i].base == (uintptr_t)addr)
            {
                found = heap_directs[i];
                heap_directs[i] = heap_directs[--heap_direct_count];
                heap_direct_bytes -= found.size;
                break;
            }
        heap_direct_leave();
    }
#ifdef PW_HK_IRP_TRACE
    heap_path(23);
#endif
    if (!found.base) return __real___munmap(addr, len);
    int result = __real___munmap(addr, found.size);
    sceKernelReleaseDirectMemory(found.offset, found.size);
    return result;
}

void pw_native_heap_report(void)
{
    unsigned long long calls, recursion, contention;
    int heap_errno = errno;
#ifdef PW_HK_IRP_TRACE
    heap_owner_pc_setup();
#endif
    heap_enter(9,(uintptr_t)__builtin_return_address(0),0);
    calls = operations;
    recursion = nested;
    contention = __atomic_load_n(&waits, __ATOMIC_RELAXED);
    heap_leave();
    fprintf(stderr, "PWHEAP serialized_sdk_allocator entries=8 operations=%llu nested=%llu waits=%llu\n",
            calls, recursion, contention);
    errno = heap_errno;
}
