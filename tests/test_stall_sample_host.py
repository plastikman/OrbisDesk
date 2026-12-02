#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Stall sampler (platform/ps4/pw_stall_sample.c) with the real thread table (pw_wine_threads.c) on the host.

Checks: only marked threads outside their Nt call are signalled; a thread inside one is counted as waiting; the
handler's stack copy through the pipe for a 32-bit and a 64-bit frame, and an unmapped stack giving no words without
faulting; the sampler's S/K lines. Linux signal frames are not the console's: the handler is also called directly
with crafted Orbis contexts. Does not claim console raw-signal acceptance.
"""
import pathlib,subprocess,sys,tempfile
ROOT=pathlib.Path(__file__).resolve().parents[1]
N=r'''
#define _GNU_SOURCE
#include <assert.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#define __ORBIS__ 1
'''+(ROOT/'platform/ps4/pw_wine_threads.c').read_text()+r'''
'''+(ROOT/'platform/ps4/pw_stall_sample.c').read_text()+r'''
#undef sa_sigaction
#define sa_sigaction __sigaction_handler.sa_sigaction
int pthread_getthreadid_np(void){return syscall(SYS_gettid);}
int pw_wine_orbis_signal(int sig){return sig;}
int pw_wine_pthread_sigmask(int how,const sigset_t *set,sigset_t *old){return pthread_sigmask(how,set,old);}
int __real_pthread_create(pthread_t *t,const pthread_attr_t *a,void *(*r)(void *),void *p){return pthread_create(t,a,r,p);}
int scePthreadSetaffinity(pthread_t t,uint64_t m){(void)t;(void)m;return 0;}
void scePthreadGetaffinity(pthread_t t,uint64_t *m){(void)t;*m=63;}
uint64_t sceKernelGetProcessTime(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1000000ull+t.tv_nsec/1000;}
int pw_wine_native_signals_active(void){return 1;}
uintptr_t pw_native_raw_syscall=1;
long pw_native_syscall_at(uintptr_t entry,long number,long a1,long a2,long a3){
 (void)entry;long r=syscall(number==3?SYS_read:SYS_write,a1,a2,a3);return r;}
static _Atomic int host_hits;
static void host_handler(int sig,siginfo_t *info,void *ctx){(void)sig;(void)info;(void)ctx;atomic_fetch_add(&host_hits,1);}
int pw_wine_sigaction(int sig,const struct sigaction *a,struct sigaction *o){
 struct sigaction h;memset(&h,0,sizeof(h));h.sa_flags=SA_SIGINFO|SA_RESTART;h.sa_sigaction=host_handler;(void)a;return sigaction(sig,&h,o);}
static _Atomic int go,stop;static long busy_tid,run_tid;
static void *busy_thread(void *u){(void)u;busy_tid=pthread_getthreadid_np();pw_wine_thread_busy(1);atomic_fetch_add(&go,1);while(!atomic_load(&stop))sched_yield();return NULL;}
static void *run_thread(void *u){(void)u;run_tid=pthread_getthreadid_np();pw_wine_thread_busy(1);pw_wine_thread_busy(0);atomic_fetch_add(&go,1);
 while(!atomic_load(&stop)){volatile unsigned x=0;for(int i=0;i<1000;i++)x+=i;}return NULL;}
static void *native_thread(void *u){(void)u;atomic_fetch_add(&go,1);while(!atomic_load(&stop))sched_yield();return NULL;}
static PwSample *call(uint64_t cs,uint64_t rsp,uint64_t rip){
 PwOrbisUcontext uc;memset(&uc,0,sizeof(uc));uc.uc_mcontext.mc_cs=cs;uc.uc_mcontext.mc_rsp=rsp;uc.uc_mcontext.mc_rip=rip;
 unsigned n=atomic_load(&ring_head);sample_handler(SIGPROF,NULL,&uc);PwSample *s=&ring[n%PW_SAMPLE_RING];assert(atomic_load(&s->seq)==n+1);return s;}
int main(void){
 assert(!pipe(probe_fd));for(int i=0;i<2;i++)assert(!fcntl(probe_fd[i],F_SETFL,fcntl(probe_fd[i],F_GETFL)|O_NONBLOCK));
 /* the table: one thread inside a call, one running, one native (never marked) */
 setenv("PW_STALLSAMPLE","",1);
 pthread_t a,b,c;__wrap_pthread_create(&a,NULL,busy_thread,NULL);__wrap_pthread_create(&b,NULL,run_thread,NULL);__wrap_pthread_create(&c,NULL,native_thread,NULL);
 while(atomic_load(&go)<3)sched_yield();
 struct sigaction h;memset(&h,0,sizeof(h));h.sa_flags=SA_SIGINFO|SA_RESTART;h.sa_sigaction=host_handler;sigaction(SIGPROF,&h,NULL);
 unsigned waiting=9,sent=pw_wine_threads_signal_running(SIGPROF,pthread_getthreadid_np(),&waiting);
 assert(sent==1&&waiting==1);
 for(int i=0;i<1000&&atomic_load(&host_hits)<1;i++)usleep(1000);
 assert(atomic_load(&host_hits)==1);
 assert(atomic_load(&state)==2);  /* empty path: off */
 /* 32-bit frame: esp's dwords, return candidates filtered */
 uint32_t *stack32=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_32BIT,-1,0);
 assert(stack32!=MAP_FAILED&&(uintptr_t)stack32<0x80000000u);memset(stack32,0,4096);
 uint32_t sp32=(uint32_t)(uintptr_t)stack32;
 stack32[0]=0x8f530a+0x400000;stack32[1]=7;stack32[2]=sp32+16;stack32[3]=0x470e8e;
 /* the upper half of a 32-bit thread's RSP is ignored */
 PwSample *s=call(0x33,0xdead00000000ull|sp32,0xcf530a);
 assert(s->bytes==PW_SAMPLE_STACK);
 char text[512];FILE *m=fmemopen(text,sizeof(text),"w");put_sample(m,s);fclose(m);
 assert(strstr(text," 32 cf530a ")&&strstr(text,"| cf530a 470e8e\n"));puts(text);
 /* 64-bit frame on this thread's stack */
 uint64_t stack64[32];memset(stack64,0,sizeof(stack64));stack64[1]=0x1100ea06c6ull;stack64[2]=(uint64_t)(uintptr_t)stack64;stack64[5]=0x7ffff1234ull;
 s=call(0x43,(uint64_t)(uintptr_t)stack64,0x110000d183ull);assert(s->bytes==PW_SAMPLE_STACK);
 m=fmemopen(text,sizeof(text),"w");put_sample(m,s);fclose(m);
 assert(strstr(text," 64 110000d183 ")&&strstr(text,"| 1100ea06c6 7ffff1234\n"));puts(text);
 /* unmapped stack: no words, no fault, pipe left empty */
 void *page=mmap(NULL,4096,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);assert(page!=MAP_FAILED);
 s=call(0x43,(uint64_t)(uintptr_t)page,0x1234);assert(s->bytes==0);
 /* stack ending inside the copy: the mapped part of the page before a hole */
 char *two=mmap(NULL,8192,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);assert(!mprotect(two+4096,4096,PROT_NONE));
 s=call(0x43,(uint64_t)(uintptr_t)(two+4096-64),0x1234);assert(s->bytes<=64);
 char probe;assert(read(probe_fd[0],&probe,1)<0&&errno==EAGAIN);
 s=call(0x43,(uint64_t)(uintptr_t)stack64,0x5678);assert(s->bytes==PW_SAMPLE_STACK);
 atomic_store(&stop,1);pthread_join(a,NULL);pthread_join(b,NULL);pthread_join(c,NULL);
 puts("stall sample host ok");return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src=pathlib.Path(tmp)/'t.c';src.write_text(N);exe=pathlib.Path(tmp)/'t'
    subprocess.run(['cc','-std=gnu11','-O1','-g','-Wall','-Wno-unused-function','-I'+str(ROOT/'platform/ps4'),str(src),'-o',str(exe),'-lpthread'],check=True)
    out=subprocess.run([str(exe)],capture_output=True,text=True,timeout=60)
    print(out.stdout,out.stderr)
    if out.returncode:raise SystemExit('stall sample host test failed: '+str(out.returncode))
