#!/usr/bin/env python3
"""Test the actual MMIO bounds helper with a host C compiler, no device."""
import argparse
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='clang', help='host C compiler')
args = parser.parse_args()
source = (Path(__file__).resolve().parents[1] / 'src' / 'MaliHw.c').read_text()
start = source.index('static BOOLEAN MaliRegionOffsetValid(')
end = source.index('\nstatic ULONG MaliReadRegion(', start)
helper = source[start:end]
test = r'''
#include <stdint.h>
#include <stdio.h>
typedef uint32_t ULONG;
typedef int BOOLEAN;
''' + helper + r'''
int main(void) {
    uint32_t seed = 0x12345678u;
    const uint32_t sizes[] = {0, 1, 3, 4, 5, 0x1000, 0x4000, 0xffffffffu};
    const uint32_t offsets[] = {0, 1, 3, 4, 0xffc, 0x1000, 0x3ffc,
                                0x4000, 0xfffffff8u, 0xfffffffcu, 0xffffffffu};
    unsigned i, j;
    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        for (j = 0; j < sizeof(offsets) / sizeof(offsets[0]); ++j) {
            uint32_t off = offsets[j], size = sizes[i];
            int expected = !(off & 3u) && (uint64_t)off + 4 <= size;
            if (MaliRegionOffsetValid(off, size) != expected) return 1;
        }
    }
    for (i = 0; i < 1000000; ++i) {
        uint32_t off, size;
        seed = seed * 1664525u + 1013904223u; off = seed;
        seed = seed * 1664525u + 1013904223u; size = seed;
        if (MaliRegionOffsetValid(off, size) !=
            (!(off & 3u) && (uint64_t)off + 4 <= size)) return 2;
    }
    puts("PASS: MMIO boundary checks and 1,000,000 32-bit input pairs");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='mali-mmio-test-') as temporary:
    root = Path(temporary)
    harness = root / 'test.c'
    executable = root / ('test.exe' if __import__('os').name == 'nt' else 'test')
    harness.write_text(test, encoding='utf-8')
    subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror',
                    str(harness), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
