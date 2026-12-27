param(
    [ValidateSet("x64", "arm64", "x86")]
    [string]$Arch = "x64",
    [switch]$SelfTestOnly
)

$ErrorActionPreference = "Stop"

$Root = "D:\PORT\iOS 27\MT6789__WINDRIVER"
$MesaSrc = "$Root\external\mesa-d3d10-v9-lab"
$ClHeaders = "$Root\external\clvk\external\OpenCL-Headers"
$PanclSrc = "$Root\windrv\mesa\exp-pancl"
$MesaBuild = "$Root\windrv\mesa\build\exp-panfrost-wgl-$Arch"
$OutDir = "$Root\windrv\mesa\build\exp-pancl-$Arch"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$ClangCl = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
$LldLink = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\lld-link.exe"
$VcInc = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\include"
$VcLib = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\lib"
$SdkInc = "C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0"
$SdkLib = "C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0"

switch ($Arch) {
    "x64" {
        $Target = "x86_64-pc-windows-msvc"
        $Machine = "/machine:x64"
        $SdkArch = "x64"
        $DllName = "RennsProject_pancl_exp_x64.dll"
        $MaliShim = "$Root\windrv\mesa\build\runtime-x64\mali_shim_x64.lib"
        $CrtLibs = @("libcmt.lib", "libvcruntime.lib", "libcpmt.lib", "libucrt.lib")
    }
    "x86" {
        $Target = "i686-pc-windows-msvc"
        $Machine = "/machine:x86"
        $SdkArch = "x86"
        $DllName = "RennsProject_pancl_exp_wow.dll"
        $MaliShim = "$Root\windrv\mesa\build\runtime-x86\mali_shim_x86.lib"
        $CrtLibs = @("libcmt.lib", "libvcruntime.lib", "libcpmt.lib", "libucrt.lib")
    }
    "arm64" {
        $Target = "aarch64-pc-windows-msvc"
        $Machine = "/machine:arm64"
        $SdkArch = "arm64"
        $DllName = "RennsProject_pancl_exp_arm64.dll"
        $MaliShim = "$Root\windrv\mesa\build\runtime\mali_cxxrt.lib"
        $CrtLibs = @("/nodefaultlib", "ucrt.lib", "BufferOverflow.lib", "msvcurt.lib")
    }
}

$CrtFlag = if ($Arch -eq "arm64") { "/MD" } else { "/MT" }

$CommonCFlags = @(
    "/nologo", "/utf-8", "/O2", $CrtFlag, "/DNDEBUG",
    "/clang:--target=$Target",
    "/clang:-std=c11",
    "/FI$Root\windrv\mesa\cross\msvc-compat.h",
    "-I$Root\windrv\mesa\cross\compat",
    "-I$PanclSrc",
    "-I$ClHeaders",
    "-I$MesaSrc\include",
    "-I$MesaSrc\src",
    "-I$MesaSrc\src\compiler",
    "-I$MesaSrc\src\compiler\nir",
    "-I$MesaSrc\src\compiler\spirv",
    "-I$MesaSrc\src\gallium\include",
    "-I$MesaSrc\src\gallium\auxiliary",
    "-I$MesaSrc\src\gallium\drivers",
    "-I$MesaSrc\src\gallium\drivers\panfrost",
    "-I$MesaSrc\src\panfrost",
    "-I$MesaSrc\src\panfrost\compiler",
    "-I$MesaSrc\src\panfrost\compiler\bifrost",
    "-I$MesaSrc\src\panfrost\lib",
    "-I$MesaSrc\src\panfrost\model",
    "-I$MesaSrc\src\panfrost\shared",
    "-I$MesaSrc\src\panfrost\genxml",
    "-I$MesaBuild\src",
    "-I$MesaBuild\src\util",
    "-I$MesaBuild\src\util\format",
    "-I$MesaBuild\src\compiler",
    "-I$MesaBuild\src\compiler\nir",
    "-I$MesaBuild\src\compiler\spirv",
    "-I$MesaBuild\src\panfrost\compiler\bifrost",
    "-I$MesaBuild\src\panfrost\compiler\bifrost\valhall",
    "-I$MesaBuild\src\panfrost",
    "-I$MesaBuild\src\panfrost\genxml",
    "-DHAVE_FUNC_ATTRIBUTE_PACKED",
    "-DHAVE_STRUCT_TIMESPEC",
    "/imsvc", "$VcInc",
    "/imsvc", "$SdkInc\ucrt",
    "/imsvc", "$SdkInc\shared",
    "/imsvc", "$SdkInc\um"
)

Write-Host "=== Compiling PanCL ($Arch) ==="
& $ClangCl @CommonCFlags /c "$PanclSrc\pancl_spirv.c" "/Fo$OutDir\pancl_spirv.obj"
if ($LASTEXITCODE -ne 0) { throw "pancl_spirv.c compile failed" }

$CompilerMesaLibs = @(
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
    "$MesaBuild\src\util\libmesa_util_neon.a",
    "$MesaBuild\src\util\blake3\libblake3.a",
    "$MesaBuild\src\util\libxmlconfig.a",
    "$MesaBuild\subprojects\zlib-1.3.1\libz.a"
) | Where-Object { Test-Path $_ }

$PanfrostGalliumLibs = @(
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
    "$MesaBuild\src\gallium\winsys\panfrost\drm\libpanfrostwinsys.a",
    "$MesaBuild\src\gallium\auxiliary\libgallium.a",
    "$MesaBuild\src\gallium\auxiliary\libgalliumvl_stub.a"
) | Where-Object { Test-Path $_ }

$C11Whole = if ($Arch -eq "arm64") { "$MesaBuild\src\c11\impl\libmesa_util_c11.a" } else { "/WHOLEARCHIVE:$MesaBuild\src\c11\impl\libmesa_util_c11.a" }
$LibPaths = @(
    "/libpath:$SdkLib\um\$SdkArch",
    "/libpath:$SdkLib\ucrt\$SdkArch",
    "/libpath:$VcLib\$SdkArch"
)
$WinLibs = @("kernel32.lib", "ntdll.lib", "setupapi.lib", "advapi32.lib", "gdi32.lib", "user32.lib", "ws2_32.lib", "synchronization.lib")

if ($Arch -eq "x64") {
    Write-Host "=== Compiling & Linking pancl_valhall_selftest.exe ==="
    & $ClangCl @CommonCFlags /c "$PanclSrc\pancl_valhall_selftest.c" "/Fo$OutDir\pancl_valhall_selftest.obj"
    if ($LASTEXITCODE -ne 0) { throw "pancl_valhall_selftest.c compile failed" }

    $TestLinkArgs = @(
        "/nologo", "/OPT:REF", $Machine, "/SUBSYSTEM:CONSOLE", "/force:multiple"
    ) + $LibPaths + @(
        "$OutDir\pancl_valhall_selftest.obj",
        "$OutDir\pancl_spirv.obj",
        $C11Whole,
        $MaliShim
    ) + $PanfrostGalliumLibs + $CompilerMesaLibs + $CrtLibs + $WinLibs + @(
        "/out:$OutDir\pancl_valhall_selftest.exe"
    )
    & $LldLink @TestLinkArgs
    if ($LASTEXITCODE -ne 0) { throw "pancl_valhall_selftest.exe link failed" }
}

if (-not $SelfTestOnly) {
    Write-Host "=== Compiling & Linking Direct PanCL ICD ($DllName) ==="
    & $ClangCl @CommonCFlags /c "$PanclSrc\pancl_icd.c" "/Fo$OutDir\pancl_icd.obj"
    if ($LASTEXITCODE -ne 0) { throw "pancl_icd.c compile failed" }

    $DllLinkArgs = @(
        "/nologo", "/DLL", "/OPT:REF", $Machine, "/force:multiple",
        "/DEF:$PanclSrc\pancl.def"
    ) + $LibPaths + @(
        "$OutDir\pancl_icd.obj",
        "$OutDir\pancl_spirv.obj",
        $C11Whole,
        $MaliShim
    ) + $PanfrostGalliumLibs + $CompilerMesaLibs + $CrtLibs + $WinLibs + @(
        "/out:$OutDir\$DllName"
    )
    & $LldLink @DllLinkArgs
    if ($LASTEXITCODE -ne 0) { throw "$DllName link failed" }
    Write-Host "BUILT: $OutDir\$DllName ($((Get-Item "$OutDir\$DllName").Length) bytes)"
}
