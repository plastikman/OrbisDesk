/* SPDX-License-Identifier: LGPL-2.1-or-later
 * syncbench: cost of Windows synchronization calls under Wine (OrbisDesk 05.10).
 *
 * GTA IV ran at 10-15 fps on the console with the GPU mostly idle; its threads spent their time in
 * NtWaitForSingleObject / NtSetEvent (~120 us each, run-0060 of 05.00). This program measures the same calls in
 * isolation, so a build can be compared before and after a change, on the console and on a host Wine:
 *
 *   event_pingpong   two threads hand two auto-reset events back and forth (one round trip = 2 set + 2 wait)
 *   sem_pingpong     the same with two semaphores
 *   set_event        SetEvent on an event nobody waits for
 *   wait_signaled    WaitForSingleObject on a signaled manual-reset event (returns at once)
 *   wait_timeout0    WaitForSingleObject(unsignaled event, 0)
 *   mutex_cycle      WaitForSingleObject + ReleaseMutex on an unowned mutex
 *   cs_pingpong      CRITICAL_SECTION + CONDITION_VARIABLE hand-off (Wine's thread-id alerts, no server)
 *   peek_empty       PeekMessage on an empty message queue
 *
 * --threads N parks N extra threads in an infinite wait first and --pipes N opens N anonymous pipes: each adds
 * descriptors to the in-process wineserver, as a game's threads and files do. Results go to stdout and to
 * --out FILE (default syncbench.txt in the current directory), one "SYNCBENCH" line per test.
 *
 * Build: i686-w64-mingw32-gcc -O2 -o syncbench32.exe syncbench.c   (x86_64-w64-mingw32-gcc for syncbench64.exe) */
#define _WIN32_WINNT 0x0600  /* condition variables */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double seconds_per_test = 2.0;
static FILE *out_file;
static LARGE_INTEGER qpf;

static double now_s( void )
{
    LARGE_INTEGER c;
    QueryPerformanceCounter( &c );
    return (double)c.QuadPart / (double)qpf.QuadPart;
}

static void report( const char *test, unsigned long long ops, double secs, const char *unit )
{
    char line[256];
    double per = ops ? secs * 1e6 / (double)ops : 0.0;
    snprintf( line, sizeof(line), "SYNCBENCH test=%s ops=%llu seconds=%.3f us_per_%s=%.2f rate_per_s=%.0f\n",
              test, ops, secs, unit, per, secs > 0 ? (double)ops / secs : 0.0 );
    fputs( line, stdout );
    fflush( stdout );
    if (out_file) { fputs( line, out_file ); fflush( out_file ); }
    OutputDebugStringA( line );
}

/* ping-pong between two threads on a pair of waitable objects */
struct pingpong
{
    HANDLE a, b;
    int semaphore;
    volatile LONG stop;
    unsigned long long rounds;
};

static void signal_obj( HANDLE h, int semaphore )
{
    if (semaphore) ReleaseSemaphore( h, 1, NULL );
    else SetEvent( h );
}

static DWORD WINAPI pong_thread( void *arg )
{
    struct pingpong *pp = arg;
    for (;;)
    {
        if (WaitForSingleObject( pp->a, INFINITE ) != WAIT_OBJECT_0) break;
        if (pp->stop) { signal_obj( pp->b, pp->semaphore ); break; }
        signal_obj( pp->b, pp->semaphore );
    }
    return 0;
}

static void run_pingpong( const char *name, int semaphore )
{
    struct pingpong pp = {0};
    HANDLE thread;
    double start, end;

    pp.semaphore = semaphore;
    pp.a = semaphore ? CreateSemaphoreA( NULL, 0, 1, NULL ) : CreateEventA( NULL, FALSE, FALSE, NULL );
    pp.b = semaphore ? CreateSemaphoreA( NULL, 0, 1, NULL ) : CreateEventA( NULL, FALSE, FALSE, NULL );
    thread = CreateThread( NULL, 0, pong_thread, &pp, 0, NULL );
    start = now_s();
    end = start + seconds_per_test;
    for (;;)
    {
        signal_obj( pp.a, semaphore );
        WaitForSingleObject( pp.b, INFINITE );
        pp.rounds++;
        if (!(pp.rounds & 63) && now_s() >= end) break;
    }
    end = now_s();
    pp.stop = 1;
    signal_obj( pp.a, semaphore );
    WaitForSingleObject( thread, INFINITE );
    report( name, pp.rounds, end - start, "round_trip" );
    CloseHandle( thread );
    CloseHandle( pp.a );
    CloseHandle( pp.b );
}

/* a single call in a loop, timed in batches */
#define LOOP_TEST(name, setup, call, cleanup) do { \
    unsigned long long ops = 0; double start, end; \
    setup; \
    start = now_s(); end = start + seconds_per_test; \
    for (;;) { call; ops++; if (!(ops & 63) && now_s() >= end) break; } \
    end = now_s(); \
    cleanup; \
    report( name, ops, end - start, "call" ); \
} while (0)

/* critical section + condition variable hand-off */
static CRITICAL_SECTION cs;
static CONDITION_VARIABLE cv;
static volatile LONG turn, cs_stop;

static DWORD WINAPI cs_thread( void *arg )
{
    EnterCriticalSection( &cs );
    for (;;)
    {
        while (turn != 1 && !cs_stop) SleepConditionVariableCS( &cv, &cs, INFINITE );
        if (cs_stop) break;
        turn = 0;
        WakeAllConditionVariable( &cv );
    }
    LeaveCriticalSection( &cs );
    return 0;
}

static void run_cs_pingpong( void )
{
    unsigned long long rounds = 0;
    double start, end;
    HANDLE thread;

    InitializeCriticalSection( &cs );
    InitializeConditionVariable( &cv );
    turn = 0;
    cs_stop = 0;
    thread = CreateThread( NULL, 0, cs_thread, NULL, 0, NULL );
    start = now_s();
    end = start + seconds_per_test;
    EnterCriticalSection( &cs );
    for (;;)
    {
        turn = 1;
        WakeAllConditionVariable( &cv );
        while (turn != 0) SleepConditionVariableCS( &cv, &cs, INFINITE );
        rounds++;
        if (!(rounds & 63) && now_s() >= end) break;
    }
    cs_stop = 1;
    WakeAllConditionVariable( &cv );
    LeaveCriticalSection( &cs );
    end = now_s();
    WaitForSingleObject( thread, INFINITE );
    CloseHandle( thread );
    DeleteCriticalSection( &cs );
    report( "cs_pingpong", rounds, end - start, "round_trip" );
}

static DWORD WINAPI parked_thread( void *arg )
{
    WaitForSingleObject( (HANDLE)arg, INFINITE );
    return 0;
}

static int wanted( const char *only, const char *name )
{
    if (!only) return 1;
    return strstr( only, name ) != NULL;
}

int main( int argc, char **argv )
{
    const char *out_path = "syncbench.txt", *only = NULL;
    int threads = 0, pipes = 0, i, repeat = 1, r;
    HANDLE park_event, *parked = NULL, *pipe_handles = NULL;

    for (i = 1; i < argc; i++)
    {
        if (!strcmp( argv[i], "--threads" ) && i + 1 < argc) threads = atoi( argv[++i] );
        else if (!strcmp( argv[i], "--pipes" ) && i + 1 < argc) pipes = atoi( argv[++i] );
        else if (!strcmp( argv[i], "--seconds" ) && i + 1 < argc) seconds_per_test = atof( argv[++i] );
        else if (!strcmp( argv[i], "--out" ) && i + 1 < argc) out_path = argv[++i];
        else if (!strcmp( argv[i], "--only" ) && i + 1 < argc) only = argv[++i];
        else if (!strcmp( argv[i], "--repeat" ) && i + 1 < argc) repeat = atoi( argv[++i] );
        else
        {
            fprintf( stderr, "usage: syncbench [--threads N] [--pipes N] [--seconds S] [--repeat N] [--only a,b] [--out FILE]\n" );
            return 2;
        }
    }
    QueryPerformanceFrequency( &qpf );
    out_file = fopen( out_path, "a" );

    park_event = CreateEventA( NULL, TRUE, FALSE, NULL );
    if (threads > 0)
    {
        parked = calloc( threads, sizeof(*parked) );
        for (i = 0; i < threads; i++) parked[i] = CreateThread( NULL, 64 * 1024, parked_thread, park_event, 0, NULL );
    }
    if (pipes > 0)
    {
        pipe_handles = calloc( pipes * 2, sizeof(*pipe_handles) );
        for (i = 0; i < pipes; i++)
            if (!CreatePipe( &pipe_handles[2 * i], &pipe_handles[2 * i + 1], NULL, 0 ))
            {
                pipes = i;
                break;
            }
    }
    Sleep( 200 );  /* let the parked threads reach their wait */

    {
        char line[256];
        snprintf( line, sizeof(line), "SYNCBENCH start arch=%d threads=%d pipes=%d seconds=%.1f repeat=%d\n",
                  (int)(sizeof(void *) * 8), threads, pipes, seconds_per_test, repeat );
        fputs( line, stdout );
        if (out_file) fputs( line, out_file );
        OutputDebugStringA( line );
    }

    for (r = 0; r < repeat; r++)
    {
        if (wanted( only, "event_pingpong" )) run_pingpong( "event_pingpong", 0 );
        if (wanted( only, "sem_pingpong" )) run_pingpong( "sem_pingpong", 1 );
        if (wanted( only, "set_event" ))
        {
            HANDLE e;
            LOOP_TEST( "set_event", e = CreateEventA( NULL, FALSE, FALSE, NULL ), SetEvent( e ), CloseHandle( e ) );
        }
        if (wanted( only, "wait_signaled" ))
        {
            HANDLE e;
            LOOP_TEST( "wait_signaled", e = CreateEventA( NULL, TRUE, TRUE, NULL ), WaitForSingleObject( e, INFINITE ),
                       CloseHandle( e ) );
        }
        if (wanted( only, "wait_timeout0" ))
        {
            HANDLE e;
            LOOP_TEST( "wait_timeout0", e = CreateEventA( NULL, TRUE, FALSE, NULL ), WaitForSingleObject( e, 0 ),
                       CloseHandle( e ) );
        }
        if (wanted( only, "mutex_cycle" ))
        {
            HANDLE m;
            LOOP_TEST( "mutex_cycle", m = CreateMutexA( NULL, FALSE, NULL ),
                       (WaitForSingleObject( m, INFINITE ), ReleaseMutex( m )), CloseHandle( m ) );
        }
        if (wanted( only, "cs_pingpong" )) run_cs_pingpong();
        if (wanted( only, "peek_empty" ))
        {
            MSG msg;
            PeekMessageA( &msg, NULL, 0, 0, PM_NOREMOVE );  /* creates the queue */
            LOOP_TEST( "peek_empty", (void)0, PeekMessageA( &msg, NULL, 0, 0, PM_REMOVE ), (void)0 );
        }
    }

    SetEvent( park_event );
    for (i = 0; i < threads; i++)
    {
        WaitForSingleObject( parked[i], 5000 );
        CloseHandle( parked[i] );
    }
    for (i = 0; i < 2 * pipes; i++) CloseHandle( pipe_handles[i] );
    {
        const char *done = "SYNCBENCH done\n";
        fputs( done, stdout );
        if (out_file) { fputs( done, out_file ); fclose( out_file ); }
        OutputDebugStringA( done );
    }
    return 0;
}
