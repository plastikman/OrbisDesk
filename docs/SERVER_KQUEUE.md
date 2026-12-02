# The in-process wineserver waits with kqueue

[English](SERVER_KQUEUE.md) | [Español](SERVER_KQUEUE-es.md)

**Status (2026-11-29):** implemented and checked on the host against a simulated `kevent`; compiled for the console. Not yet run on the console. The first console build carrying it is the 05.10 test build; its results belong in a hardware report, not here.

## The problem

GTA IV 1.0.8.0 ran at 10–15 fps on the console with the GPU busy 11–17 % of the time (05.00, `reports/wine-hardware-w303/physical/20261129T144138Z/run-0060.log`). No thread used more than about 25 % of a core. Over 210 s of play, `PWOP` recorded about 8000 `NtWaitForSingleObject` calls per second and 760 `NtSetEvent` calls per second at **~120 µs each**. A set of an event nobody waits for does nothing but one round trip to the wineserver, so that is the cost of one server request.

The wineserver runs on a thread of the title process. Its main loop (`server/fd.c`) waits for the next request with Linux epoll where it exists, and otherwise with `poll()` over every descriptor it watches. Epoll does not exist on the console's FreeBSD 9 kernel, so every run logged `PWSERVER poll_loop epoll_fd=-1`. In that loop, each wake calls `poll()` with the whole table: one request socket per Windows thread, plus pipes, sockets and files. GTA IV had 257–320 entries (`PWNET poll_count n=257`). The kernel walks the entire table on every call. It checks each descriptor, records a wait on the descriptors that are not ready and then releases those records. The cost grows with the number of descriptors and is paid on every server request.

## The change

The console's libkernel exports `kqueue` and `kevent`. The OpenOrbis SDK has no `<sys/event.h>`, so [tools/wine_server_kqueue.py](../tools/wine_server_kqueue.py) declares the FreeBSD 9 ABI itself: a 32-byte `struct kevent`, `EVFILT_READ`/`EVFILT_WRITE` and the `EV_*` flags. [tools/build-wine-delete-server.py](../tools/build-wine-delete-server.py) applies it to the PS4 `server/fd.c`. Wine's own kqueue branch for macOS/BSD is the model: `set_fd_events` registers or enables a descriptor's read and write filters, and the main loop gets only the ready descriptors from one `kevent` call.

The console version adds these precautions:

- **Self-test before first use.** The test creates a pipe, registers it, writes one byte and expects exactly that event from a zero-timeout `kevent`. An emulator stub or a refusing kernel fails the test, and the old `poll()` loop stays. After a failed test the returned descriptor is not closed, because a stub may return a number that is not a kqueue.
- **Per-descriptor fallback.** Each registration uses `EV_RECEIPT`, so a refusal is reported for that descriptor. A refused descriptor waits in a small `poll()` together with the kqueue descriptor itself. In the same iteration, the loop serves both the kqueue events and the fallback descriptors. `ENOMEM` and any other failure of the kqueue itself fall back to the old loop. The `pollfd` table is kept current in either mode.
- **A/B on one build.** `/data/orbisdesk/server-kqueue.txt` containing `0` keeps the old loop. If the file is missing or contains anything else, kqueue is used. The choice is made once, when the server starts.

Event mapping follows Wine's kqueue branch: `EV_EOF` becomes `POLLHUP` and `EV_ERROR` becomes `POLLERR`. Unchanged events cost no system call. Changing a descriptor's events costs one `kevent` call.

## What the log shows

Always, once per start:

| Line | Meaning |
| --- | --- |
| `PWSERVER kqueue fd=N self_test=ok` | the server waits with kqueue |
| `PWSERVER kqueue_off reason=server-kqueue.txt` | the control file asked for the old loop |
| `PWSERVER kqueue_off reason=kqueue errno=E` / `reason=self_test errno=E` | kqueue is unavailable or failed the test; old loop |
| `PWSERVER kqueue_refused n=… fd=… errno=… fallbacks=…` | one descriptor is served by the small `poll()` (first 16, then every 1000th) |
| `PWSERVER poll_loop kqueue_fd=-1` | the server entered the old loop (replaces `epoll_fd=-1`) |

With traces or performance summaries on, both loops log a line every 5 s:

```text
PWSERVER loop mode=kqueue window_ms=5000 wakes=… events=… busy_pct=… busy_ms=… max_busy_us=… users=… active=… fallbacks=…
```

`busy_pct` is the share of the window the server thread spent outside its wait: handling requests, timers and descriptor events. A server near 100 % is the bottleneck for every thread that calls it. `wakes` counts the server's waits that returned. `events` counts the descriptors those waits returned. `mode=poll` lines from the same build with the control file set to `0` give the comparison.

## Measuring it: `syncbench`

[fixtures/win32/syncbench.c](../fixtures/win32/syncbench.c) measures the calls in isolation. Build it with `i686-w64-mingw32-gcc -O2 -o syncbench32.exe syncbench.c`, or with `x86_64-w64-mingw32-gcc` for the 64-bit version. It measures event and semaphore ping-pong between two threads, a lone `SetEvent`, a wait that returns at once, a zero-timeout wait, a mutex cycle, a critical-section and condition-variable hand-off, which uses Wine's thread-id alerts and never calls the server, and `PeekMessage` on an empty queue. `--threads N` parks N extra threads, and `--pipes N` opens N anonymous pipes. Both add server descriptors, as a game's threads and files do. Results are appended to `--out FILE` as `SYNCBENCH` lines.

Reference on the host (Wine in WSL2, Linux epoll server, 2026-11-29): `set_event` 75–83 µs, `event_pingpong` 121–136 µs per round trip, `cs_pingpong` 69–73 µs, `peek_empty` 2 µs. Results did not change with 100 parked threads and 100 pipes. These numbers show that a Linux server does not slow down with more descriptors. Cross-thread wakes in WSL2 are slow, so the host numbers are not a target for the console.

## Tests

[tests/test_server_kqueue_host.py](../tests/test_server_kqueue_host.py) compiles the generated branch on the host. It uses a simulated kqueue (level-triggered, `EV_RECEIPT` receipts, configurable refusals and an emulator-like stub) and Wine's poll-user bookkeeping. The test checks:

- the self-test, and its refusal of the stub without closing descriptor 0;
- the control file;
- dispatch of the ready descriptors only;
- a refused descriptor served in the same iteration as kqueue events;
- `events == -1`, re-registration and removal;
- `POLLOUT`.

When the checkout has `.deps/wine/ps4-overlay/server/fd.c`, the test also applies the patch contexts to that file. The console kernel's behaviour, including which descriptor types it accepts, is checked only on hardware.

## Not covered

- Waits and sets themselves still go to the server. This change makes each request cheaper. It does not remove requests. Events, semaphores and mutexes handled inside the process without the server, like Wine's ntsync path, are a separate change.
- The descriptors per thread (request socket and wait pipe) are unchanged. This change does not decide whether the image-view descriptor release of `patches/wine/0004-ps4-image-view-fds.patch` is still needed.
- `PeekMessage` costs about 1 ms when the queue is empty (run-0060). Most of that is probably `NtYieldExecution` and the surface flush, not the server. This change does not address it.
