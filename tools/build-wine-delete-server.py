#!/usr/bin/env python3
"""W109: audit the server's actual directory-empty check with the proven compile recipe.

Phase 8: the same build also revises server/sock.c (network sockets). wineserver made each
socket non-blocking with fcntl(F_SETFL, O_NONBLOCK), which the console refuses on a socket
(W013), so sockets stayed blocking and connect/accept would block the in-process server. The
three calls go to pw_wine_socket_nonblock (platform/ps4/pw_wine_net.c: fcntl, then libSceNet's
SO_NBIO, traced when both fail). The one MSG_DONTWAIT recv gets the kernel's flag number (the
SDK's 0x40 is FreeBSD's MSG_WAITALL)."""
import pathlib,json,hashlib,subprocess
ROOT=pathlib.Path(__file__).resolve().parents[1]
base=json.loads((ROOT/'build/wine-server/report.json').read_text())
entry=next(e for e in base['results'] if e['unit']=='fd')
source=ROOT/'.deps/wine/ps4-overlay/server/fd.c'
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
if sha(source)!=entry['source_sha256']:raise SystemExit('Server fd source changed from proven input')
work=ROOT/'build/delete-server-ps4';work.mkdir(parents=True,exist_ok=True)
text=source.read_text();start=text.index('static int is_dir_empty( int fd )');end=text.index('\nstatic inline int is_valid_mounted_device',start)
replacement=r'''static int is_dir_empty( int original )
{
    DIR *dir;
    struct dirent *de;
    int fd, empty = 1, saved;
    if ((fd = dup(original)) == -1) return -1;
    if (!(dir = fdopendir(fd))) { saved = errno; close(fd); errno = saved; return -1; }
    errno = 0;
    rewinddir(dir);
    if (errno) empty = -1;
    while (empty == 1)
    {
        errno = 0;
        de = readdir(dir);
        if (!de) { if (errno) empty = -1; break; }
        if (!strcmp(de->d_name,".") || !strcmp(de->d_name,"..")) continue;
        fprintf(stderr,"PWDELETE blocking_entry fd=%d name=%s\n",original,de->d_name);
        empty = 0;
    }
    saved = errno;
    closedir(dir);
    {
        /* alpha-1: an empty directory (the delete goes on) is traced only with traces (platform/ps4/pw_trace.h);
         * a full or unreadable one always, with the blocking entry above */
        extern int pw_trace_enabled( void );
        if (empty != 1 || pw_trace_enabled())
            fprintf(stderr,"PWDELETE empty_check fd=%d result=%d errno=%d\n",original,empty,empty<0?saved:0);
    }
    errno = saved;
    return empty;
}
'''
selected=work/'fd.c';selected.write_text(text[:start]+replacement+text[end:]);obj=work/'fd.o'
# Wnnn (W199: Pale Moon as a guest; every thread that calls the server stopped, the explorer
# dump stopped at its first server call): a watchdog thread in the server reports a main-loop
# step (fd event, request included, or timer) running more than 5 s. Read only.
fd_text=selected.read_text()
for old,new in (
    ('''    struct object        obj;         /* object header */
    const struct fd_ops *fd_ops;''',
     '''    struct object        obj;         /* object header */
#ifdef __ORBIS__
    struct timeout_user *request_retry;
#endif
    const struct fd_ops *fd_ops;'''),
    ('''    struct fd *fd = (struct fd *)obj;

    free_async_queue( &fd->read_q );''',
     '''    struct fd *fd = (struct fd *)obj;

#ifdef __ORBIS__
    if (fd->request_retry) remove_timeout_user( fd->request_retry );
#endif
    free_async_queue( &fd->read_q );'''),
    ('''/* get the events we want to poll() for */''',
     '''#ifdef __ORBIS__
static void pw_resume_request( void *private )
{
    struct fd *fd = private;
    fd->request_retry = NULL;
    set_fd_events( fd, POLLIN );
}

void pw_defer_request( struct fd *fd );
void pw_defer_request( struct fd *fd )
{
    /* Defer only this client. Other fds and timers keep their normal dispatch. */
    if (!fd->request_retry &&
        (fd->request_retry = add_timeout_user( -10 * 10000, pw_resume_request, fd )))
        set_fd_events( fd, -1 );
}
#endif

/* get the events we want to poll() for */'''),
    ('''static inline void fd_poll_event( struct fd *fd, int event )
{
    if (fd->fd_ops->poll_event) fd->fd_ops->poll_event( fd, event );
    else default_poll_event( fd, event );
}''',
     '''#ifdef __ORBIS__
/* OrbisDesk Wnnn: the main loop's progress, for pw_server_watch. pw_server_step is odd while a
 * step runs; the watchdog reports one that has not ended after 5 s (tools/build-wine-delete-server.py) */
#include <pthread.h>
#include <stdio.h>
static volatile unsigned int pw_server_step;
static volatile int pw_server_kind, pw_server_unix_fd, pw_server_event;
static void *volatile pw_server_func;

extern volatile int pw_request_stage, pw_request_fd;   /* request.c, PoP D.7 */
/* 05.24 (The Lost Forest "stuck ... req=29", Age of Empires II "req=8"; tools/build-wine-delete-server.py): rstage
 * 3 | req << 8 while a request's handler runs, 4 while its reply is written, 5 | sig << 8 while a thread is
 * signalled, with that thread's id as pw_request_detail */
extern volatile int pw_request_detail;
extern int pw_trace_enabled( void );
#include <sys/ioctl.h>
#ifndef FIONREAD
#define FIONREAD 0x4004667f    /* FreeBSD sys/filio.h */
#endif
#define PW_FIONWRITE 0x40046677   /* FreeBSD sys/filio.h: bytes in the send queue */
#define PW_FIONSPACE 0x40046676   /* FreeBSD sys/filio.h: free space in the send queue */

static void *pw_server_watch( void *arg )
{
    unsigned int seen = 0, stuck = 0;

    for (;;)
    {
        unsigned int step;
        char text[256];
        int len = 0, detail_len = 0;
        char detail[160];

        sleep( 1 );
        step = pw_server_step;
        if ((step & 1) && step == seen)
        {
            if (++stuck == 5 || stuck == 20 || !(stuck % 60))
            {
                struct thread *client = current;  /* set while a request is handled */

                len = snprintf( text, sizeof(text),
                                "PWSERVER stuck_s=%u kind=%s func=%p watch=%p unix_fd=%d event=%x client=%04x req=%d rstage=%x rfd=%d\\n",
                                stuck, pw_server_kind == 1 ? "fd" : "timer", pw_server_func, (void *)pw_server_watch,
                                pw_server_unix_fd,
                                pw_server_event, client ? client->id : 0,
                                client ? (int)client->req.request_header.req : -1, pw_request_stage, pw_request_fd );
                if (pw_trace_enabled())  /* 05.24: traces only (platform/ps4/pw_trace.h) */
                {
                    int fd = pw_request_fd, in = -1, out = -1, space = -1;

                    if (fd >= 0)
                    {
                        ioctl( fd, FIONREAD, &in );
                        ioctl( fd, PW_FIONWRITE, &out );
                        ioctl( fd, PW_FIONSPACE, &space );
                    }
                    detail_len = snprintf( detail, sizeof(detail),
                                           "PWSERVER stuck_detail stage=%x arg=%d fd=%d unread=%d unsent=%d space=%d\\n",
                                           pw_request_stage, pw_request_detail, fd, in, out, space );
                }
            }
        }
        else
        {
            if (stuck >= 5) len = snprintf( text, sizeof(text), "PWSERVER resumed after_s=%u\\n", stuck );
            stuck = 0;
        }
        if (len > 0) write( 2, text, len < (int)sizeof(text) ? len : (int)sizeof(text) - 1 );
        if (detail_len > 0) write( 2, detail, detail_len < (int)sizeof(detail) ? detail_len : (int)sizeof(detail) - 1 );
        seen = step;
    }
    return arg;
}
#endif

static inline void fd_poll_event( struct fd *fd, int event )
{
#ifdef __ORBIS__
    pw_server_kind = 1;
    pw_server_func = (void *)fd->fd_ops->poll_event;
    pw_server_unix_fd = fd->unix_fd;
    pw_server_event = event;
    pw_server_step++;
#endif
    if (fd->fd_ops->poll_event) fd->fd_ops->poll_event( fd, event );
    else default_poll_event( fd, event );
#ifdef __ORBIS__
    pw_server_step++;
#endif
}'''),
    ('''            list_remove( &timeout->entry );
            timeout->callback( timeout->private );
            free( timeout );''',
     '''            list_remove( &timeout->entry );
#ifdef __ORBIS__
            pw_server_kind = 2;
            pw_server_func = (void *)timeout->callback;
            pw_server_unix_fd = -1;
            pw_server_event = 0;
            pw_server_step++;
#endif
            timeout->callback( timeout->private );
#ifdef __ORBIS__
            pw_server_step++;
#endif
            free( timeout );'''),
    ('''        ret = poll( pollfd, nb_users, timeout );
        set_current_time();
''',
     '''        ret = poll( pollfd, nb_users, timeout );
        set_current_time();
#ifdef __ORBIS__
        /* OrbisDesk W202: a failing poll() reads no request at all (W192-W201: platform/ps4
         * pw_wine_poll refused more than 256 descriptors); traced, the loop is unchanged */
        if (ret < 0)
        {
            static unsigned int failures;
            if (failures++ < 5 || !(failures % 100000))
                fprintf( stderr, "PWSERVER poll_failed n=%u errno=%d users=%d active=%d\\n",
                         failures, errno, nb_users, active_users );
        }
#endif
'''),
    ('''    main_loop_epoll();
    /* fall through to normal poll loop */
''',
     '''    main_loop_epoll();
    /* fall through to normal poll loop */
#if defined(__ORBIS__)
    fprintf( stderr, "PWSERVER poll_loop kqueue_fd=%d\\n", kqueue_fd );  /* OrbisDesk W202, 05.10 */
#endif
'''),
    # W268 (W266: NFS Underground 2 stalled 1-4 s in explorer's world until a pad or key event): server timers that
    # fire late and poll() waits longer than asked. Read only.
    ('''static int get_next_timeout( struct timespec *ts )
{''',
     '''#ifdef __ORBIS__
/* OrbisDesk W268 (W266: NFS Underground 2 stalled until a pad or key event): server timers that expire more than
 * 50 ms late and poll() waits that last more than 50 ms past their timeout; the first 20 of each, then every 100th */
static unsigned int pw_late_timers, pw_late_wakes;
static timeout_t pw_poll_start;

extern int pw_trace_enabled( void );  /* alpha-1: W268's lines, traces only (platform/ps4/pw_trace.h) */

static void pw_late_timer( const char *list, timeout_t late, void *callback )
{
    if (late > 50 * 10000 && pw_trace_enabled() && (pw_late_timers++ < 20 || !(pw_late_timers % 100)))
        fprintf( stderr, "PWSERVER late_timer n=%u late_ms=%lld list=%s callback=%p\\n", pw_late_timers,
                 (long long)(late / 10000), list, callback );
}
#endif

static int get_next_timeout( struct timespec *ts )
{'''),
    ('''            if (timeout->when <= current_time)
            {
''',
     '''            if (timeout->when <= current_time)
            {
#ifdef __ORBIS__
                pw_late_timer( "abs", current_time - timeout->when, (void *)timeout->callback );  /* W268 */
#endif
'''),
    ('''            if (-timeout->when <= monotonic_time)
            {
''',
     '''            if (-timeout->when <= monotonic_time)
            {
#ifdef __ORBIS__
                pw_late_timer( "rel", monotonic_time + timeout->when, (void *)timeout->callback );  /* W268 */
#endif
'''),
    ('''        ret = poll( pollfd, nb_users, timeout );
        set_current_time();
''',
     '''#ifdef __ORBIS__
        pw_poll_start = pw_trace_enabled() ? monotonic_counter() : 0;  /* W268; alpha-1: no clock read without traces */
#endif
        ret = poll( pollfd, nb_users, timeout );
        set_current_time();
#ifdef __ORBIS__
        if (pw_poll_start && timeout >= 0 && (monotonic_time - pw_poll_start) / 10000 > (timeout_t)timeout + 50 &&
            (pw_late_wakes++ < 20 || !(pw_late_wakes % 100)))
            fprintf( stderr, "PWSERVER late_wake n=%u asked_ms=%d took_ms=%lld ret=%d users=%d\\n", pw_late_wakes,
                     timeout, (long long)((monotonic_time - pw_poll_start) / 10000), ret, nb_users );
#endif
'''),
    ('''void main_loop(void)
{
    int i, ret, timeout;
''',
     '''void main_loop(void)
{
    int i, ret, timeout;
#ifdef __ORBIS__
    pthread_t watch;
    int watch_rc = pthread_create( &watch, NULL, pw_server_watch, NULL );

    fprintf( stderr, "PWSERVER watch rc=%d\\n", watch_rc );
    if (!watch_rc) pthread_detach( watch );
#endif
'''),
    # LockFile/LockFileEx (docs/SEAMONKEY_FILE_LOCKS.md; 04.12: SeaMonkey's NS_ERROR_STORAGE_BUSY on YouTube): the SDK's
    # struct flock and F_RDLCK/F_WRLCK are Linux's and reached the kernel unchanged, so every byte-range lock failed with
    # EINVAL (STATUS_INVALID_PARAMETER). The two calls go through pw_wine_fcntl_lock (platform/ps4/pw_wine_fs.c).
    ('''static int set_unix_lock( struct fd *fd, file_pos_t start, file_pos_t end, int type )
{''',
     '''#ifdef __ORBIS__
#define PW_LOCK_FCNTL pw_wine_fcntl_lock  /* OrbisDesk: the kernel's struct flock (tools/build-wine-delete-server.py) */
extern int pw_wine_fcntl_lock( int fd, int cmd, struct flock *lock );
#else
#define PW_LOCK_FCNTL fcntl
#endif

static int set_unix_lock( struct fd *fd, file_pos_t start, file_pos_t end, int type )
{'''),
    ('''        if (fcntl( fd->unix_fd, F_SETLK, &fl ) != -1) return 1;''',
     '''        if (PW_LOCK_FCNTL( fd->unix_fd, F_SETLK, &fl ) != -1) return 1;'''),
    ('''            if (fcntl( fd->unix_fd, F_GETLK, &fl ) != -1)''',
     '''            if (PW_LOCK_FCNTL( fd->unix_fd, F_GETLK, &fl ) != -1)''')):
    if fd_text.count(old)!=1:raise SystemExit('Unexpected context in server/fd.c: '+old[:60])
    fd_text=fd_text.replace(old,new)
# 05.10 (GTA IV at 10-15 fps, run-0060 of 05.00: NtSetEvent ~120 us per call, the in-process server's main loop
# "PWSERVER poll_loop epoll_fd=-1"): Linux epoll does not exist on the console, so every server wake was a poll() over
# the whole descriptor table (257-320 descriptors in that run, one request socket and wait pipe per Windows thread),
# which the FreeBSD 9 kernel scans and clears in full on each call. The console's libkernel exports kqueue/kevent
# (the SDK has no <sys/event.h>), so the server waits there: one kevent call returns only ready descriptors.
# A descriptor kqueue refuses stays on a small poll() next to the kqueue descriptor; any kqueue failure falls back to
# the old poll loop. /data/orbisdesk/server-kqueue.txt with "0" keeps the old loop (A/B on the same build).
# With traces or performance summaries on, "PWSERVER loop" reports the main loop's busy share every 5 s.
from wine_server_kqueue import apply as apply_server_kqueue
fd_text=apply_server_kqueue(fd_text)
# Only the two constructors initialize request_retry. A completed image can
# remove its poll slot later without discarding an existing timeout owner.
fd_init = '\n    fd->poll_index = -1;'
if fd_text.count(fd_init) != 2: raise SystemExit('Unexpected fd initializers')
selected.write_text(fd_text.replace(fd_init, fd_init + '''
#ifdef __ORBIS__
    fd->request_retry = NULL;
#endif'''))
command=[str(selected) if arg==str(source) else str(obj) if arg==str(ROOT/'build/wine-server/fd.o') else arg for arg in entry['command']]
with (work/'compile.log').open('w') as log:subprocess.run(command,cwd=ROOT/'.deps/wine/ps4-unix',stdout=log,stderr=subprocess.STDOUT,check=True)
# Phase 8: server/sock.c, as described above
sock_entry=next(e for e in base['results'] if e['unit']=='sock')
sock_source=ROOT/'.deps/wine/ps4-overlay/server/sock.c'
if sha(sock_source)!=sock_entry['source_sha256']:raise SystemExit('Server sock source changed from proven input')
sock_text=sock_source.read_text()
for old,new in (('    fcntl(sockfd, F_SETFL, O_NONBLOCK); /* make socket nonblocking */',
                 '    pw_wine_socket_nonblock( sockfd ); /* make socket nonblocking (OrbisDesk phase 8) */'),
                ('        fcntl( acceptfd, F_SETFL, O_NONBLOCK );',
                 '        pw_wine_socket_nonblock( acceptfd ); /* OrbisDesk phase 8 */'),
                ('    fcntl( unix_fd, F_SETFL, O_NONBLOCK ); /* make socket nonblocking */',
                 '    pw_wine_socket_nonblock( unix_fd ); /* make socket nonblocking (OrbisDesk phase 8) */'),
                ('    r = recv( get_unix_fd(fd), buffer, sizeof(buffer), MSG_DONTWAIT );',
                 '    r = recv( get_unix_fd(fd), buffer, sizeof(buffer), pw_wine_kernel_msg_flags( MSG_DONTWAIT ) ); /* OrbisDesk phase 8 */')):
    if sock_text.count(old)!=1:raise SystemExit('Unexpected context in server/sock.c: '+old[:60])
    sock_text=sock_text.replace(old,new)
sock_selected=work/'sock.c';sock_selected.write_text(sock_text);sock_obj=work/'sock.o'
sock_command=[str(sock_selected) if arg==str(sock_source) else str(sock_obj) if arg==str(ROOT/'build/wine-server/sock.o') else arg
              for arg in sock_entry['command']]
if str(sock_obj) not in sock_command or str(sock_selected) not in sock_command:raise SystemExit('sock.o recipe changed')
with (work/'sock-compile.log').open('w') as log:
    subprocess.run(sock_command,cwd=ROOT/'.deps/wine/ps4-unix',stdout=log,stderr=subprocess.STDOUT,check=True)
# W186: server/thread.c. Another thread's context needs that thread stopped, which the server
# asks for with SIGUSR1; the console has no thread-directed signal (W064, ptrace.c), so the
# request stayed STATUS_PENDING and GetThreadContext/SetThreadContext waited for good. Pale
# Moon's hang monitor does that while holding a lock its UI thread needs: W184/W185 froze with
# "RtlpWaitForCriticalSection … blocked by 0050" right after "thread_signal unavailable … sig=10".
# When the signal cannot be sent, the pending context is dropped as for a thread that died
# (cleanup_thread) and the context request fails with STATUS_UNSUCCESSFUL. SuspendThread itself
# is unchanged: the thread still stops at its next server call.
thread_entry=next(e for e in base['results'] if e['unit']=='thread')
thread_source=ROOT/'.deps/wine/source/server/thread.c'
if sha(thread_source)!=thread_entry['source_sha256']:raise SystemExit('Server thread source changed from proven input')
thread_text=thread_source.read_text()
for old,new in (
    ('''    if (is_process_init_done(thread->process)) send_thread_signal( thread, SIGUSR1 );''',
     '''    if (is_process_init_done(thread->process) && !send_thread_signal( thread, SIGUSR1 ))
    {
#ifdef __ORBIS__
        /* OrbisDesk W186: no signal reaches the thread here (tools/build-wine-delete-server.py) */
        thread->context->status = STATUS_UNSUCCESSFUL;
        signal_sync( thread->context->sync );
        release_object( thread->context );
        thread->context = NULL;
#endif
    }'''),
    ('''            if (thread != current) stop_thread( thread );''',
     '''            if (thread != current) stop_thread( thread );
            if (thread != current && !thread->context) set_error( STATUS_UNSUCCESSFUL );  /* OrbisDesk W186 */'''),
    ('''        if (thread != current) stop_thread( thread );
        else if (flags) set_thread_context( thread, &contexts[CTX_NATIVE], flags );''',
     '''        if (thread != current) stop_thread( thread );
        else if (flags) set_thread_context( thread, &contexts[CTX_NATIVE], flags );
        if (thread != current && !thread->context) set_error( STATUS_UNSUCCESSFUL );  /* OrbisDesk W186 */'''),
    # W278 (W276: SetThreadAffinityMask failed with ENOSYS, "can't map error Function not implemented"): the SDK's
    # sched_setaffinity is Linux's; a thread's cores are set through libkernel (platform/ps4/pw_wine_threads.c)
    ('''int set_thread_affinity( struct thread *thread, affinity_t affinity )
{
    int ret = 0;
#ifdef HAVE_SCHED_SETAFFINITY''',
     '''int set_thread_affinity( struct thread *thread, affinity_t affinity )
{
    int ret = 0;
#ifdef __ORBIS__
    if (thread->unix_tid != -1)
    {
        extern int pw_wine_thread_setaffinity( long tid, unsigned long long mask );
        ret = pw_wine_thread_setaffinity( thread->unix_tid, affinity );
    }
#elif defined(HAVE_SCHED_SETAFFINITY)'''),
    # 04.25 (run-0224, run-0229: the title ran out of descriptors, most of them threads' pipes; docs/SEAMONKEY_DESCRIPTORS.md):
    # a thread made by NtCreateThreadEx may send one end of a Unix socket pair as its request fd, already non-blocking
    # (tools/prepare-wine-boot.py, ntdll thread.c); fcntl may refuse a socket on the console, so it gets the same
    # fallback as the server's other sockets. Its replies go back on the same descriptor (reply_fd -2).
    ('''DECL_HANDLER(new_thread)
{''',
     '''#ifdef __ORBIS__
extern int pw_wine_socket_nonblock( int fd );  /* OrbisDesk 04.25 (platform/ps4/pw_wine_net.c) */
#endif
DECL_HANDLER(new_thread)
{'''),
    ('''    else if (request_fd == -1 || fcntl( request_fd, F_SETFL, O_NONBLOCK ) == -1)''',
     '''#ifdef __ORBIS__
    else if (request_fd == -1 || (fcntl( request_fd, F_SETFL, O_NONBLOCK ) == -1 &&
                                  pw_wine_socket_nonblock( request_fd ) == -1))  /* OrbisDesk 04.25 */
#else
    else if (request_fd == -1 || fcntl( request_fd, F_SETFL, O_NONBLOCK ) == -1)
#endif'''),
    ('''static int init_thread( struct thread *thread, int reply_fd, int wait_fd )
{''',
     '''static int init_thread( struct thread *thread, int reply_fd, int wait_fd )
{
#ifdef __ORBIS__
    /* OrbisDesk 04.25: replies on the thread's request socket (tools/build-wine-delete-server.py) */
    if (reply_fd == -2 && thread->request_fd && !thread->reply_fd)
    {
        if ((wait_fd = thread_get_inflight_fd( thread, wait_fd )) == -1)
        {
            set_error( STATUS_TOO_MANY_OPENED_FILES );
            return 0;
        }
        thread->reply_fd = (struct fd *)grab_object( thread->request_fd );
        thread->wait_fd  = create_anonymous_fd( &thread_fd_ops, wait_fd, &thread->obj, 0 );
        return thread->wait_fd != NULL;
    }
#endif''')):
    if thread_text.count(old)!=1:raise SystemExit('Unexpected context in server/thread.c: '+old[:60])
    thread_text=thread_text.replace(old,new)
# 05.12: check_wait under the in-process device lock; the device and alert ids through the mailbox, only for
# clients in this process (tools/wine_inproc_sync.py)
import wine_inproc_sync
thread_text=wine_inproc_sync.server_thread(thread_text)
thread_selected=work/'thread.c';thread_selected.write_text(thread_text);thread_obj=work/'thread.o'
thread_command=[str(thread_selected) if arg==str(thread_source) else str(thread_obj) if arg==str(ROOT/'build/wine-server/thread.o') else arg
                for arg in thread_entry['command']]
if str(thread_obj) not in thread_command or str(thread_selected) not in thread_command:raise SystemExit('thread.o recipe changed')
with (work/'thread-compile.log').open('w') as log:
    subprocess.run(thread_command,cwd=ROOT/'.deps/wine/ps4-unix',stdout=log,stderr=subprocess.STDOUT,check=True)
# W190: server/registry.c. The server writes the registry to disk every 30 s and when it shuts
# down; the console kills the title, so a change made in the last 30 s was lost (W189: winecfg's
# theme, OK about 7 s before the app was quit, came back as the old one). RegFlushKey did nothing
# (flush_key). On the console flush_key writes the changed branches as Windows does, and the
# periodic save runs every 5 s; save_branch writes only branches that changed.
registry_entry=next(e for e in base['results'] if e['unit']=='registry')
registry_source=ROOT/'.deps/wine/source/server/registry.c'
if sha(registry_source)!=registry_entry['source_sha256']:raise SystemExit('Server registry source changed from proven input')
registry_text=registry_source.read_text()
for old,new in (
    ('''static const timeout_t save_period = 30 * -TICKS_PER_SEC;  /* delay between periodic saves */''',
     '''#ifdef __ORBIS__
/* OrbisDesk W190: the console kills the title without a server shutdown (tools/build-wine-delete-server.py) */
static const timeout_t save_period = 5 * -TICKS_PER_SEC;  /* delay between periodic saves */
#else
static const timeout_t save_period = 30 * -TICKS_PER_SEC;  /* delay between periodic saves */
#endif'''),
    ('''    save_all_subkeys( key, f );
    ret = !fclose(f);''',
     '''    save_all_subkeys( key, f );
#ifdef __ORBIS__
    /* OrbisDesk PoP D.7 (hardware 2026-11-13 and 14: a console restart while the title ran left system.reg,
     * user.reg and userdef.reg at 0 bytes, and Wine's boot stopped): the temporary file reaches the disk before
     * it replaces the old one (tools/build-wine-delete-server.py) */
    if (!fflush( f )) fsync( fileno( f ));
#endif
    ret = !fclose(f);'''),
    ('''        if (!lstat( filename, &st ) && (!S_ISREG(st.st_mode) || st.st_nlink > 1))''',
     '''#ifdef __ORBIS__
        /* OrbisDesk PoP D.7 (hardware 2026-11-14: system.reg at 0 bytes again after a forced restart, with the
         * fsync below in place): this branch truncates the file and writes it in place, and the SDK's struct
         * stat does not match the kernel's (native/wine_hardware.c, W230), so st_nlink is not reliable; the
         * prefix's registry files are plain files, always replaced through a temporary one */
        if (0 && !lstat( filename, &st ))
#else
        if (!lstat( filename, &st ) && (!S_ISREG(st.st_mode) || st.st_nlink > 1))
#endif'''),
    ('''        /* we don't need to do anything here with the current implementation */
        release_object( key );''',
     '''#ifdef __ORBIS__
        /* OrbisDesk W190: write the changed branches now; the title is killed, not shut down */
        flush_registry();
#endif
        release_object( key );''')):
    if registry_text.count(old)!=1:raise SystemExit('Unexpected context in server/registry.c: '+old[:60])
    registry_text=registry_text.replace(old,new)
registry_selected=work/'registry.c';registry_selected.write_text(registry_text);registry_obj=work/'registry.o'
registry_command=[str(registry_selected) if arg==str(registry_source) else str(registry_obj) if arg==str(ROOT/'build/wine-server/registry.o') else arg
                  for arg in registry_entry['command']]
if str(registry_obj) not in registry_command or str(registry_selected) not in registry_command:raise SystemExit('registry.o recipe changed')
with (work/'registry-compile.log').open('w') as log:
    subprocess.run(registry_command,cwd=ROOT/'.deps/wine/ps4-unix',stdout=log,stderr=subprocess.STDOUT,check=True)
# W195: server/ptrace.c. SIGUSR1 (suspend, another thread's context) goes to the one thread
# through pw_wine_thread_kill (platform/ps4/pw_wine_threads.c: kernel id to pthread_t, then
# libkernel's pthread_kill). W194: Mono (The Lost Forest, Unity) stops other threads for its
# GC with SuspendThread/GetThreadContext; without the signal the request failed (W186) and was
# retried for good ("thread_signal unavailable thread=004c sig=10", about 17 800 times). Other
# signals stay unavailable as in W064 (SIGQUIT to a running thread had ended the title).
ptrace_entry=next(e for e in base['results'] if e['unit']=='ptrace')
ptrace_source=ROOT/'.deps/wine/ps4-overlay/server/ptrace.c'
if sha(ptrace_source)!=ptrace_entry['source_sha256']:raise SystemExit('Server ptrace source changed from proven input')
ptrace_text=ptrace_source.read_text()
for old,new in (
    ('''#ifdef __ORBIS__
        fprintf( stderr, "PWBOOT thread_signal unavailable thread=%04x sig=%d\\n", thread->id, sig );
        errno = ENOSYS;
#else''',
     '''#ifdef __ORBIS__
        extern int pw_wine_thread_kill( int pid, long tid, int sig );
        extern int pw_wine_thread_quit_ready(void);
        /* 04.52: SIGQUIT is now thread-directed through the proven raw signal
         * entry, never the W064 process-wide kill fallback. Without that entry
         * preserve the failure; the guest must retain its code mappings. */
        extern volatile int pw_request_stage, pw_request_detail;   /* request.c; 05.24 */
        if (sig == SIGUSR1 || (sig == SIGQUIT && pw_wine_thread_quit_ready()))
        {
            int stage = pw_request_stage, detail = pw_request_detail;

            /* 05.24: rstage 5 | sig << 8 and the target thread's id while the signal is sent (pw_server_watch) */
            pw_request_stage = 5 | (sig << 8);
            pw_request_detail = thread->id;
            ret = pw_wine_thread_kill( thread->unix_pid, thread->unix_tid, sig );
            pw_request_stage = stage;
            pw_request_detail = detail;
        }
        else
        {
            fprintf( stderr, "PWBOOT thread_signal unavailable thread=%04x sig=%d\\n", thread->id, sig );
            errno = ENOSYS;
        }
#else'''),):
    if ptrace_text.count(old)!=1:raise SystemExit('Unexpected context in server/ptrace.c: '+old[:60])
    ptrace_text=ptrace_text.replace(old,new)
ptrace_selected=work/'ptrace.c';ptrace_selected.write_text(ptrace_text);ptrace_obj=work/'ptrace.o'
ptrace_command=[str(ptrace_selected) if arg==str(ptrace_source) else str(ptrace_obj) if arg==str(ROOT/'build/wine-server/ptrace.o') else arg
                for arg in ptrace_entry['command']]
if str(ptrace_obj) not in ptrace_command or str(ptrace_selected) not in ptrace_command:raise SystemExit('ptrace.o recipe changed')
with (work/'ptrace-compile.log').open('w') as log:
    subprocess.run(ptrace_command,cwd=ROOT/'.deps/wine/ps4-unix',stdout=log,stderr=subprocess.STDOUT,check=True)
# W279 (W278: NFS Underground 2 called SetProcessAffinityMask(1); once thread affinity worked, that put every thread
# of the title on core 0, explorer and the server included, and its own new threads still went to the core its guest
# was kept on, so it ran on two cores again and crashed): programs run as guests of this one process, so a process
# affinity change is refused with STATUS_ACCESS_DENIED and traced; a thread's own affinity still applies.
process_entry=next(e for e in base['results'] if e['unit']=='process')
process_source=next(p for p in (ROOT/'.deps/wine/ps4-overlay/server/process.c',ROOT/'.deps/wine/source/server/process.c')
                    if p.exists() and sha(p)==process_entry['source_sha256'])
process_text=process_source.read_text()
old='''        if (req->mask & SET_PROCESS_INFO_AFFINITY) set_process_affinity( process, req->affinity );'''
if process_text.count(old)!=1:raise SystemExit('Unexpected context in server/process.c: '+old[:60])
process_text=process_text.replace(old,'''#ifdef __ORBIS__
        if (req->mask & SET_PROCESS_INFO_AFFINITY)
        {
            /* OrbisDesk W279: one process holds every program (tools/build-wine-delete-server.py) */
            fprintf( stderr, "PWTHREAD process_affinity refused mask=%llx by thread %04x\\n",
                     (unsigned long long)req->affinity, current ? current->id : 0 );
            set_error( STATUS_ACCESS_DENIED );
        }
#else
        if (req->mask & SET_PROCESS_INFO_AFFINITY) set_process_affinity( process, req->affinity );
#endif''')
process_selected=work/'process.c';process_selected.write_text(process_text);process_obj=work/'process.o'
process_command=[str(process_selected) if arg==str(process_source) else str(process_obj) if arg==str(ROOT/'build/wine-server/process.o') else arg
                 for arg in process_entry['command']]
if str(process_obj) not in process_command or str(process_selected) not in process_command:raise SystemExit('process.o recipe changed')
with (work/'process-compile.log').open('w') as log:
    subprocess.run(process_command,cwd=ROOT/'.deps/wine/ps4-unix',stdout=log,stderr=subprocess.STDOUT,check=True)
# PoP D.7: server/request.c. read_request reads a client's request in a loop that ends on EAGAIN, so it relies on
# the request fd being non-blocking. A separate process's threads hand their request fds over the bridge socket
# (native/pop_loader_spawn.h); hardware 2026-11-13 (Tony Hawk's launcher, separate, starting its DirectInput and
# XInput threads) left the whole title frozen with "PWSERVER stuck_s=60 kind=fd func=thread_poll_event ... req=-1":
# the server sat in read() on such an fd. Each read now first asks poll() with no wait; nothing to read is EAGAIN,
# as on a non-blocking fd, so the server never blocks on a client.
request_entry=next(e for e in base['results'] if e['unit']=='request')
request_source=ROOT/'.deps/wine/ps4-overlay/server/request.c'
if sha(request_source)!=request_entry['source_sha256']:raise SystemExit('Server request source changed from proven input')
request_text=request_source.read_text()
for old,new in (
    ("""void read_request( struct thread *thread )
{
    int ret;
""","""#ifdef __ORBIS__
/* OrbisDesk PoP D.7: read() on a client fd only when poll() says there is data (tools/build-wine-delete-server.py) */
/* PoP D.7 (hardware 2026-11-13, d29: still "stuck ... func=thread_poll_event client=0000 req=-1" with Tony Hawk's
 * launcher in a separate process): where a request read stands, reported by pw_server_watch (fd.c). 1 = poll,
 * 2 | revents << 8 = read after poll answered, 0 = not reading */
volatile int pw_request_stage, pw_request_fd;
volatile int pw_request_detail;   /* 05.24: the signalled thread's id, for pw_server_watch's traced detail */
#include <sys/ioctl.h>
#ifndef FIONREAD
#define FIONREAD 0x4004667f   /* FreeBSD sys/filio.h, _IOR('f', 127, int); the SDK headers have Linux's only */
#endif
extern void pw_defer_request( struct fd *fd );
static ssize_t pw_request_read( struct thread *thread, void *buffer, size_t size, int header )
{
    struct fd *request_fd = thread->request_fd;
    int fd = get_unix_fd( request_fd );
    struct pollfd pfd = { fd, POLLIN, 0 };
    ssize_t ret;

    pw_request_fd = fd;
    pw_request_stage = 1;
    if (poll( &pfd, 1, 0 ) <= 0 || !(pfd.revents & (POLLIN | POLLHUP | POLLERR)))
        goto retry;
    /* PoP D.7 (hardware 2026-11-13, d30: "rstage=102 rfd=195", poll() answered POLLIN for a separate process's
     * request pipe and read() then blocked the server): read no more than the kernel says is waiting. Nothing
     * waiting is EAGAIN, as on a non-blocking descriptor; a descriptor without FIONREAD keeps the plain read. */
    {
        int waiting = -1;

        if (!ioctl( fd, FIONREAD, &waiting ))
        {
            if (waiting <= 0 || (header && (size_t)waiting < size))
            {
                static unsigned int reported;
                extern int pw_trace_enabled( void );  /* alpha 2: platform/ps4/pw_trace.h */

                if (pw_trace_enabled() && (++reported <= 16 || !(reported % 256)))
                    fprintf( stderr, "PWSERVER request_deferred fd=%d revents=%x waiting=%d header=%d "
                             "client=%04x req=%d remaining=%u total=%u n=%u\\n",
                             fd, pfd.revents, waiting, header, thread->id,
                             header ? -1 : (int)thread->req.request_header.req,
                             header ? 0 : thread->req_toread,
                             header ? 0 : thread->req.request_header.request_size, reported );
                if (pfd.revents & (POLLHUP | POLLERR))
                {
                    pw_request_stage = 0;
                    return 0;
                }
                goto retry;
            }
            if ((size_t)waiting < size) size = waiting;
        }
    }
    pw_request_stage = 2 | (pfd.revents << 8);
    ret = read( fd, buffer, size );
    pw_request_stage = 0;
    return ret;

retry:
    pw_request_stage = 0;
    pw_defer_request( request_fd );
    errno = EWOULDBLOCK;
    return -1;
}
#define REQUEST_READ(thread, buffer, size, header) pw_request_read( thread, buffer, size, header )
#else
#define REQUEST_READ(thread, buffer, size, header) read( get_unix_fd( (thread)->request_fd ), buffer, size )
#endif

void read_request( struct thread *thread )
{
    int ret;
"""),
    ('''read( get_unix_fd( thread->request_fd ), &thread->req,
                         sizeof(thread->req) )''',
     '''REQUEST_READ( thread, &thread->req, sizeof(thread->req), 1 )'''),
    ('''read( get_unix_fd( thread->request_fd ),
                    (char *)thread->req_data + thread->req.request_header.request_size
                      - thread->req_toread,
                    thread->req_toread )''',
     '''REQUEST_READ( thread,
                            (char *)thread->req_data + thread->req.request_header.request_size
                              - thread->req_toread,
                            thread->req_toread, 0 )'''),
    # 05.24 (The Lost Forest, W303 run-0007, run-0008 on 04.44 and run-0019 on 05.22, "stuck ... req=29" = select;
    # Age of Empires II closed by the overlay, performance-05.23 run-0021, "stuck ... req=8" = terminate_thread: the
    # whole title froze with "PWSERVER stuck_s=20.. kind=fd func=thread_poll_event rstage=0", and the overlay's renderer
    # question went unanswered, "renderer no responde"). Both requests can signal another thread (send_thread_signal:
    # SIGUSR1 to suspend, SIGQUIT to end), which takes the native thread table's lock; platform/ps4/pw_wine_threads.c
    # now keeps those signals out of a thread that holds it. Here: rstage says where a request stands (3 | req << 8 in
    # its handler, 4 writing its reply, 5 | sig << 8 signalling a thread, its id as the traced "arg"), and with traces
    # the watchdog adds the descriptor's queues ("PWSERVER stuck_detail"). Reply writes also never block now (D.7 above:
    # the server relies on non-blocking descriptors, which a separate process's do not guarantee): only what poll() and
    # FIONSPACE say the descriptor takes now; the rest waits for POLLOUT through write_reply, as Wine already does for a
    # reply's data.
    ('''/* write the remaining part of the reply */
void write_reply( struct thread *thread )
{
    int ret;

    if ((ret = write( get_unix_fd( thread->reply_fd ),
                      (char *)thread->reply_data + thread->reply_size - thread->reply_towrite,
                      thread->reply_towrite )) >= 0)''',
     '''#ifdef __ORBIS__
/* OrbisDesk 05.24: a reply write that never blocks the server (tools/build-wine-delete-server.py) */
#include <sys/uio.h>
#include <sys/ioctl.h>
#define PW_FIONSPACE 0x40046676   /* FreeBSD sys/filio.h, _IOR('f', 118, int): free space in the send queue */
extern volatile int pw_request_stage, pw_request_fd, pw_request_detail;   /* defined with read_request below */
/* writes no more than the descriptor can take now: nothing (EWOULDBLOCK) unless poll() says it can take data, and
 * no more than FIONSPACE says is free, so a write on a blocking descriptor returns at once (count is 1 or 2) */
static ssize_t pw_reply_write( int fd, struct iovec *vec, int count )
{
    struct pollfd pfd = { fd, POLLOUT, 0 };
    struct iovec capped[2];
    size_t total = 0, left;
    int space = -1, i, n = 0;

    if (poll( &pfd, 1, 0 ) <= 0 || !(pfd.revents & (POLLOUT | POLLHUP | POLLERR)))
    {
        errno = EWOULDBLOCK;
        return -1;
    }
    if (pfd.revents & (POLLHUP | POLLERR)) return writev( fd, vec, count );  /* EPIPE: the client is gone */
    for (i = 0; i < count; i++) total += vec[i].iov_len;
    if (!ioctl( fd, PW_FIONSPACE, &space ) && space >= 0 && (size_t)space < total)
    {
        if (!space)
        {
            errno = EWOULDBLOCK;
            return -1;
        }
        for (i = 0, left = space; i < count && left; i++)
        {
            capped[n] = vec[i];
            if (capped[n].iov_len > left) capped[n].iov_len = left;
            left -= capped[n++].iov_len;
        }
        return writev( fd, capped, n );
    }
    return writev( fd, vec, count );
}
static ssize_t pw_reply_write1( int fd, void *data, size_t size )
{
    struct iovec vec = { data, size };
    return pw_reply_write( fd, &vec, 1 );
}
#define REPLY_WRITE(fd, data, size) pw_reply_write1( fd, data, size )
#else
#define REPLY_WRITE(fd, data, size) write( fd, data, size )
#endif

/* write the remaining part of the reply */
void write_reply( struct thread *thread )
{
    int ret;

    if ((ret = REPLY_WRITE( get_unix_fd( thread->reply_fd ),
                      (char *)thread->reply_data + thread->reply_size - thread->reply_towrite,
                      thread->reply_towrite )) >= 0)'''),
    ('''/* send a reply to the current thread */
static void send_reply( union generic_reply *reply )
{
    int ret;

    if (!current->reply_size)''',
     '''/* send a reply to the current thread */
static void send_reply( union generic_reply *reply )
{
    int ret;

#ifdef __ORBIS__
    {
        /* OrbisDesk 05.24: the reply goes out without blocking; what does not fit waits for POLLOUT */
        struct iovec vec[2] = { { reply, sizeof(*reply) }, { current->reply_data, current->reply_size } };
        size_t total = sizeof(*reply) + current->reply_size, sent;
        ssize_t wrote;
        char *rest;

        pw_request_fd = get_unix_fd( current->reply_fd );
        pw_request_stage = 4;
        wrote = pw_reply_write( pw_request_fd, vec, current->reply_size ? 2 : 1 );
        pw_request_stage = 0;
        if (wrote < 0 && (errno == EWOULDBLOCK || errno == EAGAIN)) wrote = 0;
        if (wrote < 0)
        {
            if (errno == EPIPE) kill_thread( current, 0 );  /* normal death */
            else fatal_protocol_error( current, "reply write: %s\\n", strerror( errno ));
            return;
        }
        sent = wrote;
        if (sent == total)
        {
            free( current->reply_data );
            current->reply_data = NULL;
            return;
        }
        if (!(rest = malloc( total - sent )))
        {
            fatal_protocol_error( current, "reply write: out of memory\\n" );
            return;
        }
        if (sent < sizeof(*reply))
        {
            memcpy( rest, (char *)reply + sent, sizeof(*reply) - sent );
            if (current->reply_size)
                memcpy( rest + sizeof(*reply) - sent, current->reply_data, current->reply_size );
        }
        else memcpy( rest, (char *)current->reply_data + (sent - sizeof(*reply)), total - sent );
        {
            static unsigned int deferred;
            extern int pw_trace_enabled( void );

            if (pw_trace_enabled() && (++deferred <= 16 || !(deferred % 256)))
                fprintf( stderr, "PWSERVER reply_deferred client=%04x req=%d sent=%u total=%u n=%u\\n", current->id,
                         (int)current->req.request_header.req, (unsigned int)sent, (unsigned int)total, deferred );
        }
        free( current->reply_data );
        current->reply_data = rest;
        current->reply_size = current->reply_towrite = total - sent;
        set_fd_events( current->reply_fd, POLLOUT );
        if (current->reply_fd != current->request_fd)  /* OrbisDesk 04.25: one socket */
            set_fd_events( current->request_fd, 0 );
        return;
    }
#endif
    if (!current->reply_size)'''),
    ('''    if (req < REQ_NB_REQUESTS)
        req_handlers[req]( &current->req, &reply );
    else
        set_error( STATUS_NOT_IMPLEMENTED );
''','''#ifdef __ORBIS__
    pw_request_stage = 3 | ((int)req << 8);   /* OrbisDesk 05.24: in the handler, for pw_server_watch */
    pw_request_detail = 0;
#endif
    if (req < REQ_NB_REQUESTS)
        req_handlers[req]( &current->req, &reply );
    else
        set_error( STATUS_NOT_IMPLEMENTED );
#ifdef __ORBIS__
    pw_request_stage = 0;
#endif
''')):
    if request_text.count(old)!=1:raise SystemExit('Unexpected context in server/request.c: '+old[:60])
    request_text=request_text.replace(old,new)
if '#include <poll.h>' not in request_text:
    request_text=request_text.replace('#include <errno.h>\n','#include <errno.h>\n#include <poll.h>\n#include <sys/ioctl.h>\n',1)
    if '#include <poll.h>' not in request_text:raise SystemExit('server/request.c: no errno.h include to follow')
request_selected=work/'request.c';request_selected.write_text(request_text);request_obj=work/'request.o'
request_command=[str(request_selected) if arg==str(request_source) else str(request_obj) if arg==str(ROOT/'build/wine-server/request.o') else arg
                 for arg in request_entry['command']]
if str(request_obj) not in request_command or str(request_selected) not in request_command:raise SystemExit('request.o recipe changed')
with (work/'request-compile.log').open('w') as log:
    subprocess.run(request_command,cwd=ROOT/'.deps/wine/ps4-unix',stdout=log,stderr=subprocess.STDOUT,check=True)
diag_units={}
# 05.12: inproc syncs that the server can wait on, and event/mutex/semaphore requests that accept them
# (separate processes and mixed waits keep working; tools/wine_inproc_sync.py)
for name,patch in wine_inproc_sync.SERVER_UNITS:
    diag_entry=next(e for e in base['results'] if e['unit']==name)
    diag_source=ROOT/'.deps/wine/source/server'/(name+'.c')
    if sha(diag_source)!=diag_entry['source_sha256']:raise SystemExit('Server '+name+' source changed from proven input')
    diag_selected=work/(name+'.c');diag_selected.write_text(patch(diag_source.read_text()));diag_obj=work/(name+'.o')
    diag_command=[str(diag_selected) if arg==str(diag_source) else str(diag_obj) if arg==str(ROOT/'build/wine-server'/(name+'.o')) else arg
                  for arg in diag_entry['command']]
    if str(diag_obj) not in diag_command or str(diag_selected) not in diag_command:raise SystemExit(name+'.o recipe changed')
    with (work/(name+'-compile.log')).open('w') as log:
        subprocess.run(diag_command,cwd=ROOT/'.deps/wine/ps4-unix',stdout=log,stderr=subprocess.STDOUT,check=True)
    diag_units[name]={'obj':diag_obj,'original_source_sha256':sha(diag_source),'source_sha256':sha(diag_selected),
                      'object_sha256':sha(diag_obj),'command':diag_command}
units=[]
for unit in base['results']:
    original=ROOT/'build/wine-server'/(unit['unit']+'.o')
    if sha(original)!=unit['object_sha256']:raise SystemExit('Original server object changed: '+unit['unit'])
    units.append(obj if unit['unit']=='fd' else sock_obj if unit['unit']=='sock' else
                 thread_obj if unit['unit']=='thread' else registry_obj if unit['unit']=='registry' else
                 ptrace_obj if unit['unit']=='ptrace' else process_obj if unit['unit']=='process' else
                 request_obj if unit['unit']=='request' else
                 diag_units[unit['unit']]['obj'] if unit['unit'] in diag_units else original)
combined=work/'combined.o'
subprocess.run(['ld.lld','-r','-o',str(combined),*map(str,units)],check=True)
mapping=ROOT/'build/wine-server/namespace.txt'
namespaced=work/'inprocess.o'
subprocess.run(['objcopy','--redefine-syms='+str(mapping),str(combined),str(namespaced)],check=True)
report={'wine_commit':base['wine_commit'],'original_source_sha256':sha(source),'source_sha256':sha(selected),
        'fd_object_sha256':sha(obj),'object':str(namespaced.relative_to(ROOT)),'object_sha256':sha(namespaced),
        'namespace_sha256':sha(mapping),'original_units_verified':len(units),'command':command,
        'sock':{'original_source_sha256':sha(sock_source),'source_sha256':sha(sock_selected),
                'object_sha256':sha(sock_obj),'command':sock_command},
        'thread':{'original_source_sha256':sha(thread_source),'source_sha256':sha(thread_selected),
                  'object_sha256':sha(thread_obj),'command':thread_command},
        'registry':{'original_source_sha256':sha(registry_source),'source_sha256':sha(registry_selected),
                    'object_sha256':sha(registry_obj),'command':registry_command},
        'ptrace':{'original_source_sha256':sha(ptrace_source),'source_sha256':sha(ptrace_selected),
                  'object_sha256':sha(ptrace_obj),'command':ptrace_command},
        'request':{'original_source_sha256':sha(request_source),'source_sha256':sha(request_selected),
                   'object_sha256':sha(request_obj),'command':request_command}}
for name,info in diag_units.items():  # 'diag_' prefix: report['object'] is inprocess.o's path (build-wine-hardware.py)
    report['diag_'+name]={k:v for k,v in info.items() if k!='obj'}
(work/'report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report))
