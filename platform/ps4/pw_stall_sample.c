/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* OrbisDesk 05.17: where running Wine threads execute, twenty times a second (GTA IV hitches while driving, 05.15
 * run-0153/0154: every thread waits but one for 200-800 ms). 05.16's stallprobe64.exe suspended the game's threads
 * through Wine, read no register context for 96% of its samples and froze the game; this samples from the native
 * side instead.
 *
 * The launcher sets PW_STALLSAMPLE to an output path when /data/orbisdesk/stallsample.on exists (native/
 * wine_hardware.c); nothing runs otherwise. Once signals take the raw entry (pw_wine_signals.c: a signal in 32-bit
 * code needs the host FS base back before any C), the first Wine thread to mark itself busy starts one sampler
 * thread. Every 50 ms it sends SIGPROF to each Wine thread outside its outer Nt call (pw_wine_threads.c); the
 * handler records the interrupted CS, RIP and RSP and copies 128 bytes of the stack through a pipe with raw
 * system calls (an unmapped range fails the write with EFAULT instead of faulting here; write is wrapped in this
 * link, raw calls avoid its lock). The sampler thread prints the records:
 *   H header;  K <us> sent=<n> waiting=<n>  per tick;
 *   S <us> <native tid> <32|64> <rip> <rsp> | <stack words that look like code addresses, up to 8>
 * Times are sceKernelGetProcessTime microseconds, as PWFRAME and PWOP lines. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "pw_wine_context.h"

extern uint64_t sceKernelGetProcessTime(void);
extern int pthread_getthreadid_np(void);
extern int pw_wine_sigaction(int,const struct sigaction *,struct sigaction *);
extern int pw_wine_pthread_sigmask(int,const sigset_t *,sigset_t *);
extern int pw_wine_native_signals_active(void);
extern unsigned pw_wine_threads_signal_running(int signal,long self,unsigned *waiting);
extern long pw_native_syscall_at(uintptr_t entry,long number,long a1,long a2,long a3);
extern uintptr_t pw_native_raw_syscall;

enum {PW_SAMPLE_RING=1024,PW_SAMPLE_STACK=128,PW_SAMPLE_PERIOD_US=50000,PW_SYS_READ=3,PW_SYS_WRITE=4};
enum {PW_ORBIS_CS32=0x33};  /* pw_wine_signals.c: CS of a thread interrupted in 32-bit code */
static const uint64_t PW_SAMPLE_MAX_BYTES=512ull<<20;
typedef struct PwSample {
    _Atomic unsigned seq;
    int tid;
    unsigned bytes;
    uint64_t us,cs,rip,rsp;
    unsigned char stack[PW_SAMPLE_STACK];
} PwSample;
static PwSample ring[PW_SAMPLE_RING];
static _Atomic unsigned ring_head;
static _Atomic int pipe_busy;
static int probe_fd[2]={-1,-1};
static _Atomic int state;  /* 0 not decided, 1 started, 2 off */

static void sample_handler(int signal,void *info,void *context)
{
    const PwOrbisUcontext *uc=context;
    int saved=errno;
    unsigned n=atomic_fetch_add_explicit(&ring_head,1,memory_order_relaxed);
    PwSample *s=&ring[n%PW_SAMPLE_RING];
    (void)signal;(void)info;
    s->tid=pthread_getthreadid_np();s->us=sceKernelGetProcessTime();
    s->cs=uc->uc_mcontext.mc_cs;s->rip=uc->uc_mcontext.mc_rip;s->rsp=uc->uc_mcontext.mc_rsp;s->bytes=0;
    if(!atomic_exchange_explicit(&pipe_busy,1,memory_order_acquire)) {
        uint64_t sp=s->cs==PW_ORBIS_CS32?(uint32_t)s->rsp:s->rsp;
        long w=pw_native_syscall_at(pw_native_raw_syscall,PW_SYS_WRITE,probe_fd[1],(long)sp,PW_SAMPLE_STACK);
        if(w>0) {
            long r=pw_native_syscall_at(pw_native_raw_syscall,PW_SYS_READ,probe_fd[0],(long)s->stack,w);
            if(r>0)s->bytes=(unsigned)r;
        }
        /* a write that faulted part way may leave bytes behind: the pipe is empty for the next sample */
        unsigned char drain[PW_SAMPLE_STACK];
        while(pw_native_syscall_at(pw_native_raw_syscall,PW_SYS_READ,probe_fd[0],(long)drain,sizeof(drain))>0) {}
        atomic_store_explicit(&pipe_busy,0,memory_order_release);
    }
    atomic_store_explicit(&s->seq,n+1,memory_order_release);
    errno=saved;
}

static int code_address(uint64_t value,uint64_t sp,int wow)
{
    if(value+0x100000>sp && value<sp+0x100000)return 0;  /* the stack itself */
    return wow?value>=0x10000&&value<0x80000000u:value>=0x100000000ull&&value<0x800000000000ull;
}

static size_t put_sample(FILE *out,const PwSample *s)
{
    int wow=s->cs==PW_ORBIS_CS32;
    uint64_t sp=wow?(uint32_t)s->rsp:s->rsp;
    unsigned found=0,step=wow?4:8;
    int length=fprintf(out,"S %llu %d %s %llx %llx |",(unsigned long long)s->us,s->tid,wow?"32":"64",
                       (unsigned long long)s->rip,(unsigned long long)sp);
    size_t total=length>0?(size_t)length:0;
    for(unsigned i=0;i+step<=s->bytes&&found<8;i+=step) {
        uint64_t value=0;
        memcpy(&value,s->stack+i,step);
        if(!code_address(value,sp,wow))continue;
        length=fprintf(out," %llx",(unsigned long long)value);
        if(length>0)total+=(size_t)length;
        found++;
    }
    fputc('\n',out);
    return total+1;
}

static void *sampler(void *value)
{
    FILE *out=value;
    unsigned tail=0,lost=0;
    uint64_t last_flush=0,bytes=0;
    long self=pthread_getthreadid_np();
    sigset_t block;sigemptyset(&block);sigaddset(&block,SIGPROF);
    pw_wine_pthread_sigmask(SIG_BLOCK,&block,NULL);
    for(;;) {
        usleep(PW_SAMPLE_PERIOD_US);
        unsigned waiting=0,sent=pw_wine_threads_signal_running(SIGPROF,self,&waiting);
        uint64_t now=sceKernelGetProcessTime();
        /* the records of the previous ticks; one still being written waits for the next tick, unless far behind */
        unsigned head=atomic_load_explicit(&ring_head,memory_order_acquire);
        while(tail!=head) {
            PwSample *s=&ring[tail%PW_SAMPLE_RING];
            if(head-tail>PW_SAMPLE_RING/2) {tail++;lost++;continue;}
            if(atomic_load_explicit(&s->seq,memory_order_acquire)!=tail+1) {
                if(head-tail>64) {tail++;lost++;continue;}
                break;
            }
            bytes+=put_sample(out,s);
            tail++;
        }
        int length=fprintf(out,"K %llu sent=%u waiting=%u lost=%u\n",(unsigned long long)now,sent,waiting,lost);
        if(length>0)bytes+=(uint64_t)length;
        if(now-last_flush>=1000000) {fflush(out);last_flush=now;}
        if(bytes>PW_SAMPLE_MAX_BYTES) {
            fprintf(out,"H end bytes=%llu\n",(unsigned long long)bytes);fclose(out);
            fprintf(stderr,"PWSAMPLE stop bytes=%llu\n",(unsigned long long)bytes);
            return NULL;
        }
    }
}

static int sampler_start(const char *path)
{
    if(pipe(probe_fd))return -errno;
    for(int i=0;i<2;i++) {
        int flags=fcntl(probe_fd[i],F_GETFL);
        if(flags<0||fcntl(probe_fd[i],F_SETFL,flags|O_NONBLOCK))return -errno;
    }
    FILE *out=fopen(path,"w");
    if(!out)return -errno;
    setvbuf(out,NULL,_IOFBF,1<<16);
    fprintf(out,"H stallsample version=1 period_us=%d stack_bytes=%d\n",PW_SAMPLE_PERIOD_US,PW_SAMPLE_STACK);
    fflush(out);
    struct sigaction action;
    memset(&action,0,sizeof(action));
    void (*handler)(int,void *,void *)=sample_handler;
    memcpy(&action,&handler,sizeof(handler));  /* the handler union opens the structure, as pw_wine_sigaction reads it */
    action.sa_flags=SA_SIGINFO|SA_RESTART|SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    if(pw_wine_sigaction(SIGPROF,&action,NULL)) {int e=errno;fclose(out);return -e;}
    pthread_t thread;
    int rc=pthread_create(&thread,NULL,sampler,out);
    if(rc) {fclose(out);return -rc;}
    pthread_detach(thread);
    return 0;
}

/* pw_wine_threads.c, the first busy mark of each Wine thread */
void pw_stall_sample_thread_seen(void)
{
    if(atomic_load_explicit(&state,memory_order_acquire))return;
    const char *path=getenv("PW_STALLSAMPLE");
    if(!path||!path[0]) {atomic_store(&state,2);return;}
    if(!pw_wine_native_signals_active()||!pw_native_raw_syscall)return;  /* a later thread starts it */
    int expected=0;
    if(!atomic_compare_exchange_strong(&state,&expected,1))return;
    int rc=sampler_start(path);
    fprintf(stderr,"PWSAMPLE start path=%s rc=%d\n",path,rc);
}
