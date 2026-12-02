#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""05.10 server kqueue loop (tools/wine_server_kqueue.py) on the host, against a simulated kevent.

The console kernel's kqueue cannot run on the host, so the generated C branch is compiled with a mock kqueue/kevent
(level-triggered, EV_RECEIPT receipts, configurable refusals, an emulator-like stub mode) and Wine's poll-user
bookkeeping (add_poll_user, set_fd_events, remove_poll_user). Checked: the start-up self-test and its stub refusal,
dispatch of only the ready users, a refused descriptor served by the small poll() next to the kqueue in the same
iteration, events -1 and removal, the control file, and the patch contexts against the PS4 server/fd.c when present.
"""
import pathlib, subprocess, sys, tempfile

r = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(r / 'tools'))
import wine_server_kqueue as k

branch = k.KQUEUE_BRANCH.split('#elif defined(USE_EPOLL)')[0]
assert branch.startswith('#ifdef __ORBIS__')
branch = branch[len('#ifdef __ORBIS__'):]

code = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
typedef long long timeout_t;
#define TICKS_PER_SEC 10000000
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
struct fd { int unix_fd; int poll_index; int hits; int last_event; };
static struct fd **poll_users;
static struct pollfd *pollfd;
static int nb_users, active_users, allocated_users;
static int pw_loop_stats_on, loops_left, accounted;
static timeout_t monotonic_counter( void ) { struct timespec ts; clock_gettime( CLOCK_MONOTONIC, &ts ); return ts.tv_sec * 10000000LL + ts.tv_nsec / 100; }
static void set_current_time( void ) {}
static int get_next_timeout( struct timespec *ts )
{
    if (loops_left-- <= 0) active_users = 0;  /* ends main_loop_epoll after the wanted iterations */
    ts->tv_sec = 0; ts->tv_nsec = 20 * 1000000;
    return 20;
}
static void pw_loop_account( const char *mode, timeout_t a, timeout_t b, int events ) { (void)mode; (void)a; (void)b; (void)events; accounted++; }
static void fd_poll_event( struct fd *fd, int event )
{
    char c;
    fd->hits++; fd->last_event = event;
    if (event & POLLIN) assert( read( fd->unix_fd, &c, 1 ) == 1 );
}

static int mock_poll( struct pollfd *fds, nfds_t n, int timeout );
#define kqueue mock_kqueue
#define kevent mock_kevent
#define poll mock_poll
''' + branch + r'''
#undef poll
#undef kqueue
#undef kevent
/* ---- mock kqueue: knotes over real descriptors, level-triggered ---- */
struct knote { uintptr_t ident; short filter; int enabled, used; void *udata; };
static struct knote knotes[64];
static int mock_kq_fd = -1, mock_stub, refused_fd = -1, kevent_calls;
int mock_kqueue( void )
{
    if (mock_stub) return 0;
    mock_kq_fd = open( "/dev/null", O_RDONLY );
    return mock_kq_fd;
}
static struct knote *find( uintptr_t ident, short filter )
{
    for (int i = 0; i < 64; i++) if (knotes[i].used && knotes[i].ident == ident && knotes[i].filter == filter) return &knotes[i];
    return NULL;
}
static int ready_knotes( struct pw_kevent *out, int max )
{
    int n = 0;
    for (int i = 0; i < 64 && n < max; i++)
    {
        struct pollfd p;
        if (!knotes[i].used || !knotes[i].enabled) continue;
        p.fd = (int)knotes[i].ident; p.events = knotes[i].filter == -1 ? POLLIN : POLLOUT; p.revents = 0;
        if (poll( &p, 1, 0 ) <= 0) continue;
        if (out)
        {
            memset( &out[n], 0, sizeof(out[n]) );
            out[n].ident = knotes[i].ident; out[n].filter = knotes[i].filter; out[n].udata = knotes[i].udata; out[n].data = 1;
            if (p.revents & POLLHUP) out[n].flags |= 0x8000;
        }
        n++;
    }
    return n;
}
int mock_kevent( int kq, const struct pw_kevent *ch, int nch, struct pw_kevent *ev, int nev, const struct timespec *ts )
{
    int receipts = 0, deadline_ms;
    kevent_calls++;
    if (mock_stub) return 0;
    assert( kq == mock_kq_fd );
    for (int i = 0; i < nch; i++)
    {
        struct knote *kn = find( ch[i].ident, ch[i].filter );
        int err = 0;
        if (ch[i].flags & 0x0002) { if (kn) kn->used = 0; else err = ENOENT; }
        else if (ch[i].flags & 0x0001)
        {
            if ((int)ch[i].ident == refused_fd) err = ENODEV;
            else
            {
                if (!kn) { for (int j = 0; j < 64; j++) if (!knotes[j].used) { kn = &knotes[j]; break; } }
                kn->used = 1; kn->ident = ch[i].ident; kn->filter = ch[i].filter; kn->udata = ch[i].udata;
                kn->enabled = !(ch[i].flags & 0x0008);
            }
        }
        else if (!kn) err = ENOENT;
        else { kn->udata = ch[i].udata; if (ch[i].flags & 0x0004) kn->enabled = 1; if (ch[i].flags & 0x0008) kn->enabled = 0; }
        if (err || (ch[i].flags & 0x0040))
        {
            if (nev <= receipts) { errno = err; if (err) return -1; continue; }
            memset( &ev[receipts], 0, sizeof(ev[receipts]) );
            ev[receipts].ident = ch[i].ident; ev[receipts].filter = ch[i].filter; ev[receipts].flags = 0x4000; ev[receipts].data = err;
            receipts++;
        }
    }
    if (receipts) return receipts;
    if (!nev) return 0;
    deadline_ms = ts ? (int)(ts->tv_sec * 1000 + ts->tv_nsec / 1000000) : 1000;
    for (int waited = 0;; waited++)
    {
        int n = ready_knotes( ev, nev );
        if (n || waited >= deadline_ms) return n;
        usleep( 1000 );
    }
}
static int mock_poll( struct pollfd *fds, nfds_t n, int timeout )
{
    for (int waited = 0;; waited++)
    {
        int ready = 0;
        for (nfds_t i = 0; i < n; i++)
        {
            fds[i].revents = 0;
            if (fds[i].fd == mock_kq_fd) { if (ready_knotes( NULL, 64 )) fds[i].revents = POLLIN; }
            else if (fds[i].fd >= 0) { struct pollfd p = fds[i]; if (poll( &p, 1, 0 ) > 0) fds[i].revents = p.revents; }
            if (fds[i].revents) ready++;
        }
        if (ready || waited >= timeout) return ready;
        usleep( 1000 );
    }
}
/* Wine's poll-user bookkeeping (server/fd.c), reduced */
static int add_poll_user( struct fd *fd )
{
    if (nb_users == allocated_users)
    {
        allocated_users = allocated_users ? allocated_users * 2 : 16;
        poll_users = realloc( poll_users, allocated_users * sizeof(*poll_users) );
        pollfd = realloc( pollfd, allocated_users * sizeof(*pollfd) );
        if (nb_users == 0) init_epoll();
    }
    pollfd[nb_users].fd = -1; pollfd[nb_users].events = 0; pollfd[nb_users].revents = 0;
    poll_users[nb_users] = fd; active_users++;
    return fd->poll_index = nb_users++;
}
static void set_fd_events( struct fd *fd, int events )
{
    int user = fd->poll_index;
    set_fd_epoll_events( fd, user, events );
    if (events == -1) { pollfd[user].fd = -1; pollfd[user].events = POLLERR; pollfd[user].revents = 0; }
    else { pollfd[user].fd = fd->unix_fd; pollfd[user].events = events; }
}
static void remove_poll_user( struct fd *fd )
{
    int user = fd->poll_index;
    remove_epoll_user( fd, user );
    pollfd[user].fd = -1; pollfd[user].events = 0; pollfd[user].revents = 0;
    active_users--;
}
static void run( int loops ) { int saved = active_users; loops_left = loops; main_loop_epoll(); active_users = saved; }

int main( void )
{
    struct fd f[3];
    int p[3][2], kept_fd;
    FILE *control;

    /* control file "0": the poll loop stays */
    control = fopen( PW_KQ_CONTROL_FILE, "w" ); fputs( "0\n", control ); fclose( control );
    init_epoll(); assert( kqueue_fd == -1 );
    unlink( PW_KQ_CONTROL_FILE );

    /* emulator-like stub: kqueue() returns 0, kevent() returns 0 -> self-test fails, descriptor 0 not closed */
    mock_stub = 1; kept_fd = dup( 0 );
    init_epoll(); assert( kqueue_fd == -1 ); assert( fcntl( 0, F_GETFD ) != -1 );
    close( kept_fd ); mock_stub = 0;

    for (int i = 0; i < 3; i++)
    {
        assert( !pipe( p[i] ) );
        memset( &f[i], 0, sizeof(f[i]) ); f[i].unix_fd = p[i][0];
        assert( add_poll_user( &f[i] ) == i );
    }
    assert( kqueue_fd == mock_kq_fd && kqueue_fd != -1 );   /* self-test passed at the first user */
    refused_fd = p[2][0];
    for (int i = 0; i < 3; i++) set_fd_events( &f[i], POLLIN );
    assert( pw_kq_state[0] == 1 && pw_kq_state[1] == 1 && pw_kq_state[2] == 2 && pw_kq_fallbacks == 1 );

    /* only the ready kqueue user is dispatched */
    assert( write( p[1][1], "x", 1 ) == 1 );
    run( 1 );
    assert( f[1].hits == 1 && (f[1].last_event & POLLIN) && !f[0].hits && !f[2].hits );

    /* a kqueue user and the refused (poll fallback) user ready together: both in one iteration */
    assert( write( p[0][1], "x", 1 ) == 1 && write( p[2][1], "x", 1 ) == 1 );
    run( 1 );
    assert( f[0].hits == 1 && f[2].hits == 1 && f[1].hits == 1 );

    /* unchanged events cost no kevent call */
    { int calls = kevent_calls; set_fd_events( &f[0], POLLIN ); assert( kevent_calls == calls ); }

    /* events -1: no more dispatch, the knotes are gone */
    set_fd_events( &f[1], -1 );
    assert( pw_kq_state[1] == 0 && !find( p[1][0], -1 ) && !find( p[1][0], -2 ) );
    assert( write( p[1][1], "x", 1 ) == 1 );
    run( 1 );
    assert( f[1].hits == 1 );
    /* and back to POLLIN: added again, the pending byte is delivered */
    set_fd_events( &f[1], POLLIN );
    run( 1 );
    assert( f[1].hits == 2 && pw_kq_state[1] == 1 );

    /* removing the fallback user ends the poll() fallback */
    remove_poll_user( &f[2] );
    assert( pw_kq_fallbacks == 0 && pw_kq_state[2] == 0 );
    remove_poll_user( &f[0] );
    assert( !find( p[0][0], -1 ) );

    /* POLLOUT is reported through EVFILT_WRITE */
    set_fd_events( &f[1], POLLOUT );
    { struct fd w = { p[1][1], 0, 0, 0 }; int user = add_poll_user( &w ); (void)user;
      set_fd_events( &w, POLLOUT ); run( 1 ); assert( w.hits == 1 && (w.last_event & POLLOUT) ); remove_poll_user( &w ); }
    assert( accounted == 0 );  /* stats only when enabled */
    puts( "PASS: kqueue self-test and stub refusal, control file, ready-only dispatch, poll fallback in the same "
          "iteration, events -1 and re-add, removal, POLLOUT" );
    return 0;
}
'''

with tempfile.TemporaryDirectory() as t:
    p = pathlib.Path(t)
    (p / 'check.c').write_text(code)
    control = p / 'server-kqueue.txt'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-parameter',
                    '-Werror', '-fsanitize=address,undefined', '-DPW_KQ_CONTROL_FILE="%s"' % control,
                    str(p / 'check.c'), '-o', str(p / 'check')], check=True)
    subprocess.run([str(p / 'check')], check=True)

# patch contexts: the real PS4 overlay server/fd.c, when this checkout has it
overlay = r / '.deps/wine/ps4-overlay/server/fd.c'
if overlay.exists():
    text = overlay.read_text()
    text = k.apply(text)
    assert 'kqueue_fd' in text and 'main_loop_epoll' in text and 'PWSERVER loop mode=' in text
    print('PASS: patch contexts apply to', overlay.relative_to(r))
else:
    print('SKIP: no .deps/wine/ps4-overlay/server/fd.c in this checkout')
