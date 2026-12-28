param(
    [string]$FileVersion = "29.2.146.59",
    [switch]$Clean
)
$ErrorActionPreference = 'Stop'

$Root      = 'E:\driver_from_D\MT6789__WINDRIVER'
$MesaSrc   = "$Root\external\mesa-d3d10-v9-lab"
$MesaBuild = "$Root\windrv\mesa\build\exp-panfrost-wgl-arm64-v2"
$ExpRtLib  = "$Root\windrv\mesa\build\exp-runtime-arm64\mali_cxxrt_exp.lib"
$WdkRoot   = "$Root\external\wdk"
$WddmInc   = "$Root\gpu\wddm\include"
$CrossDir  = "$Root\windrv\mesa\cross"
$OutDir    = "$Root\windrv\mesa\build\d3d10umd-hlk-arm64"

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

# Generate clean ARM64 d3d10.def (strip @N suffixes from d3d10.def.in)
$defIn  = "$MesaSrc\src\gallium\targets\d3d10umd\d3d10.def.in"
$defOut = "$OutDir\d3d10_arm64.def"
$defLines = @("EXPORTS")
foreach ($ln in Get-Content $defIn) {
    $t = $ln.Trim()
    if (-not $t -or $t.StartsWith(';')) { continue }
    $t = $t -replace '@\d+$', ''
    $defLines += "    $t"
}
$defLines | Set-Content -Encoding ascii $defOut

# Compile VERSIONINFO resource
$v = [version]$FileVersion
$vParts = "$($v.Major),$($v.Minor),$($v.Build),$($v.Revision)"
$resOut = "$OutDir\MaliWddmUmdVersion.res"
Write-Host "RC  MaliWddmUmdVersion.rc ($FileVersion)"
& $RcExe /nologo /i "$SdkInc\shared" /i "$SdkInc\um" /d "MALI_FILE_VERSION=$vParts" /d "MALI_FILE_VERSION_TEXT=$FileVersion" /fo $resOut "$Root\windrv\mesa\runtime\MaliWddmUmdVersion.rc"
if ($LASTEXITCODE -ne 0) { throw "rc.exe failed" }

$commonFlags = @(
    '/clang:--target=aarch64-pc-windows-msvc',
    '/nologo', '/c', '/O2', '/MD', '/Gw', '/utf-8', '/Zc:__cplusplus',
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
    "-I$MesaSrc\src\gallium\winsys",
    "-I$MesaSrc\src\compiler",
    "-I$MesaSrc\src\compiler\nir",
    "-I$MesaBuild\include",
    "-I$MesaBuild\src",
    "-I$MesaBuild\src\util",
    "-I$MesaBuild\src\util\format",
    "-I$MesaBuild\src\compiler",
    "-I$MesaBuild\src\compiler\nir",
    "-I$MesaBuild\src\gallium\auxiliary",
    "-I$MesaBuild\src\gallium\drivers\panfrost",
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
    '-Wno-unknown-pragmas', '-Wno-deprecated-declarations',
    '-Wno-unused-variable', '-Wno-unused-function', '-Wno-sign-compare',
    '-Wno-missing-field-initializers', '-Wno-writable-strings', '-Wno-pointer-arith'
)

$d3d10Dir = "$MesaSrc\src\gallium\frontends\d3d10umd"
$sources = @(
    "$d3d10Dir\Adapter.cpp",
    "$d3d10Dir\Debug.cpp",
    "$d3d10Dir\Device.cpp",
    "$d3d10Dir\Draw.cpp",
    "$d3d10Dir\DxgiFns.cpp",
    "$d3d10Dir\Format.cpp",
    "$d3d10Dir\InputAssembly.cpp",
    "$d3d10Dir\OutputMerger.cpp",
    "$d3d10Dir\Query.cpp",
    "$d3d10Dir\Rasterizer.cpp",
    "$d3d10Dir\Resource.cpp",
    "$d3d10Dir\Shader.cpp",
    "$d3d10Dir\ShaderDump.cpp",
    "$d3d10Dir\ShaderParse.c",
    "$d3d10Dir\ShaderTGSI.c",
    "$d3d10Dir\D3D9Shader.c",
    "$d3d10Dir\D3D9Umd.cpp",
    "$d3d10Dir\D3DKMT.cpp",
    "$MesaSrc\src\gallium\targets\d3d10umd\d3d10_gdi.c",
    "$MesaSrc\src\gallium\auxiliary\renderonly\renderonly.c"
)

$objs = @()
foreach ($s in $sources) {
    $base = [IO.Path]::GetFileNameWithoutExtension($s)
    $obj  = "$OutDir\$base.obj"
    $needCompile = $Clean -or -not (Test-Path $obj) -or ((Get-Item $s).LastWriteTimeUtc -gt (Get-Item $obj).LastWriteTimeUtc)
    if ($needCompile) {
        $flags = @($commonFlags)
        if ($s.EndsWith('.cpp')) {
            $flags += @('/std:c++17', '/EHs-c-', '/GR-', '/D_HAS_EXCEPTIONS=0')
        } else {
            $flags += @('/std:c11')
        }
        Write-Host "CC  $([IO.Path]::GetFileName($s)) (ARM64)"
        & $ClangCl @flags "/Fo$obj" $s
        if ($LASTEXITCODE -ne 0) { throw "compile failed: $s" }
    }
    $objs += $obj
}

# Collect all standalone ARM64 Mesa Panfrost + Gallium + NIR static libs on E:
$StaticLibDir = "$Root\windrv\mesa\build\arm64-mesa-static-libs"
$mesaLibs = @(Get-ChildItem $StaticLibDir -Filter '*.lib' | Where-Object { $_.Length -gt 200 } | ForEach-Object { $_.FullName })

$dllOut = "$OutDir\RennsProject_arm_mali_umd.dll"
Write-Host "LINK RennsProject_arm_mali_umd.dll (ARM64, $($objs.Count) objs + $($mesaLibs.Count) libs + exp-runtime)"
$linkArgs = @(
    '/nologo', '/dll', '/machine:arm64', '/release', '/brepro',
    '/nodefaultlib', '/force:multiple',
    "/def:$defOut",
    "/out:$dllOut",
    "/libpath:$SdkLib\um\arm64",
    "/libpath:$SdkLib\ucrt\arm64",
    "/libpath:$MsvcLib"
) + $objs + @($resOut) + $mesaLibs + @(
    $ExpRtLib,
    'ucrt.lib', 'BufferOverflow.lib', 'msvcurt.lib',
    'kernel32.lib', 'ntdll.lib', 'setupapi.lib', 'advapi32.lib',
    'gdi32.lib', 'user32.lib', 'ws2_32.lib', 'synchronization.lib'
)
& $LldLink @linkArgs
if ($LASTEXITCODE -ne 0) { throw "lld-link failed" }

$fi = Get-Item $dllOut
$sha = (Get-FileHash $dllOut -Algorithm SHA256).Hash
Write-Host ("SUCCESS: {0} ({1:N0} bytes) SHA-256={2}" -f $dllOut, $fi.Length, $sha) -ForegroundColor Green
