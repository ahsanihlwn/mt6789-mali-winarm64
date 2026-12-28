param(
    [string]$FileVersion = "29.2.146.59",
    [switch]$Clean
)
$ErrorActionPreference = 'Stop'

$Root      = 'E:\driver_from_D\MT6789__WINDRIVER'
$MesaSrc   = "$Root\external\mesa-d3d10-v9-lab"
$MesaBuild = "$Root\windrv\mesa\build\exp-panfrost-wgl-arm64-v2"
$WdkRoot   = "$Root\external\wdk"
$WddmInc   = "$Root\gpu\wddm\include"
$CrossDir  = "$Root\windrv\mesa\cross"
$SrcDir    = "$Root\windrv\mesa\dxbc_compiler"
$OutDir    = "$Root\windrv\mesa\build\dxbc-valhall-compiler-arm64"
$StaticLibDir = "$Root\windrv\mesa\build\arm64-mesa-static-libs"
$ExpRtLib     = "$Root\windrv\mesa\build\exp-runtime-arm64\mali_cxxrt_exp.lib"

$ClangCl   = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe'
$LldLink   = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\lld-link.exe'
$MsvcVer   = '14.50.35717'
$MsvcInc   = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\$MsvcVer\include"
$MsvcLib   = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\$MsvcVer\lib\arm64"
$SdkVer    = '10.0.26100.0'
$SdkInc    = "C:\Program Files (x86)\Windows Kits\10\Include\$SdkVer"
$SdkLib    = "C:\Program Files (x86)\Windows Kits\10\Lib\$SdkVer"
$RcExe     = "C:\Program Files (x86)\Windows Kits\10\bin\$SdkVer\x64\rc.exe"

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$v = [version]$FileVersion
$vParts = "$($v.Major),$($v.Minor),$($v.Build),$($v.Revision)"
$resOut = "$OutDir\Version.res"
& $RcExe /nologo /i "$SdkInc\shared" /i "$SdkInc\um" /d "MALI_FILE_VERSION=$vParts" /d "MALI_FILE_VERSION_TEXT=$FileVersion" /fo $resOut "$Root\windrv\mesa\runtime\MaliWddmUmdVersion.rc"
if ($LASTEXITCODE -ne 0) { throw "rc.exe failed" }

$commonFlags = @(
    '/clang:--target=aarch64-pc-windows-msvc',
    '/nologo', '/c', '/O2', '/MD', '/Gw', '/utf-8',
    '/clang:-fno-builtin',
    "/FI$CrossDir\msvc-compat.h",
    "-I$CrossDir\compat",
    "-I$WddmInc",
    "-I$MesaSrc\include",
    "-I$MesaSrc\include\winddk",
    "-I$MesaSrc\src",
    "-I$MesaSrc\src\gallium\include",
    "-I$MesaSrc\src\gallium\auxiliary",
    "-I$MesaSrc\src\gallium\frontends\d3d10umd",
    "-I$MesaSrc\src\gallium\drivers",
    "-I$MesaSrc\src\gallium\drivers\panfrost",
    "-I$MesaSrc\src\compiler",
    "-I$MesaSrc\src\compiler\nir",
    "-I$MesaSrc\src\panfrost",
    "-I$MesaSrc\src\panfrost\compiler",
    "-I$MesaSrc\src\panfrost\lib",
    "-I$MesaSrc\src\panfrost\lib\kmod",
    "-I$MesaSrc\src\panfrost\model",
    "-I$MesaSrc\src\panfrost\shared",
    "-I$MesaSrc\src\panfrost\util",
    "-I$MesaBuild\include",
    "-I$MesaBuild\src",
    "-I$MesaBuild\src\util",
    "-I$MesaBuild\src\util\format",
    "-I$MesaBuild\src\compiler",
    "-I$MesaBuild\src\compiler\nir",
    "-I$MesaBuild\src\gallium\auxiliary",
    "-I$MesaBuild\src\gallium\drivers\panfrost",
    "-I$MesaBuild\src\panfrost",
    "-I$MesaBuild\src\panfrost\compiler",
    "-I$MesaBuild\src\panfrost\compiler\bifrost",
    "-I$MesaBuild\src\panfrost\compiler\bifrost\valhall",
    '/imsvc', "$WdkRoot\Include\$SdkVer\um",
    '/imsvc', "$WdkRoot\Include\$SdkVer\shared",
    '/imsvc', $MsvcInc,
    '/imsvc', "$SdkInc\ucrt",
    '/imsvc', "$SdkInc\shared",
    '/imsvc', "$SdkInc\um",
    '-DHAVE_FUNC_ATTRIBUTE_PACKED',
    '-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH',
    '-DPANFROST_EXP_GL46=1',
    '-DGALLIUM_PANFROST',
    '-DHAVE_PANFROST',
    '-DHAVE_WINDOWS_PLATFORM',
    '-DHAVE_STRUCT_TIMESPEC',
    '-DHAVE___BUILTIN_BSWAP32', '-DHAVE___BUILTIN_BSWAP64',
    '-DHAVE___BUILTIN_CLZ', '-DHAVE___BUILTIN_CLZLL',
    '-DHAVE___BUILTIN_CTZ', '-DHAVE___BUILTIN_EXPECT',
    '-DHAVE___BUILTIN_FFS', '-DHAVE___BUILTIN_FFSLL',
    '-DHAVE___BUILTIN_POPCOUNT', '-DHAVE___BUILTIN_POPCOUNTLL',
    '-DHAVE___BUILTIN_UNREACHABLE', '-DHAVE___BUILTIN_TYPES_COMPATIBLE_P',
    '-DHAVE___BUILTIN_ADD_OVERFLOW', '-DHAVE_UINT128',
    '-DUSE_GCC_ATOMIC_BUILTINS',
    '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00',
    '-D_USE_MATH_DEFINES', '-DNOMINMAX',
    '-D_CRT_SECURE_NO_WARNINGS', '-D_CRT_NONSTDC_NO_DEPRECATE',
    '-D__STDC_CONSTANT_MACROS', '-D__STDC_FORMAT_MACROS', '-D__STDC_LIMIT_MACROS',
    '-DPACKAGE_VERSION="26.3.0-devel"',
    '-DWIN32', '-D_WINDOWS', '-DNDEBUG',
    '/std:c11',
    '-Wno-unknown-pragmas', '-Wno-deprecated-declarations',
    '-Wno-unused-variable', '-Wno-unused-function', '-Wno-sign-compare',
    '-Wno-missing-field-initializers', '-Wno-writable-strings', '-Wno-pointer-arith'
)

$sources = @(
    "$SrcDir\mali_dxbc_valhall_compiler.c",
    "$MesaSrc\src\gallium\frontends\d3d10umd\ShaderParse.c",
    "$MesaSrc\src\gallium\frontends\d3d10umd\ShaderTGSI.c",
    "$MesaSrc\src\gallium\drivers\panfrost\pan_nir_lower_res_indices.c",
    "$MesaSrc\src\gallium\drivers\panfrost\pan_nir_lower_sysvals.c"
)

$objs = @()
foreach ($s in $sources) {
    $base = [IO.Path]::GetFileNameWithoutExtension($s)
    $obj  = "$OutDir\$base.obj"
    $need = $Clean -or -not (Test-Path $obj) -or ((Get-Item $s).LastWriteTimeUtc -gt (Get-Item $obj).LastWriteTimeUtc)
    if ($need) {
        Write-Host "CC  $([IO.Path]::GetFileName($s)) (ARM64)"
        & $ClangCl @commonFlags "/Fo$obj" $s
        if ($LASTEXITCODE -ne 0) { throw "compile failed: $s" }
    }
    $objs += $obj
}

# Only link compiler/NIR/TGSI/util static libs — ZERO Gallium context/winsys, ZERO libdrm, ZERO Vulkan!
$wantLibs = @(
    'libpanfrost_compiler.lib',
    'libpanfrost_bifrost.lib',
    'libpanfrost_bifrost_disasm.lib',
    'libpanfrost_valhall_disasm.lib',
    'libpanfrost_midgard.lib',
    'libpanfrost_midgard_disasm.lib',
    'libpanfrost_model.lib',
    'libpanfrost_util.lib',
    'libnir.lib',
    'libcompiler.lib',
    'libgallium.lib',
    'libmesa_util.lib',
    'libmesa_util_c11.lib',
    'libmesa_util_memstream.lib',
    'libblake3.lib',
    'libsha1.lib',
    'libformat.lib'
)
$linkLibs = @()
foreach ($ln in $wantLibs) {
    $p = Join-Path $StaticLibDir $ln
    if (Test-Path $p) { $linkLibs += $p }
}
# If any compiler helper lives in another lib, fallback-include remaining non-winsys/non-wgl libs
$allStaticLibs = Get-ChildItem $StaticLibDir -Filter '*.lib' | Where-Object {
    $_.Length -gt 200 -and $_.Name -notmatch 'wgl|glapi|mesa_classic|panfrost\.lib|dri|loader|winsys'
} | ForEach-Object { $_.FullName }
foreach ($p in $allStaticLibs) {
    if ($linkLibs -notcontains $p) { $linkLibs += $p }
}

$dllOut = "$OutDir\mali_dxbc_valhall_compiler.dll"
Write-Host "LINK mali_dxbc_valhall_compiler.dll (ARM64, $($objs.Count) objs + $($linkLibs.Count) compiler libs)"
$linkArgs = @(
    '/nologo', '/dll', '/machine:arm64', '/release', '/brepro',
    '/nodefaultlib', '/force:multiple',
    "/def:$SrcDir\mali_dxbc_valhall_compiler.def",
    "/out:$dllOut",
    "/libpath:$SdkLib\um\arm64",
    "/libpath:$SdkLib\ucrt\arm64",
    "/libpath:$MsvcLib"
) + $objs + @($resOut) + $linkLibs + @(
    $ExpRtLib,
    'ucrt.lib', 'BufferOverflow.lib', 'msvcurt.lib',
    'kernel32.lib', 'ntdll.lib', 'advapi32.lib', 'synchronization.lib', 'gdi32.lib', 'setupapi.lib'
)
& $LldLink @linkArgs
if ($LASTEXITCODE -ne 0) { throw "lld-link failed" }

$fi = Get-Item $dllOut
$sha = (Get-FileHash $dllOut -Algorithm SHA256).Hash
Write-Host ("SUCCESS: {0} ({1:N0} bytes) SHA-256={2}" -f $dllOut, $fi.Length, $sha) -ForegroundColor Green
