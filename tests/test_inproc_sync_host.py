#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""In-process synchronization device (platform/ps4/pw_ntsync.inc.c) on the host.

Checks the ntsync semantics Wine relies on (auto/manual events and pulse, semaphore maximum, recursive and abandoned
mutexes, wait-any lowest index, all-or-nothing wait-all, the alert index), cross-thread wakes, a contended stress
(no lost or duplicated grants), the server fallback (ENOSYS while a server-side wait watches an object), the id
mailbox and reference counts. It also times a two-thread event ping-pong through the device against the same
ping-pong through a pipe pair, which is what one server request costs at least.
"""
import errno, re, pathlib, subprocess, sys, tempfile

r = pathlib.Path(__file__).resolve().parents[1]
code = r'''
#define _GNU_SOURCE   /* sem_clockwait: parks on the monotonic clock */
#include <assert.h>
#include <poll.h>
#include <stdio.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include "pw_ntsync.inc.c"

#define DEV PW_NTSYNC_DEVICE_ID
static int ev( int manual, int signaled ) { struct ntsync_event_args a = { manual, signaled }; return pw_ntsync_ioctl_server( DEV, NTSYNC_IOC_CREATE_EVENT, &a ); }
static int sem( unsigned c, unsigned m ) { struct ntsync_sem_args a = { c, m }; return pw_ntsync_ioctl_server( DEV, NTSYNC_IOC_CREATE_SEM, &a ); }
static int mtx( unsigned owner, unsigned count ) { struct ntsync_mutex_args a = { owner, count }; return pw_ntsync_ioctl_server( DEV, NTSYNC_IOC_CREATE_MUTEX, &a ); }
static unsigned long long mono_ns( void ) { struct timespec t; clock_gettime( CLOCK_MONOTONIC, &t ); return t.tv_sec * 1000000000ull + t.tv_nsec; }
/* returns index, or -errno */
static int waitv( const int *ids, unsigned n, int all, unsigned owner, int alert, long long timeout_ns )
{
    struct ntsync_wait_args a = {0};
    a.objs = (uintptr_t)ids; a.count = n; a.owner = owner; a.alert = alert; a.index = ~0u;
    a.timeout = timeout_ns < 0 ? ~0ull : mono_ns() + timeout_ns;
    if (pw_ntsync_ioctl_client( DEV, all ? NTSYNC_IOC_WAIT_ALL : NTSYNC_IOC_WAIT_ANY, &a )) return errno == EOWNERDEAD ? 1000 + (int)a.index : -errno;
    return (int)a.index;
}
static int wait1( int id, unsigned owner, long long t ) { return waitv( &id, 1, 0, owner, 0, t ); }
static __u32 set( int id ) { __u32 p = 99; assert( !pw_ntsync_ioctl_client( id, NTSYNC_IOC_EVENT_SET, &p ) ); return p; }

/* threads */
static int pp_a, pp_b; static volatile int pp_stop;
static void *pong( void *arg ) { (void)arg; for (;;) { wait1( pp_a, 2, -1 ); if (pp_stop) break; set( pp_b ); } return NULL; }
static int pipe_a[2], pipe_b[2];
static void *pipe_pong( void *arg ) { char c; (void)arg; while (read( pipe_a[0], &c, 1 ) == 1 && c) assert( write( pipe_b[1], &c, 1 ) == 1 ); return NULL; }

static int stress_sem, stress_mutex; static long counter; static volatile long consumed;
static void *producer( void *arg ) { (void)arg; for (int i = 0; i < 20000; i++) { __u32 c = 1; while (pw_ntsync_ioctl_client( stress_sem, NTSYNC_IOC_SEM_RELEASE, &c )) { assert( errno == EOVERFLOW ); c = 1; sched_yield(); } } return NULL; }
static void *consumer( void *arg ) { unsigned me = (unsigned)(uintptr_t)arg; for (int i = 0; i < 20000; i++) { assert( wait1( stress_sem, me, -1 ) == 0 );
    assert( wait1( stress_mutex, me, -1 ) == 0 ); counter++; struct ntsync_mutex_args m = { me, 0 }; assert( !pw_ntsync_ioctl_client( stress_mutex, NTSYNC_IOC_MUTEX_UNLOCK, &m ) && m.count == 1 );
    __atomic_add_fetch( &consumed, 1, __ATOMIC_RELAXED ); } return NULL; }
static int sleeper_ev; static volatile int sleeper_result = -100;
static void *sleeper( void *arg ) { (void)arg; sleeper_result = wait1( sleeper_ev, 5, 2000000000ll ); return NULL; }
static int long_ev, long_result = -100;
static void *long_sleeper( void *arg ) { (void)arg; long_result = wait1( long_ev, 6, 5600000000ll ); return NULL; }
/* 05.15, the ps4_scm_start shape (VF3 run-0085/0089): the starter holds the loader lock, makes the named manual
   event and waits 3 s (30 s there) for it; the started side opens the same name (a reference to the same object,
   as the server hands it out) and needs the loader lock before it can set it */
#ifndef __SANITIZE_THREAD__
/* 05.17 (run-0102: VF3's and GTA IV's threads ended while asleep in a wait): Wine ends a thread from a signal
   handler (quit_handler, abort_thread, pthread_exit_wrapper); the handler holds at quit_gate as a suspended thread */
#include <signal.h>
static volatile int quit_gate;
static __thread unsigned int my_tid;
static void quit_handler( int sig )
{
    (void)sig;
    while (__atomic_load_n( &quit_gate, __ATOMIC_ACQUIRE )) usleep( 1000 );
    pw_ntsync_thread_exit( my_tid );
    pthread_exit( NULL );
}
static int victim_obj; static volatile int victim_result = -100;
static void *victim( void *arg ) { my_tid = (unsigned int)(uintptr_t)arg; victim_result = wait1( victim_obj, my_tid, -1 ); return NULL; }
static void *lock_holder( void *arg )
{
    my_tid = (unsigned int)(uintptr_t)arg;
    pw_ntsync_lock(); pw_ntsync_lock();   /* ended inside a request */
    pw_ntsync_thread_exit( my_tid );
    pthread_exit( NULL );
}
#endif
static pthread_mutex_t loader_lock = PTHREAD_MUTEX_INITIALIZER;
static int started_ev, opener_set = -100;
static void *opener( void *arg )
{
    int id = pw_ntsync_dup( started_ev ); __u32 prev = 0;
    (void)arg;
    pthread_mutex_lock( &loader_lock );
    opener_set = pw_ntsync_ioctl_client( id, NTSYNC_IOC_EVENT_SET, &prev );
    pthread_mutex_unlock( &loader_lock );
    pw_ntsync_close( id );
    return NULL;
}

int main( void )
{
    int e, m, s, a, b, ids[3]; __u32 c; struct ntsync_mutex_args ma; struct ntsync_event_args ea; pthread_t t[8];

    /* auto event */
    e = ev( 0, 0 ); assert( e >= PW_NTSYNC_ID_BASE && pw_ntsync_is_id( e ) && !pw_ntsync_is_id( 5 ) );
    assert( wait1( e, 1, 0 ) == -ETIMEDOUT );
    assert( set( e ) == 0 && set( e ) == 1 );
    assert( wait1( e, 1, 0 ) == 0 && wait1( e, 1, 0 ) == -ETIMEDOUT );
    /* manual event, reset, pulse */
    a = ev( 1, 0 ); set( a );
    assert( wait1( a, 1, 0 ) == 0 && wait1( a, 2, 0 ) == 0 );
    c = 9; assert( !pw_ntsync_ioctl_client( a, NTSYNC_IOC_EVENT_RESET, &c ) && c == 1 && wait1( a, 1, 0 ) == -ETIMEDOUT );
    c = 9; assert( !pw_ntsync_ioctl_client( a, NTSYNC_IOC_EVENT_PULSE, &c ) && c == 0 && wait1( a, 1, 0 ) == -ETIMEDOUT );
    assert( !pw_ntsync_ioctl_client( a, NTSYNC_IOC_EVENT_READ, &ea ) && ea.manual == 1 && ea.signaled == 0 );
    /* semaphore */
    s = sem( 0, 2 );
    c = 3; assert( pw_ntsync_ioctl_client( s, NTSYNC_IOC_SEM_RELEASE, &c ) == -1 && errno == EOVERFLOW );
    c = 2; assert( !pw_ntsync_ioctl_client( s, NTSYNC_IOC_SEM_RELEASE, &c ) && c == 0 );
    assert( wait1( s, 1, 0 ) == 0 && wait1( s, 1, 0 ) == 0 && wait1( s, 1, 0 ) == -ETIMEDOUT );
    /* mutex: recursion, ownership, abandonment */
    m = mtx( 0, 0 );
    assert( wait1( m, 7, 0 ) == 0 && wait1( m, 7, 0 ) == 0 && wait1( m, 8, 0 ) == -ETIMEDOUT );
    ma.owner = 8; assert( pw_ntsync_ioctl_client( m, NTSYNC_IOC_MUTEX_UNLOCK, &ma ) == -1 && errno == EPERM );
    ma.owner = 7; assert( !pw_ntsync_ioctl_client( m, NTSYNC_IOC_MUTEX_UNLOCK, &ma ) && ma.count == 2 );
    ma.owner = 7; assert( !pw_ntsync_ioctl_client( m, NTSYNC_IOC_MUTEX_UNLOCK, &ma ) && ma.count == 1 );
    assert( wait1( m, 7, 0 ) == 0 );
    c = 7; assert( !pw_ntsync_ioctl_server( m, NTSYNC_IOC_MUTEX_KILL, &c ) );
    assert( pw_ntsync_ioctl_client( m, NTSYNC_IOC_MUTEX_READ, &ma ) == -1 && errno == EOWNERDEAD );
    assert( wait1( m, 8, 0 ) == 1000 );   /* EOWNERDEAD, index 0 */
    assert( !pw_ntsync_ioctl_client( m, NTSYNC_IOC_MUTEX_READ, &ma ) && ma.owner == 8 && ma.count == 1 );
    /* wait-any: lowest index; wait-all: all or nothing */
    a = ev( 0, 1 ); b = ev( 0, 1 ); ids[0] = a; ids[1] = b;
    assert( waitv( ids, 2, 0, 1, 0, 0 ) == 0 && waitv( ids, 2, 0, 1, 0, 0 ) == 1 && waitv( ids, 2, 0, 1, 0, 0 ) == -ETIMEDOUT );
    set( a );
    assert( waitv( ids, 2, 1, 1, 0, 0 ) == -ETIMEDOUT && wait1( a, 1, 0 ) == 0 );   /* a was not consumed */
    set( a ); set( b );
    assert( waitv( ids, 2, 1, 1, 0, 0 ) == 0 && wait1( a, 1, 0 ) == -ETIMEDOUT && wait1( b, 1, 0 ) == -ETIMEDOUT );
    /* alert ends either kind of wait with index == count */
    { int alert = ev( 0, 1 ); assert( waitv( ids, 2, 1, 1, alert, 0 ) == 2 && wait1( alert, 1, 0 ) == -ETIMEDOUT ); }
    /* a bad id fails without leaking references */
    { int bad[2] = { a, PW_NTSYNC_ID_BASE + 99999 }; assert( waitv( bad, 2, 0, 1, 0, 0 ) == -EINVAL ); }
    /* cross-thread wake, and a timeout that really waits */
    sleeper_ev = ev( 0, 0 );
    assert( !pthread_create( &t[0], NULL, sleeper, NULL ) ); usleep( 50000 ); assert( sleeper_result == -100 );
    set( sleeper_ev ); pthread_join( t[0], NULL ); assert( sleeper_result == 0 );
    { unsigned long long t0 = mono_ns(); assert( wait1( sleeper_ev, 5, 30000000 ) == -ETIMEDOUT ); assert( mono_ns() - t0 >= 29000000 ); }
    /* manual pulse wakes every sleeper, then the event is clear */
    { int pm = ev( 1, 0 ); sleeper_ev = pm; sleeper_result = -100;
      assert( !pthread_create( &t[0], NULL, sleeper, NULL ) ); usleep( 50000 );
      c = 0; assert( !pw_ntsync_ioctl_client( pm, NTSYNC_IOC_EVENT_PULSE, &c ) ); pthread_join( t[0], NULL );
      assert( sleeper_result == 0 && wait1( pm, 1, 0 ) == -ETIMEDOUT ); }
    /* 05.13 (VF3 run-0085: a 30 s wait on a named manual event by a thread holding the loader lock never ended):
       a 5.6 s wait on a duplicated id, as get_inproc_sync_fd hands one out, while another thread holds a lock;
       listed by the report, parked in 1 s slices, then timed out */
    { pthread_mutex_t held = PTHREAD_MUTEX_INITIALIZER; int le = ev( 1, 0 );
      assert( pw_ntsync_dup( le ) == le ); long_ev = le; pthread_mutex_lock( &held );
      assert( !pthread_create( &t[0], NULL, long_sleeper, NULL ) ); usleep( 5300000 ); pw_ntsync_report();
      pthread_join( t[0], NULL ); pthread_mutex_unlock( &held ); assert( long_result == -ETIMEDOUT );
      assert( !pw_ntsync_close( le ) && !pw_ntsync_close( le ) ); }
    /* 05.15: the ps4_scm_start shape times out on time, and the event is set once the loader lock is free */
    { unsigned long long t0;
      pthread_mutex_lock( &loader_lock );
      started_ev = ev( 1, 0 );
      assert( !pthread_create( &t[0], NULL, opener, NULL ) );
      t0 = mono_ns();
      assert( wait1( started_ev, 0x84, 3000000000ll ) == -ETIMEDOUT );
      assert( mono_ns() - t0 >= 2990000000ull && mono_ns() - t0 < 4000000000ull && opener_set == -100 );
      pthread_mutex_unlock( &loader_lock );
      pthread_join( t[0], NULL );
      assert( opener_set == 0 && wait1( started_ev, 0x84, 0 ) == 0 );
      assert( !pw_ntsync_close( started_ev ) ); }
    /* 05.15 stages: a lookup that does not move is listed at the next report; a 10 s relative wait once it has
       been there for more than 10 s (three reports); an infinite wait never; a stage left is forgotten */
    pw_ntsync_stage( 0x84, PW_STAGE_LOOKUP, 0x2d4, 0 );
    pw_ntsync_stage( 0x88, PW_STAGE_SERVER_WAIT, 0x2d8, -10000ll * 10000 );
    pw_ntsync_stage( 0x8c, PW_STAGE_DEVICE_WAIT, 0x2dc, 0x7fffffffffffffffll );
    pw_ntsync_stage( 0x90, PW_STAGE_LOOKUP, 0x2e0, 0 );
    fputs( "STAGES first\n", stderr ); pw_ntsync_report();
    pw_ntsync_stage( 0x90, PW_STAGE_NONE, 0x2e0, 0 );
    fputs( "STAGES second\n", stderr ); pw_ntsync_report();
    fputs( "STAGES third\n", stderr ); pw_ntsync_report();
    fputs( "STAGES fourth\n", stderr ); pw_ntsync_report();
    pw_ntsync_stage( 0x84, PW_STAGE_NONE, 0x2d4, 0 ); pw_ntsync_stage( 0x88, PW_STAGE_NONE, 0x2d8, 0 );
    pw_ntsync_stage( 0x8c, PW_STAGE_NONE, 0x2dc, 0 );
    fputs( "STAGES end\n", stderr ); pw_ntsync_report();
#ifndef __SANITIZE_THREAD__
    /* 05.17: threads that end inside a wait or a request */
    { struct sigaction sa; __u32 one = 1;
      memset( &sa, 0, sizeof(sa) ); sa.sa_handler = quit_handler; sigaction( SIGUSR2, &sa, NULL );
      alarm( 20 );   /* a lock left held would hang the rest */
      /* asleep, then ended: a later set reaches a live waiter, not the dead one */
      victim_obj = ev( 0, 0 ); quit_gate = 0; victim_result = -100;
      assert( !pthread_create( &t[0], NULL, victim, (void *)0x13c ) ); usleep( 50000 );
      pthread_kill( t[0], SIGUSR2 ); pthread_join( t[0], NULL ); assert( victim_result == -100 );
      set( victim_obj ); assert( wait1( victim_obj, 1, 0 ) == 0 );
      /* granted while held in the handler (suspended), then ended: the grant goes back */
      victim_obj = sem( 0, 4 ); quit_gate = 1; victim_result = -100;
      assert( !pthread_create( &t[0], NULL, victim, (void *)0x180 ) ); usleep( 50000 );
      pthread_kill( t[0], SIGUSR2 ); usleep( 50000 );
      assert( !pw_ntsync_ioctl_client( victim_obj, NTSYNC_IOC_SEM_RELEASE, &one ) );   /* granted to it */
      __atomic_store_n( &quit_gate, 0, __ATOMIC_RELEASE ); pthread_join( t[0], NULL ); assert( victim_result == -100 );
      assert( wait1( victim_obj, 1, 0 ) == 0 && wait1( victim_obj, 1, 0 ) == -ETIMEDOUT );
      /* ended holding the lock twice: the others go on */
      assert( !pthread_create( &t[0], NULL, lock_holder, (void *)0x184 ) ); pthread_join( t[0], NULL );
      assert( wait1( victim_obj, 1, 0 ) == -ETIMEDOUT );
      alarm( 0 );
      fputs( "EXITS\n", stderr ); pw_ntsync_report(); }
#endif
    /* server fallback */
    pw_ntsync_server_watch( e, 1 );
    c = 0; assert( pw_ntsync_ioctl_client( e, NTSYNC_IOC_EVENT_SET, &c ) == -1 && errno == ENOSYS );
    assert( !pw_ntsync_ioctl_server( e, NTSYNC_IOC_EVENT_SET, &c ) );
    assert( pw_ntsync_server_signaled( e, 1 ) && pw_ntsync_server_satisfy( e, 1 ) == 0 && !pw_ntsync_server_signaled( e, 1 ) );
    assert( wait1( e, 1, 0 ) == -ETIMEDOUT );   /* waits never fall back */
    pw_ntsync_server_watch( e, -1 ); set( e ); assert( wait1( e, 1, 0 ) == 0 );
    /* mailbox */
    pw_ntsync_mailbox_put( 0x124, e ); assert( pw_ntsync_mailbox_take( 0x128 ) == -1 ); assert( pw_ntsync_mailbox_take( 0x124 ) == e );
    assert( pw_ntsync_mailbox_take( 0x124 ) == -1 );
    /* references: dup + two closes, then the id is gone and reused */
    { int x = ev( 0, 0 ); assert( pw_ntsync_dup( x ) == x ); assert( !pw_ntsync_close( x ) && wait1( x, 1, 0 ) == -ETIMEDOUT );
      assert( !pw_ntsync_close( x ) ); assert( pw_ntsync_close( x ) == -1 && errno == EBADF ); assert( ev( 0, 0 ) == x ); }
    /* contended stress: 4 producers, 4 consumers, a mutex-guarded counter */
    stress_sem = sem( 0, 8 ); stress_mutex = mtx( 0, 0 );
    for (int i = 0; i < 4; i++) { assert( !pthread_create( &t[i], NULL, producer, NULL ) ); assert( !pthread_create( &t[4 + i], NULL, consumer, (void *)(uintptr_t)(0x100 + 4 * i) ) ); }
    for (int i = 0; i < 8; i++) pthread_join( t[i], NULL );
    assert( counter == 80000 && consumed == 80000 && wait1( stress_sem, 1, 0 ) == -ETIMEDOUT );
    /* ping-pong: device vs pipe pair (a lower bound of one server round trip) */
    {
        pthread_t th; int n = 20000; unsigned long long t0, dev_ns, pipe_ns; char ch = 1;
        pp_a = ev( 0, 0 ); pp_b = ev( 0, 0 ); pp_stop = 0;
        assert( !pthread_create( &th, NULL, pong, NULL ) );
        t0 = mono_ns(); for (int i = 0; i < n; i++) { set( pp_a ); assert( wait1( pp_b, 1, -1 ) == 0 ); } dev_ns = mono_ns() - t0;
        pp_stop = 1; set( pp_a ); pthread_join( th, NULL );
        assert( !pipe( pipe_a ) && !pipe( pipe_b ) && !pthread_create( &th, NULL, pipe_pong, NULL ) );
        t0 = mono_ns(); for (int i = 0; i < n; i++) { assert( write( pipe_a[1], &ch, 1 ) == 1 && read( pipe_b[0], &ch, 1 ) == 1 ); } pipe_ns = mono_ns() - t0;
        ch = 0; assert( write( pipe_a[1], &ch, 1 ) == 1 ); pthread_join( th, NULL );
        printf( "BENCH device_pingpong_us=%.2f pipe_pingpong_us=%.2f\n", dev_ns / 1000.0 / n, pipe_ns / 1000.0 / n );
        /* no other thread involved: what most SetEvent / signaled waits cost */
        { int x = ev( 1, 1 ), y = ev( 0, 0 ); unsigned long long ts, tw; n = 1000000;
          t0 = mono_ns(); for (int i = 0; i < n; i++) set( y ); ts = mono_ns() - t0;
          t0 = mono_ns(); for (int i = 0; i < n; i++) assert( wait1( x, 1, -1 ) == 0 ); tw = mono_ns() - t0;
          printf( "BENCH device_set_event_us=%.3f device_wait_signaled_us=%.3f\n", ts / 1000.0 / n, tw / 1000.0 / n ); }
    }
    pw_ntsync_report();
    puts( "PASS: events, pulse, semaphore max, mutex recursion/ownership/abandon, wait-any order, wait-all atomicity, alert, "
          "cross-thread wake, timeout, server fallback, mailbox, references, contended stress" );
    return 0;
}
'''

with tempfile.TemporaryDirectory() as t:
    p = pathlib.Path(t)
    (p / 'check.c').write_text(code)
    subprocess.run(['cc', '-std=gnu11', '-O2', '-g', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror',
                    '-fsanitize=thread', '-DPW_NTSYNC_CONTROL_FILE="%s"' % (p / 'absent.txt'), '-I' + str(r / 'platform/ps4'),
                    str(p / 'check.c'), '-lpthread', '-o', str(p / 'check_tsan')], check=True)
    out = subprocess.run(['setarch', 'x86_64', '-R', str(p / 'check_tsan')], capture_output=True, text=True)
    if out.returncode: print(out.stderr[-5000:]); raise SystemExit('tsan failed')
    print('tsan:', out.stdout.strip().splitlines()[-1])
    subprocess.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Werror', '-DPW_NTSYNC_CONTROL_FILE="%s"' % (p / 'absent.txt'),
                    '-I' + str(r / 'platform/ps4'), str(p / 'check.c'), '-lpthread', '-o', str(p / 'check')], check=True)
    out = subprocess.run([str(p / 'check')], check=True, capture_output=True, text=True)
    print(out.stdout.strip())
    print(out.stderr.strip())
    m = re.search(r'PWSYNC long_wait tid=0006 asleep_ms=(\d+) left_ms=(\d+) parks=(\d+) park_rc=\S+ done=0 all=0 objs=event:\w+:0', out.stderr)
    assert m and int(m.group(1)) >= 5000 and int(m.group(3)) >= 5, out.stderr
    assert 'PWSYNC overdue' not in out.stderr, out.stderr
    print('PASS: a long timed wait is listed (parks=%s) and times out' % m.group(3))
    st = out.stderr[out.stderr.index('STAGES first'):]
    part = lambda a, b: st[st.index('STAGES ' + a):st.index('STAGES ' + b)]
    assert 'PWSYNC stuck' not in part('first', 'second'), st
    assert re.search(r'PWSYNC stuck tid=0084 stage=lookup handle=02d4 timeout_ms=0 for_ms>=5000\n', part('second', 'third')), st
    assert 'tid=0088' not in part('second', 'fourth') and 'tid=0090' not in st and 'tid=008c' not in st, st
    assert re.search(r'PWSYNC stuck tid=0088 stage=server_wait handle=02d8 timeout_ms=10000 for_ms>=15000\n', st[st.index('STAGES fourth'):]), st
    assert 'PWSYNC stuck' not in st[st.index('STAGES end'):], st
    print('PASS: the ps4_scm_start shape times out on time; stuck stages listed, idle infinite waits and finished stages not')
    ex = out.stderr[out.stderr.index('EXITS'):]
    assert re.search(r'exit_waits=2 exit_grants=1 exit_unlocks=2\n', ex), ex[:600]
    assert 'tid=013c' not in ex and 'tid=0180' not in ex, ex[:600]
    print('PASS: threads ended inside a wait leave the lists, a grant they never returned with goes to the next waiter, '
          'and lock levels they held are given back')

    # 05.16 (VF3 run-0098): the deadline clock. On the console the SDK's CLOCK_MONOTONIC is CLOCK_VIRTUAL, the
    # process's CPU time. The same wait built with the deadlines on CPU time (as 05.07-05.15 ran there) and on the
    # device clock: an idle process with a 1 s wait on a manual event that nobody sets.
    clock_code = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include "pw_ntsync.inc.c"
static int e; static volatile int result = -100;
static unsigned long long clk( clockid_t c ) { struct timespec t; clock_gettime( c, &t ); return t.tv_sec * 1000000000ull + t.tv_nsec; }
static void *waiter( void *arg )
{
    struct ntsync_wait_args a; int id = e;
    (void)arg;
    memset( &a, 0, sizeof(a) );
    a.timeout = clk( PW_NTSYNC_CLOCK ) + 1000000000ull;   /* as linux_wait_objs: now + relative */
    a.objs = (uintptr_t)&id; a.count = 1; a.owner = 0x84;
    result = pw_ntsync_ioctl_client( PW_NTSYNC_DEVICE_ID, NTSYNC_IOC_WAIT_ANY, &a ) ? -errno : 0;
    return NULL;
}
int main( void )
{
    struct ntsync_event_args ea = { 1, 0 }; pthread_t t; __u32 prev;
    e = pw_ntsync_ioctl_client( PW_NTSYNC_DEVICE_ID, NTSYNC_IOC_CREATE_EVENT, &ea );
    assert( !pthread_create( &t, NULL, waiter, NULL ) );
    sleep( 3 );   /* idle: CPU time hardly moves */
    printf( "after_3s result=%d\n", result );
    pw_ntsync_ioctl_client( e, NTSYNC_IOC_EVENT_SET, &prev );   /* release a waiter that is still there */
    pthread_join( t, NULL );
    printf( "final result=%d\n", result );
    return 0;
}
'''
    (p / 'clock.c').write_text(clock_code)
    runs = {}
    for name, clock in (('cpu', 'CLOCK_PROCESS_CPUTIME_ID'), ('device', None)):
        exe = p / ('clock_' + name)
        subprocess.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Werror', '-DPW_NTSYNC_CONTROL_FILE="%s"' % (p / 'absent.txt'),
                        *(['-DPW_NTSYNC_CLOCK=' + clock] if clock else []), '-I' + str(r / 'platform/ps4'),
                        str(p / 'clock.c'), '-lpthread', '-o', str(exe)], check=True)
        runs[name] = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
    # CPU-time deadlines: the console symptom, still waiting after 3 s and released only by the event
    assert 'after_3s result=-100' in runs['cpu'] and 'final result=0' in runs['cpu'], runs['cpu']
    # the device clock: timed out after 1 s
    assert 'after_3s result=-%d' % errno.ETIMEDOUT in runs['device'], runs['device']
    # the console build picks FreeBSD's CLOCK_MONOTONIC (4, the SDK's CLOCK_MONOTONIC_RAW)
    pre = subprocess.run(['cc', '-E', '-dM', '-D__ORBIS__', '-include', str(r / 'platform/ps4/pw_ntsync.h'), '-x', 'c', '/dev/null'],
                         check=True, capture_output=True, text=True).stdout
    assert re.search(r'^#define PW_NTSYNC_CLOCK 4$', pre, re.M), [l for l in pre.splitlines() if 'PW_NTSYNC_CLOCK' in l]
    # and the client computes its deadlines on that clock (dlls/ntdll/unix/sync.c, tools/wine_inproc_sync.py)
    sys.path.insert(0, str(r / 'tools'))
    import wine_inproc_sync as w
    pair = [b for a, b in w.CLIENT_SYNC_PAIRS if 'args.timeout = ((ULONGLONG)now.tv_sec' in a]
    assert len(pair) == 1 and 'clock_gettime( PW_NTSYNC_CLOCK, &now );' in pair[0], pair
    print('PASS: idle 1 s wait: CPU-time deadline still waiting at 3 s (console symptom), device clock timed out; '
          'ORBIS PW_NTSYNC_CLOCK=4; client deadline on it')
