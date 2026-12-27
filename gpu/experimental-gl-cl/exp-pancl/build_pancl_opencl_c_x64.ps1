$ErrorActionPreference = "Stop"

$Root = "D:\PORT\iOS 27\MT6789__WINDRIVER"
$MesaSrc = "$Root\external\mesa-d3d10-v9-lab"
$ClHeaders = "$Root\external\clvk\external\OpenCL-Headers"
$LlvmSrc = "$Root\external\clvk\external\clspv\third_party\llvm\llvm"
$ClangSrc = "$Root\external\clvk\external\clspv\third_party\llvm\clang"
$LlvmBuild = "$Root\windrv\mesa\build\clspv-x64\third_party\llvm"
$SpirvBuild = "$Root\windrv\mesa\build\exp-llvm-spirv-x64"
$PanclSrc = "$Root\windrv\mesa\exp-pancl"
$MesaBuild = "$Root\windrv\mesa\build\exp-panfrost-wgl-x64"
$OutDir = "$Root\windrv\mesa\build\exp-pancl-x64"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$ClangCl = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
$LldLink = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\lld-link.exe"
$VcInc = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\include"
$VcLib = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\lib\x64"
$SdkInc = "C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0"
$SdkLib = "C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0"

Write-Host "=== Step 1: Compiling pancl_opencl_c.cpp (Clang 24 + LLVM 24 SPIRV64) ==="
$CxxFlags = @(
    "/nologo", "/utf-8", "/O2", "/Ob2", "/DNDEBUG", "/MT", "/Gw", "/Oi", "/bigobj",
    "/Zc:inline", "/Zc:__cplusplus", "/permissive-", "/EHs-c-", "/GR-", "-std:c++17",
    "-Wno-error", "-w",
    "-DUNICODE", "-D_UNICODE", "-D_HAS_EXCEPTIONS=0",
    "-D_CRT_NONSTDC_NO_DEPRECATE", "-D_CRT_NONSTDC_NO_WARNINGS",
    "-D_CRT_SECURE_NO_DEPRECATE", "-D_CRT_SECURE_NO_WARNINGS",
    "-D_SCL_SECURE_NO_DEPRECATE", "-D_SCL_SECURE_NO_WARNINGS",
    "-D__STDC_CONSTANT_MACROS", "-D__STDC_FORMAT_MACROS", "-D__STDC_LIMIT_MACROS",
    "-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH",
    "-I$PanclSrc",
    "-I$SpirvBuild\gen",
    "-I$LlvmBuild\include",
    "-I$LlvmSrc\include",
    "-I$LlvmBuild\tools\clang\include",
    "-I$ClangSrc\include",
    "/imsvc", "$VcInc",
    "/imsvc", "$SdkInc\ucrt",
    "/imsvc", "$SdkInc\shared",
    "/imsvc", "$SdkInc\um"
)
& $ClangCl @CxxFlags /c "$PanclSrc\pancl_opencl_c.cpp" "/Fo$OutDir\pancl_opencl_c.obj"
if ($LASTEXITCODE -ne 0) { throw "pancl_opencl_c.cpp compile failed" }

Write-Host "=== Step 2: Compiling pancl_opencl_c_selftest.c & pancl_icd (full OpenCL C) ==="
$CFlags = @(
    "/nologo", "/utf-8", "/O2", "/MT", "/DNDEBUG",
    "/clang:--target=x86_64-pc-windows-msvc", "/clang:-std=c11",
    "/FI$Root\windrv\mesa\cross\msvc-compat.h",
    "-I$Root\windrv\mesa\cross\compat",
    "-I$PanclSrc", "-I$ClHeaders",
    "-I$MesaSrc\include", "-I$MesaSrc\src",
    "-I$MesaSrc\src\compiler", "-I$MesaSrc\src\compiler\nir", "-I$MesaSrc\src\compiler\spirv",
    "-I$MesaSrc\src\gallium\include", "-I$MesaSrc\src\gallium\auxiliary",
    "-I$MesaSrc\src\gallium\drivers", "-I$MesaSrc\src\gallium\drivers\panfrost",
    "-I$MesaSrc\src\panfrost", "-I$MesaSrc\src\panfrost\compiler",
    "-I$MesaSrc\src\panfrost\compiler\bifrost", "-I$MesaSrc\src\panfrost\lib",
    "-I$MesaSrc\src\panfrost\model", "-I$MesaSrc\src\panfrost\shared", "-I$MesaSrc\src\panfrost\genxml",
    "-I$MesaBuild\src", "-I$MesaBuild\src\util", "-I$MesaBuild\src\util\format",
    "-I$MesaBuild\src\compiler", "-I$MesaBuild\src\compiler\nir", "-I$MesaBuild\src\compiler\spirv",
    "-I$MesaBuild\src\panfrost", "-I$MesaBuild\src\panfrost\compiler\bifrost",
    "-I$MesaBuild\src\panfrost\compiler\bifrost\valhall", "-I$MesaBuild\src\panfrost\genxml",
    "-DHAVE_FUNC_ATTRIBUTE_PACKED", "-DHAVE_STRUCT_TIMESPEC",
    "-DPANCL_HAS_OPENCL_C_FRONTEND=1",
    "/imsvc", "$VcInc", "/imsvc", "$SdkInc\ucrt", "/imsvc", "$SdkInc\shared", "/imsvc", "$SdkInc\um"
)
& $ClangCl @CFlags /c "$PanclSrc\pancl_spirv.c" "/Fo$OutDir\pancl_spirv.obj"
if ($LASTEXITCODE -ne 0) { throw "pancl_spirv.c compile failed" }
& $ClangCl @CFlags /c "$PanclSrc\pancl_disk_cache.c" "/Fo$OutDir\pancl_disk_cache.obj"
if ($LASTEXITCODE -ne 0) { throw "pancl_disk_cache.c compile failed" }
& $ClangCl @CFlags /c "$PanclSrc\pancl_opencl_c_selftest.c" "/Fo$OutDir\pancl_opencl_c_selftest.obj"
if ($LASTEXITCODE -ne 0) { throw "pancl_opencl_c_selftest.c compile failed" }
& $ClangCl @CFlags /c "$PanclSrc\pancl_icd.c" "/Fo$OutDir\pancl_icd_full.obj"
if ($LASTEXITCODE -ne 0) { throw "pancl_icd.c (full) compile failed" }

# Gather ALL prebuilt LLVM 24 + Clang 24 libs (excluding clspv_core.lib and libclc!) + our LLVMSPIRV.lib
$LlvmClangLibs = @(
    "$SpirvBuild\LLVMSPIRV.lib"
) + (Get-ChildItem "$LlvmBuild\lib" -Filter "*.lib" |
     Where-Object { $_.Name -match '^(LLVM|clang)' -and $_.Name -notmatch 'clspv|libclc|Test|Testing' } |
     Select-Object -ExpandProperty FullName)

$MesaLibs = @(
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost.a",
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost-v4.a",
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost-v5.a",
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost-v6.a",
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost-v7.a",
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost-v9.a",
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost-v10.a",
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost-v11.a",
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost-v12.a",
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost-v13.a",
    "$MesaBuild\src\gallium\drivers\panfrost\libpanfrost-v14.a",
    "$MesaBuild\src\poly\nir\liblibpoly_nir.a",
    "$MesaBuild\src\gallium\winsys\panfrost\drm\libpanfrostwinsys.a",
    "$MesaBuild\src\gallium\auxiliary\libgallium.a",
    "$MesaBuild\src\gallium\auxiliary\libgalliumvl_stub.a",
    "$MesaBuild\src\compiler\spirv\libvtn.a",
    "$MesaBuild\src\compiler\nir\libnir.a",
    "$MesaBuild\src\compiler\libcompiler.a",
    "$MesaBuild\src\panfrost\compiler\libpanfrost_compiler.a",
    "$MesaBuild\src\panfrost\compiler\bifrost\libpanfrost_bifrost.a",
    "$MesaBuild\src\panfrost\compiler\bifrost\libpanfrost_bifrost_disasm.a",
    "$MesaBuild\src\panfrost\compiler\bifrost\valhall\libpanfrost_valhall_disasm.a",
    "$MesaBuild\src\panfrost\compiler\midgard\libpanfrost_midgard.a",
    "$MesaBuild\src\panfrost\compiler\midgard\libpanfrost_midgard_disasm.a",
    "$MesaBuild\src\panfrost\shared\libpanfrost_shared.a",
    "$MesaBuild\src\panfrost\model\libpanfrost_model_lib.a",
    "$MesaBuild\src\panfrost\lib\libpanfrost_lib.a",
    "$MesaBuild\src\panfrost\lib\libpan-arch-v4.a",
    "$MesaBuild\src\panfrost\lib\libpan-arch-v5.a",
    "$MesaBuild\src\panfrost\lib\libpan-arch-v6.a",
    "$MesaBuild\src\panfrost\lib\libpan-arch-v7.a",
    "$MesaBuild\src\panfrost\lib\libpan-arch-v9.a",
    "$MesaBuild\src\panfrost\lib\libpan-arch-v10.a",
    "$MesaBuild\src\panfrost\lib\libpan-arch-v11.a",
    "$MesaBuild\src\panfrost\lib\libpan-arch-v12.a",
    "$MesaBuild\src\panfrost\lib\libpan-arch-v13.a",
    "$MesaBuild\src\panfrost\lib\libpan-arch-v14.a",
    "$MesaBuild\src\panfrost\lib\libpan-format-v5.a",
    "$MesaBuild\src\panfrost\lib\libpan-format-v6.a",
    "$MesaBuild\src\panfrost\lib\libpan-format-v7.a",
    "$MesaBuild\src\panfrost\lib\libpan-format-v9.a",
    "$MesaBuild\src\panfrost\lib\libpan-format-v10.a",
    "$MesaBuild\src\panfrost\lib\libpan-format-v11.a",
    "$MesaBuild\src\panfrost\lib\libpan-format-v12.a",
    "$MesaBuild\src\panfrost\lib\libpan-format-v13.a",
    "$MesaBuild\src\panfrost\lib\libpan-format-v14.a",
    "$MesaBuild\src\panfrost\lib\kmod\libpankmod_lib.a",
    "$MesaBuild\src\panfrost\genxml\libpanfrost_decode.a",
    "$MesaBuild\src\panfrost\genxml\libpandecode-arch-v4.a",
    "$MesaBuild\src\panfrost\genxml\libpandecode-arch-v5.a",
    "$MesaBuild\src\panfrost\genxml\libpandecode-arch-v6.a",
    "$MesaBuild\src\panfrost\genxml\libpandecode-arch-v7.a",
    "$MesaBuild\src\panfrost\genxml\libpandecode-arch-v9.a",
    "$MesaBuild\src\panfrost\genxml\libpandecode-arch-v10.a",
    "$MesaBuild\src\panfrost\genxml\libpandecode-arch-v11.a",
    "$MesaBuild\src\panfrost\genxml\libpandecode-arch-v12.a",
    "$MesaBuild\src\panfrost\genxml\libpandecode-arch-v13.a",
    "$MesaBuild\src\panfrost\genxml\libpandecode-arch-v14.a",
    "$MesaBuild\src\util\libmesa_util.a",
    "$MesaBuild\src\util\libmesa_util_simd.a",
    "$MesaBuild\src\util\libmesa_util_clflush.a",
    "$MesaBuild\src\util\libmesa_util_clflushopt.a",
    "$MesaBuild\src\util\blake3\libblake3.a",
    "$MesaBuild\src\util\libxmlconfig.a",
    "$MesaBuild\subprojects\zlib-1.3.1\libz.a"
) | Where-Object { Test-Path $_ }

$CommonLink = @(
    "/nologo", "/OPT:REF", "/OPT:ICF", "/machine:x64", "/force:multiple",
    "/libpath:$SdkLib\um\x64", "/libpath:$SdkLib\ucrt\x64", "/libpath:$VcLib",
    "/WHOLEARCHIVE:$MesaBuild\src\c11\impl\libmesa_util_c11.a",
    "$Root\windrv\mesa\build\exp-runtime-x64\mali_shim_exp_x64.lib"
)
$CrtAndWin = @(
    "libcmt.lib", "libvcruntime.lib", "libcpmt.lib", "libucrt.lib",
    "kernel32.lib", "ntdll.lib", "setupapi.lib", "advapi32.lib",
    "gdi32.lib", "user32.lib", "ws2_32.lib", "synchronization.lib",
    "version.lib", "ole32.lib", "uuid.lib", "shell32.lib"
)

Write-Host "=== Step 3: Linking pancl_opencl_c_selftest.exe ==="
$TestRsp = "$OutDir\selftest_opencl_c.rsp"
($CommonLink + @("/SUBSYSTEM:CONSOLE", "$OutDir\pancl_opencl_c_selftest.obj", "$OutDir\pancl_opencl_c.obj", "$OutDir\pancl_spirv.obj", "$OutDir\pancl_disk_cache.obj") + $MesaLibs + $LlvmClangLibs + $CrtAndWin + @("/out:$OutDir\pancl_opencl_c_selftest.exe") | ForEach-Object { "`"$_`"" }) | Set-Content -Path $TestRsp -Encoding ASCII
& $LldLink "@$TestRsp"
if ($LASTEXITCODE -ne 0) { throw "pancl_opencl_c_selftest.exe link failed" }

Write-Host "=== Step 4: Linking RennsProject_pancl_full_exp_x64.dll (IN-PROCESS OPENCL 3.0 C!) ==="
$DllRsp = "$OutDir\pancl_full_dll.rsp"
($CommonLink + @("/DLL", "/DEF:$PanclSrc\pancl.def", "$OutDir\pancl_icd_full.obj", "$OutDir\pancl_opencl_c.obj", "$OutDir\pancl_spirv.obj", "$OutDir\pancl_disk_cache.obj") + $MesaLibs + $LlvmClangLibs + $CrtAndWin + @("/out:$OutDir\RennsProject_pancl_full_exp_x64.dll") | ForEach-Object { "`"$_`"" }) | Set-Content -Path $DllRsp -Encoding ASCII
& $LldLink "@$DllRsp"
if ($LASTEXITCODE -ne 0) { throw "RennsProject_pancl_full_exp_x64.dll link failed" }

$dll = Get-Item "$OutDir\RennsProject_pancl_full_exp_x64.dll"
Write-Host "BUILT: $($dll.FullName) ($($dll.Length) bytes)"
