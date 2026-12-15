<#
  build-wddm.ps1  -  Build MaliWddm.sys (WDDM render-only miniport)
  Target: ARM64 kernel-mode driver (KMDF 1.33 + WDDM)
  Requires: WDK (displib.lib, d3dkmddi.h, WdfDriverStubKm.lib)
  Output: windrv\wddm\build\MaliWddm.sys
#>
[CmdletBinding()]
param(
    [string]$KitsRoot = $env:WINDOWSSDKDIR,
    [string]$WdkRoot  = $env:WDK_ROOT,
    [string]$Clang    = $env:MALI_CLANG,
    [string]$Linker   = $env:MALI_LINKER
)

$ErrorActionPreference = 'Stop'

$wddmRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$windrv   = Split-Path -Parent $wddmRoot

Push-Location $wddmRoot
try {
    . (Join-Path $windrv 'kmd\tools\winsdk.ps1')
    $t = Resolve-MaliToolchain -WdkRoot $WdkRoot -KitsRoot $KitsRoot -Clang $Clang -Linker $Linker

    $clang = $t.ClangCl
    if (-not $clang -or -not (Test-Path -LiteralPath $clang)) {
        throw "clang-cl.exe not found; install LLVM or the VS 'C++ Clang tools for Windows'."
    }

    $libKmArm64 = Join-Path $t.KitsRoot ("Lib\{0}\km\arm64" -f $t.SdkVer)
    if (-not (Test-Path -LiteralPath $libKmArm64)) {
        throw ("WDK ARM64 kernel-mode libs not found: {0}. Install the ARM64 components of the WDK.") -f $libKmArm64
    }

    $out = Join-Path $wddmRoot 'build'
    New-Item -ItemType Directory -Force -Path $out | Out-Null

    $common = @(
        '--target=arm64-pc-windows-msvc','/nologo','/c','/O2','/W4','/GS-','/Zl','-fno-builtin',
        '/D_WIN32_WINNT=0x0A00','/DNTDDI_VERSION=0x0a00000e',
        '/DKERNEL_MODE','/DDBG=1',
        '/I', (Join-Path $wddmRoot 'include'),
        '/I', (Join-Path $windrv 'kmd\include'),
        '/imsvc', $t.SdkKm,
        '/imsvc', $t.SdkShared,
        '/imsvc', $t.SdkUcrt,
        '/wd4201',
        '/wd4214'
    )

    $objs = @()
    foreach ($src in @('src\Driver.c', 'src\Adapter.c', 'src\Memory.c', 'src\Scheduler.c', 'src\GpuVa.c', 'src\MtkWddmSoc.c')) {
        $name = [System.IO.Path]::GetFileNameWithoutExtension($src)
        $obj  = Join-Path $out ('wddm_' + $name + '.obj')
        Write-Host ("CC  {0}  (ARM64)" -f $src)
        & $clang @common "/Fo$obj" (Join-Path $wddmRoot $src)
        if ($LASTEXITCODE -ne 0) { throw ("compile failed: {0}" -f $src) }
        $objs += $obj
    }

    $sys = Join-Path $out 'MaliWddm.sys'
    $lc = @(
        '/nologo','/subsystem:native','/driver:WDM','/machine:ARM64','/entry:DriverEntry','/nodefaultlib',
        ('/libpath:{0}' -f $libKmArm64),
        ('/out:{0}' -f $sys),
        '/dll',
        '/release',
    ) + $objs + @(
        'ntoskrnl.lib',
        'hal.lib',
        'wdmsec.lib',
        'WdfDriverStubKm.lib',
        'displib.lib',
    )

    Write-Host ("LINK  MaliWddm.sys  (ARM64)")
    & $t.Linker @lc
    if ($LASTEXITCODE -ne 0) { throw 'link failed' }

    $size = (Get-Item -LiteralPath $sys).Length
    $sha  = (Get-FileHash -LiteralPath $sys -Algorithm SHA256).Hash
    Write-Host ("MaliWddm.sys: {0} bytes, SHA-256 {1}" -f $size, $sha) -ForegroundColor Green

    Write-Host ("Verifying exports...")
    & $t.LlvmReadObj --coff-exports $sys

} catch {
    Write-Host ("ERROR: {0}" -f $_.Exception.Message) -ForegroundColor Red
    exit 1
} finally {
    Pop-Location
}