#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host check of native/hw_dxvk_defaults.h (05.18: the DXVK_CONFIG every program in the title starts with).

Without an explicit DXVK_CONFIG the title gets the defaults; an explicit one keeps every option it names (any value,
spaces around '=') and gets the defaults it does not name; a name that only begins like a default is not that
default; the compiler policy's generated suffix stays last, so pw_compiler_clean still drops only it; a result
that does not fit is refused. native/wine_hardware.c adds it after gpu-env.txt and the starter's variables.
"""
import pathlib, re, subprocess, tempfile

r = pathlib.Path(__file__).resolve().parents[1]
MARK = ';[__orbisdesk_compiler_policy_v1__]'
CASES = [
    (None, 'dxvk.enableDescriptorBuffer=False'),
    ('', 'dxvk.enableDescriptorBuffer=False'),
    ('dxvk.enableDescriptorBuffer=True', 'dxvk.enableDescriptorBuffer=True'),
    (' dxvk.enableDescriptorBuffer = Auto', ' dxvk.enableDescriptorBuffer = Auto'),
    ('d3d9.maxFrameRate=30', 'd3d9.maxFrameRate=30;dxvk.enableDescriptorBuffer=False'),
    ('d3d9.maxFrameRate=30;', 'd3d9.maxFrameRate=30;dxvk.enableDescriptorBuffer=False'),
    ('dxvk.enableDescriptorBufferX=1', 'dxvk.enableDescriptorBufferX=1;dxvk.enableDescriptorBuffer=False'),
    ('a=1;dxvk.enableDescriptorBuffer=True;b=2', 'a=1;dxvk.enableDescriptorBuffer=True;b=2'),
    ('a=1' + MARK + 'dxvk.enableGraphicsPipelineLibrary=False',
     'a=1;dxvk.enableDescriptorBuffer=False' + MARK + 'dxvk.enableGraphicsPipelineLibrary=False'),
    (MARK + 'x=1', 'dxvk.enableDescriptorBuffer=False' + MARK + 'x=1'),
]

code = r'''
#include <stdio.h>
#include "hw_dxvk_defaults.h"
#include "pw_compiler_policy.h"
static void one( const char *user )
{
    char out[256], clean[256];
    if (!hw_dxvk_config( user, out, sizeof(out) )) { puts( "REFUSED" ); return; }
    pw_compiler_clean( out + 18, clean, sizeof(clean) );
    printf( "%s|%s\n", out, clean );
}
int main( int argc, char **argv )
{
    char small[24];
    int i;
    for (i = 1; i < argc; i++) one( argv[i][0] == '@' ? NULL : argv[i] + 1 );
    printf( "small=%d\n", hw_dxvk_config( NULL, small, sizeof(small) ) );
    return 0;
}
'''

policy = r / 'platform/ps4/pw_compiler_policy.h'
with tempfile.TemporaryDirectory() as t:
    p = pathlib.Path(t)
    (p / 'check.c').write_text(code)
    includes = ['-I' + str(r / 'native')]
    if policy.exists():
        includes.append('-I' + str(r / 'platform/ps4'))
    else:   # the policy header's cleaner, as it is in the tree (a checkout without it still checks the merge)
        (p / 'pw_compiler_policy.h').write_text(
            '#include <string.h>\n#define PW_COMPILER_MARK "%s"\n'
            'static int pw_compiler_clean(const char *b,char *o,size_t c){const char *m=b?strstr(b,PW_COMPILER_MARK):NULL;'
            'size_t n=b?(m?(size_t)(m-b):strlen(b)):0;if(n>=c)return 0;if(n)memcpy(o,b,n);o[n]=0;return 1;}\n' % MARK)
        includes.append('-I' + str(p))
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', *includes, str(p / 'check.c'),
                    '-o', str(p / 'check')], check=True)
    out = subprocess.run([str(p / 'check'), *[('@' if u is None else '=' + u) for u, _ in CASES]],
                         check=True, capture_output=True, text=True).stdout.splitlines()

for (user, want), line in zip(CASES, out):
    got, cleaned = line.split('|', 1)
    assert got == '--env=DXVK_CONFIG=' + want, (user, got)
    # the compiler policy cleanup still removes exactly its own suffix, and never the defaults
    assert cleaned == want.split(MARK)[0], (user, cleaned)
assert out[len(CASES)] == 'small=0', out
print('PASS: defaults alone, explicit options kept, missing defaults added, prefix names not confused, '
      'compiler policy suffix kept last, too long refused')

src = r / 'native/wine_hardware.c'
text = src.read_text() if src.exists() else ''
if 'hw_dxvk_config(' in text:
    gpu = text.index('PWGPUENV file=')
    call = text.index('hw_dxvk_config(user,dxvk_config')
    end = text.index('args[argc]=NULL;', gpu)
    assert gpu < call < end, 'DXVK defaults must come after gpu-env.txt and before the argument list ends'
    assert re.search(r'#include "hw_dxvk_defaults.h"', text)
    print('PASS: native/wine_hardware.c adds them after gpu-env.txt and the starter\'s variables')
else:
    print('SKIP: native/wine_hardware.c without the 05.18 call in this checkout')
