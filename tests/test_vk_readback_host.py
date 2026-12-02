#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""native/vk_probe/readback.h on the host: built as fixtures/win32/vkprobe64.c includes it (MinGW, warnings as
errors) and run on Lavapipe, where every case (fill, clear, draw; cold and CPU-dirty; each host-visible memory
type) must read back right, and a broken read must be caught: the same cases with the GPU work left out."""
import os, pathlib, shutil, subprocess, sys, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
icd = '/usr/share/vulkan/icd.d/lvp_icd.x86_64.json'
flags = ['-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-missing-field-initializers']
with tempfile.TemporaryDirectory(prefix='orbisdesk-readback-') as tmp:
    tmp = pathlib.Path(tmp)
    if shutil.which('x86_64-w64-mingw32-gcc'):
        # the Vulkan headers alone (not the rest of the host's /usr/include) for MinGW
        headers = tmp / 'include'
        for name in ('vulkan', 'vk_video'):
            if pathlib.Path('/usr/include', name).is_dir():
                shutil.copytree(pathlib.Path('/usr/include', name), headers / name)
        subprocess.run(['x86_64-w64-mingw32-gcc', *flags, '-fsyntax-only', '-Wno-cast-function-type', '-I' + str(headers),
                        str(root / 'fixtures/win32/vkprobe64.c')], check=True)
        print('PASS vkprobe64.c with readback.h builds for Windows')
    exe = tmp / 'readback'
    subprocess.run(['cc', *flags, str(root / 'tests/vk_readback_host.c'), '-lvulkan', '-o', str(exe)], check=True)
    env = dict(os.environ, VK_ICD_FILENAMES=icd, VK_DRIVER_FILES=icd)
    out = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=60)
    print(out.stdout, end='')
    lines = [l for l in out.stdout.splitlines() if l.startswith('readback type=')]
    assert out.returncode == 0 and lines and all(' ok ' in l for l in lines), out.stderr
    assert {l.split('case=')[1].split()[0] for l in lines} == {'fill', 'clear', 'draw'}
    print('PASS readback.h: %d cases read back right on Lavapipe' % len(lines))
    # The check itself: without the GPU's writes (no submit) every case must say WRONG.
    broken = tmp / 'broken.c'
    text = (root / 'native/vk_probe/readback.h').read_text()
    old = '  RB_CHECK(d->vkQueueSubmit(d->queue, 1, &submit, d->fence));\n  RB_CHECK(d->vkWaitForFences(d->device, 1, &d->fence, VK_TRUE, 5000000000ull));\n'
    assert text.count(old) == 1
    (tmp / 'readback.h').write_text(text.replace(old, '  (void)submit;\n'))
    source = (root / 'tests/vk_readback_host.c').read_text().replace('"../native/vk_probe/readback.h"', '"readback.h"')
    source = source.replace('"../native/vk_probe/shaders/', '"%s/' % (root / 'native/vk_probe/shaders'))
    broken.write_text(source)
    subprocess.run(['cc', *flags, str(broken), '-lvulkan', '-o', str(tmp / 'broken')], check=True)
    out = subprocess.run([str(tmp / 'broken')], env=env, capture_output=True, text=True, timeout=60)
    lines = [l for l in out.stdout.splitlines() if l.startswith('readback type=')]
    assert out.returncode == 1 and lines and all('WRONG' in l for l in lines), out.stdout
    print('PASS readback.h: %d cases without the GPU work all reported WRONG' % len(lines))
