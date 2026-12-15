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
    [string]$Linker   = $env:MALI_LINKER,
    [string]$OutputDirectory,
    [switch]$PowerProbe,
    [switch]$DisplayProbe,
    [switch]$PostOwnershipProbe,
    [switch]$DisplayIrqProbe,
    [switch]$DirectScanoutProbe,
    [switch]$DirectFlipProbe,
    [switch]$GpuDirectFlipProbe,
    [switch]$DirectSegmentProbe,
    [switch]$PagingCopy,
    [switch]$PresentResidency,
    [switch]$ClockLoadProbe,
    [switch]$Mt6789Dvfs,
    [switch]$DisplayPowerClient,
    [string]$GpuClockContractDirectory,
    [string]$DisplayPowerProtocolDirectory,
    [switch]$DisplayControl,
    [switch]$DirectDisplayControl,
    [switch]$ColdDisplayProbe,
    [switch]$StartOnce,
    [switch]$StartupTrace,
    [switch]$StartupTraceEtwOnly,
    [ValidatePattern('^[0-9]{3}$')]
    [string]$StartupTraceVariant = '012',
    [ValidatePattern('^\d+\.\d+\.\d+\.\d+$')]
    [string]$FileVersion
)

$ErrorActionPreference = 'Stop'

$wddmRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$windrv   = Split-Path -Parent $wddmRoot
if ($OutputDirectory) {
    $OutputDirectory = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
}
if ($DisplayPowerProtocolDirectory) {
    $DisplayPowerProtocolDirectory = (Resolve-Path -LiteralPath $DisplayPowerProtocolDirectory).Path
}
if ($GpuClockContractDirectory) {
    $GpuClockContractDirectory = (Resolve-Path -LiteralPath $GpuClockContractDirectory).Path
}

Push-Location $wddmRoot
try {
    . (Join-Path $windrv 'kmd\tools\winsdk.ps1')
    $t = Resolve-MaliToolchain -WdkRoot $WdkRoot -KitsRoot $KitsRoot -Clang $Clang -Linker $Linker

    # d3dkmddi.h lives in the WDK's shared include tree, not the SDK's.
    $wdkShared = Join-Path (Split-Path -Parent $t.KmInc) 'shared'
    if (-not (Test-Path -LiteralPath $wdkShared)) {
        throw ("WDK shared headers not found: {0}.") -f $wdkShared
    }

    $clang = $t.ClangCl
    if (-not $clang -or -not (Test-Path -LiteralPath $clang)) {
        throw "clang-cl.exe not found; install LLVM or the VS 'C++ Clang tools for Windows'."
    }

    $libKmArm64 = $t.KmLib
    if (-not (Test-Path -LiteralPath $libKmArm64)) {
        throw ("WDK ARM64 kernel-mode libs not found: {0}. Install the ARM64 components of the WDK.") -f $libKmArm64
    }

    $out = if ($OutputDirectory) { $OutputDirectory } else { Join-Path $wddmRoot 'build' }
    New-Item -ItemType Directory -Force -Path $out | Out-Null

    if (!$FileVersion) {
        $entry = Select-String -LiteralPath (Join-Path $wddmRoot 'MaliWddm.inf') -Pattern '^\s*DriverVer\s*=\s*[^,]+,\s*(\d+\.\d+\.\d+\.\d+)\s*$'
        if (@($entry).Count -ne 1) { throw 'Expected one version in MaliWddm.inf' }
        $FileVersion = $entry.Matches[0].Groups[1].Value
    }
    $version = [version]$FileVersion
    $versionParts = @($version.Major, $version.Minor, $version.Build, $version.Revision)
    if ($versionParts | Where-Object { $_ -gt [UInt16]::MaxValue }) {
        throw 'VERSIONINFO components must fit in 16 bits'
    }
    $resourceCompiler = Join-Path $t.KitsRoot "bin\$($t.SdkVer)\x64\rc.exe"
    if (!(Test-Path -LiteralPath $resourceCompiler -PathType Leaf)) {
        throw "SDK resource compiler not found at $resourceCompiler"
    }
    $versionResource = Join-Path $out 'MaliWddmVersion.res'
    Write-Host "RC  MaliWddmVersion.rc  ($FileVersion)"
    & $resourceCompiler /nologo /i $t.SdkShared /i $t.SdkUm /d "MALI_FILE_VERSION=$($versionParts -join ',')" /d "MALI_FILE_VERSION_TEXT=$FileVersion" /fo $versionResource (Join-Path $wddmRoot 'src\MaliWddmVersion.rc')
    if ($LASTEXITCODE -ne 0) { throw 'version resource compilation failed' }

    $common = @(
        '--target=arm64-pc-windows-msvc','/nologo','/c','/O2','/W4','/GS-','/Zl','-fno-builtin',
        '/D_WIN32_WINNT=0x0A00','/DNTDDI_VERSION=0x0a00000e',
        '/DDXGKDDI_INTERFACE_VERSION=DXGKDDI_INTERFACE_VERSION_WDDM2_9',
        '/DKERNEL_MODE','/D_KERNEL_MODE','/DDBG=1','/D_ARM64_', '/DMALI_WDDM_MINIPORT',
        '/I', (Join-Path $wddmRoot 'include'),
        '/I', (Join-Path $windrv 'kmd\include'),
        '/I', (Join-Path $windrv 'kmd\src'),
        '/imsvc', $t.KmInc,
        '/imsvc', $t.WdfInc,
        '/imsvc', $wdkShared,
        '/imsvc', $t.SdkShared,
        '/imsvc', $t.SdkUcrt,
        '/wd4201',
        '/wd4214'
    )
    if ($PowerProbe) {
        $common += '/DMALI_WDDM_POWER_PROBE'
    }
    if ($StartOnce) {
        if ($PowerProbe) {
            throw 'Choose either -PowerProbe or -StartOnce'
        }
        $common += '/DMALI_WDDM_START_ONCE'
    }
    if ($StartupTrace) {
        if (!$StartOnce) {
            throw 'StartupTrace requires StartOnce'
        }
        $common += '/DMALI_WDDM_STARTUP_TRACE'
        $common += "/DMALI_WDDM_STARTUP_TRACE_VARIANT=$StartupTraceVariant"
    }
    if ($StartupTraceEtwOnly) {
        if (!$StartupTrace) {
            throw 'StartupTraceEtwOnly requires StartupTrace'
        }
        $common += '/DMALI_WDDM_STARTUP_TRACE_ETW_ONLY'
    }
    if ($DisplayProbe) {
        if (!$StartOnce) {
            throw 'DisplayProbe requires StartOnce'
        }
        $common += @('/DMALI_WDDM_DISPLAY_PROBE', '/I', (Join-Path $windrv 'display\include'))
    }
    if ($PostOwnershipProbe) {
        if (!$DisplayProbe -or !$StartupTrace) {
            throw 'PostOwnershipProbe requires DisplayProbe and StartupTrace'
        }
        $common += '/DMALI_WDDM_POST_OWNERSHIP_PROBE'
    }
    if ($DisplayIrqProbe) {
        if (!$PostOwnershipProbe) {
            throw 'DisplayIrqProbe requires PostOwnershipProbe'
        }
        $common += '/DMALI_WDDM_DISPLAY_IRQ_PROBE'
    }
    if ($DirectScanoutProbe) {
        if (!$DisplayIrqProbe) {
            throw 'DirectScanoutProbe requires DisplayIrqProbe'
        }
        $common += '/DMALI_WDDM_DIRECT_SCANOUT_PROBE'
    }
    if ($DirectFlipProbe) {
        if (!$DirectScanoutProbe) {
            throw 'DirectFlipProbe requires DirectScanoutProbe'
        }
        $common += '/DMALI_WDDM_DIRECT_FLIP_PROBE'
    }
    if ($GpuDirectFlipProbe) {
        if (!$DirectFlipProbe) {
            throw 'GpuDirectFlipProbe requires DirectFlipProbe'
        }
        $common += '/DMALI_WDDM_GPU_DIRECT_FLIP_PROBE'
    }
    if ($DirectSegmentProbe) {
        if (!$StartOnce -or !$StartupTrace -or $DisplayProbe -or $DisplayControl) {
            throw 'DirectSegmentProbe requires StartOnce and StartupTrace on the render-only miniport'
        }
        $common += @('/DMALI_WDDM_DIRECT_SEGMENT_PROBE', '/DMALI_WDDM_DIRECT_MEMORY',
            '/I', (Join-Path $windrv 'display\include'))
    }
    if ($DisplayControl) {
        if ($DisplayProbe -or $PowerProbe) {
            throw 'DisplayControl is separate from the one-shot probes'
        }
        $common += @('/DMALI_WDDM_DISPLAY_CONTROL', '/I', (Join-Path $windrv 'display\include'))
    }
    if ($DirectDisplayControl) {
        if (!$DisplayControl -or !$StartOnce -or !$StartupTrace) {
            throw 'DirectDisplayControl requires DisplayControl, StartOnce and StartupTrace'
        }
        $common += @('/DMALI_WDDM_DIRECT_DISPLAY_CONTROL', '/DMALI_WDDM_DIRECT_MEMORY')
    }
    if ($ColdDisplayProbe) {
        if (!$DirectDisplayControl -or !$StartupTraceEtwOnly) {
            throw 'ColdDisplayProbe requires DirectDisplayControl and StartupTraceEtwOnly'
        }
        $common += '/DMALI_WDDM_COLD_DISPLAY_PROBE'
    }
    if ($DisplayPowerClient -or $DisplayPowerProtocolDirectory) {
        if (!$DirectDisplayControl) {
            throw 'DisplayPowerClient requires DirectDisplayControl'
        }
        $common += '/DMALI_WDDM_DISPLAY_POWER_CLIENT'
        if ($DisplayPowerProtocolDirectory) {
            $common += @('/I', $DisplayPowerProtocolDirectory)
        }
    }

    if ($PagingCopy) {
        if (!$DirectSegmentProbe -and !$DirectDisplayControl) {
            throw 'PagingCopy requires the direct memory segment'
        }
        $common += '/DMALI_WDDM_PAGING_COPY'
    }
    if ($PresentResidency) {
        if (!$DirectDisplayControl -or !$StartupTraceEtwOnly) {
            throw 'PresentResidency requires DirectDisplayControl and StartupTraceEtwOnly'
        }
        $common += '/DMALI_WDDM_PRESENT_RESIDENCY'
    }
    if ($ClockLoadProbe) {
        $common += '/DMALI_WDDM_CLOCK_LOAD_PROBE'
    }

    $objs = @()
    $sources = @(
        'src\Driver.c', 'src\Adapter.c', 'src\Memory.c', 'src\Scheduler.c',
        'src\Engine.c', 'src\GpuVa.c', 'src\MtkWddmSoc.c', 'src\Platform.c',
        '..\kmd\src\MaliHw.c', '..\kmd\src\MaliSoc.c'
    )
    if ($Mt6789Dvfs -or $GpuClockContractDirectory) {
        if (!$ClockLoadProbe -or !$DirectDisplayControl) {
            throw 'The MT6789 clock candidate requires ClockLoadProbe and DirectDisplayControl'
        }
        $common += @('/DMALI_WDDM_MT6789_DVFS', '/D_KERNEL_MODE')
        if ($GpuClockContractDirectory) {
            $common += @('/I', $GpuClockContractDirectory)
        }
        $sources += 'src\Mt6789Dvfs.c'
    }
    if ($PagingCopy) {
        $sources += 'src\PagingCopy.c'
    }
    if ($DisplayPowerClient -or $DisplayPowerProtocolDirectory) {
        $sources += 'src\DisplayPower.c'
    }
    if ($DirectDisplayControl -and $StartupTraceEtwOnly) {
        $sources += @('src\PresentCopy.c', 'src\PresentCopyJob.c', '..\display\src\MtkDispCopy.c')
    }
    if ($DisplayProbe) {
        $sources += @(
            '..\display\src\MtkDispPresent.c', '..\display\src\MtkDispPanel.c',
            '..\display\src\MtkDispScanout.c', '..\display\src\MtkDispSoc.c',
            '..\display\src\MtkDispM4u.c', '..\display\src\MtkDispGce.c',
            '..\display\src\MtkDispResources.c'
        )
    }
    if ($DirectSegmentProbe) {
        $sources += @('..\display\src\MtkDispSoc.c', '..\display\src\MtkDispResources.c')
    }
    if ($DisplayControl) {
        $sources += @(
            '..\display\src\MtkDispVidPn.c', '..\display\src\MtkDispPanel.c',
            '..\display\src\MtkDispPresent.c', '..\display\src\MtkDispScanout.c', '..\display\src\MtkDispSoc.c',
            '..\display\src\MtkDispM4u.c', '..\display\src\MtkDispGce.c', '..\display\src\MtkDispResources.c'
        )
    }
    foreach ($src in $sources) {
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
        '/brepro'
    ) + $objs + @(
        $versionResource,
        'ntoskrnl.lib',
        'hal.lib',
        'bufferoverflowfastfailk.lib',
        'libcntpr.lib',
        'wdmsec.lib',
        'displib.lib'
    )

    Write-Host ("LINK  MaliWddm.sys  (ARM64)")
    & $t.Linker @lc
    if ($LASTEXITCODE -ne 0) { throw 'link failed' }

    $size = (Get-Item -LiteralPath $sys).Length
    $fileInfo = [Diagnostics.FileVersionInfo]::GetVersionInfo($sys)
    $linkedVersion = @($fileInfo.FileMajorPart, $fileInfo.FileMinorPart, $fileInfo.FileBuildPart, $fileInfo.FilePrivatePart) -join '.'
    if (!$fileInfo.FileVersion -or $linkedVersion -ne $version.ToString()) {
        throw "Missing or unexpected linked file version: $linkedVersion"
    }
    $sha  = (Get-FileHash -LiteralPath $sys -Algorithm SHA256).Hash
    Write-Host ("MaliWddm.sys: {0} bytes, SHA-256 {1}" -f $size, $sha) -ForegroundColor Green

    $readObj = Join-Path (Split-Path -Parent $t.ClangCl) 'llvm-readobj.exe'
    if (Test-Path -LiteralPath $readObj) {
        Write-Host ("Verifying PE headers and exports...")
        & $readObj --file-headers $sys | Select-String -Pattern 'Machine:|IMAGE_FILE_MACHINE_ARM64'
        & $readObj --coff-exports $sys
    } else {
        Write-Host ("llvm-readobj.exe not found next to clang-cl; PE header check skipped")
    }

    # A driver has no COFF exports; llvm-readobj may return non-zero for that.
    # The link itself already succeeded, so report success explicitly.
    exit 0

} catch {
    Write-Host ("ERROR: {0}" -f $_.Exception.Message) -ForegroundColor Red
    exit 1
} finally {
    Pop-Location
}
