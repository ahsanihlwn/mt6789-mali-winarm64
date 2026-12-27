param(
    [ValidateSet("arm64", "x64", "all")]
    [string]$Arch = "all"
)

$ErrorActionPreference = "Stop"

$Root       = "D:\PORT\iOS 27\MT6789__WINDRIVER"
$MesaRoot   = "$Root\windrv\mesa"
$RuntimeSrc = "$MesaRoot\runtime"
$ExpRtSrc   = "$MesaRoot\exp-runtime"
$UmdSrc     = "$Root\windrv\umd\src"
$MesaInc    = "$Root\external\mesa-d3d10-v9-lab\include"

$ClangCl = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
$LlvmLib = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-lib.exe"
$VcInc   = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\include"
$SdkInc  = "C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0"

$SysInc = @(
    "/imsvc", "$SdkInc\ucrt",
    "/imsvc", "$SdkInc\um",
    "/imsvc", "$SdkInc\shared",
    "/imsvc", "$VcInc"
)

$ShimInc = @(
    "-I", "$ExpRtSrc",
    "-I", "$RuntimeSrc",
    "-I", "$MesaRoot\cross\compat",
    "-I", "$MesaRoot\cross",
    "-I", "$Root\windrv\kmd\include",
    "-I", "$Root\windrv\umd\include",
    "-I", "$Root\windrv\wddm\include",
    "-I", "$MesaInc"
)

function Build-Arm64 {
    $out = "$MesaRoot\build\exp-runtime-arm64"
    New-Item -ItemType Directory -Force -Path $out | Out-Null

    $cfCpp = @('/clang:--target=aarch64-pc-windows-msvc', '/nologo', '/c', '/O2', '/std:c++17',
               '/EHs-c-', '/GR-', '/D_HAS_EXCEPTIONS=0', '/MD', '/clang:-fno-builtin')
    $cfC   = @('/clang:--target=aarch64-pc-windows-msvc', '/nologo', '/c', '/O2', '/MD',
               '/clang:-fno-builtin')
    $cfS   = @('/clang:--target=aarch64-pc-windows-msvc', '/nologo', '/c')

    $sources = @(
        @{ Path = "$RuntimeSrc\mali_cxxrt.cpp";     Type = "cpp"; Obj = "mali_cxxrt.obj" },
        @{ Path = "$RuntimeSrc\mali_posix.cpp";     Type = "cpp"; Obj = "mali_posix.obj" },
        @{ Path = "$RuntimeSrc\mali_crt_exe.cpp";   Type = "cpp"; Obj = "mali_crt_exe.obj" },
        @{ Path = "$RuntimeSrc\mali_crt_dll.cpp";   Type = "cpp"; Obj = "mali_crt_dll.obj" },
        @{ Path = "$ExpRtSrc\mali_drm_exp.cpp";     Type = "cpp"; Obj = "mali_drm_exp.obj" },
        @{ Path = "$ExpRtSrc\mali_wddm_kmt_exp.c";  Type = "c";   Obj = "mali_wddm_kmt_exp.obj" },
        @{ Path = "$RuntimeSrc\mali_win32os.cpp";   Type = "cpp"; Obj = "mali_win32os.obj" },
        @{ Path = "$RuntimeSrc\mali_tls.cpp";       Type = "cpp"; Obj = "mali_tls.obj" },
        @{ Path = "$RuntimeSrc\mali_vcrt.cpp";      Type = "cpp"; Obj = "mali_vcrt.obj" },
        @{ Path = "$UmdSrc\mali_umd.c";             Type = "c";   Obj = "mali_umd.obj" },
        @{ Path = "$RuntimeSrc\mali_aarch64.s";     Type = "s";   Obj = "mali_aarch64.obj" }
    )

    $objs = @()
    foreach ($s in $sources) {
        $obj = Join-Path $out $s.Obj
        $flags = switch ($s.Type) { "c" { $cfC } "s" { $cfS } default { $cfCpp } }
        Write-Host "  [ARM64] $($s.Obj)"
        & $ClangCl ($flags + $SysInc + $ShimInc + @("/Fo$obj", $s.Path))
        if ($LASTEXITCODE -ne 0) { throw "ARM64 compile failed: $($s.Path)" }
        $objs += $obj
    }

    # Strip leaked /EXPORT: directives (e.g. ?_Raise_handler in mali_cxxrt.obj) so
    # experimental ARM64 GL/CL ICD DLLs export ONLY their .def API symbols.
    & python "$Root\windrv\mesa\exp-pancl\strip_coff_exports.py" "$out"
    if ($LASTEXITCODE -ne 0) { throw "strip_coff_exports.py failed on exp-runtime-arm64" }

    $lib = Join-Path $out "mali_cxxrt_exp.lib"
    & $LlvmLib /nologo /machine:arm64 "/out:$lib" @objs
    if ($LASTEXITCODE -ne 0) { throw "ARM64 archive failed" }
    Write-Host "BUILT ARM64 EXP RUNTIME: $lib ($((Get-Item $lib).Length) bytes)"
}

function Build-X64 {
    $out = "$MesaRoot\build\exp-runtime-x64"
    New-Item -ItemType Directory -Force -Path $out | Out-Null

    $cfCpp = @('/clang:--target=x86_64-pc-windows-msvc', '/nologo', '/c', '/O2', '/std:c++17',
               '/EHs-c-', '/GR-', '/D_HAS_EXCEPTIONS=0', '/MT')
    $cfC   = @('/clang:--target=x86_64-pc-windows-msvc', '/nologo', '/c', '/O2', '/MT')

    $sources = @(
        @{ Path = "$ExpRtSrc\mali_drm_exp.cpp";     Type = "cpp"; Obj = "mali_drm_exp.obj" },
        @{ Path = "$ExpRtSrc\mali_wddm_kmt_exp.c";  Type = "c";   Obj = "mali_wddm_kmt_exp.obj" },
        @{ Path = "$RuntimeSrc\mali_posix.cpp";     Type = "cpp"; Obj = "mali_posix.obj" },
        @{ Path = "$UmdSrc\mali_umd.c";             Type = "c";   Obj = "mali_umd.obj" },
        @{ Path = "$RuntimeSrc\mali_win32os_x86.cpp"; Type = "cpp"; Obj = "mali_win32os_x64.obj" }
    )

    $objs = @()
    foreach ($s in $sources) {
        $obj = Join-Path $out $s.Obj
        $flags = if ($s.Type -eq "c") { $cfC } else { $cfCpp }
        Write-Host "  [x64 host-test] $($s.Obj)"
        & $ClangCl ($flags + $SysInc + $ShimInc + @("/Fo$obj", $s.Path))
        if ($LASTEXITCODE -ne 0) { throw "x64 compile failed: $($s.Path)" }
        $objs += $obj
    }

    $lib = Join-Path $out "mali_shim_exp_x64.lib"
    & $LlvmLib /nologo /machine:x64 "/out:$lib" @objs
    if ($LASTEXITCODE -ne 0) { throw "x64 archive failed" }
    Write-Host "BUILT X64 EXP RUNTIME: $lib ($((Get-Item $lib).Length) bytes)"
}

if ($Arch -eq "arm64" -or $Arch -eq "all") { Build-Arm64 }
if ($Arch -eq "x64"   -or $Arch -eq "all") { Build-X64 }
Write-Host "EXP_RUNTIME_BUILD=PASS"
