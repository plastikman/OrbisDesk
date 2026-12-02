/* SPDX-License-Identifier: LGPL-2.1-or-later
 * OrbisDesk in-process synchronization device (tools/wine_inproc_sync.py, docs/INPROC_SYNC.md).
 *
 * Wine's in-process synchronization (dlls/ntdll/unix/sync.c, server/inproc_sync.c) talks to the Linux ntsync
 * driver through descriptors and ioctls. The console has no such driver, but the wineserver runs in the title's own
 * process, so the objects can live in that process's memory: this header gives Wine the request and argument
 * layouts it uses, and pw_ntsync.inc.c implements them in user space. Object "descriptors" are ids at and above
 * PW_NTSYNC_ID_BASE; they are never kernel descriptors, cost no descriptor slot and are closed with
 * pw_ntsync_close. Only the requests and fields Wine uses exist here; the numbering is this file's own. */
#ifndef PW_NTSYNC_H
#define PW_NTSYNC_H

#include <stdint.h>

typedef uint32_t pw_ntsync_u32;
typedef uint64_t pw_ntsync_u64;
#ifndef __u32
#define __u32 pw_ntsync_u32
#define __u64 pw_ntsync_u64
#endif

struct ntsync_sem_args   { __u32 count; __u32 max; };
struct ntsync_mutex_args { __u32 owner; __u32 count; };
struct ntsync_event_args { __u32 manual; __u32 signaled; };

#define NTSYNC_WAIT_REALTIME 0x1

/* 05.16 (VF3 run-0098: a 30 s wait never timed out): the clock of the absolute timeouts and of their deadlines.
 * The SDK carries Linux clock numbers and the console's kernel reads them as FreeBSD's (W048, pw_wine_posix.h):
 * CLOCK_MONOTONIC (1) is FreeBSD's CLOCK_VIRTUAL, the process's CPU time, so a 30 s deadline came only after 30 s
 * of CPU, never in a process that waits. CLOCK_MONOTONIC_RAW (4) is FreeBSD's CLOCK_MONOTONIC. A host test can
 * define it to another clock. */
#ifndef PW_NTSYNC_CLOCK
# ifdef __ORBIS__
#  define PW_NTSYNC_CLOCK 4
# else
#  define PW_NTSYNC_CLOCK CLOCK_MONOTONIC
# endif
#endif

struct ntsync_wait_args
{
    __u64 timeout;   /* absolute, ns; PW_NTSYNC_CLOCK unless NTSYNC_WAIT_REALTIME; ~0 waits for good */
    __u64 objs;      /* pointer to count ids */
    __u32 count;
    __u32 index;     /* out: the satisfying object; count means the alert */
    __u32 flags;
    __u32 owner;     /* waiting thread id, for mutexes */
    __u32 alert;     /* id of the alert event, 0 for none */
    __u32 pad;
};

/* requests on the device id */
#define NTSYNC_IOC_CREATE_SEM     0x5001
#define NTSYNC_IOC_CREATE_MUTEX   0x5002
#define NTSYNC_IOC_CREATE_EVENT   0x5003
#define NTSYNC_IOC_WAIT_ANY       0x5004
#define NTSYNC_IOC_WAIT_ALL       0x5005
/* requests on an object id */
#define NTSYNC_IOC_SEM_RELEASE    0x5101
#define NTSYNC_IOC_SEM_READ       0x5102
#define NTSYNC_IOC_MUTEX_UNLOCK   0x5201
#define NTSYNC_IOC_MUTEX_KILL     0x5202
#define NTSYNC_IOC_MUTEX_READ     0x5203
#define NTSYNC_IOC_EVENT_SET      0x5301
#define NTSYNC_IOC_EVENT_RESET    0x5302
#define NTSYNC_IOC_EVENT_PULSE    0x5303
#define NTSYNC_IOC_EVENT_READ     0x5304

#define PW_NTSYNC_ID_BASE   0x40000000
#define PW_NTSYNC_DEVICE_ID 0x3fffff00

/* Returns 0 or -1 with errno (EINVAL, EBADF, EOVERFLOW, EPERM, EOWNERDEAD, ETIMEDOUT, EINTR, ENOMEM), as the
 * driver does. The client entry refuses with ENOSYS a change to an object that a server-side wait is watching:
 * Wine then sends that change through the server, which wakes those waiters (separate processes). */
int pw_ntsync_ioctl_client( int id, unsigned long request, void *arg );
int pw_ntsync_ioctl_server( int id, unsigned long request, void *arg );
int pw_ntsync_close( int id );
int pw_ntsync_dup( int id );             /* one more reference; the same id */
int pw_ntsync_is_id( int fd );

/* the server hands an id to the requesting client thread (in place of a descriptor over the socket) */
void pw_ntsync_mailbox_put( unsigned int tid, int id );
int pw_ntsync_mailbox_take( unsigned int tid );

/* server-side waits (server/inproc_sync.c object ops); called with pw_ntsync_lock held */
void pw_ntsync_lock( void );
void pw_ntsync_unlock( void );
void pw_ntsync_server_watch( int id, int delta );
int pw_ntsync_server_signaled( int id, unsigned int owner );
int pw_ntsync_server_satisfy( int id, unsigned int owner );   /* 1 when an abandoned mutex was taken */

/* /data/orbisdesk/inproc-sync.txt with "0" turns the device off (the server then keeps every object itself) */
int pw_ntsync_enabled( void );
void pw_ntsync_report( void );

/* 05.15 diagnostics: where each client thread is in ntdll's in-process path. A thread in the same stage, with no
 * change since the previous report, is listed by pw_ntsync_report ("PWSYNC stuck"). timeout is the NT timeout
 * (negative: relative, 100 ns units; INT64_MAX or no timeout: infinite). Lock-free, no clock read. */
enum { PW_STAGE_NONE, PW_STAGE_LOOKUP, PW_STAGE_DEVICE_WAIT, PW_STAGE_SERVER_WAIT };

/* 05.17: the calling thread is ending (ntdll's pthread_exit_wrapper, signals blocked), maybe from a signal handler
 * that interrupted a wait or a request here: its wait leaves the lists, a grant it never returned with goes to the
 * next waiter, and the lock levels it held are given back */
void pw_ntsync_thread_exit( unsigned int tid );
void pw_ntsync_stage( unsigned int tid, int stage, unsigned int handle, long long timeout );

#endif
