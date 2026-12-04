# Oblivion MP3 music without GStreamer

[English](OBLIVION_MP3.md) | [Español](OBLIVION_MP3-es.md)

OrbisDesk issue [#143](https://github.com/jl-casella/OrbisDesk/issues/143) reports that Oblivion loses its MP3 music unless `bMusicEnabled=0` is set. OrbisDesk builds Wine without GStreamer, so Wine's MPEG-I splitter and Layer-3 decoder wrappers cannot load their `winegstreamer` implementations.

## Ported support

The OrbisDesk product build applies the no-GStreamer MP3 patch carried by Orbis-Win (Wine patch 0987; also submitted upstream as [prospero-win PR #749](https://github.com/mpereiraesaa/prospero-win/pull/749)) to the pinned Wine source while producing the host Wine modules. The patch adds an elementary MPEG audio splitter in Quartz and falls back to Wine's `mp3dmod` DMO, which uses the bundled mpg123 decoder. `tools/wine_source_patches.py` applies it: the product build keeps it applied for the whole host Wine block (`build-wine.py`, `build-host-wine-closure.py` and `build-host-wine-tree.py` all compile from the checkout) and reverses it afterwards, so the pinned checkout ends clean. A local `build-wine.py` run applies it to a clean checkout and leaves it there for the following host steps; `python3 tools/wine_source_patches.py reverse` restores the clean pin. Any other modification of the checkout stops the build.

OrbisDesk's DirectShow stager checks for the new Quartz and decoder markers, stages `l3codecx.ax`, and writes 32-bit filter registrations for the splitter and decoder. This fallback covers elementary MPEG audio such as `.mp3` files. It does not add AVI, MPEG video, or multiplexed MPEG system-stream support.

## Validation

- Source patch application was checked against Wine commit `490f6d5dcbb2a5047345b8af88d114bbcaad69a8`, the OrbisDesk pin.
- The modified Python build and staging scripts passed syntax compilation.
- Hosted product build run [47373577741](https://github.com/plastikman/OrbisDesk/actions/runs/47373577741) completed successfully from source commit `11637ea65943a0feb7ce0bf4a81ed33795a2d602`, which includes the merged issue-fix commit `57b0987`.
- The preserved CI evidence contains the i386 compile of `dlls/quartz/mpegaudiosplit.c`; the host Wine report includes `l3codecx.ax` and `mp3dmod.dll`, and the prefix-setup log shows both filters being registered. The product manifest also lists those staged files.
- The candidate is OrbisDesk `05.05`, title ID `ORBW00002`, package SHA-256 `3276093587b337fef8a35023e0081a3e438e886f25d7116e3c04c906646354c0`. It was uploaded to `/data/pkg/IV0000-ORBW00002_00-ORBW000020000000.pkg` on 2026-12-04. The build manifest reports `Wine_booted=false` and `hardware_status=pending`; this is not console validation.
- On 2026-12-04, the user confirmed the PS4 test with Oblivion audio working on this candidate. The console log was not captured in this session, so this is user-reported hardware validation; the build-time `hardware_status=pending` field predates the console test.
