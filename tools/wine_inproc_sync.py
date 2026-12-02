#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Wine's in-process synchronization on the console, over an in-process device (docs/INPROC_SYNC.md).

Wine 11 keeps events, semaphores, mutexes and its internal waitable state (threads, processes, message queues,
alerts) in "inproc syncs" when a Linux ntsync device is present: clients then set, release and wait on them without
a wineserver round trip. The console has no such driver; platform/ps4/pw_ntsync.inc.c implements the same requests
in user space, since the wineserver runs in the title's process (one address space, one lock).

Client side (tools/prepare-wine-boot.py; dlls/ntdll/unix/sync.c, server.c, thread.c): the device, the ids and the
alert id come through a per-thread mailbox instead of a descriptor over the request socket, requests go to
pw_ntsync_ioctl_client, and ENOSYS (a server-side wait watches the object) sends the change through the server.
The implementation is compiled into ntdll's sync.c, so the separate-process PRX (tools/build-pop-wine-child.py,
which reuses the title's link without the server) still links; there the device is never handed over.

Server side (tools/build-wine-delete-server.py; server/inproc_sync.c, event.c, mutex.c, semaphore.c, thread.c):
the device exists while /data/orbisdesk/inproc-sync.txt does not say "0", and only for clients in the server's own
process (init_first_thread, unix pid): another process (native/pop_wine_child.c) keeps every request on the server.
Upstream assumes every client uses the device; here inproc syncs are also server-waitable (add_queue, signaled,
satisfied) and the event/mutex/semaphore requests accept them, waking the server's waiters after each change.
check_wait runs under the device lock, so a server-side wait-all acquires atomically against client waits.
"""


def _replace(text, pairs, unit):
    for old, new in pairs:
        if text.count(old) != 1:
            raise SystemExit('Unexpected context in %s (inproc sync): %s' % (unit, old.strip().splitlines()[0][:70]))
        text = text.replace(old, new)
    return text


# ---------------------------------------------------------------- client (ntdll unix)

# 05.15 (VF3 run-0085/0089: a 30 s WaitForSingleObject on a named event never returned, and was not asleep in
# pw_wait_objs): each thread marks where it is in the in-process path; pw_ntsync_report lists the ones stuck there
# ("PWSYNC stuck"): the handle lookup (fd_cache_mutex and get_inproc_sync_fd), the device wait, or the server wait
# that NtWaitFor*Object(s) falls back to when the in-process path answers STATUS_NOT_IMPLEMENTED.
_STAGE_TIMEOUT = '(timeout ? timeout->QuadPart : TIMEOUT_INFINITE)'
STAGE_PAIRS = (
    ('static NTSTATUS get_inproc_sync( HANDLE handle, enum inproc_sync_type desired_type, ACCESS_MASK desired_access,\n'
     '                                 struct inproc_sync *stack, struct inproc_sync **out )\n{',
     'static NTSTATUS get_inproc_sync_unstaged( HANDLE handle, enum inproc_sync_type desired_type,\n'
     '                                          ACCESS_MASK desired_access, struct inproc_sync *stack,\n'
     '                                          struct inproc_sync **out )\n{'),
    ('    *out = sync;\n    return STATUS_SUCCESS;\n}\n',
     '    *out = sync;\n    return STATUS_SUCCESS;\n}\n\n'
     '/* 05.15: the lookup stage (tools/wine_inproc_sync.py) */\n'
     'static NTSTATUS get_inproc_sync( HANDLE handle, enum inproc_sync_type desired_type, ACCESS_MASK desired_access,\n'
     '                                 struct inproc_sync *stack, struct inproc_sync **out )\n{\n'
     '    NTSTATUS ret;\n\n'
     '    pw_ntsync_stage( GetCurrentThreadId(), PW_STAGE_LOOKUP, wine_server_obj_handle( handle ), 0 );\n'
     '    ret = get_inproc_sync_unstaged( handle, desired_type, desired_access, stack, out );\n'
     '    pw_ntsync_stage( GetCurrentThreadId(), PW_STAGE_NONE, wine_server_obj_handle( handle ), 0 );\n'
     '    return ret;\n}\n'),
    ('    if (alertable) alert_fd = get_inproc_alert_fd();\n'
     '    ret = linux_wait_objs( inproc_device_fd, count, objs, type, alert_fd, timeout );\n',
     '    pw_ntsync_stage( GetCurrentThreadId(), PW_STAGE_DEVICE_WAIT, wine_server_obj_handle( handles[0] ), %s );\n'
     '    if (alertable) alert_fd = get_inproc_alert_fd();\n'
     '    ret = linux_wait_objs( inproc_device_fd, count, objs, type, alert_fd, timeout );\n'
     '    pw_ntsync_stage( GetCurrentThreadId(), PW_STAGE_NONE, wine_server_obj_handle( handles[0] ), 0 );\n'
     % _STAGE_TIMEOUT),
    ('    ret = server_wait( &select_op, offsetof( union select_op, wait.handles[1] ), flags, timeout );\n',
     '    pw_ntsync_stage( GetCurrentThreadId(), PW_STAGE_SERVER_WAIT, wine_server_obj_handle( handle ), %s );\n'
     '    ret = server_wait( &select_op, offsetof( union select_op, wait.handles[1] ), flags, timeout );\n'
     '    pw_ntsync_stage( GetCurrentThreadId(), PW_STAGE_NONE, wine_server_obj_handle( handle ), 0 );\n'
     % _STAGE_TIMEOUT),
    ('    ret = server_wait( &select_op, offsetof( union select_op, wait.handles[count] ), flags, timeout );\n',
     '    pw_ntsync_stage( GetCurrentThreadId(), PW_STAGE_SERVER_WAIT, wine_server_obj_handle( handles[0] ), %s );\n'
     '    ret = server_wait( &select_op, offsetof( union select_op, wait.handles[count] ), flags, timeout );\n'
     '    pw_ntsync_stage( GetCurrentThreadId(), PW_STAGE_NONE, wine_server_obj_handle( handles[0] ), 0 );\n'
     % _STAGE_TIMEOUT),
)


CLIENT_SYNC_PAIRS = (
    ('#ifdef HAVE_LINUX_NTSYNC_H\n# include <linux/ntsync.h>\n#endif\n',
     '#ifdef __ORBIS__\n/* OrbisDesk: in-process device (tools/wine_inproc_sync.py) */\n'
     '# include "pw_ntsync.h"\n#elif defined(HAVE_LINUX_NTSYNC_H)\n# include <linux/ntsync.h>\n#endif\n'),
    ('#include "ntstatus.h"\n#include "windef.h"\n#include "winternl.h"\n#include "ddk/wdm.h"\n',
     '#include "ntstatus.h"\n#include "windef.h"\n#include "winternl.h"\n#include "ddk/wdm.h"\n'
     '#ifdef __ORBIS__\n#include "pw_ntsync.inc.c"\n#endif\n'),
    ('    do { ret = ioctl( device, request, &args ); }',
     '    do { ret = pw_ntsync_ioctl_client( device, request, &args ); }'),
    # 05.16: a relative timeout's deadline on the device's clock; the SDK's CLOCK_MONOTONIC is the console's
    # CLOCK_VIRTUAL (process CPU time), where a 30 s wait in an idle process never ended (pw_ntsync.h)
    ('        clock_gettime( CLOCK_MONOTONIC, &now );\n'
     '        args.timeout = ((ULONGLONG)now.tv_sec * NSECPERSEC) + now.tv_nsec + (-timeout->QuadPart * 100);',
     '        clock_gettime( PW_NTSYNC_CLOCK, &now );\n'
     '        args.timeout = ((ULONGLONG)now.tv_sec * NSECPERSEC) + now.tv_nsec + (-timeout->QuadPart * 100);'),
    # changes the server must make itself while one of its waits watches the object (ENOSYS)
    ('    if (ioctl( obj, NTSYNC_IOC_SEM_RELEASE, &count ) < 0)\n    {\n',
     '    if (pw_ntsync_ioctl_client( obj, NTSYNC_IOC_SEM_RELEASE, &count ) < 0)\n    {\n'
     '        if (errno == ENOSYS) return STATUS_NOT_IMPLEMENTED;\n'),
    ('    if (ioctl( obj, NTSYNC_IOC_EVENT_SET, &prev ) < 0) return errno_to_status( errno );',
     '    if (pw_ntsync_ioctl_client( obj, NTSYNC_IOC_EVENT_SET, &prev ) < 0)\n'
     '        return errno == ENOSYS ? STATUS_NOT_IMPLEMENTED : errno_to_status( errno );'),
    ('    if (ioctl( obj, NTSYNC_IOC_EVENT_PULSE, &prev ) < 0) return errno_to_status( errno );',
     '    if (pw_ntsync_ioctl_client( obj, NTSYNC_IOC_EVENT_PULSE, &prev ) < 0)\n'
     '        return errno == ENOSYS ? STATUS_NOT_IMPLEMENTED : errno_to_status( errno );'),
    ('    if (ioctl( obj, NTSYNC_IOC_MUTEX_UNLOCK, &args ) < 0)\n    {\n',
     '    if (pw_ntsync_ioctl_client( obj, NTSYNC_IOC_MUTEX_UNLOCK, &args ) < 0)\n    {\n'
     '        if (errno == ENOSYS) return STATUS_NOT_IMPLEMENTED;\n'),
    # the ids live in this process: no descriptor to close, no descriptor to receive
    ('    if (!ref) close( fd );', '    if (!ref) pw_ntsync_close( fd );'),
    ('            sync->fd = wine_server_receive_fd( &fd_handle );',
     '            sync->fd = pw_ntsync_mailbox_take( GetCurrentThreadId() );\n'
     '            fd_handle = wine_server_obj_handle( handle );'),
    ('                data->alert_fd = fd = wine_server_receive_fd( &token );',
     '                data->alert_fd = fd = pw_ntsync_mailbox_take( GetCurrentThreadId() );\n'
     '                token = reply->handle;'),
)


def client_sync(text):
    text = _replace(text, CLIENT_SYNC_PAIRS, 'dlls/ntdll/unix/sync.c')
    text = _replace(text, STAGE_PAIRS, 'dlls/ntdll/unix/sync.c')
    for request in ('SEM_READ', 'EVENT_RESET', 'EVENT_READ', 'MUTEX_READ'):
        old = 'ioctl( obj, NTSYNC_IOC_%s,' % request
        if text.count(old) != 1:
            raise SystemExit('Unexpected context in dlls/ntdll/unix/sync.c (inproc sync): ' + old)
        text = text.replace(old, 'pw_ntsync_ioctl_client( obj, NTSYNC_IOC_%s,' % request)
    if 'ioctl( obj, NTSYNC' in text or 'ioctl( device' in text:
        raise SystemExit('dlls/ntdll/unix/sync.c (inproc sync): an ntsync request was left on ioctl')
    return text


CLIENT_SERVER_OLD = '''                inproc_device_fd = wine_server_receive_fd( &handle );
                assert( handle == reply->inproc_device );'''
CLIENT_SERVER_NEW = '''#ifdef __ORBIS__
                extern int pw_ntsync_mailbox_take( unsigned int tid );  /* tools/wine_inproc_sync.py */
                inproc_device_fd = pw_ntsync_mailbox_take( reply->tid );
                handle = reply->inproc_device;
#else
                inproc_device_fd = wine_server_receive_fd( &handle );
#endif
                assert( handle == reply->inproc_device );'''


def client_server(text):
    return _replace(text, ((CLIENT_SERVER_OLD, CLIENT_SERVER_NEW),), 'dlls/ntdll/unix/server.c')


def client_thread(text):
    return _replace(text, ((
        '    close( data->alert_fd );\n    close( data->wait_fd[0] );',
        '#ifdef __ORBIS__\n'
        '    {\n'
        '        extern int pw_ntsync_is_id( int fd ), pw_ntsync_close( int id );  /* tools/wine_inproc_sync.py */\n'
        '        extern void pw_ntsync_thread_exit( unsigned int tid );\n'
        '        /* 05.17: ended inside a device wait or request (quit_handler, abort_thread): take it out */\n'
        '        pw_ntsync_thread_exit( HandleToULong( NtCurrentTeb()->ClientId.UniqueThread ) );\n'
        '        if (pw_ntsync_is_id( data->alert_fd )) pw_ntsync_close( data->alert_fd );\n'
        '        else close( data->alert_fd );\n'
        '    }\n'
        '#else\n'
        '    close( data->alert_fd );\n'
        '#endif\n'
        '    close( data->wait_fd[0] );'),), 'dlls/ntdll/unix/thread.c')


# ---------------------------------------------------------------- server

SERVER_DECLS = '''#ifdef __ORBIS__
/* OrbisDesk in-process device: inproc syncs reach these requests too (server/inproc_sync.c, tools/wine_inproc_sync.py) */
extern int pw_inproc_is( struct object *sync );
extern unsigned int pw_inproc_event_op( struct object *sync, int op, unsigned int *prev );
extern unsigned int pw_inproc_event_query( struct object *sync, unsigned int *manual, unsigned int *signaled );
extern unsigned int pw_inproc_mutex_release( struct object *sync, unsigned int owner, unsigned int *prev );
extern unsigned int pw_inproc_mutex_query( struct object *sync, unsigned int me, unsigned int *count,
                                           unsigned int *owned, unsigned int *abandoned );
extern unsigned int pw_inproc_sem_release( struct object *sync, unsigned int count, unsigned int *prev );
extern unsigned int pw_inproc_sem_query( struct object *sync, unsigned int *count, unsigned int *max );
#endif
'''

INPROC_OPS_OLD = '''static const struct object_ops inproc_sync_ops =
{
    .size    = sizeof(struct inproc_sync),
    .type    = &no_type,
    .dump    = inproc_sync_dump,
    .signal  = inproc_sync_signal,
    .destroy = inproc_sync_destroy,
};
'''
INPROC_OPS_NEW = '''#ifdef __ORBIS__
static int inproc_sync_add_queue( struct object *obj, struct wait_queue_entry *entry );
static void inproc_sync_remove_queue( struct object *obj, struct wait_queue_entry *entry );
static int inproc_sync_signaled( struct object *obj, struct wait_queue_entry *entry );
static void inproc_sync_satisfied( struct object *obj, struct wait_queue_entry *entry );
#endif

static const struct object_ops inproc_sync_ops =
{
    .size    = sizeof(struct inproc_sync),
    .type    = &no_type,
    .dump    = inproc_sync_dump,
#ifdef __ORBIS__
    /* server-side waits: another process, or a wait that mixes in objects without an inproc sync */
    .add_queue    = inproc_sync_add_queue,
    .remove_queue = inproc_sync_remove_queue,
    .signaled     = inproc_sync_signaled,
    .satisfied    = inproc_sync_satisfied,
#endif
    .signal  = inproc_sync_signal,
    .destroy = inproc_sync_destroy,
};
'''

INPROC_TAIL = r'''
#ifdef __ORBIS__
/* OrbisDesk: server-side waits on inproc syncs, and the event/mutex/semaphore requests (tools/wine_inproc_sync.py).
 * check_wait holds pw_ntsync_lock, so signaled and satisfied see one state. Every change made here is followed by
 * wake_up(), as the server's own sync objects do. */
static int inproc_sync_add_queue( struct object *obj, struct wait_queue_entry *entry )
{
    struct inproc_sync *sync = (struct inproc_sync *)obj;
    pw_ntsync_server_watch( sync->fd, 1 );
    return add_queue( obj, entry );
}

static void inproc_sync_remove_queue( struct object *obj, struct wait_queue_entry *entry )
{
    struct inproc_sync *sync = (struct inproc_sync *)obj;
    remove_queue( obj, entry );
    pw_ntsync_server_watch( sync->fd, -1 );
}

static int inproc_sync_signaled( struct object *obj, struct wait_queue_entry *entry )
{
    struct inproc_sync *sync = (struct inproc_sync *)obj;
    return pw_ntsync_server_signaled( sync->fd, get_wait_queue_thread( entry )->id );
}

static void inproc_sync_satisfied( struct object *obj, struct wait_queue_entry *entry )
{
    struct inproc_sync *sync = (struct inproc_sync *)obj;
    if (pw_ntsync_server_satisfy( sync->fd, get_wait_queue_thread( entry )->id )) make_wait_abandoned( entry );
}

int pw_inproc_is( struct object *sync )
{
    return sync && sync->ops == &inproc_sync_ops;
}

unsigned int pw_inproc_event_op( struct object *obj, int op, unsigned int *prev )
{
    struct inproc_sync *sync = (struct inproc_sync *)obj;
    __u32 state = 0, ignored;
    switch (op)
    {
    case SET_EVENT:
        if (ioctl( sync->fd, NTSYNC_IOC_EVENT_SET, &state ) < 0) return STATUS_INVALID_HANDLE;
        wake_up( obj, 0 );
        break;
    case PULSE_EVENT:  /* the server's waiters must see the event set, as with a server event */
        if (ioctl( sync->fd, NTSYNC_IOC_EVENT_SET, &state ) < 0) return STATUS_INVALID_HANDLE;
        wake_up( obj, 0 );
        ioctl( sync->fd, NTSYNC_IOC_EVENT_RESET, &ignored );
        break;
    case RESET_EVENT:
        if (ioctl( sync->fd, NTSYNC_IOC_EVENT_RESET, &state ) < 0) return STATUS_INVALID_HANDLE;
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }
    if (prev) *prev = state;
    return STATUS_SUCCESS;
}

unsigned int pw_inproc_event_query( struct object *obj, unsigned int *manual, unsigned int *signaled )
{
    struct inproc_sync *sync = (struct inproc_sync *)obj;
    struct ntsync_event_args args = {0};
    if (ioctl( sync->fd, NTSYNC_IOC_EVENT_READ, &args ) < 0) return STATUS_INVALID_HANDLE;
    *manual = args.manual;
    *signaled = args.signaled;
    return STATUS_SUCCESS;
}

unsigned int pw_inproc_mutex_release( struct object *obj, unsigned int owner, unsigned int *prev )
{
    struct inproc_sync *sync = (struct inproc_sync *)obj;
    struct ntsync_mutex_args args = { .owner = owner };
    if (ioctl( sync->fd, NTSYNC_IOC_MUTEX_UNLOCK, &args ) < 0)
        return errno == EPERM ? STATUS_MUTANT_NOT_OWNED : STATUS_INVALID_HANDLE;
    if (prev) *prev = args.count;
    wake_up( obj, 0 );
    return STATUS_SUCCESS;
}

unsigned int pw_inproc_mutex_query( struct object *obj, unsigned int me, unsigned int *count,
                                    unsigned int *owned, unsigned int *abandoned )
{
    struct inproc_sync *sync = (struct inproc_sync *)obj;
    struct ntsync_mutex_args args = {0};
    *abandoned = 0;
    if (ioctl( sync->fd, NTSYNC_IOC_MUTEX_READ, &args ) < 0)
    {
        if (errno != EOWNERDEAD) return STATUS_INVALID_HANDLE;
        *abandoned = 1;
    }
    *count = args.count;
    *owned = args.count && args.owner == me;
    return STATUS_SUCCESS;
}

unsigned int pw_inproc_sem_release( struct object *obj, unsigned int count, unsigned int *prev )
{
    struct inproc_sync *sync = (struct inproc_sync *)obj;
    __u32 value = count;
    if (ioctl( sync->fd, NTSYNC_IOC_SEM_RELEASE, &value ) < 0)
        return errno == EOVERFLOW ? STATUS_SEMAPHORE_LIMIT_EXCEEDED : STATUS_INVALID_HANDLE;
    if (prev) *prev = value;
    if (count) wake_up( obj, 0 );
    return STATUS_SUCCESS;
}

unsigned int pw_inproc_sem_query( struct object *obj, unsigned int *count, unsigned int *max )
{
    struct inproc_sync *sync = (struct inproc_sync *)obj;
    struct ntsync_sem_args args = {0};
    if (ioctl( sync->fd, NTSYNC_IOC_SEM_READ, &args ) < 0) return STATUS_INVALID_HANDLE;
    *count = args.count;
    *max = args.max;
    return STATUS_SUCCESS;
}
#endif
'''


def server_inproc_sync(text):
    text = _replace(text, (
        ('#ifdef HAVE_LINUX_NTSYNC_H\n# include <linux/ntsync.h>\n#endif\n',
         '#ifdef __ORBIS__\n# include <errno.h>\n# include "process.h"\n'
         '# include "pw_ntsync.h"  /* OrbisDesk in-process device (tools/wine_inproc_sync.py) */\n'
         '#elif defined(HAVE_LINUX_NTSYNC_H)\n# include <linux/ntsync.h>\n#endif\n'),
        ('#include <sys/stat.h>\n#include <unistd.h>\n',
         '#include <sys/stat.h>\n#include <unistd.h>\n'
         '#ifdef __ORBIS__\n#undef close\n'
         '#define ioctl( fd, request, arg ) pw_ntsync_ioctl_server( fd, request, arg )\n'
         '#define close( fd ) pw_ntsync_close( fd )\n#endif\n'),
        ('    if (fd == -2) fd = open( "/dev/ntsync", O_CLOEXEC | O_RDONLY );',
         '#ifdef __ORBIS__\n    if (fd == -2) fd = pw_ntsync_enabled() ? PW_NTSYNC_DEVICE_ID : -1;\n'
         '#else\n    if (fd == -2) fd = open( "/dev/ntsync", O_CLOEXEC | O_RDONLY );\n#endif'),
        (INPROC_OPS_OLD, INPROC_OPS_NEW),
        ('    ioctl( sync->fd, NTSYNC_IOC_EVENT_SET, &count );\n}',
         '    ioctl( sync->fd, NTSYNC_IOC_EVENT_SET, &count );\n'
         '#ifdef __ORBIS__\n    wake_up( &sync->obj, 0 );  /* server-side waiters */\n#endif\n}'),
        ('        ioctl( mutex->fd, NTSYNC_IOC_MUTEX_KILL, &tid );',
         '    {\n        ioctl( mutex->fd, NTSYNC_IOC_MUTEX_KILL, &tid );\n'
         '#ifdef __ORBIS__\n        wake_up( &mutex->obj, 0 );\n#endif\n    }'),
        ('    else send_client_fd( current->process, fd, req->handle );',
         '#ifdef __ORBIS__\n'
         '    else if (current->process->unix_pid != getpid()) set_error( STATUS_NOT_IMPLEMENTED );\n'
         '    else pw_ntsync_mailbox_put( current->id, pw_ntsync_dup( fd ) );  /* same process: the id itself */\n'
         '#else\n'
         '    else send_client_fd( current->process, fd, req->handle );\n'
         '#endif'),
        ('#else /* NTSYNC_IOC_EVENT_READ */\n', INPROC_TAIL + '\n#else /* NTSYNC_IOC_EVENT_READ */\n'),
    ), 'server/inproc_sync.c')
    return text


def server_event(text):
    return _replace(text, (
        ('#include "request.h"\n', '#include "request.h"\n' + SERVER_DECLS),
        ('''    assert( event->sync->ops == &event_sync_ops ); /* never called with inproc syncs */
    assert( signal == -1 ); /* always called from signal_object */
''', '''#ifdef __ORBIS__
    if (pw_inproc_is( event->sync ))
    {
        unsigned int status;
        if (!(access & EVENT_MODIFY_STATE))
        {
            set_error( STATUS_ACCESS_DENIED );
            return 0;
        }
        if ((status = pw_inproc_event_op( event->sync, SET_EVENT, NULL ))) set_error( status );
        return !status;
    }
#endif
    assert( event->sync->ops == &event_sync_ops ); /* never called with inproc syncs */
    assert( signal == -1 ); /* always called from signal_object */
'''),
        ('''    if (!(event = get_event_obj( current->process, req->handle, EVENT_MODIFY_STATE ))) return;
    assert( event->sync->ops == &event_sync_ops ); /* never called with inproc syncs */''',
         '''    if (!(event = get_event_obj( current->process, req->handle, EVENT_MODIFY_STATE ))) return;
#ifdef __ORBIS__
    if (pw_inproc_is( event->sync ))
    {
        unsigned int prev = 0, status = pw_inproc_event_op( event->sync, req->op, &prev );
        if (status) set_error( status );
        else reply->state = prev;
        release_object( event );
        return;
    }
#endif
    assert( event->sync->ops == &event_sync_ops ); /* never called with inproc syncs */'''),
        ('''    if (!(event = get_event_obj( current->process, req->handle, EVENT_QUERY_STATE ))) return;
    assert( event->sync->ops == &event_sync_ops ); /* never called with inproc syncs */''',
         '''    if (!(event = get_event_obj( current->process, req->handle, EVENT_QUERY_STATE ))) return;
#ifdef __ORBIS__
    if (pw_inproc_is( event->sync ))
    {
        unsigned int manual = 0, signaled = 0, status = pw_inproc_event_query( event->sync, &manual, &signaled );
        if (status) set_error( status );
        else
        {
            reply->manual_reset = manual;
            reply->state = signaled;
        }
        release_object( event );
        return;
    }
#endif
    assert( event->sync->ops == &event_sync_ops ); /* never called with inproc syncs */'''),
    ), 'server/event.c')


def server_mutex(text):
    return _replace(text, (
        ('#include "request.h"\n', '#include "request.h"\n' + SERVER_DECLS),
        ('''    assert( mutex->sync->ops == &mutex_sync_ops ); /* never called with inproc syncs */
    assert( signal == -1 ); /* always called from signal_object */
''', '''#ifdef __ORBIS__
    if (pw_inproc_is( mutex->sync ))
    {
        unsigned int status;
        if (!(access & SYNCHRONIZE))
        {
            set_error( STATUS_ACCESS_DENIED );
            return 0;
        }
        if ((status = pw_inproc_mutex_release( mutex->sync, current->id, NULL ))) set_error( status );
        return !status;
    }
#endif
    assert( mutex->sync->ops == &mutex_sync_ops ); /* never called with inproc syncs */
    assert( signal == -1 ); /* always called from signal_object */
'''),
        ('''        struct mutex_sync *sync = (struct mutex_sync *)mutex->sync;
        assert( mutex->sync->ops == &mutex_sync_ops ); /* never called with inproc syncs */

        reply->prev_count = sync->count;''',
         '''        struct mutex_sync *sync = (struct mutex_sync *)mutex->sync;
#ifdef __ORBIS__
        if (pw_inproc_is( mutex->sync ))
        {
            unsigned int prev = 0, status = pw_inproc_mutex_release( mutex->sync, current->id, &prev );
            if (status) set_error( status );
            else reply->prev_count = prev;
            release_object( mutex );
            return;
        }
#endif
        assert( mutex->sync->ops == &mutex_sync_ops ); /* never called with inproc syncs */

        reply->prev_count = sync->count;'''),
        ('''        struct mutex_sync *sync = (struct mutex_sync *)mutex->sync;
        assert( mutex->sync->ops == &mutex_sync_ops ); /* never called with inproc syncs */

        reply->count = sync->count;''',
         '''        struct mutex_sync *sync = (struct mutex_sync *)mutex->sync;
#ifdef __ORBIS__
        if (pw_inproc_is( mutex->sync ))
        {
            unsigned int count = 0, owned = 0, abandoned = 0;
            unsigned int status = pw_inproc_mutex_query( mutex->sync, current->id, &count, &owned, &abandoned );
            if (status) set_error( status );
            else
            {
                reply->count = count;
                reply->owned = owned;
                reply->abandoned = abandoned;
            }
            release_object( mutex );
            return;
        }
#endif
        assert( mutex->sync->ops == &mutex_sync_ops ); /* never called with inproc syncs */

        reply->count = sync->count;'''),
    ), 'server/mutex.c')


def server_semaphore(text):
    return _replace(text, (
        ('#include "request.h"\n', '#include "request.h"\n' + SERVER_DECLS),
        ('''    assert( sem->sync->ops == &semaphore_sync_ops ); /* never called with inproc syncs */
    assert( signal == -1 ); /* always called from signal_object */
''', '''#ifdef __ORBIS__
    if (pw_inproc_is( sem->sync ))
    {
        unsigned int status;
        if (!(access & SEMAPHORE_MODIFY_STATE))
        {
            set_error( STATUS_ACCESS_DENIED );
            return 0;
        }
        if ((status = pw_inproc_sem_release( sem->sync, 1, NULL ))) set_error( status );
        return !status;
    }
#endif
    assert( sem->sync->ops == &semaphore_sync_ops ); /* never called with inproc syncs */
    assert( signal == -1 ); /* always called from signal_object */
'''),
        ('''        struct semaphore_sync *sync = (struct semaphore_sync *)sem->sync;
        assert( sem->sync->ops == &semaphore_sync_ops ); /* never called with inproc syncs */

        release_semaphore( sync, req->count, &reply->prev_count );''',
         '''        struct semaphore_sync *sync = (struct semaphore_sync *)sem->sync;
#ifdef __ORBIS__
        if (pw_inproc_is( sem->sync ))
        {
            unsigned int prev = 0, status = pw_inproc_sem_release( sem->sync, req->count, &prev );
            if (status) set_error( status );
            else reply->prev_count = prev;
            release_object( sem );
            return;
        }
#endif
        assert( sem->sync->ops == &semaphore_sync_ops ); /* never called with inproc syncs */

        release_semaphore( sync, req->count, &reply->prev_count );'''),
        ('''        struct semaphore_sync *sync = (struct semaphore_sync *)sem->sync;
        assert( sem->sync->ops == &semaphore_sync_ops ); /* never called with inproc syncs */

        reply->current = sync->count;''',
         '''        struct semaphore_sync *sync = (struct semaphore_sync *)sem->sync;
#ifdef __ORBIS__
        if (pw_inproc_is( sem->sync ))
        {
            unsigned int count = 0, max = 0, status = pw_inproc_sem_query( sem->sync, &count, &max );
            if (status) set_error( status );
            else
            {
                reply->current = count;
                reply->max = max;
            }
            release_object( sem );
            return;
        }
#endif
        assert( sem->sync->ops == &semaphore_sync_ops ); /* never called with inproc syncs */

        reply->current = sync->count;'''),
    ), 'server/semaphore.c')


def server_thread(text):
    return _replace(text, (
        ('static int check_wait( struct thread *thread )\n{\n',
         '#ifdef __ORBIS__\n'
         '#include "pw_ntsync.h"  /* OrbisDesk in-process device (tools/wine_inproc_sync.py) */\n'
         'static int check_wait_locked( struct thread *thread );\n'
         '/* inproc syncs answer signaled/satisfied under the device lock: one state for the whole check */\n'
         'static int check_wait( struct thread *thread )\n{\n'
         '    int ret;\n'
         '    pw_ntsync_lock();\n'
         '    ret = check_wait_locked( thread );\n'
         '    pw_ntsync_unlock();\n'
         '    return ret;\n'
         '}\n'
         'static int check_wait_locked( struct thread *thread )\n#else\n'
         'static int check_wait( struct thread *thread )\n#endif\n{\n'),
        ('''    if ((fd = get_inproc_device_fd()) >= 0)
    {
        reply->inproc_device = get_process_id( process ) | 1;
        send_client_fd( process, fd, reply->inproc_device );
    }''',
         '''#ifdef __ORBIS__
    /* only a client in this process can reach the in-process device; another process keeps the server */
    if ((fd = get_inproc_device_fd()) >= 0 && process->unix_pid == getpid())
    {
        reply->inproc_device = get_process_id( process ) | 1;
        pw_ntsync_mailbox_put( current->id, fd );
    }
#else
    if ((fd = get_inproc_device_fd()) >= 0)
    {
        reply->inproc_device = get_process_id( process ) | 1;
        send_client_fd( process, fd, reply->inproc_device );
    }
#endif'''),
        ('''        reply->handle = get_thread_id( current ) | 1; /* arbitrary token */
        send_client_fd( current->process, fd, reply->handle );''',
         '''        reply->handle = get_thread_id( current ) | 1; /* arbitrary token */
#ifdef __ORBIS__
        pw_ntsync_mailbox_put( current->id, pw_ntsync_dup( fd ) );
#else
        send_client_fd( current->process, fd, reply->handle );
#endif'''),
    ), 'server/thread.c')


SERVER_UNITS = (('inproc_sync', server_inproc_sync), ('event', server_event), ('mutex', server_mutex),
                ('semaphore', server_semaphore))
