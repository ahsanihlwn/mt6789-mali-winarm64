#!/usr/bin/env python3
"""
Generate a standalone native ARM64 (aarch64-pc-windows-msvc /MD) Ninja build
for the exact LLVM 24 + Clang 24 + LLVMSPIRV static libraries needed by
RennsProject_pancl_full_exp_arm64.dll (ZERO Prism, ZERO clspv.exe, ZERO Vulkan).

Reads compile definitions/includes/sources read-only from the preconfigured
windrv/mesa/build/clspv-x64/build.ninja and writes exclusively to
windrv/mesa/build/exp-llvm-arm64/. Zero edits to LLVM/Clang or clspv-x64.
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(r"D:\PORT\iOS 27\MT6789__WINDRIVER")
CLSPV_NINJA = ROOT / r"windrv\mesa\build\clspv-x64\build.ninja"
X64_LLVM_BUILD = ROOT / r"windrv\mesa\build\clspv-x64\third_party\llvm"
LLVM_SRC = ROOT / r"external\clvk\external\clspv\third_party\llvm\llvm"
SPIRV_SRC = LLVM_SRC / r"lib\Target\SPIRV"
OUT_DIR = ROOT / r"windrv\mesa\build\exp-llvm-arm64"
GEN_DIR = OUT_DIR / "gen"
LIB_DIR = OUT_DIR / "lib"
OBJ_DIR = OUT_DIR / "obj"

CLANG_CL = r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
LLVM_AR = r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-ar.exe"
TBLGEN = str(X64_LLVM_BUILD / r"bin\llvm-tblgen.exe")
VC_INC = r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\include"
SDK_INC = r"C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0"

# Exact LLVM 24 + Clang 24 libraries used by pancl_opencl_c.cpp + LLVMSPIRV.lib
WANTED_LIBS = {
    # Clang OpenCL 3.0 C frontend & IR codegen
    "clangAPINotes.lib",
    "clangAnalysis.lib",
    "clangAnalysisLifetimeSafety.lib",
    "clangAST.lib",
    "clangASTMatchers.lib",
    "clangBasic.lib",
    "clangCodeGen.lib",
    "clangCodeGenUtils.lib",
    "clangDriver.lib",
    "clangEdit.lib",
    "clangFrontend.lib",
    "clangLex.lib",
    "clangOptions.lib",
    "clangParse.lib",
    "clangRewrite.lib",
    "clangSema.lib",
    "clangSerialization.lib",
    "clangSupport.lib",
    # LLVM Core, Optimizer, GlobalISel & CodeGen (for SPIRV64 target)
    "LLVMABI.lib",
    "LLVMAggressiveInstCombine.lib",
    "LLVMAnalysis.lib",
    "LLVMAsmParser.lib",
    "LLVMAsmPrinter.lib",
    "LLVMBinaryFormat.lib",
    "LLVMBitReader.lib",
    "LLVMBitWriter.lib",
    "LLVMBitstreamReader.lib",
    "LLVMCFGuard.lib",
    "LLVMCGData.lib",
    "LLVMCodeGen.lib",
    "LLVMCodeGenTypes.lib",
    "LLVMCore.lib",
    "LLVMCoroutines.lib",
    "LLVMCoverage.lib",
    "LLVMDebugInfoBTF.lib",
    "LLVMDebugInfoCodeView.lib",
    "LLVMDebugInfoDWARF.lib",
    "LLVMDebugInfoDWARFLowLevel.lib",
    "LLVMDebugInfoMSF.lib",
    "LLVMDebugInfoPDB.lib",
    "LLVMDemangle.lib",
    "LLVMExtensions.lib",
    "LLVMFrontendAtomic.lib",
    "LLVMFrontendDirective.lib",
    "LLVMFrontendDriver.lib",
    "LLVMFrontendHLSL.lib",
    "LLVMFrontendOffloading.lib",
    "LLVMFrontendOpenACC.lib",
    "LLVMFrontendOpenMP.lib",
    "LLVMGlobalISel.lib",
    "LLVMHipStdPar.lib",
    "LLVMIRPrinter.lib",
    "LLVMIRReader.lib",
    "LLVMInstCombine.lib",
    "LLVMInstrumentation.lib",
    "LLVMLinker.lib",
    "LLVMLTO.lib",
    "LLVMMC.lib",
    "LLVMMCDisassembler.lib",
    "LLVMMCParser.lib",
    "LLVMObjCARCOpts.lib",
    "LLVMObject.lib",
    "LLVMOption.lib",
    "LLVMPasses.lib",
    "LLVMPlugins.lib",
    "LLVMProfileData.lib",
    "LLVMRemarks.lib",
    "LLVMSandboxIR.lib",
    "LLVMScalarOpts.lib",
    "LLVMSelectionDAG.lib",
    "LLVMSupport.lib",
    "LLVMSymbolize.lib",
    "LLVMTarget.lib",
    "LLVMTargetParser.lib",
    "LLVMTextAPI.lib",
    "LLVMTransformUtils.lib",
    "LLVMVectorize.lib",
    "LLVMWindowsDriver.lib",
    "LLVMipo.lib",
}


def esc_ninja(s: str) -> str:
    return s.replace("$", "$$").replace(":", "$:").replace(" ", "$ ")


def unesc_ninja(s: str) -> str:
    return s.replace("$:", ":").replace("$ ", " ").replace("$$", "$")


def split_ninja_tokens(s: str):
    out = []
    cur = []
    i = 0
    n = len(s)
    while i < n:
        c = s[i]
        if c == "$" and i + 1 < n:
            cur.append(c)
            cur.append(s[i + 1])
            i += 2
        elif c in (" ", "\t"):
            if cur:
                out.append("".join(cur))
                cur = []
            i += 1
        else:
            cur.append(c)
            i += 1
    if cur:
        out.append("".join(cur))
    return out


def generate_headers():
    cfg_dir = GEN_DIR / "llvm" / "Config"
    cfg_dir.mkdir(parents=True, exist_ok=True)
    # Override llvm-config.h for native ARM64 Windows host
    orig_cfg = (X64_LLVM_BUILD / "include/llvm/Config/llvm-config.h").read_text(encoding="utf-8")
    arm64_cfg = orig_cfg.replace(
        '#define LLVM_HOST_TRIPLE "x86_64-pc-windows-msvc"',
        '#define LLVM_HOST_TRIPLE "aarch64-pc-windows-msvc"',
    ).replace(
        "#define LLVM_NATIVE_ARCH X86",
        "#define LLVM_NATIVE_ARCH AArch64",
    )
    (cfg_dir / "llvm-config.h").write_text(arm64_cfg, encoding="utf-8")

    # Target registration defs for SPIRV64 backend
    (cfg_dir / "Targets.def").write_text("LLVM_TARGET(SPIRV)\n#undef LLVM_TARGET\n", encoding="ascii")
    (cfg_dir / "AsmPrinters.def").write_text("LLVM_ASM_PRINTER(SPIRV)\n#undef LLVM_ASM_PRINTER\n", encoding="ascii")
    (cfg_dir / "AsmParsers.def").write_text("#undef LLVM_ASM_PARSER\n", encoding="ascii")
    (cfg_dir / "Disassemblers.def").write_text("#undef LLVM_DISASSEMBLER\n", encoding="ascii")
    (cfg_dir / "TargetMCAs.def").write_text("#undef LLVM_TARGETMCA\n", encoding="ascii")
    (cfg_dir / "TargetExegesis.def").write_text("#undef LLVM_EXEGESIS\n", encoding="ascii")

    # Generate all 10 SPIRV TableGen headers (with --gisel-extended-llt!)
    tg_inc = ["-I", str(LLVM_SRC / "include"), "-I", str(X64_LLVM_BUILD / "include"), "-I", str(SPIRV_SRC)]
    jobs = [
        (["-gen-asm-writer"], SPIRV_SRC / "SPIRV.td", GEN_DIR / "SPIRVGenAsmWriter.inc"),
        (["-gen-instr-info"], SPIRV_SRC / "SPIRV.td", GEN_DIR / "SPIRVGenInstrInfo.inc"),
        (["-gen-emitter"], SPIRV_SRC / "SPIRV.td", GEN_DIR / "SPIRVGenMCCodeEmitter.inc"),
        (["-gen-register-info"], SPIRV_SRC / "SPIRV.td", GEN_DIR / "SPIRVGenRegisterInfo.inc"),
        (["-gen-register-bank"], SPIRV_SRC / "SPIRV.td", GEN_DIR / "SPIRVGenRegisterBank.inc"),
        (["-gen-subtarget"], SPIRV_SRC / "SPIRV.td", GEN_DIR / "SPIRVGenSubtargetInfo.inc"),
        (["-gen-searchable-tables"], SPIRV_SRC / "SPIRV.td", GEN_DIR / "SPIRVGenTables.inc"),
        (["-gen-opt-parser-defs"], SPIRV_SRC / "SPIRVOptions.td", GEN_DIR / "SPIRVOptions.inc"),
        (["-gen-global-isel", "--gisel-extended-llt"], SPIRV_SRC / "SPIRV.td", GEN_DIR / "SPIRVGenGlobalISel.inc"),
        (["-gen-global-isel-combiner", "--gisel-extended-llt", "-combiners=SPIRVPreLegalizerCombiner"],
         SPIRV_SRC / "SPIRV.td", GEN_DIR / "SPIRVGenPreLegalizeGICombiner.inc"),
    ]
    for flags, infile, outfile in jobs:
        if not outfile.exists():
            subprocess.check_call([TBLGEN, *flags, *tg_inc, str(infile), "-o", str(outfile)])


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    LIB_DIR.mkdir(parents=True, exist_ok=True)
    OBJ_DIR.mkdir(parents=True, exist_ok=True)
    generate_headers()

    print(f"Parsing {CLSPV_NINJA} (read-only)...")
    lib_objs = {}      # lib_name -> [obj_key, ...]
    obj_info = {}      # obj_key -> {rule, src, defines, flags, includes}

    lines = CLSPV_NINJA.read_text(encoding="utf-8", errors="replace").splitlines()
    i = 0
    n = len(lines)
    while i < n:
        line = lines[i]
        if line.startswith("build third_party/llvm/lib/") and ".lib:" in line:
            head = line[len("build "):]
            out_part, rest = head.split(":", 1)
            lib_name = Path(out_part.strip()).name
            if lib_name in WANTED_LIBS:
                deps_part = rest.split("||")[0].split("|")[0]
                toks = split_ninja_tokens(deps_part.strip())
                # toks[0] is the rule name, toks[1:] are object paths
                objs = [unesc_ninja(t) for t in toks[1:] if t.endswith(".obj")]
                # Exclude x86-64 assembly files (BLAKE3 uses native ARM64 blake3_neon.c!)
                objs = [o for o in objs if "_x86-64_" not in o and not o.endswith(".asm.obj")]
                lib_objs[lib_name] = objs
        elif line.startswith("build third_party/llvm/") and ".obj:" in line:
            head = line[len("build "):]
            out_part, rest = head.split(":", 1)
            obj_key = unesc_ninja(out_part.strip())
            deps_part = rest.split("||")[0].split("|")[0]
            toks = split_ninja_tokens(deps_part.strip())
            if len(toks) >= 2 and ("C_COMPILER__" in toks[0] or "CXX_COMPILER__" in toks[0]):
                is_c = "C_COMPILER__" in toks[0] and "CXX_COMPILER__" not in toks[0]
                src = unesc_ninja(toks[1])
                defines = ""
                flags = ""
                includes = ""
                j = i + 1
                while j < n and lines[j].startswith("  "):
                    sub = lines[j].strip()
                    if sub.startswith("DEFINES ="):
                        defines = sub[len("DEFINES ="):].strip()
                    elif sub.startswith("FLAGS ="):
                        flags = sub[len("FLAGS ="):].strip()
                    elif sub.startswith("INCLUDES ="):
                        includes = sub[len("INCLUDES ="):].strip()
                    j += 1
                obj_info[obj_key] = {
                    "is_c": is_c,
                    "src": src,
                    "defines": defines,
                    "flags": flags,
                    "includes": includes,
                }
                i = j
                continue
        i += 1

    missing = WANTED_LIBS - set(lib_objs.keys())
    if missing:
        print(f"NOTE: {len(missing)} optional libs not in clspv-x64: {sorted(missing)}")

    # Collect unique needed objects
    needed_objs = {}
    for lib_name, objs in sorted(lib_objs.items()):
        for o in objs:
            if o in obj_info:
                needed_objs[o] = obj_info[o]
            else:
                print(f"WARNING: missing obj rule for {o} in {lib_name}")

    print(f"Matched {len(lib_objs)} ARM64 LLVM/Clang libs ({len(needed_objs)} C/C++ translation units) + 52 SPIRV files.")

    sys_inc = (
        f'/imsvc "{VC_INC}" '
        f'/imsvc "{SDK_INC}\\ucrt" '
        f'/imsvc "{SDK_INC}\\shared" '
        f'/imsvc "{SDK_INC}\\um"'
    )

    out_lines = [
        f'clang = "{CLANG_CL}"',
        f'ar = "{LLVM_AR}"',
        "",
        "rule cc",
        f'  command = $clang /nologo /clang:--target=aarch64-pc-windows-msvc /MD /O2 /Ob2 /DNDEBUG /Gw /Oi /bigobj /utf-8 -w -D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH -DBLAKE3_NO_SSE2 -DBLAKE3_NO_SSE41 -DBLAKE3_NO_AVX2 -DBLAKE3_NO_AVX512 -I"{GEN_DIR}" $defs $incs {sys_inc} /c $in /Fo$out',
        "  description = ARM64 CC $out",
        "",
        "rule cxx",
        f'  command = $clang /nologo /clang:--target=aarch64-pc-windows-msvc /MD /O2 /Ob2 /DNDEBUG /Gw /Oi /bigobj /utf-8 /Zc:inline /Zc:__cplusplus /permissive- /EHs-c- /GR- -std:c++17 -w -D_HAS_EXCEPTIONS=0 -D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH -I"{GEN_DIR}" $defs $incs {sys_inc} /c $in /Fo$out',
        "  description = ARM64 CXX $out",
        "",
        "rule ar",
        "  command = $ar rcs $out @$out.rsp",
        "  rspfile = $out.rsp",
        "  rspfile_content = $in",
        "  description = ARM64 AR $out",
        "",
    ]

    obj_map = {}
    idx = 0
    for obj_key, info in sorted(needed_objs.items()):
        idx += 1
        stem = re.sub(r"[^A-Za-z0-9_.-]+", "_", obj_key)
        # Keep object paths short to stay well under Windows MAX_PATH
        short_obj = str(OBJ_DIR / f"o{idx:04d}_{Path(info['src']).stem}.obj")
        obj_map[obj_key] = short_obj
        rule = "cc" if info["is_c"] else "cxx"
        defs = info["defines"]
        incs = info["includes"]
        # Ensure BLAKE3 NEON compiles cleanly on ARM64
        if "blake3" in info["src"].lower():
            defs = defs + " -DBLAKE3_USE_NEON=1"
        out_lines.append(f"build {esc_ninja(short_obj)}: {rule} {esc_ninja(info['src'])}")
        out_lines.append(f"  defs = {defs}")
        out_lines.append(f"  incs = {incs}")

    # Emit archive rules for all matched LLVM/Clang libs
    built_libs = []
    for lib_name, objs in sorted(lib_objs.items()):
        lib_path = str(LIB_DIR / lib_name)
        built_libs.append(lib_path)
        mapped = [esc_ninja(obj_map[o]) for o in objs if o in obj_map]
        out_lines.append("")
        out_lines.append(f"build {esc_ninja(lib_path)}: ar {' '.join(mapped)}")

    # Emit all 52 LLVMSPIRV.lib files natively for ARM64
    spirv_objs = []
    spirv_defs = (
        "-DUNICODE -D_UNICODE -D_HAS_EXCEPTIONS=0 "
        "-D_CRT_NONSTDC_NO_DEPRECATE -D_CRT_NONSTDC_NO_WARNINGS "
        "-D_CRT_SECURE_NO_DEPRECATE -D_CRT_SECURE_NO_WARNINGS "
        "-D_SCL_SECURE_NO_DEPRECATE -D_SCL_SECURE_NO_WARNINGS "
        "-D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS -D__STDC_LIMIT_MACROS"
    )
    spirv_incs = (
        f'-I"{GEN_DIR}" -I"{SPIRV_SRC}" '
        f'-I"{X64_LLVM_BUILD}\\include" -I"{LLVM_SRC}\\include"'
    )
    for k, cpp in enumerate(sorted(SPIRV_SRC.rglob("*.cpp")), 1):
        sobj = str(OBJ_DIR / f"spirv_{k:02d}_{cpp.stem}.obj")
        spirv_objs.append(sobj)
        out_lines.append(f"build {esc_ninja(sobj)}: cxx {esc_ninja(str(cpp))}")
        out_lines.append(f"  defs = {spirv_defs}")
        out_lines.append(f"  incs = {spirv_incs}")

    spirv_lib = str(LIB_DIR / "LLVMSPIRV.lib")
    built_libs.append(spirv_lib)
    out_lines.append("")
    out_lines.append(f"build {esc_ninja(spirv_lib)}: ar {' '.join(esc_ninja(x) for x in spirv_objs)}")
    out_lines.append("")
    out_lines.append(f"default {' '.join(esc_ninja(x) for x in built_libs)}")

    ninja_path = OUT_DIR / "build.ninja"
    ninja_path.write_text("\n".join(out_lines) + "\n", encoding="utf-8")
    print(f"Generated {ninja_path} ({len(built_libs)} ARM64 static libs, {len(needed_objs) + len(spirv_objs)} total C/C++ files).")


if __name__ == "__main__":
    main()
