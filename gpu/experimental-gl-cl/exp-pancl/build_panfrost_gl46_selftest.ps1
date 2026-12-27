$ErrorActionPreference = "Stop"

$Root      = "D:\PORT\iOS 27\MT6789__WINDRIVER"
$MesaSrc   = "$Root\external\mesa-d3d10-v9-lab"
$MesaBuild = "$Root\windrv\mesa\build\exp-panfrost-wgl-x64"
$PanclSrc  = "$Root\windrv\mesa\exp-pancl"
$OutDir    = "$Root\windrv\mesa\build\exp-pancl-x64"
$ExpRtX64  = "$Root\windrv\mesa\build\exp-runtime-x64\mali_shim_exp_x64.lib"

$ClangCl = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
$LldLink = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\lld-link.exe"
$VcInc   = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\include"
$VcLib   = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\lib\x64"
$SdkInc  = "C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0"
$SdkLib  = "C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0"

$CFlags = @(
    "/nologo", "/utf-8", "/O2", "/MT", "/DNDEBUG",
    "/clang:--target=x86_64-pc-windows-msvc", "/clang:-std=c11",
    "/FI$Root\windrv\mesa\cross\msvc-compat.h",
    "-I$Root\windrv\mesa\cross\compat",
    "-I$MesaSrc\include", "-I$MesaSrc\src", "-I$MesaSrc\src\mesa",
    "-I$MesaSrc\src\compiler", "-I$MesaSrc\src\compiler\nir",
    "-I$MesaSrc\src\compiler\glsl", "-I$MesaSrc\src\compiler\spirv",
    "-I$MesaSrc\src\gallium\include", "-I$MesaSrc\src\gallium\auxiliary",
    "-I$MesaSrc\src\gallium\drivers", "-I$MesaSrc\src\gallium\drivers\panfrost",
    "-I$MesaSrc\src\panfrost", "-I$MesaSrc\src\panfrost\compiler",
    "-I$MesaSrc\src\panfrost\compiler\bifrost", "-I$MesaSrc\src\panfrost\lib",
    "-I$MesaSrc\src\panfrost\model", "-I$MesaSrc\src\panfrost\shared",
    "-I$MesaSrc\src\panfrost\genxml", "-I$MesaSrc\src\poly", "-I$MesaSrc\src\poly\nir",
    "-I$MesaBuild\src", "-I$MesaBuild\src\util", "-I$MesaBuild\src\util\format",
    "-I$MesaBuild\src\compiler", "-I$MesaBuild\src\compiler\nir",
    "-I$MesaBuild\src\compiler\glsl", "-I$MesaBuild\src\compiler\spirv",
    "-I$MesaBuild\src\mesa", "-I$MesaBuild\src\mesa\main",
    "-I$MesaBuild\src\panfrost", "-I$MesaBuild\src\panfrost\compiler\bifrost",
    "-I$MesaBuild\src\panfrost\compiler\bifrost\valhall", "-I$MesaBuild\src\panfrost\genxml",
    "-DHAVE_FUNC_ATTRIBUTE_PACKED", "-DHAVE_STRUCT_TIMESPEC", "-DPANFROST_EXP_GL46=1",
    "/imsvc", "$VcInc", "/imsvc", "$SdkInc\ucrt", "/imsvc", "$SdkInc\shared", "/imsvc", "$SdkInc\um"
)

Write-Host "=== Compiling panfrost_gl46_valhall_selftest.c ==="
& $ClangCl @CFlags /c "$PanclSrc\panfrost_gl46_valhall_selftest.c" "/Fo$OutDir\panfrost_gl46_valhall_selftest.obj"
if ($LASTEXITCODE -ne 0) { throw "panfrost_gl46_valhall_selftest.c compile failed" }

$Libs = @(
    "$MesaBuild\src\mesa\libmesa.a",
    "$MesaBuild\src\mesa\glapi\glapi\libglapi_bridge.a",
    "$MesaBuild\src\mesa\glapi\shared-glapi\libglapi.a",
    "$MesaBuild\src\compiler\glsl\libglsl.a",
    "$MesaBuild\src\mesa\libmesa_sse41.a",
    "$MesaBuild\src\compiler\glsl\glcpp\libglcpp.a",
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
    "$MesaBuild\src\util\libmesa_util_sse41.a",
    "$MesaBuild\src\util\blake3\libblake3.a",
    "$MesaBuild\src\util\libxmlconfig.a",
    "$MesaBuild\subprojects\zlib-1.3.1\libz.a"
) | Where-Object { Test-Path $_ }

Write-Host "=== Linking panfrost_gl46_valhall_selftest.exe ==="
$Rsp = "$OutDir\gl46_selftest.rsp"
$Args = @(
    "/nologo", "/OPT:REF", "/machine:x64", "/SUBSYSTEM:CONSOLE", "/force:multiple",
    "/libpath:$SdkLib\um\x64", "/libpath:$SdkLib\ucrt\x64", "/libpath:$VcLib",
    "$OutDir\panfrost_gl46_valhall_selftest.obj",
    "/WHOLEARCHIVE:$MesaBuild\src\c11\impl\libmesa_util_c11.a",
    $ExpRtX64
) + $Libs + @(
    "libcmt.lib", "libvcruntime.lib", "libcpmt.lib", "libucrt.lib",
    "kernel32.lib", "ntdll.lib", "setupapi.lib", "advapi32.lib",
    "gdi32.lib", "user32.lib", "ws2_32.lib", "synchronization.lib",
    "/out:$OutDir\panfrost_gl46_valhall_selftest.exe"
)
($Args | ForEach-Object { "`"$_`"" }) | Set-Content -Path $Rsp -Encoding ASCII
& $LldLink "@$Rsp"
if ($LASTEXITCODE -ne 0) { throw "panfrost_gl46_valhall_selftest.exe link failed" }
Write-Host "BUILT: $OutDir\panfrost_gl46_valhall_selftest.exe"
