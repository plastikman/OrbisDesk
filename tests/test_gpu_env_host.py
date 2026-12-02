#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host check of native/hw_gpu_env.h (/data/orbisdesk/gpu-env.txt -> --env= launch arguments).

Compiles the header's parser with ASan/UBSan and feeds it files: allowed and refused names,
values with spaces, comments, CRLF, an over-long line, more lines than HW_GPU_ENV_MAX and a
missing final newline. Not a console test: whether RADV/DXVK read the variables is checked by
the PWGPUENV and launch_arg lines of a physical run.
"""
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]

DRIVER = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "hw_gpu_env.h"

static int run(const char *text, char out[][HW_GPU_ENV_LEN], int *rejected)
{
    FILE *f=tmpfile();
    assert(f);
    fputs(text,f);
    rewind(f);
    int n=hw_gpu_env_parse(f,out,HW_GPU_ENV_MAX,rejected);
    fclose(f);
    return n;
}

int main(void)
{
    char out[HW_GPU_ENV_MAX][HW_GPU_ENV_LEN];
    int rejected, n;

    n=run("RADV_DEBUG=nohiz,nofastclears\r\n# comment\n\nDXVK_HUD=fps\n",out,&rejected);
    assert(n==2 && rejected==0);
    assert(!strcmp(out[0],"--env=RADV_DEBUG=nohiz,nofastclears"));
    assert(!strcmp(out[1],"--env=DXVK_HUD=fps"));

    /* not allowed: other prefixes, lowercase, spaces, no '=', empty name */
    n=run("WINEDEBUG=+all\nLD_PRELOAD=/x.so\nradv_debug=nohiz\nRADV_DEBUG=a b\nRADV_DEBUG\n=x\nPW_TRACE=1\n",out,&rejected);
    assert(n==0 && rejected==7);

    /* empty value is allowed (unsets the meaning of a switch for Mesa) */
    n=run("ACO_DEBUG=\n",out,&rejected);
    assert(n==1 && rejected==0 && !strcmp(out[0],"--env=ACO_DEBUG="));

    /* more than HW_GPU_ENV_MAX: the extra ones are refused, never written past out[] */
    n=run("RADV_A=1\nRADV_B=2\nRADV_C=3\nRADV_D=4\nRADV_E=5\nMESA_F=6\n",out,&rejected);
    assert(n==HW_GPU_ENV_MAX && rejected==2);
    assert(!strcmp(out[3],"--env=RADV_D=4"));

    /* too long for HW_GPU_ENV_LEN, and longer than the read buffer (its tail must not be read
     * as a line of its own) */
    char big[2048];
    memset(big,'A',sizeof(big));
    memcpy(big,"RADV_X=",7);
    big[200]='\n';
    big[201]=0;
    n=run(big,out,&rejected);
    assert(n==0 && rejected==1);
    memset(big,'B',sizeof(big));
    memcpy(big,"RADV_Y=",7);
    big[1500]='\n';
    memcpy(big+1501,"MESA_OK=1\n",11);
    n=run(big,out,&rejected);
    assert(n==1 && rejected==1 && !strcmp(out[0],"--env=MESA_OK=1"));

    /* last line without a newline */
    n=run("RADV_PERFTEST=nosam",out,&rejected);
    assert(n==1 && rejected==0 && !strcmp(out[0],"--env=RADV_PERFTEST=nosam"));

    puts("gpu-env host check: ok");
    return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory() as tmp:
        src = pathlib.Path(tmp) / 'gpu_env_check.c'
        exe = pathlib.Path(tmp) / 'gpu_env_check'
        src.write_text(DRIVER)
        cmd = ['cc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-Wall', '-Wextra', '-Werror', '-g',
               '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
               '-I', str(ROOT / 'native'), str(src), '-o', str(exe)]
        subprocess.run(cmd, check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stdout.write(result.stdout)
        sys.stderr.write(result.stderr)
        if result.returncode != 0:
            print('gpu-env host check: FAILED', file=sys.stderr)
            return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
