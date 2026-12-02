/* SPDX-License-Identifier: MIT */
/* 05.09: GPU driver switches for the next starts without a rebuild (GTA IV colours, GFX7 HTILE).
 * /data/orbisdesk/gpu-env.txt holds up to HW_GPU_ENV_MAX lines NAME=VALUE; each becomes a
 * --env= launch argument, so RADV, ACO and DXVK in this title read it (wine_boot.c putenv).
 * Only RADV_, ACO_, DXVK_ and MESA_ names are taken: the file cannot change Wine's or the
 * launcher's own variables. Blank lines and lines starting with '#' are skipped. The file is
 * kept: delete it to go back. Every start logs what it took (PWGPUENV), so a run's log says
 * which switches its frames were rendered with. */
#ifndef HW_GPU_ENV_H
#define HW_GPU_ENV_H

#include <stdio.h>
#include <string.h>

#define HW_GPU_ENV "/data/orbisdesk/gpu-env.txt"
enum {HW_GPU_ENV_MAX=4, HW_GPU_ENV_LEN=160};

/* 1 when `line` (no line end) is NAME=VALUE with an allowed prefix, a NAME of [A-Z0-9_] and a
 * VALUE of printable characters without spaces that fits "--env=" in HW_GPU_ENV_LEN. */
static int hw_gpu_env_allowed(const char *line)
{
    static const char *const prefixes[]={"RADV_","ACO_","DXVK_","MESA_"};
    int prefixed=0;
    for(unsigned i=0;i<sizeof(prefixes)/sizeof(prefixes[0]);i++)
        if(!strncmp(line,prefixes[i],strlen(prefixes[i]))) prefixed=1;
    if(!prefixed) return 0;
    const char *eq=strchr(line,'=');
    if(!eq || eq==line) return 0;
    for(const char *p=line;p<eq;p++)
        if(!((*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||*p=='_')) return 0;
    for(const char *p=eq+1;*p;p++)
        if(*p<=' '||*p>'~') return 0;
    return strlen(line)+6<HW_GPU_ENV_LEN;
}

/* Reads `file` into out[i] = "--env=NAME=VALUE"; returns how many were taken (at most max).
 * *rejected counts non-blank, non-comment lines refused (bad name, prefix, value, too long or
 * over max). */
static int hw_gpu_env_parse(FILE *file,char out[][HW_GPU_ENV_LEN],int max,int *rejected)
{
    char line[512];
    int taken=0;
    *rejected=0;
    while(fgets(line,sizeof(line),file)) {
        size_t len=strcspn(line,"\r\n");
        int whole=line[len]!=0 || feof(file);
        line[len]=0;
        if(!whole) {  /* longer than the buffer: refuse it and skip its rest */
            int c;
            while((c=fgetc(file))!=EOF && c!='\n') {}
            ++*rejected;
            continue;
        }
        if(!line[0] || line[0]=='#') continue;
        if(taken>=max || !hw_gpu_env_allowed(line)) {++*rejected;continue;}
        len=strlen(line);  /* hw_gpu_env_allowed: 6 + len < HW_GPU_ENV_LEN */
        memcpy(out[taken],"--env=",6);
        memcpy(out[taken]+6,line,len+1);
        taken++;
    }
    return taken;
}

#endif
