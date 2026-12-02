#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""fixtures/win32/sdlgpu64.c on the host. Built for Windows (MinGW, warnings as errors), and for Linux against an
SDL3 build and run on Lavapipe (Vulkan only, the device without a window: SDLGPU64_DEVICE_ONLY), where both
parts must pass: the shaderless steps, VF3's probe with VF3's own shaders (its output exactly the polygon's pixels
in white), and part 3's tiles (textures, alpha, quads, layers) exactly as the CPU's arithmetic gives them.

Inputs (not in this repository):
  SDL3_DIR     an SDL3 3.4 build folder with libSDL3.so.0 and its source's include/ beside it (SDL3_INCLUDE to
               name the include folder elsewhere). Without it only the Windows build is checked.
  VF3_SHADERS  a folder with VF3's vs_poly/fs_opq/fs_tr/fs_opq_q/fs_tr_q/vs_quad/fs_fog/fs_out .spv files
               (Virtua Fighter 3 Recomp's src/gpu/r3d_shaders.h arrays). Without it part 2 must say "skipped".
The checks themselves: with the probe's draw left out the run must report WRONG, and with other texture RAM on
the GPU the textured tiles must."""
import os, pathlib, shutil, subprocess, sys, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
source = root / 'fixtures/win32/sdlgpu64.c'
icd = '/usr/share/vulkan/icd.d/lvp_icd.x86_64.json'
flags = ['-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror']
sdl_dir = os.environ.get('SDL3_DIR')
include = os.environ.get('SDL3_INCLUDE') or (sdl_dir and str(pathlib.Path(sdl_dir).parent / 'src/include'))
shaders = os.environ.get('VF3_SHADERS')

with tempfile.TemporaryDirectory(prefix='orbisdesk-sdlgpu-') as tmp:
    tmp = pathlib.Path(tmp)
    if shutil.which('x86_64-w64-mingw32-gcc') and include:
        subprocess.run(['x86_64-w64-mingw32-gcc', *flags, '-Wno-cast-function-type', '-I' + include, str(source),
                        '-o', str(tmp / 'sdlgpu64.exe')], check=True)
        print('PASS sdlgpu64.c builds for Windows')
    if not sdl_dir:
        print('SKIP the Lavapipe run: SDL3_DIR is not set')
        sys.exit(0)

    def run(name, text):
        c = tmp / (name + '.c')
        c.write_text(text)
        exe = tmp / name
        subprocess.run(['cc', *flags, '-I' + include, str(c), '-ldl', '-lm', '-o', str(exe)], check=True)
        env = dict(os.environ, VK_ICD_FILENAMES=icd, VK_DRIVER_FILES=icd, SDL_VIDEO_DRIVER='offscreen',
                   SDLGPU64_DRIVERS='vulkan', SDLGPU64_DEVICE_ONLY='1')
        args = [str(exe), sdl_dir] + ([shaders] if shaders else [str(tmp / 'no-shaders')])
        out = subprocess.run(args, env=env, capture_output=True, text=True, timeout=300)
        return out.returncode, out.stdout + out.stderr

    text = source.read_text()
    code, log = run('sdlgpu', text)
    print(log, end='')
    assert 'vulkan: PASSED' in log and code == 0, 'sdlgpu64 failed on Lavapipe'
    if not shaders:
        assert 'VF3\'s probe: skipped' in log
        print('PASS part 1 on Lavapipe; part 2 skipped (VF3_SHADERS not set)')
        sys.exit(0)
    assert "VF3's probe: PASSED" in log and 'the GPU draws the 3D' in log
    print("PASS sdlgpu64 on Lavapipe: VF3's probe draws its polygon")
    # without the polygon's draw, the output must be caught empty
    old = '                p_SDL_DrawGPUPrimitives( rp, 6, 1, 0, 0 );\n'
    assert text.count(old) == 1
    code, log = run('broken', text.replace(old, ''))
    assert code != 0 and 'output: WRONG' in log and 'no 3D on the GPU' in log, log
    print("PASS sdlgpu64 without the polygon's draw: reported WRONG, as VF3's 'no 3D'")
    # part 3's check: the texture RAM the GPU gets differs from the CPU's (zeros): the textured tiles are WRONG
    old = '        memcpy( map + from[4], texram, TEXRAM_SIZE );\n'
    assert text.count(old) == 1
    code, log = run('zeros', text.replace(old, '        memset( map + from[4], 0, TEXRAM_SIZE );\n'))
    wrong = [l for l in log.splitlines() if l.strip().startswith('tile ') and 'WRONG' in l]
    assert code != 0 and len(wrong) >= 20 and 'tile layered pair (first kept)      ok' in log, log
    print('PASS sdlgpu64 with other texture RAM on the GPU: %d textured tiles reported WRONG' % len(wrong))
