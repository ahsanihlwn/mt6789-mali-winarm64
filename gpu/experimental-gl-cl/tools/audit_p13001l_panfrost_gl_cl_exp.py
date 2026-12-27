#!/usr/bin/env python3
"""Offline binary & architectural audit for experimental Direct Panfrost WGL (OpenGL)
and Direct PanCL (OpenCL) binaries (ZERO Zink, ZERO Vulkan, ZERO clvk).
"""

import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

LLVM_READOBJ = r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-readobj.exe"
LLVM_OBJDUMP = r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-objdump.exe"

FORBIDDEN_IMPORTS = [
    "vulkan-1.dll",
    "vcruntime140",
    "msvcp140",
    "ucrtbased",
    "z-1.dll",
    "libz",
    "rennsproject_arm_mali_vk",
    "vulkan_panfrost",
    "libglesv2_angle",
    "d3dcompiler",
]

REQUIRED_WGL_EXPORTS = [
    "DrvCopyContext",
    "DrvCreateContext",
    "DrvCreateLayerContext",
    "DrvDeleteContext",
    "DrvDescribeLayerPlane",
    "DrvDescribePixelFormat",
    "DrvGetLayerPaletteEntries",
    "DrvGetProcAddress",
    "DrvPresentBuffers",
    "DrvRealizeLayerPalette",
    "DrvReleaseContext",
    "DrvSetCallbackProcs",
    "DrvSetContext",
    "DrvSetLayerPaletteEntries",
    "DrvSetPixelFormat",
    "DrvShareLists",
    "DrvSwapBuffers",
    "DrvSwapLayerBuffers",
    "DrvValidateVersion",
]

REQUIRED_CL_EXPORTS = [
    "clIcdGetPlatformIDsKHR",
    "clGetPlatformIDs",
    "clGetPlatformInfo",
    "clGetDeviceIDs",
    "clGetDeviceInfo",
    "clCreateContext",
    "clCreateCommandQueue",
    "clCreateCommandQueueWithProperties",
    "clCreateBuffer",
    "clCreateImage",
    "clCreateImage2D",
    "clCreateImage3D",
    "clGetSupportedImageFormats",
    "clGetImageInfo",
    "clCreateSampler",
    "clCreateSamplerWithProperties",
    "clCreateProgramWithIL",
    "clCreateProgramWithSource",
    "clCreateProgramWithBinary",
    "clBuildProgram",
    "clCreateKernel",
    "clSetKernelArg",
    "clEnqueueNDRangeKernel",
    "clEnqueueReadBuffer",
    "clEnqueueWriteBuffer",
    "clEnqueueReadImage",
    "clEnqueueWriteImage",
    "clEnqueueCopyImage",
    "clEnqueueFillImage",
    "clEnqueueMapImage",
    "clFinish",
    "clGetExtensionFunctionAddress",
]

REQUIRED_EGL_EXPORTS = [
    "eglBindAPI",
    "eglChooseConfig",
    "eglClientWaitSync",
    "eglCreateContext",
    "eglCreateImage",
    "eglCreatePbufferSurface",
    "eglCreatePlatformWindowSurface",
    "eglCreateSync",
    "eglCreateWindowSurface",
    "eglDestroyContext",
    "eglDestroySurface",
    "eglGetDisplay",
    "eglGetError",
    "eglGetPlatformDisplay",
    "eglGetProcAddress",
    "eglInitialize",
    "eglMakeCurrent",
    "eglQueryAPI",
    "eglQueryString",
    "eglSwapBuffers",
    "eglTerminate",
]

REQUIRED_GLES2_EXPORTS = [
    "glActiveTexture",
    "glAttachShader",
    "glBindFramebuffer",
    "glBindImageTexture",
    "glBindTexture",
    "glBindVertexArray",
    "glBlendBarrier",
    "glClear",
    "glCompileShader",
    "glCopyImageSubData",
    "glCreateProgram",
    "glCreateShader",
    "glDispatchCompute",
    "glDrawArrays",
    "glDrawElements",
    "glDrawElementsBaseVertex",
    "glFramebufferTexture",
    "glGetString",
    "glLinkProgram",
    "glPatchParameteri",
    "glTexStorage2D",
    "glTexStorage3D",
    "glUseProgram",
    "glViewport",
]


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run_tool(args):
    p = subprocess.run(args, capture_output=True, text=True, check=False)
    return p.returncode, p.stdout, p.stderr


def audit_pe(path: Path, expected_arch: str, kind: str) -> dict:
    res = {
        "path": str(path),
        "kind": kind,
        "exists": path.exists(),
        "passed": False,
        "errors": [],
    }
    if not path.exists():
        res["errors"].append("file not found")
        return res

    res["size_bytes"] = path.stat().st_size
    res["sha256"] = sha256_file(path)

    rc, out, err = run_tool([LLVM_READOBJ, "--file-headers", "--coff-imports", "--coff-exports", str(path)])
    if rc != 0:
        res["errors"].append(f"llvm-readobj failed: {err.strip()}")
        return res

    # Machine check
    arch_line = ""
    for line in out.splitlines():
        if "Machine:" in line:
            arch_line = line.strip()
            break
    res["machine"] = arch_line
    arch_token = "AMD64" if expected_arch.upper() == "X64" else expected_arch.upper()
    if arch_token not in arch_line.upper():
        res["errors"].append(f"arch mismatch: expected {expected_arch}, got {arch_line}")

    # Imports check
    imports = []
    imported_syms = []
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("Name:") and s.lower().endswith(".dll"):
            imports.append(s.split(":", 1)[1].strip())
        elif s.startswith("Symbol:"):
            imported_syms.append(s.split(":", 1)[1].strip())
    res["imports"] = sorted(set(imports))

    for dll in res["imports"]:
        low = dll.lower()
        for bad in FORBIDDEN_IMPORTS:
            if bad in low:
                res["errors"].append(f"forbidden import detected: {dll}")

    # Bug A C11 mutex ABI check: Mesa libmesa_util_c11.a uses EnterCriticalSection +
    # SleepConditionVariableCS (linked via /WHOLEARCHIVE before libucrt.lib).
    # Thin libGLESv2 dispatch DLL delegates into shared glapi DLL and needs no mutexes itself.
    has_srw_cond = any("SleepConditionVariableSRW" in s for s in imported_syms)
    has_cs_cond = any("SleepConditionVariableCS" in s for s in imported_syms)
    has_enter_cs = any("EnterCriticalSection" in s for s in imported_syms)
    res["c11_mutex_audit"] = {
        "has_EnterCriticalSection": has_enter_cs,
        "has_SleepConditionVariableCS": has_cs_cond,
        "has_SleepConditionVariableSRW_from_libcpmt": has_srw_cond,
    }
    if kind in ("wgl", "cl"):
        if not has_enter_cs:
            res["errors"].append("EnterCriticalSection not imported")
        if not has_cs_cond:
            res["errors"].append("SleepConditionVariableCS not imported (Mesa C11 threads missing)")
    elif kind == "egl":
        if not has_enter_cs:
            res["errors"].append("EnterCriticalSection not imported in libEGL")

    # Exports check
    exports = set()
    raw_exports = []
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("Name:") and not s.lower().endswith(".dll"):
            name = s.split(":", 1)[1].strip()
            # Strip stdcall @N suffix on x86
            base = name.split("@")[0].lstrip("_")
            exports.add(name)
            exports.add(base)
            raw_exports.append(name)

    if kind == "wgl":
        req = REQUIRED_WGL_EXPORTS
    elif kind == "cl":
        req = REQUIRED_CL_EXPORTS
    elif kind == "egl":
        req = REQUIRED_EGL_EXPORTS
    elif kind == "glesv2":
        req = REQUIRED_GLES2_EXPORTS
    else:
        req = []

    leaked_stl = [e for e in raw_exports if e.startswith("?") or "std@@" in e]
    if leaked_stl:
        res["errors"].append(f"leaked C++/STL exports ({len(leaked_stl)}): {leaked_stl[:5]}")

    missing = [e for e in req if e not in exports]
    res["export_count"] = len(raw_exports)
    res["missing_exports"] = missing
    if missing:
        res["errors"].append(f"missing exports: {missing}")

    res["passed"] = len(res["errors"]) == 0
    return res


def main():
    targets = []
    for arg in sys.argv[1:]:
        kind, arch, p = arg.split(":", 2)
        targets.append((kind, arch, Path(p)))

    results = [audit_pe(p, arch, kind) for kind, arch, p in targets]
    all_ok = all(r["passed"] for r in results) and len(results) > 0
    print(json.dumps({"all_passed": all_ok, "results": results}, indent=2))
    sys.exit(0 if all_ok else 1)


if __name__ == "__main__":
    main()
