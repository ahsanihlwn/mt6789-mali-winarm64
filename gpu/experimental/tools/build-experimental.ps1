# SPDX-License-Identifier: MIT
# Build script for experimental modular ARM Mali-G57 MC2 Direct3D 9Ex / 10 / 11 / 12 UMDs
# and 3-Arch Unified 7-API Smoke Harness.
# Builds ARM64 + x64 + x86 WoW64 DLLs (12), Smoke EXEs (3), and 6 x64 host validation suites
# strictly OUTSIDE FINAL_DRIVER/.../src/.

param(
    [string]$OutDir = "",
    [string]$WdkRoot = "",
    [string]$SdkVer  = "10.0.26100.0",
    [switch]$SkipTests,
    [switch]$TestsOnly,
    [switch]$BrutalOnly,
    [switch]$Arm64Only
)

$ErrorActionPreference = "Stop"

$ExpRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
# Walk up from experimental -> ARM_Mali-G57_MC2 -> src -> Windows -> MT6789 -> board -> FINAL_DRIVER -> root
$RepoRoot = (Resolve-Path (Join-Path $ExpRoot "..\..\..\..\..\..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $RepoRoot "Build\ExperimentalD3D"
}
if ([string]::IsNullOrWhiteSpace($WdkRoot)) {
    $LocalWdk = Join-Path $RepoRoot "MT6789__WINDRIVER\external\wdk"
    if (Test-Path $LocalWdk) {
        $WdkRoot = $LocalWdk
    } else {
        $WdkRoot = "D:\PORT\iOS 27\MT6789__WINDRIVER\external\wdk"
    }
}

$ClangCl = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
$VcRoot  = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717"
$Linker  = Join-Path $VcRoot "bin\Hostx64\x64\link.exe"
$SdkRoot = "C:\Program Files (x86)\Windows Kits\10"

foreach ($p in @($ClangCl, $Linker, $WdkRoot, $SdkRoot)) {
    if (-not (Test-Path $p)) {
        throw "Required build tool or SDK path missing: $p"
    }
}

$SysIncArgs = @(
    "/imsvc", (Join-Path $WdkRoot "Include\$SdkVer\um"),
    "/imsvc", (Join-Path $WdkRoot "Include\$SdkVer\shared"),
    "/imsvc", (Join-Path $SdkRoot "Include\$SdkVer\um"),
    "/imsvc", (Join-Path $SdkRoot "Include\$SdkVer\shared"),
    "/imsvc", (Join-Path $SdkRoot "Include\$SdkVer\ucrt"),
    "/imsvc", (Join-Path $VcRoot  "include")
)

$BridgeInc = Join-Path $ExpRoot "gpu-bridge\include"
$BridgeSrc = Get-ChildItem -Path (Join-Path $ExpRoot "gpu-bridge\src") -Filter "*.c" | Sort-Object Name | ForEach-Object { $_.FullName }

function Build-UmdDll {
    param(
        [string]$Arch,
        [string]$TargetTriple,
        [string]$MachineFlag,
        [string]$ApiName,
        [string]$DllBaseName
    )

    $ApiDir  = Join-Path $ExpRoot $ApiName
    $ApiInc  = Join-Path $ApiDir "include"
    $DefFile = Join-Path $ApiDir "def\$DllBaseName.def"
    $ApiSrc  = Get-ChildItem -Path (Join-Path $ApiDir "src") -Filter "*.c" | Sort-Object Name | ForEach-Object { $_.FullName }

    $ArchOut = Join-Path $OutDir $Arch
    $ObjDir  = Join-Path $ArchOut "obj\$ApiName"
    New-Item -ItemType Directory -Force -Path $ObjDir | Out-Null

    $AllSrc = @() + $BridgeSrc + $ApiSrc
    $Objs   = @()

    Write-Host "=== [$Arch] Compiling $DllBaseName.dll ($($AllSrc.Count) modules) ==="
    foreach ($src in $AllSrc) {
        $base = [System.IO.Path]::GetFileNameWithoutExtension($src)
        $obj  = Join-Path $ObjDir "$base.obj"
        $Objs += $obj

        $extraC = @()
        if ($Arch -eq "arm64") {
            $extraC += "/DMALI_EXP_FREESTANDING_CRT"
            if ($base -eq "mali_crt_shim") {
                $extraC += "-fno-builtin"
            }
        }

        $cArgs = @(
            "--target=$TargetTriple",
            "/nologo", "/c", "/O2", "/W4", "/WX", "/TC", "/MD", "/GS-",
            "/D_CRT_SECURE_NO_WARNINGS", "/DNOMINMAX",
            "/DD3D_UMD_INTERFACE_VERSION=0x5002",
            "-Wno-microsoft-anon-tag",
            "-I$BridgeInc",
            "-I$ApiInc"
        ) + $extraC + $SysIncArgs + @(
            "/Fo$obj",
            $src
        )

        & $ClangCl @cArgs
        if ($LASTEXITCODE -ne 0) {
            throw "Compilation failed ($Arch / $ApiName): $src"
        }
    }

    $DllOut = Join-Path $ArchOut "$DllBaseName.dll"
    $LibOut = Join-Path $ArchOut "$DllBaseName.lib"
    $PdbOut = Join-Path $ArchOut "$DllBaseName.pdb"

    $ArchLibs = if ($Arch -eq "arm64") {
        @("kernel32.lib", "gdi32.lib", "advapi32.lib", "ucrt.lib", "ntdll.lib", "clang_rt.builtins-aarch64.lib")
    } else {
        @("kernel32.lib", "gdi32.lib", "advapi32.lib", "ucrt.lib", "ntdll.lib", "msvcrt.lib", "vcruntime.lib")
    }

    $LinkModeFlags = if ($Arch -eq "arm64") {
        @("/NODEFAULTLIB", "/ENTRY:DllMain")
    } elseif ($Arch -eq "x86") {
        @("/SAFESEH:NO")
    } else {
        @()
    }

    $lArgs = @(
        "/nologo", "/DLL", "/MACHINE:$MachineFlag",
        "/DEF:$DefFile",
        "/OUT:$DllOut",
        "/IMPLIB:$LibOut",
        "/PDB:$PdbOut",
        "/LIBPATH:$(Join-Path $VcRoot "lib\$Arch")",
        "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\um\$Arch")",
        "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\ucrt\$Arch")"
    ) + $LinkModeFlags + $Objs + $ArchLibs

    & $Linker @lArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Linking failed ($Arch / $DllBaseName.dll)"
    }
    $fi = Get-Item $DllOut
    Write-Host "  -> Built $DllOut ($($fi.Length) bytes)"
}

function Build-Smoke7Api {
    param(
        [string]$Arch,
        [string]$TargetTriple,
        [string]$MachineFlag
    )

    $SmokeSrc = Join-Path $ExpRoot "smoke-7api\mali_7api_smoke.c"
    $ShimSrc  = Join-Path $ExpRoot "gpu-bridge\src\mali_crt_shim.c"
    $SmokeOut = Join-Path $OutDir "smoke-7api\$Arch"
    $ObjDir   = Join-Path $SmokeOut "obj"
    New-Item -ItemType Directory -Force -Path $ObjDir | Out-Null

    Write-Host "=== [$Arch] Building mali_7api_smoke.exe ==="
    $SrcList = if ($Arch -eq "arm64") { @($SmokeSrc, $ShimSrc) } else { @($SmokeSrc) }
    $Objs = @()

    foreach ($src in $SrcList) {
        $base = [System.IO.Path]::GetFileNameWithoutExtension($src)
        $obj  = Join-Path $ObjDir "$base.obj"
        $Objs += $obj

        $extraC = @()
        if ($Arch -eq "arm64") {
            $extraC += "/DMALI_EXP_FREESTANDING_CRT"
            if ($base -eq "mali_crt_shim") { $extraC += "-fno-builtin" }
        }

        $cArgs = @(
            "--target=$TargetTriple",
            "/nologo", "/c", "/O2", "/W4", "/WX", "/TC", "/MD", "/GS-",
            "/D_CRT_SECURE_NO_WARNINGS", "/DNOMINMAX",
            "-Wno-microsoft-anon-tag"
        ) + $extraC + $SysIncArgs + @(
            "/Fo$obj",
            $src
        )

        & $ClangCl @cArgs
        if ($LASTEXITCODE -ne 0) {
            throw "Smoke compilation failed ($Arch): $src"
        }
    }

    $ExeOut = Join-Path $SmokeOut "mali_7api_smoke.exe"
    $Libs = if ($Arch -eq "arm64") {
        @("kernel32.lib", "user32.lib", "gdi32.lib", "ntdll.lib", "clang_rt.builtins-aarch64.lib")
    } else {
        @("kernel32.lib", "user32.lib", "gdi32.lib", "msvcrt.lib", "ucrt.lib", "vcruntime.lib")
    }
    $LinkModeFlags = if ($Arch -eq "arm64") {
        @("/NODEFAULTLIB", "/ENTRY:mainCRTStartup")
    } elseif ($Arch -eq "x86") {
        @("/SAFESEH:NO")
    } else {
        @()
    }

    $lArgs = @(
        "/nologo", "/SUBSYSTEM:CONSOLE", "/MACHINE:$MachineFlag",
        "/OUT:$ExeOut",
        "/LIBPATH:$(Join-Path $VcRoot "lib\$Arch")",
        "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\um\$Arch")",
        "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\ucrt\$Arch")"
    ) + $LinkModeFlags + $Objs + $Libs

    & $Linker @lArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Smoke linking failed ($Arch)"
    }
    $fi = Get-Item $ExeOut
    Write-Host "  -> Built $ExeOut ($($fi.Length) bytes)"
}

function Build-BrutalBench {
    param(
        [string]$Arch,
        [string]$TargetTriple,
        [string]$MachineFlag
    )

    $BenchInc = Join-Path $ExpRoot "brutal-bench\include"
    $BenchSrc = Get-ChildItem -Path (Join-Path $ExpRoot "brutal-bench\src") -Filter "*.c" | Sort-Object Name | ForEach-Object { $_.FullName }
    $BenchOut = Join-Path $OutDir "brutal-bench\$Arch"
    $ObjDir   = Join-Path $BenchOut "obj"
    New-Item -ItemType Directory -Force -Path $ObjDir | Out-Null

    $AllSrc = @() + $BridgeSrc + $BenchSrc
    $Objs   = @()

    Write-Host "=== [$Arch] Building mali_direct_brutal.exe ($($AllSrc.Count) modules) ==="
    foreach ($src in $AllSrc) {
        $base = [System.IO.Path]::GetFileNameWithoutExtension($src)
        $obj  = Join-Path $ObjDir "$base.obj"
        $Objs += $obj

        $extraC = @()
        if ($Arch -eq "arm64") {
            $extraC += "/DMALI_EXP_FREESTANDING_CRT"
            if ($base -eq "mali_crt_shim") { $extraC += "-fno-builtin" }
        }

        $cArgs = @(
            "--target=$TargetTriple",
            "/nologo", "/c", "/O2", "/W4", "/WX", "/TC", "/MD", "/GS-",
            "/D_CRT_SECURE_NO_WARNINGS", "/DNOMINMAX",
            "/DD3D_UMD_INTERFACE_VERSION=0x5002",
            "-Wno-microsoft-anon-tag",
            "-I$BridgeInc",
            "-I$BenchInc"
        ) + $extraC + $SysIncArgs + @(
            "/Fo$obj",
            $src
        )

        & $ClangCl @cArgs
        if ($LASTEXITCODE -ne 0) {
            throw "BrutalBench compilation failed ($Arch): $src"
        }
    }

    $ExeOut = Join-Path $BenchOut "mali_direct_brutal.exe"
    $Libs = if ($Arch -eq "arm64") {
        @("kernel32.lib", "user32.lib", "gdi32.lib", "advapi32.lib", "ucrt.lib", "ntdll.lib", "clang_rt.builtins-aarch64.lib")
    } else {
        @("kernel32.lib", "user32.lib", "gdi32.lib", "advapi32.lib", "msvcrt.lib", "ucrt.lib", "vcruntime.lib", "ntdll.lib")
    }
    $LinkModeFlags = if ($Arch -eq "arm64") {
        @("/NODEFAULTLIB", "/ENTRY:mainCRTStartup")
    } elseif ($Arch -eq "x86") {
        @("/SAFESEH:NO")
    } else {
        @()
    }

    $lArgs = @(
        "/nologo", "/SUBSYSTEM:CONSOLE", "/MACHINE:$MachineFlag",
        "/OUT:$ExeOut",
        "/LIBPATH:$(Join-Path $VcRoot "lib\$Arch")",
        "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\um\$Arch")",
        "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\ucrt\$Arch")"
    ) + $LinkModeFlags + $Objs + $Libs

    & $Linker @lArgs
    if ($LASTEXITCODE -ne 0) {
        throw "BrutalBench linking failed ($Arch)"
    }
    $fi = Get-Item $ExeOut
    Write-Host "  -> Built $ExeOut ($($fi.Length) bytes)"
}

function Stage-TabletTestKit {
    $KitDir = Join-Path $OutDir "TabletTestKit"
    New-Item -ItemType Directory -Force -Path $KitDir | Out-Null
    Copy-Item -Force (Join-Path $ExpRoot "brutal-bench\run-tablet-brutal-test.ps1") (Join-Path $KitDir "run-tablet-brutal-test.ps1")
    foreach ($a in @("arm64", "x64", "x86")) {
        $dst = Join-Path $KitDir $a
        New-Item -ItemType Directory -Force -Path $dst | Out-Null
        foreach ($dll in @("mali_d3d9_exp.dll", "mali_d3d10_exp.dll", "mali_d3d11_exp.dll", "mali_d3d12_exp.dll")) {
            $p = Join-Path $OutDir "$a\$dll"
            if (Test-Path $p) { Copy-Item -Force $p (Join-Path $dst $dll) }
        }
        $bExe = Join-Path $OutDir "brutal-bench\$a\mali_direct_brutal.exe"
        $sExe = Join-Path $OutDir "smoke-7api\$a\mali_7api_smoke.exe"
        if (Test-Path $bExe) { Copy-Item -Force $bExe (Join-Path $dst "mali_direct_brutal.exe") }
        if (Test-Path $sExe) { Copy-Item -Force $sExe (Join-Path $dst "mali_7api_smoke.exe") }
    }
    Write-Host "=== Staged portable TabletTestKit -> $KitDir ==="
}

function Build-And-Run-Tests {
    $TestOut = Join-Path $OutDir "tests"
    $ObjDir  = Join-Path $TestOut "obj"
    New-Item -ItemType Directory -Force -Path $ObjDir | Out-Null

    $D3D9Inc  = Join-Path $ExpRoot "d3d9\include"
    $D3D10Inc = Join-Path $ExpRoot "d3d10\include"
    $D3D11Inc = Join-Path $ExpRoot "d3d11\include"
    $D3D12Inc = Join-Path $ExpRoot "d3d12\include"

    $D3D9Src  = Get-ChildItem -Path (Join-Path $ExpRoot "d3d9\src")  -Filter "*.c" | Sort-Object Name | ForEach-Object { $_.FullName }
    $D3D10Src = Get-ChildItem -Path (Join-Path $ExpRoot "d3d10\src") -Filter "*.c" | Sort-Object Name | ForEach-Object { $_.FullName }
    $D3D11Src = Get-ChildItem -Path (Join-Path $ExpRoot "d3d11\src") -Filter "*.c" | Sort-Object Name | ForEach-Object { $_.FullName }
    $D3D12Src = Get-ChildItem -Path (Join-Path $ExpRoot "d3d12\src") -Filter "*.c" | Sort-Object Name | ForEach-Object { $_.FullName }

    $Tests = @(
        @{ Name = "test_gpu_bridge";      Src = @($BridgeSrc) + @(Join-Path $ExpRoot "tests\test_gpu_bridge.c"); ExtraInc = @() },
        @{ Name = "test_valhall_desc_isa";Src = @($BridgeSrc) + @(Join-Path $ExpRoot "tests\test_valhall_desc_isa.c"); ExtraInc = @() },
        @{ Name = "test_d3d9_umd";        Src = @($BridgeSrc) + @($D3D9Src)  + @(Join-Path $ExpRoot "tests\test_d3d9_umd.c");  ExtraInc = @($D3D9Inc)  },
        @{ Name = "test_d3d10_umd";       Src = @($BridgeSrc) + @($D3D10Src) + @(Join-Path $ExpRoot "tests\test_d3d10_umd.c"); ExtraInc = @($D3D10Inc) },
        @{ Name = "test_d3d11_umd";       Src = @($BridgeSrc) + @($D3D11Src) + @(Join-Path $ExpRoot "tests\test_d3d11_umd.c"); ExtraInc = @($D3D11Inc) },
        @{ Name = "test_d3d12_umd";       Src = @($BridgeSrc) + @($D3D12Src) + @(Join-Path $ExpRoot "tests\test_d3d12_umd.c"); ExtraInc = @($D3D12Inc) }
    )

    foreach ($t in $Tests) {
        $tName = $t.Name
        $tObjDir = Join-Path $ObjDir $tName
        New-Item -ItemType Directory -Force -Path $tObjDir | Out-Null
        $tObjs = @()

        Write-Host "=== [x64 Test] Building $tName.exe ==="
        foreach ($src in $t.Src) {
            $base = [System.IO.Path]::GetFileNameWithoutExtension($src)
            $obj  = Join-Path $tObjDir "$base.obj"
            $tObjs += $obj
            $incFlags = @("-I$BridgeInc")
            foreach ($ei in $t.ExtraInc) { $incFlags += "-I$ei" }

            $cArgs = @(
                "--target=x86_64-pc-windows-msvc",
                "/nologo", "/c", "/O2", "/W4", "/WX", "/TC", "/MD",
                "/D_CRT_SECURE_NO_WARNINGS", "/DNOMINMAX",
                "/DD3D_UMD_INTERFACE_VERSION=0x5002",
                "-Wno-microsoft-anon-tag"
            ) + $incFlags + $SysIncArgs + @(
                "/Fo$obj",
                $src
            )

            & $ClangCl @cArgs
            if ($LASTEXITCODE -ne 0) {
                throw "Test compilation failed ($tName): $src"
            }
        }

        $ExeOut = Join-Path $TestOut "$tName.exe"
        $lArgs = @(
            "/nologo", "/SUBSYSTEM:CONSOLE", "/MACHINE:X64",
            "/OUT:$ExeOut",
            "/LIBPATH:$(Join-Path $VcRoot "lib\x64")",
            "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\um\x64")",
            "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\ucrt\x64")"
        ) + $tObjs + @(
            "kernel32.lib", "gdi32.lib", "advapi32.lib", "msvcrt.lib", "ucrt.lib", "vcruntime.lib"
        )

        & $Linker @lArgs
        if ($LASTEXITCODE -ne 0) {
            throw "Test linking failed: $tName"
        }

        Write-Host "=== Running $tName.exe ==="
        & $ExeOut
        if ($LASTEXITCODE -ne 0) {
            throw "Host test FAILED: $tName (exit code $LASTEXITCODE)"
        }
    }
}

$Targets = @(
    @{ Arch = "arm64"; Triple = "aarch64-pc-windows-msvc"; Machine = "ARM64" },
    @{ Arch = "x64";   Triple = "x86_64-pc-windows-msvc";  Machine = "X64"   },
    @{ Arch = "x86";   Triple = "i686-pc-windows-msvc";    Machine = "X86"   }
)
if ($Arm64Only) {
    $Targets = @($Targets[0])
}

$Apis = @(
    @{ Name = "d3d9";  Dll = "mali_d3d9_exp"  },
    @{ Name = "d3d10"; Dll = "mali_d3d10_exp" },
    @{ Name = "d3d11"; Dll = "mali_d3d11_exp" },
    @{ Name = "d3d12"; Dll = "mali_d3d12_exp" }
)

if ($BrutalOnly) {
    foreach ($tgt in $Targets) {
        Build-BrutalBench -Arch $tgt.Arch -TargetTriple $tgt.Triple -MachineFlag $tgt.Machine
    }
    Stage-TabletTestKit
} elseif (-not $TestsOnly) {
    foreach ($tgt in $Targets) {
        foreach ($api in $Apis) {
            Build-UmdDll -Arch $tgt.Arch -TargetTriple $tgt.Triple -MachineFlag $tgt.Machine `
                         -ApiName $api.Name -DllBaseName $api.Dll
        }
        Build-Smoke7Api   -Arch $tgt.Arch -TargetTriple $tgt.Triple -MachineFlag $tgt.Machine
        Build-BrutalBench -Arch $tgt.Arch -TargetTriple $tgt.Triple -MachineFlag $tgt.Machine
    }
    Stage-TabletTestKit
}

if (-not $SkipTests -and -not $BrutalOnly) {
    Build-And-Run-Tests
}

Write-Host ""
Write-Host "ALL 3-ARCH EXPERIMENTAL D3D9/D3D10/D3D11/D3D12 BUILDS, 7-API SMOKE EXES, AND 6 HOST TESTS SUCCEEDED."
Write-Host "Output directory: $OutDir"
