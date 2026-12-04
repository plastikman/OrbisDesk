# Música MP3 de Oblivion sin GStreamer

[English](OBLIVION_MP3.md) | [Español](OBLIVION_MP3-es.md)

El issue [#143](https://github.com/jl-casella/OrbisDesk/issues/143) informa que Oblivion pierde la música MP3 a menos que se establezca `bMusicEnabled=0`. OrbisDesk compila Wine sin GStreamer, por lo que los envoltorios de Wine para el divisor MPEG-I y el decodificador Layer-3 no pueden cargar sus implementaciones `winegstreamer`.

## Compatibilidad portada

La compilación del producto OrbisDesk aplica al código fuente fijado de Wine el parche sin GStreamer para MP3 que lleva Orbis-Win (parche de Wine 0987; también enviado en [prospero-win PR #749](https://github.com/mpereiraesaa/prospero-win/pull/749)) al generar los módulos Wine del host. El parche añade a Quartz un divisor de audio MPEG elemental y recurre al DMO `mp3dmod` de Wine, que utiliza el decodificador mpg123 incluido. Lo aplica `tools/wine_source_patches.py`: la compilación del producto lo mantiene aplicado durante todo el bloque de Wine del host (`build-wine.py`, `build-host-wine-closure.py` y `build-host-wine-tree.py` compilan desde el checkout) y después lo revierte, así que el checkout fijado termina limpio. Una ejecución local de `build-wine.py` lo aplica a un checkout limpio y lo deja para los pasos siguientes del host; `python3 tools/wine_source_patches.py reverse` restaura el pin limpio. Cualquier otra modificación del checkout detiene la compilación.

El preparador DirectShow de OrbisDesk comprueba los nuevos marcadores de Quartz y del decodificador, prepara `l3codecx.ax` y escribe los registros de filtros de 32 bits para el divisor y el decodificador. Esta alternativa cubre audio MPEG elemental, como archivos `.mp3`. No añade compatibilidad con AVI, vídeo MPEG ni flujos de sistema MPEG multiplexados.

## Validación

- Se comprobó que el parche se aplica sobre el commit de Wine `490f6d5dcbb2a5047345b8af88d114bbcaad69a8`, fijado por OrbisDesk.
- Los scripts Python modificados de compilación y preparación pasaron la compilación sintáctica.
- La compilación alojada del producto y la validación en PS4 están pendientes. Para aceptar el cambio en la consola hay que iniciar Oblivion con `bMusicEnabled=1` y confirmar que la música se reproduce y cambia de pista sin usar el ajuste alternativo. Registrar el manifiesto/marcador de compilación del paquete y el log correspondiente de la consola.
