# Oblivion MP3 music without GStreamer

[English](OBLIVION_MP3.md) | [Español](OBLIVION_MP3-es.md)

OrbisDesk issue [#143](https://github.com/jl-casella/OrbisDesk/issues/143) reports that Oblivion loses its MP3 music unless `bMusicEnabled=0` is set. OrbisDesk builds Wine without GStreamer, so Wine's MPEG-I splitter and Layer-3 decoder wrappers cannot load their `winegstreamer` implementations.

## Ported support

The OrbisDesk product build applies the no-GStreamer MP3 patch carried by Orbis-Win (Wine patch 0987; also submitted upstream as [prospero-win PR #749](https://github.com/mpereiraesaa/prospero-win/pull/749)) to the pinned Wine source while producing the host Wine modules. The patch adds an elementary MPEG audio splitter in Quartz and falls back to Wine's `mp3dmod` DMO, which uses the bundled mpg123 decoder. `tools/wine_source_patches.py` applies it: the product build keeps it applied for the whole host Wine block (`build-wine.py`, `build-host-wine-closure.py` and `build-host-wine-tree.py` all compile from the checkout) and reverses it afterwards, so the pinned checkout ends clean. A local `build-wine.py` run applies it to a clean checkout and leaves it there for the following host steps; `python3 tools/wine_source_patches.py reverse` restores the clean pin. Any other modification of the checkout stops the build.

OrbisDesk's DirectShow stager checks for the new Quartz and decoder markers, stages `l3codecx.ax`, and writes 32-bit filter registrations for the splitter and decoder. This fallback covers elementary MPEG audio such as `.mp3` files. It does not add AVI, MPEG video, or multiplexed MPEG system-stream support.

## Validation

- Source patch application was checked against Wine commit `490f6d5dcbb2a5047345b8af88d114bbcaad69a8`, the OrbisDesk pin.
- The modified Python build and staging scripts passed syntax compilation.
- Hosted product build and PS4 validation are pending. Console acceptance requires launching Oblivion with `bMusicEnabled=1` and confirming music playback and track changes without the config workaround. Record the package manifest/build marker and matching console log with the result.
