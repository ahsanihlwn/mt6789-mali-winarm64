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
$LlvmAr    = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-ar.exe'
$LlvmNm    = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-nm.exe'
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

# Build a clean non-GL46 libpanfrost_d3d.lib so the OS D3D10/11/9 UMD
# (loaded by dwm.exe, LogonUI.exe, SystemSettings.exe, games) NEVER links
# experimental GL 4.6 libpoly hooks (pan_exp_gl46 / pan_exp_poly).
$panD3dDir = "$OutDir\panfrost-d3d"
New-Item -ItemType Directory -Force -Path $panD3dDir | Out-Null

$panFlags = @(
    '/clang:--target=aarch64-pc-windows-msvc',
    '/nologo', '/c', '/O2', '/MD', '/Gw', '/utf-8', '/W2',
    '/clang:-std=c11', '/clang:-fno-builtin',
    "/FI$CrossDir\msvc-compat.h",
    "-I$CrossDir\compat",
    "-I$MesaBuild\src\gallium\drivers\panfrost",
    "-I$MesaSrc\src\gallium\drivers\panfrost",
    "-I$MesaSrc\src\gallium\include",
    "-I$MesaBuild\src\gallium\auxiliary",
    "-I$MesaSrc\src\gallium\auxiliary",
    "-I$MesaBuild\include",
    "-I$MesaSrc\include",
    "-I$MesaBuild\src",
    "-I$MesaSrc\src",
    "-I$MesaBuild\src\panfrost",
    "-I$MesaSrc\src\panfrost",
    "-I$MesaBuild\src\panfrost\shared",
    "-I$MesaSrc\src\panfrost\shared",
    "-I$MesaBuild\src\panfrost\compiler",
    "-I$MesaSrc\src\panfrost\compiler",
    "-I$MesaBuild\src\panfrost\lib",
    "-I$MesaSrc\src\panfrost\lib",
    "-I$MesaBuild\src\panfrost\libpan",
    "-I$MesaSrc\src\panfrost\libpan",
    "-I$MesaBuild\src\panfrost\model",
    "-I$MesaSrc\src\panfrost\model",
    "-I$MesaBuild\src\panfrost\genxml",
    "-I$MesaSrc\src\panfrost\genxml",
    "-I$MesaBuild\src\compiler\nir",
    "-I$MesaSrc\src\compiler\nir",
    "-I$MesaBuild\src\compiler",
    "-I$MesaSrc\src\compiler",
    "-I$MesaBuild\src\util",
    "-I$MesaBuild\src\util\format",
    "-I$MesaSrc\subprojects\zlib-1.3.1",
    '/imsvc', $MsvcInc,
    '/imsvc', "$SdkInc\ucrt",
    '/imsvc', "$SdkInc\shared",
    '/imsvc', "$SdkInc\um",
    '-DNDEBUG', '-DMESA_DEBUG=0',
    '-D__STDC_CONSTANT_MACROS', '-D__STDC_FORMAT_MACROS', '-D__STDC_LIMIT_MACROS',
    '-DPACKAGE_VERSION="26.3.0-devel"',
    '-DHAVE_OPENGL=1', '-DHAVE_OPENGL_ES_1=0', '-DHAVE_OPENGL_ES_2=1',
    '-DHAVE_PANFROST', '-DGALLIUM_PANFROST',
    '-DHAVE_PAN_KMOD_PANFROST', '-DHAVE_PAN_KMOD_PANTHOR',
    '-DMESA_SYSTEM_HAS_KMS_DRM=0',
    '-DHAVE_WINDOWS_PLATFORM', '-DHAVE_SURFACELESS_PLATFORM',
    '-DUSE_LIBGLVND=0', '-DHAVE_GFX_COMPUTE', '-DALLOW_KCMP',
    '-DHAVE___BUILTIN_BSWAP32', '-DHAVE___BUILTIN_BSWAP64',
    '-DHAVE___BUILTIN_CLZ', '-DHAVE___BUILTIN_CLZLL',
    '-DHAVE___BUILTIN_CTZ', '-DHAVE___BUILTIN_EXPECT',
    '-DHAVE___BUILTIN_FFS', '-DHAVE___BUILTIN_FFSLL',
    '-DHAVE___BUILTIN_POPCOUNT', '-DHAVE___BUILTIN_POPCOUNTLL',
    '-DHAVE___BUILTIN_UNREACHABLE', '-DHAVE___BUILTIN_TYPES_COMPATIBLE_P',
    '-DHAVE___BUILTIN_ADD_OVERFLOW', '-DHAVE_UINT128',
    '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-D_USE_MATH_DEFINES',
    '-D_CRT_NONSTDC_NO_DEPRECATE', '-D_CRT_SECURE_NO_WARNINGS', '-D_CRT_SECURE_NO_DEPRECATE',
    '-D_ALLOW_KEYWORD_MACROS', '-D_HAS_EXCEPTIONS=0', '-DNOMINMAX',
    '-D_UCRT_NOISY_NAN', '-DUSE_GCC_ATOMIC_BUILTINS', '-DMAJOR_IN_SYSMACROS',
    '-DHAS_SCHED_H', '-DHAVE_DLFCN_H', '-DHAVE_CET_H', '-DHAVE_POLL_H',
    '-DHAVE_SYSCONF', '-DHAVE_STRUCT_TIMESPEC', '-DHAVE_ZLIB', '-DHAVE_COMPRESSION',
    '-DWIN32_LEAN_AND_MEAN', '-DDRAW_LLVM_AVAILABLE=0', '-DAMD_LLVM_AVAILABLE=0',
    '-DGALLIVM_USE_ORCJIT=0', '-DTHREAD_SANITIZER=0', '-DHAVE_RENDERDOC_INTEGRATION=0',
    '-DHAVE_FUNC_ATTRIBUTE_PACKED', '-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH',
    '-DXXH_FORCE_ALIGN_CHECK=0', '-DXXH_FORCE_MEMORY_ACCESS=0',
    '-Wno-pointer-arith', '-Wno-unused-variable', '-Wno-unused-function',
    '-Wno-sign-compare', '-Wno-missing-field-initializers', '-Wno-unknown-pragmas'
)

$panDir = "$MesaSrc\src\gallium\drivers\panfrost"
$panCleanSources = @(
    "$panDir\pan_screen.c",
    "$panDir\pan_context.c",
    "$panDir\pan_shader.c",
    "$panDir\pan_disk_cache.c",
    "$panDir\pan_blitter.c"
)
$panCleanObjs = @()
foreach ($ps in $panCleanSources) {
    $pbase = [IO.Path]::GetFileNameWithoutExtension($ps)
    $pobj  = "$panD3dDir\$pbase.c.obj"
    $needP = $Clean -or -not (Test-Path $pobj) -or ((Get-Item $ps).LastWriteTimeUtc -gt (Get-Item $pobj).LastWriteTimeUtc)
    if ($needP) {
        Write-Host "CC  $([IO.Path]::GetFileName($ps)) (ARM64, clean non-GL46)"
        & $ClangCl @panFlags "/Fo$pobj" $ps
        if ($LASTEXITCODE -ne 0) { throw "panfrost clean compile failed: $ps" }
    }
    $panCleanObjs += $pobj
}

# Repack libpanfrost.lib -> libpanfrost_d3d.lib without GL46/libpoly members
$StaticLibDir = "$Root\windrv\mesa\build\arm64-mesa-static-libs"
$origPanLib   = "$StaticLibDir\libpanfrost.lib"
$d3dPanLib    = "$OutDir\libpanfrost_d3d.lib"
$extractDir   = "$panD3dDir\extracted"
if (Test-Path $extractDir) { Remove-Item -Recurse -Force $extractDir }
New-Item -ItemType Directory -Force -Path $extractDir | Out-Null

$dropMembers = @(
    'pan_screen.c.obj', 'pan_context.c.obj', 'pan_shader.c.obj',
    'pan_disk_cache.c.obj', 'pan_blitter.c.obj',
    'pan_exp_gl46.c.obj', 'pan_exp_poly.c.obj', '.._.._.._poly_cl_libpoly.cpp.obj'
)
$allMembers = & $LlvmAr t $origPanLib
if ($LASTEXITCODE -ne 0) { throw "llvm-ar t failed" }
$keepMembers = @($allMembers | ForEach-Object { $_.Trim() } | Where-Object { $_ -and ($_ -notin $dropMembers) })

Push-Location $extractDir
try {
    & $LlvmAr x $origPanLib @keepMembers
    if ($LASTEXITCODE -ne 0) { throw "llvm-ar x failed" }
} finally {
    Pop-Location
}
$repackObjs = @($keepMembers | ForEach-Object { Join-Path $extractDir $_ }) + $panCleanObjs
if (Test-Path $d3dPanLib) { Remove-Item -Force $d3dPanLib }
$rspPath = "$panD3dDir\libpanfrost_d3d.rsp"
($repackObjs | ForEach-Object { '"' + ($_.Replace('\', '/')) + '"' }) | Set-Content -Encoding ascii $rspPath
& $LlvmAr rcs $d3dPanLib "@$rspPath"
if ($LASTEXITCODE -ne 0) { throw "llvm-ar rcs libpanfrost_d3d.lib failed" }
Write-Host "AR  libpanfrost_d3d.lib ($($repackObjs.Count) clean non-GL46 objs)"

# Collect all standalone ARM64 Mesa static libs EXCEPT GL46 libpanfrost.lib & liblibpoly_nir.lib
$mesaLibs = @($d3dPanLib) + @(
    Get-ChildItem $StaticLibDir -Filter '*.lib' |
        Where-Object { $_.Length -gt 200 -and $_.Name -notin @('libpanfrost.lib', 'liblibpoly_nir.lib') } |
        ForEach-Object { $_.FullName }
)

# Compile updated mali_wddm_kmt_exp.c (includes ../runtime/mali_wddm_kmt.c) and repack mali_cxxrt_exp.lib on E:
$kmtSrc = "$Root\windrv\mesa\exp-runtime\mali_wddm_kmt_exp.c"
$kmtObj = "$OutDir\mali_wddm_kmt_patched.obj"
$kmtFlags = @(
    '/clang:--target=aarch64-pc-windows-msvc',
    '/nologo', '/c', '/O2', '/MD', '/Gw', '/utf-8', '/std:c11',
    "-I$WddmInc", "-I$Root\windrv\mesa\exp-runtime", "-I$Root\windrv\mesa\runtime", "-I$Root\gpu\kmd\include",
    '-ID:\PORT\iOS 27\MT6789__WINDRIVER\windrv\umd\include',
    '/imsvc', "$WdkRoot\Include\$SdkVer\um",
    '/imsvc', "$WdkRoot\Include\$SdkVer\shared",
    '/imsvc', $MsvcInc,
    '/imsvc', "$SdkInc\ucrt",
    '/imsvc', "$SdkInc\shared",
    '/imsvc', "$SdkInc\um",
    '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-D_CRT_SECURE_NO_WARNINGS', '-DNDEBUG'
)
Write-Host "CC  mali_wddm_kmt.c (ARM64)"
& $ClangCl @kmtFlags "/Fo$kmtObj" $kmtSrc
if ($LASTEXITCODE -ne 0) { throw "mali_wddm_kmt.c ARM64 compile failed" }
$rtExtract = "$OutDir\rt-extracted"
if (Test-Path $rtExtract) { Remove-Item -Recurse -Force $rtExtract }
New-Item -ItemType Directory -Force -Path $rtExtract | Out-Null
$rtMembers = @(& $LlvmAr t $ExpRtLib | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$rtKeep = @()
Push-Location $rtExtract
try {
    foreach ($rm in $rtMembers) {
        if ($rm -notmatch 'mali_wddm_kmt') {
            & $LlvmAr x $ExpRtLib $rm
            $rtKeep += (Join-Path $rtExtract ([IO.Path]::GetFileName($rm)))
        }
    }
} finally {
    Pop-Location
}
$patchedRtLib = "$OutDir\mali_runtime_arm64_patched.lib"
if (Test-Path $patchedRtLib) { Remove-Item -Force $patchedRtLib }
$rtRsp = "$OutDir\mali_runtime_arm64_patched.rsp"
(@($rtKeep) + @($kmtObj) | ForEach-Object { '"' + ($_.Replace('\', '/')) + '"' }) | Set-Content -Encoding ascii $rtRsp
& $LlvmAr rcs $patchedRtLib "@$rtRsp"
if ($LASTEXITCODE -ne 0) { throw "llvm-ar rcs patchedRtLib failed" }

$dllOut = "$OutDir\RennsProject_arm_mali_umd.dll"
$mapOut = "$OutDir\RennsProject_arm_mali_umd.map"
Write-Host "LINK RennsProject_arm_mali_umd.dll (ARM64, $($objs.Count) objs + $($mesaLibs.Count) libs + patched-runtime)"
$linkArgs = @(
    '/nologo', '/dll', '/machine:arm64', '/release', '/brepro',
    '/nodefaultlib', '/force:multiple',
    "/def:$defOut",
    "/map:$mapOut",
    "/out:$dllOut",
    "/libpath:$SdkLib\um\arm64",
    "/libpath:$SdkLib\ucrt\arm64",
    "/libpath:$MsvcLib"
) + $objs + @($resOut) + $mesaLibs + @(
    $patchedRtLib,
    'ucrt.lib', 'BufferOverflow.lib', 'msvcurt.lib',
    'kernel32.lib', 'ntdll.lib', 'setupapi.lib', 'advapi32.lib',
    'gdi32.lib', 'user32.lib', 'ws2_32.lib', 'synchronization.lib'
)
& $LldLink @linkArgs
if ($LASTEXITCODE -ne 0) { throw "lld-link failed" }

# Mandatory static safety gate: ZERO experimental GL46/libpoly code in OS D3D10/11/9 UMD!
$mapText = Get-Content -Raw $mapOut
foreach ($forbidden in @('pan_exp_gl46', 'pan_exp_poly', 'execute_single_poly_draw')) {
    if ($mapText -match [regex]::Escape($forbidden)) {
        throw "SAFETY GATE FAILED: forbidden symbol '$forbidden' found in $mapOut!"
    }
}
$dllBytes = [IO.File]::ReadAllBytes($dllOut)
$dllAscii = [Text.Encoding]::ASCII.GetString($dllBytes)
if ($dllAscii.Contains('PANFROST_EXP_GL46')) {
    throw "SAFETY GATE FAILED: 'PANFROST_EXP_GL46' string found in $dllOut!"
}
if ($mapText -notmatch 'panfrost_blitter_blit_rotated') {
    throw "SAFETY GATE FAILED: 'panfrost_blitter_blit_rotated' missing from $mapOut!"
}
Write-Host "SAFETY GATE PASS: 0 GL46/libpoly symbols, panfrost_blitter_blit_rotated present" -ForegroundColor Cyan

$fi = Get-Item $dllOut
$sha = (Get-FileHash $dllOut -Algorithm SHA256).Hash
Write-Host ("SUCCESS: {0} ({1:N0} bytes) SHA-256={2}" -f $dllOut, $fi.Length, $sha) -ForegroundColor Green
