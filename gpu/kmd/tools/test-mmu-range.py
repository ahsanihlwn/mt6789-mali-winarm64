#!/usr/bin/env python3
"""Exercise the actual GPU MMU range guard without accessing hardware."""
from pathlib import Path
import argparse,subprocess,tempfile

p=argparse.ArgumentParser(description=__doc__);p.add_argument('--cc',default='gcc');a=p.parse_args()
src=(Path(__file__).resolve().parents[1]/'src/MaliMmu.c').read_text()
start=src.index('static BOOLEAN MaliMmuRangeValid(');end=src.index('\n}',start)+2
test=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
typedef uint64_t UINT64; typedef int BOOLEAN;
#define MALI_PAGE_SIZE 4096ull
#define MALI_VA_LIMIT (1ull << 40)
/* FUNCTION */
int main(void) {
 assert(MaliMmuRangeValid(0,4096));
 assert(MaliMmuRangeValid(MALI_VA_LIMIT-4096,4096));
 assert(MaliMmuRangeValid(0,MALI_VA_LIMIT));
 assert(!MaliMmuRangeValid(0,0));
 assert(!MaliMmuRangeValid(1,4096));
 assert(!MaliMmuRangeValid(0,4095));
 assert(!MaliMmuRangeValid(MALI_VA_LIMIT,4096));
 assert(!MaliMmuRangeValid(MALI_VA_LIMIT-4096,8192));
 assert(!MaliMmuRangeValid(UINT64_MAX-4095,8192));
 assert(!MaliMmuRangeValid(0,UINT64_MAX-4095));
 puts("PASS: actual MMU guard handles alignment, limits and overflow");return 0;
}
'''.replace('/* FUNCTION */',src[start:end])
with tempfile.TemporaryDirectory() as d:
 root=Path(d);(root/'test.c').write_text(test)
 subprocess.run([a.cc,'-std=c11','-Wall','-Wextra','-Werror',str(root/'test.c'),'-o',str(root/'test')],check=True)
 subprocess.run([str(root/'test')],check=True)
