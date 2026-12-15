#!/usr/bin/env python3
"""Stress the real BO snapshot function with host pthreads; no hardware."""
import argparse
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='gcc')
parser.add_argument('--asan', action='store_true', help='enable AddressSanitizer')
args = parser.parse_args()
source = (Path(__file__).resolve().parents[1] / 'src' / 'MaliMem.c').read_text()
a = source.index('NTSTATUS MaliMemGetInfo(')
b = source.index('\nNTSTATUS MaliMemFree(', a)
template = '\n#include <pthread.h>\n#include <stdint.h>\n#include <stddef.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\ntypedef uint32_t ULONG; typedef uint64_t UINT64; typedef uintptr_t ULONG_PTR; typedef int NTSTATUS;\n#define STATUS_SUCCESS 0\n#define STATUS_INVALID_PARAMETER -1\n#define STATUS_NOT_FOUND -2\n#define CONTAINING_RECORD(p,t,f) ((t *)((char *)(p)-offsetof(t,f)))\ntypedef struct _LINK {struct _LINK *Flink,*Blink;} LINK,*PLIST_ENTRY;\ntypedef struct {LINK Link; ULONG Handle,Flags; UINT64 Size,PhysBase; void *UserVa;} MALI_BO,*PMALI_BO;\ntypedef struct {ULONG Handle,Flags; UINT64 Size,GpuVa,PhysBase,UserVa;} MALI_KMD_BO_INFO;\ntypedef struct {LINK BoList; pthread_mutex_t BoLock;} DEVICE,*PMALI_KMD_DEVICE;\n#define KeAcquireGuardedMutex(p) pthread_mutex_lock(p)\n#define KeReleaseGuardedMutex(p) pthread_mutex_unlock(p)\n/* ACTUAL_SNAPSHOT_FUNCTION */\n\nstatic DEVICE d; static int errors;\nstatic void *reader(void *unused) {unsigned i;(void)unused;for(i=0;i<100000;i++) {MALI_KMD_BO_INFO x={.Handle=19};int s=MaliMemGetInfo(&d,19,&x);if(s==STATUS_SUCCESS && (x.Flags!=7 || x.Size!=4096 || x.GpuVa!=0x1234000 || x.UserVa!=0x9876000)) __sync_fetch_and_add(&errors,1);else if(s!=STATUS_SUCCESS && s!=STATUS_NOT_FOUND) __sync_fetch_and_add(&errors,1);}return 0;}\nint main(void) {pthread_t t[4];unsigned i,j;d.BoList.Flink=d.BoList.Blink=&d.BoList;pthread_mutex_init(&d.BoLock,0);\n for(i=0;i<4;i++) pthread_create(&t[i],0,reader,0);\n for(i=0;i<30000;i++) {MALI_BO *b=calloc(1,sizeof(*b));if(!b)return 2;b->Handle=19;b->Flags=7;b->Size=4096;b->PhysBase=0x1234000;b->UserVa=(void*)0x9876000;\n pthread_mutex_lock(&d.BoLock);b->Link.Flink=b->Link.Blink=&d.BoList;d.BoList.Flink=d.BoList.Blink=&b->Link;pthread_mutex_unlock(&d.BoLock);\n pthread_mutex_lock(&d.BoLock);d.BoList.Flink=d.BoList.Blink=&d.BoList;pthread_mutex_unlock(&d.BoLock);free(b);}\n for(j=0;j<4;j++) pthread_join(t[j],0);\n if(errors || MaliMemGetInfo(&d,19,0)!=STATUS_INVALID_PARAMETER) return 1;\n puts("PASS: actual locked BO snapshot under concurrent insert/remove (host mock)");return 0;}\n'
harness = template.replace('/* ACTUAL_SNAPSHOT_FUNCTION */', source[a:b])
with tempfile.TemporaryDirectory(prefix='mali-bo-test-') as temporary:
    root = Path(temporary)
    test = root / 'test.c'
    exe = root / 'test'
    test.write_text(harness, encoding='utf-8')
    flags = ['-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-pthread']
    if args.asan:
        flags.append('-fsanitize=address')
    subprocess.run([args.cc, *flags, str(test), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
