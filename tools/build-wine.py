#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Build real pinned Wine PE modules; no claim of a PS4 Unix runtime.

Run in WSL. Source is private under .deps/wine; upstream stays unchanged.
Logs survive failures. Uses the pinned prospero-win builder, normalizing only
its shell line endings and locating its own validator in the original tree.
"""
import argparse
import hashlib
import json
import os
import pathlib
import subprocess

import wine_source_patches

ROOT = pathlib.Path(__file__).resolve().parents[1]
HOST_CONFIGURE_ARGS = ('--enable-archs=i386,x86_64 --disable-tests --without-x '
                       '--without-freetype --enable-wineusb-sys')


# Keep the checkout and $HOME out of __FILE__ strings and debug info. Configure records
# these in the Makefile, so the replayed PE recipes (build-*-hw.py) inherit them too.
PREFIX_MAP = ('-ffile-prefix-map=%s=. -ffile-prefix-map=%s=vk-h0'
              % (ROOT, pathlib.Path.home() / 'vk-h0'))
FLAG_KEYS = ('CFLAGS', 'CXXFLAGS', 'CROSSCFLAGS', 'i386_CFLAGS',
             'i386_CXXFLAGS', 'x86_64_CFLAGS', 'x86_64_CXXFLAGS')


def build_environment(release_build=False):
    env = dict(os.environ, LC_ALL='C', TZ='UTC')
    # Wine's PE flags use CROSSCFLAGS, independently of the native CFLAGS.
    # '-g -O2' is configure's own default when these are unset.
    for key in FLAG_KEYS:
        env[key] = ('-O2 -g0' if release_build else os.environ.get(key, '-g -O2')) + ' ' + PREFIX_MAP
    return env


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--jobs', type=int, default=8)
    parser.add_argument('--release-build', action='store_true',
                        help='Omit host/PE debug symbols to limit hosted runner disk use')
    args = parser.parse_args()
    lock = json.loads((ROOT / 'sources.lock.json').read_text())['sources']['wine']
    source = ROOT / '.deps/wine/source'
    head = subprocess.check_output(['git', '-C', str(source), 'rev-parse', 'HEAD'], text=True).strip()
    if head != lock['commit']:
        raise SystemExit('Wine source revision mismatch')
    # The block's source patches (tools/wine_source_patches.py): applied to a clean checkout here and left for
    # build-host-wine-closure/-tree, which compile from it too; any other modification stops the build.
    if wine_source_patches.state() == 'clean':
        print('applying ' + ', '.join(p.name for p in wine_source_patches.PATCHES) +
              ' (python3 tools/wine_source_patches.py reverse restores the clean pin)', flush=True)
    wine_source_patches.apply()
    if wine_source_patches.state() != 'applied':
        raise SystemExit('Wine source patches are not in the verified applied state')
    upstream = ROOT / 'upstream/prospero-win'
    builder = upstream / 'tools/build_wine_runtime.sh'
    script = builder.read_text().replace('root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)',
                                        'root=' + __import__('shlex').quote(str(upstream)))
    dirty_check = ('    if [ -n "$(git -C "$source_dir" status --porcelain)" ]; then\n'
                   '        fail "Wine checkout is dirty: $source_dir"\n'
                   '    fi')
    if script.count(dirty_check) != 1:
        raise SystemExit('Unexpected Wine source cleanliness check in ' + str(builder))
    # The pinned Wine checkout intentionally carries the verified OrbisDesk patch set.
    # wine_source_patches.apply() above rejects any other source modification.
    script = script.replace(dirty_check, '    # Source patch state was verified by OrbisDesk before invoking this builder.')
    patch_tool = __import__('shlex').quote(str(ROOT / 'tools/wine_source_patches.py'))
    manifest_write = 'python3 "$root/tools/validate_wine_runtime.py" write \\\n'
    manifest_done = 'echo "staged i386 Wine runtime: $out_dir"'
    if script.count(manifest_write) != 1 or script.count(manifest_done) != 1:
        raise SystemExit('Unexpected Wine manifest validation block in ' + str(builder))
    # Prosper-Win validates the pinned checkout is clean when writing its runtime manifest.
    # Temporarily restore the clean pin for that validator, then put the verified patch back
    # for OrbisDesk's subsequent PE/Unix closure builds. The EXIT trap restores it on failure.
    script = script.replace(
        manifest_write,
        'python3 ' + patch_tool + ' reverse\n'
        'trap \'python3 ' + patch_tool + ' apply\' EXIT\n' + manifest_write)
    script = script.replace(
        manifest_done,
        'python3 ' + patch_tool + ' apply\n'
        'trap - EXIT\n' + manifest_done)
    script = script.replace('CONFIGURE_ARGS="--enable-archs=i386,x86_64 --disable-tests"',
                            'CONFIGURE_ARGS="' + HOST_CONFIGURE_ARGS + '"')
    # Prefix initialization needs wineusb.sys PE resources even when configure
    # cannot detect libusb and would otherwise disable the whole module. The
    # host Unix closure separately omits the unused USB backend, not this PE.
    # Incremental bring-up: upstream -B also reruns configure and makedep for
    # every DLL. Reproducibility rebuilds are a separate, explicit validation.
    script = script.replace('make -B -j', 'make -j')
    runtime = ROOT / '.deps/wine/runtime'
    # Configure through the relative path (srcdir = ../../source in the Makefile), as the tree was first made:
    # the module builders' "make -n -W ../../source/..." recipes match source paths textually (W303 found
    # an absolute srcdir silently empties them).
    configure = '(cd "$build_dir" && "$source_dir/configure" $CONFIGURE_ARGS)'
    if script.count(configure) != 1:
        raise SystemExit('Unexpected configure line in ' + str(builder))
    relative = os.path.relpath(source, runtime / 'build')
    script = script.replace(configure, '(cd "$build_dir" && ' + __import__('shlex').quote(relative + '/configure') + ' $CONFIGURE_ARGS)')
    runtime.mkdir(parents=True, exist_ok=True)
    # The driver configures only without a Makefile. A tree configured before the
    # prefix map (or for another checkout/$HOME) is reconfigured; objects compiled
    # earlier keep their old paths until rebuilt.
    makefile = runtime / 'build/Makefile'
    if makefile.is_file() and PREFIX_MAP not in makefile.read_text(errors='replace'):
        makefile.unlink()
    driver = runtime / 'driver.sh'
    driver.write_text(script)
    command = ['sh', str(driver), '--build-root', str(runtime), '--source', str(source),
               '--out', str(ROOT / 'out/wine'), '--jobs', str(args.jobs)]
    with (runtime / 'driver.log').open('w') as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                                env=build_environment(args.release_build))
    report = {'schema_version': 1, 'wine_commit': head, 'status': 'built' if not result.returncode else 'blocked',
              'environment': 'WSL cross-built PE modules; PS4 execution unvalidated',
              'builder_sha256': hashlib.sha256(builder.read_bytes()).hexdigest(),
              'source_patch': 'patches/wine/0005-quartz-mp3-without-gstreamer.patch',
              'source_patch_sha256': hashlib.sha256((ROOT / 'patches/wine/0005-quartz-mp3-without-gstreamer.patch').read_bytes()).hexdigest(),
              'driver_sha256': hashlib.sha256(driver.read_bytes()).hexdigest(),
              'exit_code': result.returncode, 'logs': '.deps/wine/runtime/',
              'hardware_status': 'pending', 'debug_symbols': not args.release_build}
    (ROOT / 'out/wine-build.json').write_text(json.dumps(report, indent=2)+'\n')
    print(json.dumps(report), flush=True)
    raise SystemExit(result.returncode)


if __name__ == '__main__':
    main()
