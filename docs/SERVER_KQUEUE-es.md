# El wineserver en proceso espera con kqueue

[English](SERVER_KQUEUE.md) | [Español](SERVER_KQUEUE-es.md)

**Estado (2026-11-29):** implementado, probado en el host contra un `kevent` simulado y compilado para la consola. Todavía no se ejecutó en la consola. El primer build de consola que lo trae es el build de prueba 05.10; sus resultados van en un informe de hardware, no acá.

## El problema

GTA IV 1.0.8.0 corría a 10–15 fps en la consola, con la GPU ocupada solo el 11–17 % del tiempo (05.00, `reports/wine-hardware-w303/physical/20261129T144138Z/run-0060.log`). Ningún hilo usaba más de un 25 % de un núcleo, aproximadamente. En 210 s de juego, `PWOP` registró unas 8000 llamadas a `NtWaitForSingleObject` por segundo y 760 llamadas a `NtSetEvent` por segundo, a **~120 µs cada una**. Un set sobre un evento que nadie espera solo hace una ida y vuelta al wineserver, así que ese es el costo de una petición al server.

El wineserver corre en un hilo del proceso del título. Su loop principal (`server/fd.c`) espera la próxima petición con epoll de Linux cuando existe y, si no, con `poll()` sobre todos los descriptores que vigila. En el kernel FreeBSD 9 de la consola no hay epoll, por eso cada run registraba `PWSERVER poll_loop epoll_fd=-1`. En ese loop, cada despertar llama a `poll()` con la tabla entera: un socket de peticiones por hilo de Windows, más pipes, sockets y archivos. GTA IV tenía entre 257 y 320 entradas (`PWNET poll_count n=257`). El kernel recorre la tabla completa en cada llamada. Revisa cada descriptor, anota una espera en los que no están listos y después libera esas anotaciones. El costo crece con la cantidad de descriptores y se paga en cada petición al server.

## El cambio

La libkernel de la consola exporta `kqueue` y `kevent`. El SDK de OpenOrbis no trae `<sys/event.h>`, así que [tools/wine_server_kqueue.py](../tools/wine_server_kqueue.py) declara él mismo la ABI de FreeBSD 9: un `struct kevent` de 32 bytes, `EVFILT_READ`/`EVFILT_WRITE` y los flags `EV_*`. [tools/build-wine-delete-server.py](../tools/build-wine-delete-server.py) lo aplica sobre el `server/fd.c` de PS4. El modelo es la rama kqueue del propio Wine para macOS/BSD: `set_fd_events` registra o habilita los filtros de lectura y escritura de un descriptor, y el loop principal recibe solo los descriptores listos en una sola llamada a `kevent`.

La versión de consola agrega estas precauciones:

- **Autotest antes del primer uso.** El test crea un pipe, lo registra, escribe un byte y espera exactamente ese evento de un `kevent` con timeout cero. Un stub de emulador o un kernel que no lo soporte hacen fallar el test, y queda el loop `poll()` de antes. Después de un test fallido no se cierra el descriptor devuelto, porque un stub puede devolver un número que no es un kqueue.
- **Fallback por descriptor.** Cada registro usa `EV_RECEIPT`, así que un rechazo se informa para ese descriptor. Un descriptor rechazado espera en un `poll()` chico junto con el propio descriptor del kqueue. En la misma vuelta, el loop atiende tanto los eventos del kqueue como los descriptores de fallback. `ENOMEM` y cualquier otra falla del propio kqueue vuelven al loop de antes. La tabla `pollfd` se mantiene al día en los dos modos.
- **A/B en el mismo build.** Si `/data/orbisdesk/server-kqueue.txt` contiene `0`, queda el loop de antes. Si el archivo no existe o contiene cualquier otra cosa, se usa kqueue. La elección se hace una sola vez, cuando arranca el server.

El mapeo de eventos sigue la rama kqueue de Wine: `EV_EOF` pasa a `POLLHUP` y `EV_ERROR` pasa a `POLLERR`. Si los eventos de un descriptor no cambian, no hay llamada al sistema. Cambiarlos cuesta una llamada a `kevent`.

## Qué muestra el log

Siempre, una vez por arranque:

| Línea | Significado |
| --- | --- |
| `PWSERVER kqueue fd=N self_test=ok` | el server espera con kqueue |
| `PWSERVER kqueue_off reason=server-kqueue.txt` | el archivo de control pidió el loop de antes |
| `PWSERVER kqueue_off reason=kqueue errno=E` / `reason=self_test errno=E` | kqueue no está disponible o falló el autotest; loop de antes |
| `PWSERVER kqueue_refused n=… fd=… errno=… fallbacks=…` | un descriptor lo atiende el `poll()` chico (los primeros 16, después uno cada 1000) |
| `PWSERVER poll_loop kqueue_fd=-1` | el server entró al loop de antes (reemplaza `epoll_fd=-1`) |

Con trazas o resúmenes de rendimiento activos, los dos loops escriben una línea cada 5 s:

```text
PWSERVER loop mode=kqueue window_ms=5000 wakes=… events=… busy_pct=… busy_ms=… max_busy_us=… users=… active=… fallbacks=…
```

`busy_pct` es la parte de la ventana que el hilo del server pasó fuera de su espera: atendiendo peticiones, timers y eventos de descriptores. Un server cerca del 100 % es el cuello de botella de todos los hilos que lo llaman. `wakes` cuenta las esperas del server que volvieron. `events` cuenta los descriptores que devolvieron esas esperas. Para comparar, sirven las líneas `mode=poll` del mismo build con el archivo de control en `0`.

## Cómo medirlo: `syncbench`

[fixtures/win32/syncbench.c](../fixtures/win32/syncbench.c) mide las llamadas aisladas. Se compila con `i686-w64-mingw32-gcc -O2 -o syncbench32.exe syncbench.c`, o con `x86_64-w64-mingw32-gcc` para la versión de 64 bits. Mide el ping-pong de eventos y de semáforos entre dos hilos, un `SetEvent` suelto, una espera que vuelve enseguida, una espera con timeout cero, un ciclo de mutex, un traspaso con critical section y condition variable (usa las alertas por id de hilo de Wine y nunca llama al server) y `PeekMessage` con la cola vacía. `--threads N` deja N hilos extra estacionados y `--pipes N` abre N pipes anónimos. Los dos agregan descriptores al server, como los hilos y archivos de un juego. Los resultados se agregan a `--out FILE` como líneas `SYNCBENCH`.

Referencia en el host (Wine en WSL2, server Linux con epoll, 2026-11-29): `set_event` 75–83 µs, `event_pingpong` 121–136 µs por ida y vuelta, `cs_pingpong` 69–73 µs, `peek_empty` 2 µs. Los resultados no cambiaron con 100 hilos estacionados y 100 pipes. Estos números muestran que un server Linux no se vuelve más lento con más descriptores. Los despertares entre hilos en WSL2 son lentos, así que los números del host no son una meta para la consola.

## Tests

[tests/test_server_kqueue_host.py](../tests/test_server_kqueue_host.py) compila la rama generada en el host. Usa un kqueue simulado (por nivel, con recibos `EV_RECEIPT`, rechazos configurables y un stub tipo emulador) y la contabilidad de usuarios de poll de Wine. El test comprueba:

- el autotest, y que rechace el stub sin cerrar el descriptor 0;
- el archivo de control;
- el despacho solo de los descriptores listos;
- un descriptor rechazado atendido en la misma vuelta que los eventos del kqueue;
- `events == -1`, el nuevo registro y la baja;
- `POLLOUT`.

Cuando el checkout tiene `.deps/wine/ps4-overlay/server/fd.c`, el test también aplica los contextos del parche sobre ese archivo. El comportamiento del kernel de la consola, incluidos los tipos de descriptor que acepta, solo se comprueba en el hardware.

## Lo que no cubre

- Las esperas y los sets siguen yendo al server. Este cambio abarata cada petición. No elimina peticiones. Resolver eventos, semáforos y mutex dentro del proceso sin pasar por el server, como hace la ruta ntsync de Wine, es otro cambio.
- Los descriptores por hilo (socket de peticiones y pipe de espera) no cambian. Este cambio no decide si sigue haciendo falta la liberación de descriptores de vistas de imagen de `patches/wine/0004-ps4-image-view-fds.patch`.
- `PeekMessage` cuesta alrededor de 1 ms cuando la cola está vacía (run-0060). Probablemente la mayor parte sea `NtYieldExecution` y el flush de superficies, no el server. Este cambio no lo aborda.
