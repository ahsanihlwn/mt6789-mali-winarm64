#!/usr/bin/env python3
"""
Strip /EXPORT:... linker directives from COFF object (.obj) .drectve sections
in-place by overwriting them with ASCII spaces (0x20).

Why:
  arm64_stl_exp.lib compiles Microsoft's STL sources with -DCRTDLL2 so symbols
  satisfy /MD __declspec(dllimport) references locally via lld-link without any
  MSVCP140.dll runtime dependency. However -DCRTDLL2 also embeds /EXPORT:
  directives inside each STL .obj's .drectve section, polluting the PanCL DLL
  export table with ~1,800 internal C++ STL symbols.

  Replacing /EXPORT:... tokens in .drectve with spaces keeps every COFF header,
  section size, file offset, relocation, and symbol table 100% unchanged while
  producing an exact, clean 54-export OpenCL ICD DLL from pancl.def.

SPDX-License-Identifier: MIT
"""
import re
import struct
import sys
from pathlib import Path

EXPORT_TOKEN_RE = re.compile(
    rb'(?i)/EXPORT:(?:"[^"]*"(?:,[A-Za-z0-9_@]+)*|[^\s]+)'
)


def strip_obj_exports(obj_path: Path) -> int:
    data = bytearray(obj_path.read_bytes())
    if len(data) < 20:
        return 0
    machine, num_sections = struct.unpack_from("<HH", data, 0)
    # Skip non-COFF (e.g., bigobj anon header machine==0x0000) unless handled
    if machine == 0 and len(data) >= 56 and data[4:6] == b"\x02\x00":
        # COFF bigobj: header is 56 bytes, NumberOfSections is uint32 at offset 44
        num_sections = struct.unpack_from("<I", data, 44)[0]
        sec_off = 56
    else:
        opt_hdr_sz = struct.unpack_from("<H", data, 16)[0]
        sec_off = 20 + opt_hdr_sz

    stripped = 0
    for i in range(num_sections):
        sh = sec_off + i * 40
        if sh + 40 > len(data):
            break
        name = bytes(data[sh:sh + 8]).rstrip(b"\x00")
        if name != b".drectve":
            continue
        raw_size, raw_ptr = struct.unpack_from("<II", data, sh + 16)
        if raw_size == 0 or raw_ptr + raw_size > len(data):
            continue
        sec_bytes = bytes(data[raw_ptr:raw_ptr + raw_size])

        def _blank(m: re.Match) -> bytes:
            nonlocal stripped
            stripped += 1
            return b" " * (m.end() - m.start())

        new_bytes = EXPORT_TOKEN_RE.sub(_blank, sec_bytes)
        if len(new_bytes) == len(sec_bytes) and new_bytes != sec_bytes:
            data[raw_ptr:raw_ptr + raw_size] = new_bytes

    if stripped:
        obj_path.write_bytes(data)
    return stripped


def main(argv: list[str]) -> int:
    total_objs = 0
    total_exports = 0
    for arg in argv[1:]:
        p = Path(arg)
        if p.is_dir():
            files = sorted(p.glob("*.obj"))
        else:
            files = [p]
        for f in files:
            n = strip_obj_exports(f)
            if n:
                total_objs += 1
                total_exports += n
    print(f"strip_coff_exports: stripped {total_exports} /EXPORT directives across {total_objs} COFF objects")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
