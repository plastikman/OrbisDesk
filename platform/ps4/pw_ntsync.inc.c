/* SPDX-License-Identifier: LGPL-2.1-or-later
 * OrbisDesk in-process synchronization device: user-space implementation of the requests in pw_ntsync.h.
 * Included once, by the PS4 dlls/ntdll/unix/sync.c (tools/wine_inproc_sync.py): the title's server calls it from
 * there, and the separate-process PRX, which has ntdll but no server, still links. The host test
 * tests/test_inproc_sync_host.py includes it directly.
 *
 * Semantics follow Wine's use of the ntsync driver: auto/manual events with pulse, semaphores with a maximum,
 * recursive mutexes owned by a thread id that can be abandoned (EOWNERDEAD once), wait-any returning the lowest
 * acquirable index, wait-all taking every object at once, and an alert event that ends either kind of wait with
 * index == count. One process-wide recursive lock guards every object and wait list; whoever makes an object
 * acquirable hands it to the queued waiters in order (under the lock) before waking them, so a wake never loses or
 * duplicates a grant. A waiting thread sleeps on its own kernel parker with the lock released (an event flag on the
 * console, the primitive Wine's thread alerts already use there), so a signal handler that runs during the wait
 * (SuspendThread) holds no lock the server needs.
 *
 * Server-side waits (other processes on the same wineserver, or a wait that mixes object types the device does not
 * cover) register on an object with pw_ntsync_server_watch. While any is registered the client entry refuses changes
 * with ENOSYS, Wine sends them through the server, and the server wakes its own waiters after the change. */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef __ORBIS__
#include <orbis/libkernel.h>
#endif
#include "pw_ntsync.h"

#define PW_MAX_WAIT 65   /* 64 objects and the alert */

/* ---- per-thread parker: woken with no user-space lock held on either side ---- */
#ifdef __ORBIS__
#include <orbis/_types/errors.h>
typedef OrbisKernelEventFlag pw_parker;
static int pw_parker_create( pw_parker *parker )
{
    /* as Wine's thread alerts (pw_wine_thread_alert.inc.c): bit 1, consumed by the wait */
    return sceKernelCreateEventFlag( parker, "pw-ntsync", 0x21, 0, NULL ) ? -1 : 0;
}
static void pw_parker_delete( pw_parker parker ) { sceKernelDeleteEventFlag( parker ); }
static void pw_unpark( pw_parker parker ) { if (parker) sceKernelSetEventFlag( parker, 1 ); }
static int pw_park( pw_parker parker, long long timeout_ns )
{
    OrbisKernelUseconds us = 0;
    if (timeout_ns >= 0)
    {
        unsigned long long value = ((unsigned long long)timeout_ns + 999) / 1000;
        us = value > 0xffffffffull ? 0xffffffffu : (OrbisKernelUseconds)value;
    }
    return sceKernelWaitEventFlag( parker, 1, 0x22, NULL, timeout_ns >= 0 ? &us : NULL );  /* EINTR, timeout: recheck */
}
#else
#include <semaphore.h>
typedef sem_t *pw_parker;
static int pw_parker_create( pw_parker *parker )
{
    if (!(*parker = malloc( sizeof(sem_t) ))) return -1;
    if (!sem_init( *parker, 0, 0 )) return 0;
    free( *parker );
    return -1;
}
static void pw_parker_delete( pw_parker parker ) { sem_destroy( parker ); free( parker ); }
static void pw_unpark( pw_parker parker ) { if (parker) sem_post( parker ); }
static int pw_park( pw_parker parker, long long timeout_ns )
{
    struct timespec ts;
    unsigned long long ns;
    if (timeout_ns < 0) return sem_wait( parker ) ? errno : 0;
#if defined(__USE_GNU) && defined(__GLIBC__) && (__GLIBC__ > 2 || __GLIBC_MINOR__ >= 30)
    /* monotonic: a wall-clock step (WSL2 resyncs it) does not stretch the park. Elapsed time, as the console's
     * relative event flag timeout, whatever PW_NTSYNC_CLOCK a test chooses for the deadlines */
    clock_gettime( CLOCK_MONOTONIC, &ts );
    ns = (unsigned long long)ts.tv_nsec + (unsigned long long)timeout_ns;
    ts.tv_sec += (time_t)(ns / 1000000000ull);
    ts.tv_nsec = (long)(ns % 1000000000ull);
    return sem_clockwait( parker, CLOCK_MONOTONIC, &ts ) ? errno : 0;
#endif
    clock_gettime( CLOCK_REALTIME, &ts );
    ns = (unsigned long long)ts.tv_nsec + (unsigned long long)timeout_ns;
    ts.tv_sec += (time_t)(ns / 1000000000ull);
    ts.tv_nsec = (long)(ns % 1000000000ull);
    return sem_timedwait( parker, &ts ) ? errno : 0;
}
#endif

struct pw_wait;
/* per thread: its parker, and the wait it is asleep in (05.17: removed if the thread ends inside it) */
struct pw_thread
{
    pw_parker parker;
    struct pw_wait *wait;   /* under the lock */
};
static pthread_key_t pw_parker_key;
static pthread_once_t pw_parker_once = PTHREAD_ONCE_INIT;
static void pw_parker_free( void *value )
{
    struct pw_thread *self = value;
    pw_parker_delete( self->parker );
    free( self );
}
static void pw_parker_key_init( void ) { pthread_key_create( &pw_parker_key, pw_parker_free ); }
/* the calling thread's record, made on first use and freed when the thread ends; NULL if none can be made */
static struct pw_thread *pw_thread_self( void )
{
    struct pw_thread *self;
    pthread_once( &pw_parker_once, pw_parker_key_init );
    if ((self = pthread_getspecific( pw_parker_key ))) return self;
    if (!(self = calloc( 1, sizeof(*self) ))) return NULL;
    if (pw_parker_create( &self->parker )) { free( self ); return NULL; }
    pthread_setspecific( pw_parker_key, self );
    return self;
}

enum pw_type { PW_FREE, PW_SEM, PW_MUTEX, PW_EVENT };

struct pw_link
{
    struct pw_link *next, *prev;
    struct pw_wait *wait;
};

struct pw_obj
{
    int type;
    unsigned int refs;
    unsigned int server_waiters;
    unsigned int count, max;        /* semaphore */
    unsigned int owner, ownerdead;  /* mutex (count is the recursion count) */
    unsigned int manual, signaled;  /* event */
    struct pw_link waiters;         /* queued pw_wait links, oldest first */
};

struct pw_wait
{
    unsigned int owner, count, nobjs, all, done, result, abandoned;
    /* 05.13 diagnostics: sleeping waits are listed (pw_sleepers) for pw_ntsync_report; parks and park_rc are
     * written by the sleeper without the lock */
    struct pw_wait *sleep_next, *sleep_prev;
    unsigned long long sleep_start, deadline;
    int infinite, park_rc;
    unsigned int parks;
    struct pw_obj *objs[PW_MAX_WAIT];
    int ids[PW_MAX_WAIT];
    struct pw_link links[PW_MAX_WAIT];
    pw_parker parker;
};

static pthread_mutex_t pw_lock;
static pthread_once_t pw_lock_once = PTHREAD_ONCE_INIT;
static struct pw_obj **pw_objs;
static unsigned int pw_nobjs, pw_capacity, pw_live, pw_peak;
static int *pw_free_ids;
static unsigned int pw_nfree, pw_free_capacity;
static struct { unsigned long long creates, waits, fast_waits, sleeps, wakes, timeouts, fallbacks, server_ops;
                unsigned long long exit_waits, exit_grants, exit_unlocks; } pw_stats;
static struct pw_wait pw_sleepers = { .sleep_next = &pw_sleepers, .sleep_prev = &pw_sleepers };
/* 05.17: who holds the lock and how deep (written under it), so a thread that ends inside a request gives it back */
static pthread_t pw_lock_owner;
static unsigned int pw_lock_depth;

static void pw_lock_init( void )
{
    pthread_mutexattr_t attr;
    pthread_mutexattr_init( &attr );
    pthread_mutexattr_settype( &attr, PTHREAD_MUTEX_RECURSIVE );
    pthread_mutex_init( &pw_lock, &attr );
    pthread_mutexattr_destroy( &attr );
}

/* 05.24 (The Lost Forest, W303 05.24 run-0026: "PWSERVER stuck ... req=29 rstage=1d03", the server inside select's
 * handler, the whole title frozen): the server's check_wait takes this lock (tools/wine_inproc_sync.py). A thread
 * that SuspendThread (Mono's GC) stopped while it held the lock waited in its SIGUSR1 handler for the server, and the
 * server waited for the lock. While the lock is held, SIGUSR1 (suspend) and SIGQUIT (end) wait; they arrive at the
 * outermost unlock. The mask before the outermost lock is kept with the owner (written under the lock). */
#include <signal.h>
#ifdef __ORBIS__
extern int pw_wine_pthread_sigmask( int how, const sigset_t *set, sigset_t *old );  /* SDK signal layout */
#define PW_LOCK_SIGMASK pw_wine_pthread_sigmask
#else
#define PW_LOCK_SIGMASK pthread_sigmask
#endif
static sigset_t pw_lock_saved_mask;

void pw_ntsync_lock( void )
{
    sigset_t block, previous;
    int masked;

    sigemptyset( &block );
    sigaddset( &block, SIGUSR1 );
    sigaddset( &block, SIGQUIT );
    masked = !PW_LOCK_SIGMASK( SIG_BLOCK, &block, &previous );
    pthread_once( &pw_lock_once, pw_lock_init );
    pthread_mutex_lock( &pw_lock );
    if (!pw_lock_depth++)
    {
        pw_lock_owner = pthread_self();
        if (masked) pw_lock_saved_mask = previous;
        else PW_LOCK_SIGMASK( SIG_BLOCK, NULL, &pw_lock_saved_mask );   /* nothing to restore but the current mask */
    }
}

void pw_ntsync_unlock( void )
{
    sigset_t restore;
    int outermost = !--pw_lock_depth;

    if (outermost) restore = pw_lock_saved_mask;
    pthread_mutex_unlock( &pw_lock );
    if (outermost) PW_LOCK_SIGMASK( SIG_SETMASK, &restore, NULL );
}

int pw_ntsync_is_id( int fd )
{
    return fd >= PW_NTSYNC_ID_BASE;
}

#ifndef PW_NTSYNC_CONTROL_FILE
#define PW_NTSYNC_CONTROL_FILE "/data/orbisdesk/inproc-sync.txt"
#endif
int pw_ntsync_enabled( void )
{
    static int enabled = -1;
    if (enabled == -1)
    {
        char text[8] = {0};
#ifdef __ORBIS__
        /* the kernel's own calls: Wine's open/close wrappers translate Windows-side paths */
        int fd = sceKernelOpen( PW_NTSYNC_CONTROL_FILE, 0, 0 );
        enabled = 1;
        if (fd >= 0)
        {
            if (sceKernelRead( fd, text, sizeof(text) - 1 ) > 0 && text[0] == '0') enabled = 0;
            sceKernelClose( fd );
        }
#else
        int fd = open( PW_NTSYNC_CONTROL_FILE, O_RDONLY );
        enabled = 1;
        if (fd != -1)
        {
            if (read( fd, text, sizeof(text) - 1 ) > 0 && text[0] == '0') enabled = 0;
            close( fd );
        }
#endif
        fprintf( stderr, "PWSYNC inproc_sync=%s\n", enabled ? "on" : "off (inproc-sync.txt)" );
    }
    return enabled;
}

/* ---- object table (lock held) ---- */

static struct pw_obj *pw_get( int id )
{
    unsigned int index;
    if (id < PW_NTSYNC_ID_BASE) return NULL;
    index = (unsigned int)(id - PW_NTSYNC_ID_BASE);
    if (index >= pw_nobjs || !pw_objs[index] || pw_objs[index]->type == PW_FREE) return NULL;
    return pw_objs[index];
}

static int pw_new( int type )
{
    struct pw_obj *obj;
    unsigned int index;

    if (!(obj = calloc( 1, sizeof(*obj) ))) return -1;
    if (pw_nfree) index = (unsigned int)(pw_free_ids[--pw_nfree] - PW_NTSYNC_ID_BASE);
    else
    {
        if (pw_nobjs == pw_capacity)
        {
            unsigned int capacity = pw_capacity ? pw_capacity * 2 : 1024;
            struct pw_obj **table = realloc( pw_objs, capacity * sizeof(*table) );
            if (!table) { free( obj ); return -1; }
            memset( table + pw_capacity, 0, (capacity - pw_capacity) * sizeof(*table) );
            pw_objs = table;
            pw_capacity = capacity;
        }
        index = pw_nobjs++;
    }
    obj->type = type;
    obj->refs = 1;
    obj->waiters.next = obj->waiters.prev = &obj->waiters;
    pw_objs[index] = obj;
    pw_stats.creates++;
    if (++pw_live > pw_peak) pw_peak = pw_live;
    return PW_NTSYNC_ID_BASE + (int)index;
}

static void pw_unref( int id, struct pw_obj *obj )
{
    if (--obj->refs) return;
    /* a waiter keeps its own reference (pw_wait_objs), so nobody can be queued here */
    if (pw_nfree == pw_free_capacity)
    {
        unsigned int capacity = pw_free_capacity ? pw_free_capacity * 2 : 1024;
        int *ids = realloc( pw_free_ids, capacity * sizeof(*ids) );
        if (!ids) { obj->type = PW_FREE; return; }   /* the slot leaks; the id is never reused */
        pw_free_ids = ids;
        pw_free_capacity = capacity;
    }
    pw_objs[id - PW_NTSYNC_ID_BASE] = NULL;
    pw_free_ids[pw_nfree++] = id;
    pw_live--;
    free( obj );
}

/* ---- acquire / grant (lock held) ---- */

static int pw_acquirable( const struct pw_obj *obj, unsigned int owner )
{
    switch (obj->type)
    {
    case PW_SEM:   return obj->count > 0;
    case PW_MUTEX: return !obj->count || obj->owner == owner;
    case PW_EVENT: return obj->signaled;
    }
    return 0;
}

/* returns 1 when an abandoned mutex was taken */
static int pw_acquire( struct pw_obj *obj, unsigned int owner )
{
    int abandoned = 0;
    switch (obj->type)
    {
    case PW_SEM:   obj->count--; break;
    case PW_MUTEX:
        if (obj->ownerdead) { abandoned = 1; obj->ownerdead = 0; }
        obj->owner = owner;
        obj->count++;
        break;
    case PW_EVENT: if (!obj->manual) obj->signaled = 0; break;
    }
    return abandoned;
}

/* grants the wait if it can be satisfied now; lock held */
static int pw_try_satisfy( struct pw_wait *wait )
{
    unsigned int i;

    if (wait->done) return 1;
    if (!wait->all)
    {
        for (i = 0; i < wait->nobjs; i++)
            if (pw_acquirable( wait->objs[i], wait->owner ))
            {
                wait->abandoned = pw_acquire( wait->objs[i], wait->owner );
                wait->result = i;
                __atomic_store_n( &wait->done, 1, __ATOMIC_RELEASE );
                return 1;
            }
        return 0;
    }
    for (i = 0; i < wait->count; i++)
    {
        unsigned int j;
        if (!pw_acquirable( wait->objs[i], wait->owner )) break;
        /* the same object twice in a wait-all must be acquirable twice */
        for (j = 0; j < i; j++)
            if (wait->objs[j] == wait->objs[i] && wait->objs[i]->type != PW_MUTEX &&
                !(wait->objs[i]->type == PW_EVENT && wait->objs[i]->manual) &&
                !(wait->objs[i]->type == PW_SEM && wait->objs[i]->count > 1)) break;
        if (j < i) break;
    }
    if (i == wait->count)
    {
        wait->abandoned = 0;
        for (i = 0; i < wait->count; i++) wait->abandoned |= pw_acquire( wait->objs[i], wait->owner );
        wait->result = 0;
        __atomic_store_n( &wait->done, 1, __ATOMIC_RELEASE );
        return 1;
    }
    if (wait->nobjs > wait->count && pw_acquirable( wait->objs[wait->count], wait->owner ))  /* the alert */
    {
        pw_acquire( wait->objs[wait->count], wait->owner );
        wait->result = wait->count;
        __atomic_store_n( &wait->done, 1, __ATOMIC_RELEASE );
        return 1;
    }
    return 0;
}

/* an object became acquirable: hand it to its queued waiters, oldest first */
static void pw_wake_obj( struct pw_obj *obj )
{
    struct pw_link *link, *next;
    for (link = obj->waiters.next; link != &obj->waiters; link = next)
    {
        next = link->next;
        if (__atomic_load_n( &link->wait->done, __ATOMIC_RELAXED )) continue;
        if (pw_try_satisfy( link->wait ))
        {
            pw_stats.wakes++;
            pw_unpark( link->wait->parker );
        }
        if (!pw_acquirable( obj, 0 ) && obj->type != PW_MUTEX) break;
    }
}

/* ---- waits ---- */

static unsigned long long pw_now_ns( clockid_t clock )
{
    struct timespec now;
    clock_gettime( clock, &now );
    return (unsigned long long)now.tv_sec * 1000000000ull + (unsigned long long)now.tv_nsec;
}

/* the monotonic deadline of a finite wait */
static unsigned long long pw_deadline( const struct ntsync_wait_args *args )
{
    unsigned long long mono = pw_now_ns( PW_NTSYNC_CLOCK );
    if (args->flags & NTSYNC_WAIT_REALTIME)
    {
        unsigned long long real = pw_now_ns( CLOCK_REALTIME );
        return mono + (args->timeout > real ? args->timeout - real : 0);
    }
    return args->timeout;
}

static int pw_wait_objs( struct ntsync_wait_args *args, int all )
{
    const int *ids = (const int *)(uintptr_t)args->objs;
    struct pw_wait wait;
    struct pw_thread *self;
    unsigned long long deadline = 0;
    unsigned int i;
    int infinite = args->timeout == ~(pw_ntsync_u64)0, ret = 0;

    if (args->count > PW_MAX_WAIT - 1 || (args->count && !ids)) { errno = EINVAL; return -1; }
    memset( &wait, 0, sizeof(wait) );
    wait.owner = args->owner;
    wait.count = args->count;
    wait.all = all;
    self = pw_thread_self();
    if (self) wait.parker = self->parker;
    if (!infinite) deadline = pw_deadline( args );

    pw_ntsync_lock();
    pw_stats.waits++;
    for (i = 0; i < args->count + (args->alert ? 1 : 0); i++)
    {
        struct pw_obj *obj = pw_get( i < args->count ? ids[i] : (int)args->alert );
        if (!obj)
        {
            while (i--) pw_unref( wait.ids[i], wait.objs[i] );
            pw_ntsync_unlock();
            errno = EINVAL;
            return -1;
        }
        obj->refs++;
        wait.objs[i] = obj;
        wait.ids[i] = i < args->count ? ids[i] : (int)args->alert;
    }
    wait.nobjs = i;

    if (pw_try_satisfy( &wait )) pw_stats.fast_waits++;
    else
    {
        for (i = 0; i < wait.nobjs; i++)
        {
            struct pw_link *link = &wait.links[i];
            link->wait = &wait;
            link->prev = wait.objs[i]->waiters.prev;
            link->next = &wait.objs[i]->waiters;
            link->prev->next = link;
            wait.objs[i]->waiters.prev = link;
        }
        pw_stats.sleeps++;
        wait.sleep_start = pw_now_ns( PW_NTSYNC_CLOCK );
        wait.deadline = deadline;
        wait.infinite = infinite;
        wait.sleep_prev = pw_sleepers.sleep_prev;
        wait.sleep_next = &pw_sleepers;
        wait.sleep_prev->sleep_next = &wait;
        pw_sleepers.sleep_prev = &wait;
        if (self) self->wait = &wait;   /* 05.17: pw_ntsync_thread_exit takes it out if the thread ends asleep */
        /* sleep with the lock released: a signal handler that runs here (SuspendThread) holds nothing */
        pw_ntsync_unlock();
        while (!__atomic_load_n( &wait.done, __ATOMIC_ACQUIRE ))
        {
            long long left = -1;
            if (!infinite)
            {
                unsigned long long now = pw_now_ns( PW_NTSYNC_CLOCK );
                if (now >= deadline) break;
                left = (long long)(deadline - now);
                if (left > 1000000000ll) left = 1000000000ll;   /* 05.13: re-check the deadline every second */
            }
            if (self)   /* a stale or early wake loops back to the check */
                __atomic_store_n( &wait.park_rc, pw_park( self->parker, left ), __ATOMIC_RELAXED );
            else usleep( 100 );                     /* no kernel parker: poll */
            __atomic_add_fetch( &wait.parks, 1, __ATOMIC_RELAXED );
        }
        pw_ntsync_lock();   /* a grant made after the deadline still counts: done is read under the lock */
        if (self) self->wait = NULL;
        wait.sleep_prev->sleep_next = wait.sleep_next;
        wait.sleep_next->sleep_prev = wait.sleep_prev;
        for (i = 0; i < wait.nobjs; i++)
        {
            wait.links[i].prev->next = wait.links[i].next;
            wait.links[i].next->prev = wait.links[i].prev;
        }
    }
    if (!wait.done)
    {
        pw_stats.timeouts++;
        errno = ETIMEDOUT;
        ret = -1;
    }
    else
    {
        args->index = wait.result;
        if (wait.abandoned) { errno = EOWNERDEAD; ret = -1; }
    }
    for (i = 0; i < wait.nobjs; i++) pw_unref( wait.ids[i], wait.objs[i] );
    pw_ntsync_unlock();
    return ret;
}

/* ---- requests ---- */

static int pw_ioctl( int id, unsigned long request, void *arg, int client )
{
    struct pw_obj *obj;
    int ret = 0, err = 0;

    if (!pw_ntsync_enabled()) { errno = ENODEV; return -1; }
    if (id == PW_NTSYNC_DEVICE_ID)
    {
        switch (request)
        {
        case NTSYNC_IOC_WAIT_ANY: return pw_wait_objs( arg, 0 );
        case NTSYNC_IOC_WAIT_ALL: return pw_wait_objs( arg, 1 );
        case NTSYNC_IOC_CREATE_SEM:
        {
            const struct ntsync_sem_args *a = arg;
            if (a->count > a->max) { errno = EINVAL; return -1; }
            pw_ntsync_lock();
            if ((ret = pw_new( PW_SEM )) != -1) { obj = pw_get( ret ); obj->count = a->count; obj->max = a->max; }
            pw_ntsync_unlock();
            if (ret == -1) errno = ENOMEM;
            return ret;
        }
        case NTSYNC_IOC_CREATE_MUTEX:
        {
            const struct ntsync_mutex_args *a = arg;
            if (!a->owner != !a->count) { errno = EINVAL; return -1; }
            pw_ntsync_lock();
            if ((ret = pw_new( PW_MUTEX )) != -1) { obj = pw_get( ret ); obj->owner = a->owner; obj->count = a->count; }
            pw_ntsync_unlock();
            if (ret == -1) errno = ENOMEM;
            return ret;
        }
        case NTSYNC_IOC_CREATE_EVENT:
        {
            const struct ntsync_event_args *a = arg;
            pw_ntsync_lock();
            if ((ret = pw_new( PW_EVENT )) != -1) { obj = pw_get( ret ); obj->manual = !!a->manual; obj->signaled = !!a->signaled; }
            pw_ntsync_unlock();
            if (ret == -1) errno = ENOMEM;
            return ret;
        }
        }
        errno = EINVAL;
        return -1;
    }

    pw_ntsync_lock();
    if (!(obj = pw_get( id ))) { pw_ntsync_unlock(); errno = EBADF; return -1; }
    if (client && obj->server_waiters &&
        (request == NTSYNC_IOC_SEM_RELEASE || request == NTSYNC_IOC_MUTEX_UNLOCK || request == NTSYNC_IOC_EVENT_SET ||
         request == NTSYNC_IOC_EVENT_PULSE))
    {
        pw_stats.fallbacks++;
        pw_ntsync_unlock();
        errno = ENOSYS;   /* through the server, which wakes its own waiters */
        return -1;
    }
    if (!client) pw_stats.server_ops++;
    switch (request)
    {
    case NTSYNC_IOC_SEM_RELEASE:
    {
        __u32 *count = arg, prev = obj->count;
        if (obj->type != PW_SEM) { err = EINVAL; break; }
        if (*count > obj->max - obj->count) { err = EOVERFLOW; break; }
        obj->count += *count;
        *count = prev;
        if (obj->count) pw_wake_obj( obj );
        break;
    }
    case NTSYNC_IOC_SEM_READ:
    {
        struct ntsync_sem_args *a = arg;
        if (obj->type != PW_SEM) { err = EINVAL; break; }
        a->count = obj->count;
        a->max = obj->max;
        break;
    }
    case NTSYNC_IOC_MUTEX_UNLOCK:
    {
        struct ntsync_mutex_args *a = arg;
        if (obj->type != PW_MUTEX) { err = EINVAL; break; }
        if (!a->owner) { err = EINVAL; break; }
        if (!obj->count || obj->owner != a->owner) { err = EPERM; break; }
        a->count = obj->count;
        if (!--obj->count)
        {
            obj->owner = 0;
            pw_wake_obj( obj );
        }
        break;
    }
    case NTSYNC_IOC_MUTEX_KILL:
    {
        const __u32 *owner = arg;
        if (obj->type != PW_MUTEX) { err = EINVAL; break; }
        if (!*owner) { err = EINVAL; break; }
        if (obj->owner != *owner || !obj->count) { err = EPERM; break; }
        obj->ownerdead = 1;
        obj->owner = 0;
        obj->count = 0;
        pw_wake_obj( obj );
        break;
    }
    case NTSYNC_IOC_MUTEX_READ:
    {
        struct ntsync_mutex_args *a = arg;
        if (obj->type != PW_MUTEX) { err = EINVAL; break; }
        a->count = obj->count;
        a->owner = obj->owner;
        if (obj->ownerdead) err = EOWNERDEAD;
        break;
    }
    case NTSYNC_IOC_EVENT_SET:
    case NTSYNC_IOC_EVENT_PULSE:
    {
        __u32 *prev = arg;
        if (obj->type != PW_EVENT) { err = EINVAL; break; }
        if (prev) *prev = obj->signaled;
        obj->signaled = 1;
        pw_wake_obj( obj );
        if (request == NTSYNC_IOC_EVENT_PULSE) obj->signaled = 0;
        break;
    }
    case NTSYNC_IOC_EVENT_RESET:
    {
        __u32 *prev = arg;
        if (obj->type != PW_EVENT) { err = EINVAL; break; }
        if (prev) *prev = obj->signaled;
        obj->signaled = 0;
        break;
    }
    case NTSYNC_IOC_EVENT_READ:
    {
        struct ntsync_event_args *a = arg;
        if (obj->type != PW_EVENT) { err = EINVAL; break; }
        a->manual = obj->manual;
        a->signaled = obj->signaled;
        break;
    }
    default:
        err = EINVAL;
        break;
    }
    pw_ntsync_unlock();
    if (err) { errno = err; return -1; }
    return ret;
}

int pw_ntsync_ioctl_client( int id, unsigned long request, void *arg ) { return pw_ioctl( id, request, arg, 1 ); }
int pw_ntsync_ioctl_server( int id, unsigned long request, void *arg ) { return pw_ioctl( id, request, arg, 0 ); }

int pw_ntsync_close( int id )
{
    struct pw_obj *obj;
    if (id == PW_NTSYNC_DEVICE_ID) return 0;
    pw_ntsync_lock();
    if (!(obj = pw_get( id ))) { pw_ntsync_unlock(); errno = EBADF; return -1; }
    pw_unref( id, obj );
    pw_ntsync_unlock();
    return 0;
}

int pw_ntsync_dup( int id )
{
    struct pw_obj *obj;
    if (id == PW_NTSYNC_DEVICE_ID) return id;
    pw_ntsync_lock();
    if (!(obj = pw_get( id ))) { pw_ntsync_unlock(); errno = EBADF; return -1; }
    obj->refs++;
    pw_ntsync_unlock();
    return id;
}

/* ---- server-side waits (lock held by the caller, recursive) ---- */

void pw_ntsync_server_watch( int id, int delta )
{
    struct pw_obj *obj;
    pw_ntsync_lock();
    if ((obj = pw_get( id ))) obj->server_waiters += delta;
    pw_ntsync_unlock();
}

int pw_ntsync_server_signaled( int id, unsigned int owner )
{
    struct pw_obj *obj;
    int ret;
    pw_ntsync_lock();
    ret = (obj = pw_get( id )) && pw_acquirable( obj, owner );
    pw_ntsync_unlock();
    return ret;
}

int pw_ntsync_server_satisfy( int id, unsigned int owner )
{
    struct pw_obj *obj;
    int ret = 0;
    pw_ntsync_lock();
    if ((obj = pw_get( id )) && pw_acquirable( obj, owner )) ret = pw_acquire( obj, owner );
    pw_ntsync_unlock();
    return ret;
}

/* ---- id hand-off from the server to the requesting thread ---- */

#define PW_MAILBOX 4096
static struct { unsigned int tid; int id; } pw_mailbox[PW_MAILBOX];

void pw_ntsync_mailbox_put( unsigned int tid, int id )
{
    unsigned int slot = (tid >> 2) % PW_MAILBOX;
    __atomic_store_n( &pw_mailbox[slot].id, id, __ATOMIC_RELAXED );
    __atomic_store_n( &pw_mailbox[slot].tid, tid, __ATOMIC_RELEASE );
}

int pw_ntsync_mailbox_take( unsigned int tid )
{
    unsigned int slot = (tid >> 2) % PW_MAILBOX;
    if (__atomic_load_n( &pw_mailbox[slot].tid, __ATOMIC_ACQUIRE ) != tid) { errno = ENOENT; return -1; }
    __atomic_store_n( &pw_mailbox[slot].tid, 0, __ATOMIC_RELAXED );
    return __atomic_load_n( &pw_mailbox[slot].id, __ATOMIC_RELAXED );
}

/* ---- 05.17: a thread that ends inside a request (VF3/GTA IV run-0102) ----
 * Wine ends a thread from a signal handler (SIGQUIT from NtTerminateThread or a guest's exit: quit_handler,
 * abort_thread, pthread_exit_wrapper), also while it sleeps here or holds the lock. Its pw_wait lives on its stack:
 * left in the object and sleeper lists, a later grant went to a dead thread (lost for the live ones) and the lists
 * pointed into a freed stack. The kernel driver takes a waiter out when its ioctl is interrupted. */

/* undo what a grant took from obj for this wait (the thread never returned with it) */
static void pw_unacquire( struct pw_obj *obj, const struct pw_wait *wait )
{
    switch (obj->type)
    {
    case PW_SEM:   if (obj->count < obj->max) obj->count++; break;
    case PW_EVENT: if (!obj->manual) obj->signaled = 1; break;
    case PW_MUTEX:
        if (obj->owner == wait->owner && obj->count && !--obj->count)
        {
            obj->owner = 0;
            if (wait->abandoned) obj->ownerdead = 1;
        }
        break;
    }
    pw_wake_obj( obj );
}

void pw_ntsync_thread_exit( unsigned int tid )
{
    struct pw_thread *self;
    struct pw_wait *wait;
    unsigned int i;

    pw_ntsync_lock();
    /* ended inside a request: give back the levels it held, keep the one just taken */
    if (pw_lock_depth > 1 && pthread_equal( pw_lock_owner, pthread_self() ))
    {
        pw_stats.exit_unlocks += pw_lock_depth - 1;
        while (pw_lock_depth > 1)
        {
            pw_lock_depth--;
            pthread_mutex_unlock( &pw_lock );
        }
    }
    pthread_once( &pw_parker_once, pw_parker_key_init );
    if ((self = pthread_getspecific( pw_parker_key )) && (wait = self->wait))
    {
        self->wait = NULL;
        pw_stats.exit_waits++;
        wait->sleep_prev->sleep_next = wait->sleep_next;
        wait->sleep_next->sleep_prev = wait->sleep_prev;
        for (i = 0; i < wait->nobjs; i++)
        {
            wait->links[i].prev->next = wait->links[i].next;
            wait->links[i].next->prev = wait->links[i].prev;
        }
        if (wait->done)   /* granted, never returned: the next waiter gets it */
        {
            pw_stats.exit_grants++;
            if (wait->all && wait->result < wait->count)
                for (i = 0; i < wait->count; i++) pw_unacquire( wait->objs[i], wait );
            else if (wait->result < wait->nobjs) pw_unacquire( wait->objs[wait->result], wait );
        }
        for (i = 0; i < wait->nobjs; i++) pw_unref( wait->ids[i], wait->objs[i] );
    }
    pw_ntsync_unlock();
    pw_ntsync_stage( tid, PW_STAGE_NONE, 0, 0 );
}

/* 05.13: finite waits asleep for 5 s or more, and any wait still asleep 1 s past its deadline (lock held) */
static void pw_report_sleepers( void )
{
    unsigned long long now = pw_now_ns( PW_NTSYNC_CLOCK );
    unsigned int lines = 0, i;
    struct pw_wait *w;
    for (w = pw_sleepers.sleep_next; w != &pw_sleepers && lines < 8; w = w->sleep_next)
    {
        int overdue = !w->infinite && now > w->deadline + 1000000000ull;
        char objs[160];
        size_t len = 0;
        if (w->infinite || now - w->sleep_start < 5000000000ull) continue;
        objs[0] = 0;
        for (i = 0; i < w->nobjs && len + 32 < sizeof(objs); i++)
        {
            const struct pw_obj *o = w->objs[i];
            len += snprintf( objs + len, sizeof(objs) - len, "%s%s:%x:%u", i ? "," : "",
                             i == w->count ? "alert" : o->type == PW_EVENT ? "event" : o->type == PW_SEM ? "sem" :
                             o->type == PW_MUTEX ? "mutex" : "free", (unsigned int)w->ids[i],
                             o->type == PW_EVENT ? o->signaled : o->type == PW_SEM ? o->count : o->owner );
        }
        fprintf( stderr, "PWSYNC %s tid=%04x asleep_ms=%llu %s_ms=%llu parks=%u park_rc=%#x done=%u all=%u objs=%s\n",
                 overdue ? "overdue" : "long_wait", w->owner, (now - w->sleep_start) / 1000000,
                 overdue ? "past_deadline" : "left", overdue ? (now - w->deadline) / 1000000 :
                 (w->deadline > now ? (w->deadline - now) / 1000000 : 0),
                 __atomic_load_n( &w->parks, __ATOMIC_RELAXED ), (unsigned int)__atomic_load_n( &w->park_rc, __ATOMIC_RELAXED ),
                 __atomic_load_n( &w->done, __ATOMIC_RELAXED ), w->all, objs );
        lines++;
    }
}

/* 05.15 (VF3 run-0089: a 30 s wait never returned and was not asleep in pw_wait_objs): per-thread stage of
 * ntdll's in-process path, keyed like the mailbox; seq changes at every stage change */
#define PW_STAGES 4096
static struct { unsigned int tid, handle, seq; int stage; long long timeout; } pw_stages[PW_STAGES];
static struct { unsigned int seq, reports; int stage; } pw_stage_seen[PW_STAGES];   /* at the last report, under the lock */

void pw_ntsync_stage( unsigned int tid, int stage, unsigned int handle, long long timeout )
{
    unsigned int slot = (tid >> 2) % PW_STAGES;
    __atomic_store_n( &pw_stages[slot].tid, tid, __ATOMIC_RELAXED );
    __atomic_store_n( &pw_stages[slot].handle, handle, __ATOMIC_RELAXED );
    __atomic_store_n( &pw_stages[slot].timeout, timeout, __ATOMIC_RELAXED );
    __atomic_store_n( &pw_stages[slot].stage, stage, __ATOMIC_RELAXED );
    __atomic_add_fetch( &pw_stages[slot].seq, 1, __ATOMIC_RELEASE );
}

/* Threads in the same stage since the previous report (reports come every ~5 s; lock held). A lookup should take
 * microseconds, so one unchanged report lists it; a wait with a relative timeout is listed once the unchanged
 * reports, counted as 5 s each, exceed that timeout (infinite and absolute waits are not listed: idle threads sit
 * in them). */
static void pw_report_stages( void )
{
    static const char * const names[] = { "none", "lookup", "device_wait", "server_wait" };
    unsigned int slot, lines = 0;
    for (slot = 0; slot < PW_STAGES; slot++)
    {
        unsigned int seq = __atomic_load_n( &pw_stages[slot].seq, __ATOMIC_ACQUIRE );
        int stage = __atomic_load_n( &pw_stages[slot].stage, __ATOMIC_RELAXED );
        long long timeout = __atomic_load_n( &pw_stages[slot].timeout, __ATOMIC_RELAXED );
        unsigned long long stuck_ms;
        int show;

        if (!seq || stage <= PW_STAGE_NONE || stage > PW_STAGE_SERVER_WAIT || seq != pw_stage_seen[slot].seq ||
            stage != pw_stage_seen[slot].stage)
        {
            pw_stage_seen[slot].seq = seq;
            pw_stage_seen[slot].stage = stage;
            pw_stage_seen[slot].reports = 0;
            continue;
        }
        stuck_ms = 5000ull * ++pw_stage_seen[slot].reports;   /* about: one report interval per unchanged report */
        if (stage == PW_STAGE_LOOKUP) show = 1;
        else show = timeout <= 0 && (unsigned long long)(-timeout / 10000) < stuck_ms;
        if (show && lines++ < 8)
            fprintf( stderr, "PWSYNC stuck tid=%04x stage=%s handle=%04x timeout_ms=%lld for_ms>=%llu\n",
                     __atomic_load_n( &pw_stages[slot].tid, __ATOMIC_RELAXED ), names[stage],
                     __atomic_load_n( &pw_stages[slot].handle, __ATOMIC_RELAXED ),
                     timeout == 0x7fffffffffffffffll ? -1ll : timeout <= 0 ? -timeout / 10000 : -2ll, stuck_ms );
    }
}

void pw_ntsync_report( void )
{
    pw_ntsync_lock();
    fprintf( stderr, "PWSYNC objects live=%u peak=%u creates=%llu waits=%llu fast=%llu sleeps=%llu wakes=%llu "
             "timeouts=%llu fallbacks=%llu server_ops=%llu exit_waits=%llu exit_grants=%llu exit_unlocks=%llu\n",
             pw_live, pw_peak, pw_stats.creates, pw_stats.waits, pw_stats.fast_waits, pw_stats.sleeps, pw_stats.wakes,
             pw_stats.timeouts, pw_stats.fallbacks, pw_stats.server_ops, pw_stats.exit_waits, pw_stats.exit_grants,
             pw_stats.exit_unlocks );
    pw_report_sleepers();
    pw_report_stages();
    pw_ntsync_unlock();
}
