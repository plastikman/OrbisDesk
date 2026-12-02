"""05.10: the in-process wineserver waits with kqueue instead of poll() on the console.

Used by tools/build-wine-delete-server.py on the PS4 server/fd.c. Until 05.0x the server's main loop polled its whole
descriptor table on every wake ("PWSERVER poll_loop epoll_fd=-1": Linux epoll does not exist on the console's
FreeBSD 9 kernel). GTA IV kept 257-320 descriptors open (run-0060 of 05.00) and each NtSetEvent took ~120 us.

The console's libkernel exports kqueue and kevent; the OpenOrbis SDK has no <sys/event.h>, so the FreeBSD 9 ABI is
declared here (struct kevent of 32 bytes: uintptr_t ident, short filter, u_short flags, u_int fflags, intptr_t data,
void *udata). Wine's own kqueue branch (macOS/BSD) is the model, with three console precautions:

* a self-test (pipe, EVFILT_READ, one byte, a zero-timeout kevent) before the first use; an emulator stub or a
  refusing kernel keeps the old poll loop;
* a descriptor whose registration fails (EV_RECEIPT reports it) waits in a small poll() next to the kqueue descriptor;
* /data/orbisdesk/server-kqueue.txt with "0" keeps the old loop, for an A/B comparison on the same build.

With traces or performance summaries on, both loops report "PWSERVER loop" every 5 s: wakes, events, the share of
time the server thread was busy (not waiting) and the longest busy stretch.
"""

EPOLL_OLD = '''#ifdef USE_EPOLL

static int epoll_fd = -1;
'''

KQUEUE_BRANCH = r'''#ifdef __ORBIS__

/* OrbisDesk 05.10: kqueue on the console (tools/wine_server_kqueue.py) */
struct pw_kevent
{
    uintptr_t      ident;
    short          filter;
    unsigned short flags;
    unsigned int   fflags;
    intptr_t       data;
    void          *udata;
};
_Static_assert( sizeof(struct pw_kevent) == 32, "FreeBSD 9 struct kevent" );
extern int kqueue( void );
extern int kevent( int kq, const struct pw_kevent *changes, int nchanges, struct pw_kevent *events, int nevents,
                   const struct timespec *timeout );
#define PW_EVFILT_READ   (-1)
#define PW_EVFILT_WRITE  (-2)
#define PW_EV_ADD        0x0001
#define PW_EV_DELETE     0x0002
#define PW_EV_ENABLE     0x0004
#define PW_EV_DISABLE    0x0008
#define PW_EV_RECEIPT    0x0040
#define PW_EV_ERROR      0x4000
#define PW_EV_EOF        0x8000
#ifndef PW_KQ_CONTROL_FILE
#define PW_KQ_CONTROL_FILE "/data/orbisdesk/server-kqueue.txt"
#endif

static int kqueue_fd = -1;
static unsigned char *pw_kq_state;   /* per poll user: 0 not registered, 1 in kqueue, 2 in the poll() fallback */
static int pw_kq_states;             /* entries allocated in pw_kq_state */
static int pw_kq_fallbacks;          /* users in the poll() fallback */
static unsigned int pw_kq_refusals;

static void pw_kq_set( struct pw_kevent *ev, int fd, short filter, unsigned short flags, long user )
{
    ev->ident  = (uintptr_t)fd;
    ev->filter = filter;
    ev->flags  = flags;
    ev->fflags = 0;
    ev->data   = 0;
    ev->udata  = (void *)user;
}

static void pw_kq_disable( const char *why, int error, int close_fd )
{
    fprintf( stderr, "PWSERVER kqueue_off reason=%s errno=%d users=%d\n", why, error, active_users );
    /* not closed after a failed self-test: an emulator stub may have returned a descriptor that is no kqueue */
    if (kqueue_fd != -1 && close_fd) close( kqueue_fd );
    kqueue_fd = -1;
}

/* "0" in the file keeps the poll loop; a missing file or anything else uses kqueue */
static int pw_kq_wanted( void )
{
    char text[8] = {0};
    int fd = open( PW_KQ_CONTROL_FILE, O_RDONLY );
    if (fd == -1) return 1;
    if (read( fd, text, sizeof(text) - 1 ) < 0) text[0] = 0;
    close( fd );
    return text[0] != '0';
}

/* the kernel must report a readable pipe through kevent, or the server keeps poll() */
static int pw_kq_self_test( int kq )
{
    static const struct timespec zero;
    struct pw_kevent change, event;
    int pipefd[2], ret = -1, error = 0;

    if (pipe( pipefd ) == -1) return errno ? errno : -1;
    pw_kq_set( &change, pipefd[0], PW_EVFILT_READ, PW_EV_ADD | PW_EV_ENABLE, 0x5157 );
    if (kevent( kq, &change, 1, NULL, 0, &zero ) == -1) error = errno ? errno : -2;
    else if (write( pipefd[1], "k", 1 ) != 1) error = errno ? errno : -3;
    else
    {
        memset( &event, 0, sizeof(event) );
        ret = kevent( kq, NULL, 0, &event, 1, &zero );
        if (ret != 1 || event.ident != (uintptr_t)pipefd[0] || event.filter != PW_EVFILT_READ ||
            (long)event.udata != 0x5157 || event.data < 1)
            error = ret == -1 && errno ? errno : -4;
    }
    pw_kq_set( &change, pipefd[0], PW_EVFILT_READ, PW_EV_DELETE, 0 );
    kevent( kq, &change, 1, NULL, 0, &zero );
    close( pipefd[0] );
    close( pipefd[1] );
    return error;
}

static inline void init_epoll(void)
{
    int error;

    if (!pw_kq_wanted())
    {
        fprintf( stderr, "PWSERVER kqueue_off reason=server-kqueue.txt\n" );
        return;
    }
    if ((kqueue_fd = kqueue()) == -1)
    {
        fprintf( stderr, "PWSERVER kqueue_off reason=kqueue errno=%d\n", errno );
        return;
    }
    if ((error = pw_kq_self_test( kqueue_fd )))
    {
        pw_kq_disable( "self_test", error, 0 );
        return;
    }
    fprintf( stderr, "PWSERVER kqueue fd=%d self_test=ok\n", kqueue_fd );
}

static int pw_kq_grow( int user )
{
    unsigned char *state;
    int count;

    if (user < pw_kq_states) return 1;
    count = pw_kq_states ? pw_kq_states : 64;
    while (count <= user) count *= 2;
    if (!(state = realloc( pw_kq_state, count ))) return 0;
    memset( state + pw_kq_states, 0, count - pw_kq_states );
    pw_kq_state = state;
    pw_kq_states = count;
    return 1;
}

static void pw_kq_delete( int unix_fd )
{
    static const struct timespec zero;
    struct pw_kevent ev[2], res[2];

    /* errors ignored: a descriptor closed under us has already left the kqueue */
    pw_kq_set( &ev[0], unix_fd, PW_EVFILT_READ, PW_EV_DELETE | PW_EV_RECEIPT, 0 );
    pw_kq_set( &ev[1], unix_fd, PW_EVFILT_WRITE, PW_EV_DELETE | PW_EV_RECEIPT, 0 );
    kevent( kqueue_fd, ev, 2, res, 2, &zero );
}

static inline void set_fd_epoll_events( struct fd *fd, int user, int events )
{
    static const struct timespec zero;
    struct pw_kevent ev[2], res[2];
    int i, ret, error = 0, state;

    if (kqueue_fd == -1) return;
    if (!pw_kq_grow( user ))
    {
        pw_kq_disable( "nomem", ENOMEM, 1 );
        return;
    }
    state = pw_kq_state[user];

    if (events == -1)  /* stop waiting on this fd completely */
    {
        if (state == 1) pw_kq_delete( fd->unix_fd );
        else if (state == 2) pw_kq_fallbacks--;
        pw_kq_state[user] = 0;
        return;
    }
    if (state == 2) return;  /* stays in the poll() fallback; set_fd_events updates pollfd */
    if (state == 1 && pollfd[user].events == events) return;  /* nothing to do */

    pw_kq_set( &ev[0], fd->unix_fd, PW_EVFILT_READ,
               (state ? 0 : PW_EV_ADD) | ((events & POLLIN) ? PW_EV_ENABLE : PW_EV_DISABLE) | PW_EV_RECEIPT, user );
    pw_kq_set( &ev[1], fd->unix_fd, PW_EVFILT_WRITE,
               (state ? 0 : PW_EV_ADD) | ((events & POLLOUT) ? PW_EV_ENABLE : PW_EV_DISABLE) | PW_EV_RECEIPT, user );
    memset( res, 0, sizeof(res) );
    ret = kevent( kqueue_fd, ev, 2, res, 2, &zero );
    if (ret == -1) error = errno ? errno : EIO;
    else for (i = 0; i < ret && i < 2; i++)
        if ((res[i].flags & PW_EV_ERROR) && res[i].data) error = (int)res[i].data;

    if (!error)
    {
        pw_kq_state[user] = 1;
        return;
    }
    if (error == ENOMEM)
    {
        pw_kq_disable( "nomem", error, 1 );
        return;
    }
    /* this descriptor waits in poll() next to the kqueue */
    if (state == 1) pw_kq_delete( fd->unix_fd );
    pw_kq_state[user] = 2;
    pw_kq_fallbacks++;
    if (pw_kq_refusals++ < 16 || !(pw_kq_refusals % 1000))
        fprintf( stderr, "PWSERVER kqueue_refused n=%u fd=%d errno=%d events=%x fallbacks=%d\n",
                 pw_kq_refusals, fd->unix_fd, error, events, pw_kq_fallbacks );
}

static inline void remove_epoll_user( struct fd *fd, int user )
{
    if (kqueue_fd == -1 || user >= pw_kq_states) return;
    if (pw_kq_state[user] == 1) pw_kq_delete( fd->unix_fd );
    else if (pw_kq_state[user] == 2) pw_kq_fallbacks--;
    pw_kq_state[user] = 0;
}

static inline void main_loop_epoll(void)
{
    static const struct timespec zero;
    int i, ret, timeout, small_count = 0, small_alloc = 0;
    struct timespec ts;
    struct pw_kevent events[128];
    struct pollfd *small = NULL;
    int *small_user = NULL;
    timeout_t wait_start = 0;

    if (kqueue_fd == -1) return;

    while (active_users)
    {
        timeout = get_next_timeout( &ts );

        if (!active_users) break;  /* last user removed by a timeout */
        if (kqueue_fd == -1) break;  /* an error occurred with kqueue */

        if (pw_loop_stats_on) wait_start = monotonic_counter();
        small_count = 0;
        if (!pw_kq_fallbacks)
            ret = kevent( kqueue_fd, NULL, 0, events, ARRAY_SIZE( events ), timeout == -1 ? NULL : &ts );
        else
        {
            if (small_alloc < pw_kq_fallbacks + 1)
            {
                int count = pw_kq_fallbacks + 17;
                struct pollfd *new_small = realloc( small, count * sizeof(*small) );
                int *new_user;
                if (new_small) small = new_small;
                new_user = new_small ? realloc( small_user, count * sizeof(*small_user) ) : NULL;
                if (!new_small || !new_user)
                {
                    pw_kq_disable( "nomem", ENOMEM, 1 );
                    break;
                }
                small_user = new_user;
                small_alloc = count;
            }
            small[0].fd = kqueue_fd;
            small[0].events = POLLIN;
            small[0].revents = 0;
            small_user[0] = -1;
            small_count = 1;
            for (i = 0; i < nb_users && i < pw_kq_states && small_count < small_alloc; i++)
            {
                if (pw_kq_state[i] != 2 || pollfd[i].fd == -1) continue;
                small[small_count] = pollfd[i];
                small[small_count].revents = 0;
                small_user[small_count++] = i;
            }
            ret = poll( small, small_count, timeout );
            if (ret > 0 && small[0].revents)
                ret = kevent( kqueue_fd, NULL, 0, events, ARRAY_SIZE( events ), &zero );
            else if (ret > 0)
                ret = 0;
        }

        set_current_time();
        if (pw_loop_stats_on) pw_loop_account( "kqueue", wait_start, monotonic_counter(), ret > 0 ? ret : 0 );

        /* put the events into the pollfd array first, like poll does */
        for (i = 0; i < ret; i++)
        {
            long user = (long)events[i].udata;
            pollfd[user].revents = 0;
        }
        for (i = 0; i < ret; i++)
        {
            long user = (long)events[i].udata;
            if (events[i].filter == PW_EVFILT_READ) pollfd[user].revents |= POLLIN;
            else if (events[i].filter == PW_EVFILT_WRITE) pollfd[user].revents |= POLLOUT;
            if (events[i].flags & PW_EV_EOF) pollfd[user].revents |= POLLHUP;
            if (events[i].flags & PW_EV_ERROR) pollfd[user].revents |= POLLERR;
        }
        for (i = 1; i < small_count; i++)
        {
            int user = small_user[i];
            if (small[i].revents && pollfd[user].fd == small[i].fd) pollfd[user].revents |= small[i].revents;
        }

        /* read events from the pollfd array, as set_fd_events may modify them */
        for (i = 0; i < ret; i++)
        {
            long user = (long)events[i].udata;
            if (pollfd[user].revents) fd_poll_event( poll_users[user], pollfd[user].revents );
            pollfd[user].revents = 0;
        }
        for (i = 1; i < small_count; i++)
        {
            int user = small_user[i];
            if (pollfd[user].revents) fd_poll_event( poll_users[user], pollfd[user].revents );
            pollfd[user].revents = 0;
        }
    }
    free( small );
    free( small_user );
}

#elif defined(USE_EPOLL)

static int epoll_fd = -1;
'''

# Loop accounting shared by both loops; declared before the epoll/kqueue section.
STATS_ANCHOR = '''static int get_next_timeout( struct timespec *ts );
'''

STATS = r'''static int get_next_timeout( struct timespec *ts );

#ifdef __ORBIS__
/* OrbisDesk 05.10: main loop accounting (tools/wine_server_kqueue.py), with traces or performance summaries only */
extern int pw_trace_enabled( void );
extern int pw_perf_level __attribute__((weak));
static int pw_loop_stats_on;
static timeout_t pw_wait_start;      /* the poll loop's wait start */
static int pw_kq_fallbacks_now( void );
static struct
{
    timeout_t start, last_wake, wait, busy, max_busy;
    unsigned int wakes, events;
} pw_loop;

static void pw_loop_account( const char *mode, timeout_t wait_start, timeout_t wait_end, int events )
{
    if (pw_loop.last_wake && wait_start >= pw_loop.last_wake)
    {
        timeout_t busy = wait_start - pw_loop.last_wake;
        pw_loop.busy += busy;
        if (busy > pw_loop.max_busy) pw_loop.max_busy = busy;
    }
    if (wait_end >= wait_start) pw_loop.wait += wait_end - wait_start;
    pw_loop.last_wake = wait_end;
    pw_loop.wakes++;
    pw_loop.events += events;
    if (!pw_loop.start) pw_loop.start = wait_start;
    if (wait_end - pw_loop.start >= 5 * TICKS_PER_SEC)
    {
        timeout_t window = wait_end - pw_loop.start;
        fprintf( stderr, "PWSERVER loop mode=%s window_ms=%u wakes=%u events=%u busy_pct=%u busy_ms=%u "
                 "max_busy_us=%u users=%d active=%d fallbacks=%d\n", mode, (unsigned int)(window / 10000),
                 pw_loop.wakes, pw_loop.events, (unsigned int)(pw_loop.busy * 100 / window),
                 (unsigned int)(pw_loop.busy / 10000), (unsigned int)(pw_loop.max_busy / 10),
                 nb_users, active_users, pw_kq_fallbacks_now() );
        {
            /* 05.12: the in-process device's counters (platform/ps4/pw_ntsync.inc.c), when it is linked */
            extern void pw_ntsync_report( void ) __attribute__((weak));
            if (pw_ntsync_report) pw_ntsync_report();
        }
        memset( &pw_loop, 0, sizeof(pw_loop) );
        pw_loop.start = pw_loop.last_wake = wait_end;
    }
}
#endif

'''

POLL_OLD = '''        ret = poll( pollfd, nb_users, timeout );
'''
POLL_NEW = '''#ifdef __ORBIS__
        if (pw_loop_stats_on) pw_wait_start = monotonic_counter();
#endif
        ret = poll( pollfd, nb_users, timeout );
#ifdef __ORBIS__
        if (pw_loop_stats_on) pw_loop_account( "poll", pw_wait_start, monotonic_counter(), ret > 0 ? ret : 0 );
#endif
'''

MAIN_OLD = '''    set_current_time();
    server_start_time = current_time;

    main_loop_epoll();'''
MAIN_NEW = '''    set_current_time();
    server_start_time = current_time;

#ifdef __ORBIS__
    pw_loop_stats_on = pw_trace_enabled() || (&pw_perf_level && pw_perf_level > 0);
#endif
    main_loop_epoll();'''

FALLBACKS_DEF = r'''#endif /* USE_EPOLL */
'''
FALLBACKS_NEW = r'''#endif /* USE_EPOLL */

#ifdef __ORBIS__
static int pw_kq_fallbacks_now( void ) { return kqueue_fd == -1 ? -1 : pw_kq_fallbacks; }
#endif
'''


def apply(text):
    """Return server/fd.c with the console's kqueue loop; fails on any unexpected context."""
    for old, new in ((EPOLL_OLD, KQUEUE_BRANCH), (STATS_ANCHOR, STATS), (POLL_OLD, POLL_NEW),
                     (MAIN_OLD, MAIN_NEW), (FALLBACKS_DEF, FALLBACKS_NEW)):
        if text.count(old) != 1:
            raise SystemExit('Unexpected context in server/fd.c (kqueue): ' + old.strip().splitlines()[0][:60])
        text = text.replace(old, new)
    return text
