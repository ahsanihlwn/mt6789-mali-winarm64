import os, shutil, subprocess, sys

CLANG_CL = r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
LLD_LINK = r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\lld-link.exe"
LLVM_AR  = r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-ar.exe"

D3D10_DIR = r"E:\driver_from_D\MT6789__WINDRIVER\external\mesa-d3d10-v9-lab\src\gallium\frontends\d3d10umd"
KMT_SRC   = r"E:\driver_from_D\MT6789__WINDRIVER\gpu\umd-runtime\mali_wddm_kmt.c"
WDDM_INC  = r"E:\driver_from_D\MT6789__WINDRIVER\gpu\wddm\include"
RT_INC    = r"E:\driver_from_D\MT6789__WINDRIVER\gpu\umd-runtime"
WDK_ROOT  = r"E:\driver_from_D\MT6789__WINDRIVER\external\wdk"
SDK_VER   = "10.0.26100.0"
SDK_INC   = rf"C:\Program Files (x86)\Windows Kits\10\Include\{SDK_VER}"
MSVC_INC  = r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\include"

PATCHED_UMD_FILES = [
    ("ShaderTGSI.c", os.path.join(D3D10_DIR, "ShaderTGSI.c")),
    ("DxgiFns.cpp",  os.path.join(D3D10_DIR, "DxgiFns.cpp")),
    ("D3D9Umd.cpp",  os.path.join(D3D10_DIR, "D3D9Umd.cpp")),
]

def unescape_ninja(s):
    return s.replace("$:", ":").replace("$ ", " ").replace("$$", "$")

def split_ninja_args(arg_str):
    tokens = []
    i = 0
    n = len(arg_str)
    while i < n:
        while i < n and arg_str[i].isspace():
            i += 1
        if i >= n:
            break
        if arg_str[i] == '"':
            i += 1
            buf = []
            while i < n:
                if arg_str[i] == '\\' and i + 1 < n and arg_str[i + 1] == '"':
                    buf.append('"')
                    i += 2
                elif arg_str[i] == '"':
                    i += 1
                    break
                else:
                    buf.append(arg_str[i])
                    i += 1
            tokens.append(unescape_ninja("".join(buf)))
        else:
            start = i
            while i < n and not arg_str[i].isspace():
                if arg_str[i] == '$' and i + 1 < n and arg_str[i + 1] == ' ':
                    i += 2
                else:
                    i += 1
            tokens.append(unescape_ninja(arg_str[start:i]))
    return tokens

def build_arch(arch, out_dll_name):
    ninja_dir = rf"D:\PORT\iOS 27\MT6789__WINDRIVER\windrv\mesa\build\d3d10-v9-lab-{arch}"
    out_dir   = rf"E:\driver_from_D\MT6789__WINDRIVER\windrv\mesa\build\d3d10umd-hlk-{arch}"
    os.makedirs(out_dir, exist_ok=True)

    lines = open(os.path.join(ninja_dir, "build.ninja"), encoding="utf-8", errors="ignore").read().splitlines()
    compile_map = {}
    link_args = None
    link_ins = None
    for i, ln in enumerate(lines):
        for fname, _ in PATCHED_UMD_FILES:
            if f"libd3d10umd.a.p/{fname}.obj:" in ln:
                for k in range(i + 1, min(len(lines), i + 10)):
                    if lines[k].strip().startswith("ARGS = "):
                        compile_map[fname] = split_ninja_args(lines[k].strip()[7:])
                        break
        if ln.startswith("build src/gallium/targets/d3d10umd/libgallium_d3d10.dll:"):
            rhs = ln.split(":", 1)[1].split("|", 1)[0].strip()
            parts = rhs.split(None, 1)
            link_ins = split_ninja_args(parts[1]) if len(parts) > 1 else []
            for k in range(i + 1, min(len(lines), i + 10)):
                if lines[k].strip().startswith("LINK_ARGS = "):
                    link_args = split_ninja_args(lines[k].strip()[12:])
                    break

    assert len(compile_map) == len(PATCHED_UMD_FILES) and link_args, f"Failed to parse build.ninja for {arch}"

    # 1. Compile patched UMD source files strictly onto E:
    new_objs = {}
    for fname, src_path in PATCHED_UMD_FILES:
        new_obj = os.path.join(out_dir, f"{fname}.obj")
        clean_cargs = [a for a in compile_map[fname] if not a.startswith("/Fd") and a != "/showIncludes"]
        cmd_c = [CLANG_CL] + clean_cargs + [f"-I{WDDM_INC}", f"/Fo{new_obj}", "/c", src_path]
        print(f"CC  {fname} ({arch}) -> {new_obj}")
        r = subprocess.run(cmd_c, cwd=ninja_dir)
        if r.returncode != 0:
            raise RuntimeError(f"clang-cl failed for {fname} ({arch})")
        new_objs[fname.lower() + ".obj"] = new_obj.replace("\\", "/")

    # 2. Repack libd3d10umd_patched.lib on E:
    orig_a = os.path.join(ninja_dir, r"src\gallium\frontends\d3d10umd\libd3d10umd.a")
    t_res = subprocess.run([LLVM_AR, "t", orig_a], capture_output=True, text=True, check=True)
    members = []
    replaced = set()
    for m in t_res.stdout.splitlines():
        m = m.strip()
        if not m:
            continue
        ml = os.path.basename(m).lower()
        if ml in new_objs:
            members.append(new_objs[ml])
            replaced.add(ml)
        else:
            members.append(m.replace("\\", "/"))
    assert len(replaced) == len(new_objs), f"Missing replaced objs in {orig_a}: {replaced}"

    patched_lib = os.path.join(out_dir, "libd3d10umd_patched.lib")
    if os.path.exists(patched_lib):
        os.remove(patched_lib)
    ar_rsp = os.path.join(out_dir, "libd3d10umd_patched.rsp")
    with open(ar_rsp, "w", encoding="utf-8") as f:
        for m in members:
            f.write(f'"{m}"\n')
    print(f"AR  libd3d10umd_patched.lib ({arch}, {len(members)} objs)")
    r = subprocess.run([LLVM_AR, "rcs", patched_lib, f"@{ar_rsp}"], cwd=ninja_dir)
    if r.returncode != 0:
        raise RuntimeError(f"llvm-ar failed for {arch}")

    # 3. Compile patched mali_wddm_kmt.c and repack mali_shim_{arch}.lib on E:
    target = "x86_64-pc-windows-msvc" if arch == "x64" else "i686-pc-windows-msvc"
    kmt_obj = os.path.join(out_dir, "mali_wddm_kmt_patched.obj")
    kmt_cmd = [
        CLANG_CL, f"/clang:--target={target}", "/nologo", "/c", "/O2", "/MT", "/Gw", "/utf-8", "/std:c11",
        f"-I{WDDM_INC}", f"-I{RT_INC}",
        r"-IE:\driver_from_D\MT6789__WINDRIVER\gpu\kmd\include",
        r"-ID:\PORT\iOS 27\MT6789__WINDRIVER\windrv\umd\include",
        "/imsvc", os.path.join(WDK_ROOT, "Include", SDK_VER, "um"),
        "/imsvc", os.path.join(WDK_ROOT, "Include", SDK_VER, "shared"),
        "/imsvc", MSVC_INC,
        "/imsvc", os.path.join(SDK_INC, "ucrt"),
        "/imsvc", os.path.join(SDK_INC, "shared"),
        "/imsvc", os.path.join(SDK_INC, "um"),
        "-D_WIN32_WINNT=0x0A00", "-DWINVER=0x0A00", "-D_CRT_SECURE_NO_WARNINGS", "-DNDEBUG",
        f"/Fo{kmt_obj}", KMT_SRC,
    ]
    print(f"CC  mali_wddm_kmt.c ({arch}) -> {kmt_obj}")
    r = subprocess.run(kmt_cmd)
    if r.returncode != 0:
        raise RuntimeError(f"mali_wddm_kmt.c compile failed for {arch}")

    orig_shim = rf"D:\PORT\iOS 27\MT6789__WINDRIVER\windrv\mesa\build\runtime-{arch}\mali_shim_{arch}.lib"
    shim_ext = os.path.join(out_dir, "shim-extracted")
    if os.path.exists(shim_ext):
        shutil.rmtree(shim_ext)
    os.makedirs(shim_ext, exist_ok=True)
    sm = subprocess.run([LLVM_AR, "t", orig_shim], capture_output=True, text=True, check=True).stdout.splitlines()
    shim_objs = []
    for m in sm:
        m = m.strip()
        if not m:
            continue
        if "mali_wddm_kmt" in os.path.basename(m).lower():
            shim_objs.append(kmt_obj.replace("\\", "/"))
        else:
            subprocess.run([LLVM_AR, "x", orig_shim, m], cwd=shim_ext, check=True)
            shim_objs.append(os.path.join(shim_ext, os.path.basename(m)).replace("\\", "/"))
    patched_shim = os.path.join(out_dir, f"mali_shim_{arch}_patched.lib")
    if os.path.exists(patched_shim):
        os.remove(patched_shim)
    shim_rsp = os.path.join(out_dir, f"mali_shim_{arch}_patched.rsp")
    with open(shim_rsp, "w", encoding="utf-8") as f:
        for o in shim_objs:
            f.write(f'"{o}"\n')
    print(f"AR  {os.path.basename(patched_shim)} ({len(shim_objs)} objs)")
    subprocess.run([LLVM_AR, "rcs", patched_shim, f"@{shim_rsp}"], check=True)

    # 4. Link DLL onto E: (zero writes to D:)
    out_dll = os.path.join(out_dir, out_dll_name)
    out_lib = os.path.join(out_dir, out_dll_name.replace(".dll", ".lib"))
    out_map = os.path.join(out_dir, out_dll_name.replace(".dll", ".map"))
    patched_norm = patched_lib.replace("\\", "/")
    shim_norm = patched_shim.replace("\\", "/")

    new_largs = []
    for a in link_args:
        al = a.lower().replace("\\", "/")
        if al.startswith("/implib:"):
            new_largs.append(f"/IMPLIB:{out_lib}")
        elif al.startswith("/wholearchive:") and "libd3d10umd.a" in al:
            new_largs.append(f"/WHOLEARCHIVE:{patched_norm}")
        elif al == "src/gallium/frontends/d3d10umd/libd3d10umd.a":
            new_largs.append(patched_norm)
        elif f"mali_shim_{arch}.lib" in al:
            new_largs.append(shim_norm)
        else:
            new_largs.append(a)

    link_rsp = os.path.join(out_dir, "link.rsp")
    with open(link_rsp, "w", encoding="utf-8") as f:
        for tok in [f"/OUT:{out_dll}", f"/MAP:{out_map}"] + link_ins + new_largs:
            if " " in tok:
                f.write(f'"{tok}"\n')
            else:
                f.write(f"{tok}\n")

    print(f"LINK {out_dll} ({arch})")
    r = subprocess.run([LLD_LINK, f"@{link_rsp}"], cwd=ninja_dir)
    if r.returncode != 0:
        raise RuntimeError(f"lld-link failed for {arch}")

    data = open(out_dll, "rb").read()
    assert b"PANFROST_EXP_GL46" not in data, f"FORBIDDEN GL46 in {out_dll}"
    assert b"MALI_BG_PACING" in data, f"Missing background pacer in {out_dll}"
    assert b"MALI_WDDM_IDLE_BATCH" in data, f"Missing idle batch tuning in {out_dll}"
    print(f"SUCCESS {arch}: {out_dll} ({len(data):,} bytes)")

if __name__ == "__main__":
    build_arch("x64", "RennsProject_arm_mali_umd_x64.dll")
    build_arch("x86", "RennsProject_arm_mali_umd_wow.dll")
    print("ALL_X64_X86_UMD_BUILDS_PASS=1")
