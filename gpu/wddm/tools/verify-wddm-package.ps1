<#
  verify-wddm-package.ps1 - Offline sanity check for the staged WDDM package.
  Run from anywhere; no tablet/bridge access.
#>
[CmdletBinding()]
param(
    [string]$OutDir = 'D:\PORT\iOS 27\MT6789__WINDRIVER\out\put-wddm',
    [string]$SrcDir = 'D:\PORT\iOS 27\MT6789__WINDRIVER\windrv\wddm\src',
    [string]$Inf    = 'D:\PORT\iOS 27\MT6789__WINDRIVER\windrv\wddm\MaliWddm.inf'
)

$ErrorActionPreference = 'Stop'
$fail = 0

function Check($name, [bool]$ok, [string]$detail) {
    if ($ok) { Write-Host ("PASS  {0}: {1}" -f $name, $detail) }
    else { Write-Host ("FAIL  {0}: {1}" -f $name, $detail) -ForegroundColor Red; $script:fail++ }
}

$sys = Join-Path $OutDir 'MALIWDDM.SYS'
$dll = Join-Path $OutDir 'MALIWDDMUMD.DLL'
$infOut = Join-Path $OutDir 'MALIWDDM.INF'
$sums = Join-Path $OutDir 'SHA256SUMS.TXT'

Check 'SYS exists' (Test-Path -LiteralPath $sys) $sys
Check 'UMD exists' (Test-Path -LiteralPath $dll) $dll
Check 'INF exists' (Test-Path -LiteralPath $infOut) $infOut
Check 'SUMS exists' (Test-Path -LiteralPath $sums) $sums

if (Test-Path -LiteralPath $sums) {
    $checked = 0
    $skipped = 0
    foreach ($line in (Get-Content -LiteralPath $sums)) {
        $m = [regex]::Match($line, '^(\S+)\s+(\d+)\s+([0-9A-Fa-f]{64})$')
        if (-not $m.Success) { continue }

        $name = $m.Groups[1].Value
        $expectedSize = [int64]$m.Groups[2].Value
        $expectedHash = $m.Groups[3].Value.ToUpperInvariant()
        $path = Join-Path $OutDir $name

        if (-not (Test-Path -LiteralPath $path)) {
            $skipped++   # informational entries for other staged packages
            continue
        }

        $item = Get-Item -LiteralPath $path
        $actualHash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToUpperInvariant()
        Check ("SUM {0}" -f $name) (($item.Length -eq $expectedSize) -and ($actualHash -eq $expectedHash)) ("size {0}, sha {1}" -f $item.Length, $actualHash.Substring(0, 12))
        $checked++
    }
    Check 'SUMS entries verified' ($checked -ge 3) ('{0} checked, {1} skipped (other packages)' -f $checked, $skipped)
}

if (Test-Path -LiteralPath $sys) {
    $bytes = [System.IO.File]::ReadAllBytes($sys)
    $peOff = [BitConverter]::ToInt32($bytes, 0x3C)
    $machine = [BitConverter]::ToUInt16($bytes, $peOff + 4)
    Check 'SYS machine ARM64' ($machine -eq 0xAA64) ('0x{0:X4}' -f $machine)
}

if (Test-Path -LiteralPath $dll) {
    $bytes = [System.IO.File]::ReadAllBytes($dll)
    $peOff = [BitConverter]::ToInt32($bytes, 0x3C)
    $machine = [BitConverter]::ToUInt16($bytes, $peOff + 4)
    Check 'UMD machine ARM64' ($machine -eq 0xAA64) ('0x{0:X4}' -f $machine)

    $text = [System.Text.Encoding]::ASCII.GetString($bytes)
    Check 'UMD exports OpenAdapter10_2' ($text.Contains('OpenAdapter10_2')) 'export name present'
    Check 'UMD exports OpenAdapter10' ($text.Contains('OpenAdapter10')) 'export name present'
}

$driverC = Join-Path $SrcDir 'Driver.c'
if (Test-Path -LiteralPath $driverC) {
    $src = Get-Content -LiteralPath $driverC -Raw
    Check 'DxgkDdiAddDevice registered' ($src -match 'DxgkDdiAddDevice\s*=\s*MtkWddmDxgkAddDevice') 'non-NULL'
    Check 'DxgkDdiStartDevice registered' ($src -match 'DxgkDdiStartDevice\s*=\s*MtkWddmDxgkStartDevice') 'non-NULL'
    Check 'DxgkDdiGetNodeMetadata registered' ($src -match 'DxgkDdiGetNodeMetadata\s*=\s*MtkWddmDxgkGetNodeMetadata') 'non-NULL'
    Check 'no mandatory DDI set to NULL' ($src -notmatch 'DxgkDdi\w+\s*=\s*NULL') 'source scan'
}

$adapterC = Join-Path $SrcDir 'Adapter.c'
if (Test-Path -LiteralPath $adapterC) {
    $src = Get-Content -LiteralPath $adapterC -Raw
    Check 'VirtualGpuOnly FALSE' ($src -match 'VirtualGpuOnly\s*=\s*FALSE') 'Task Manager visibility'
    Check 'WDDMVersion 2.9 (driver caps)' ($src -match 'pCaps->WDDMVersion\s*=\s*DXGKDDI_WDDMv2_9') 'no unimplemented 3.x DDIs owed'
    Check 'WDDMVersion 2.9 (device caps)' ($src -match 'pWddmCaps->WDDMVersion\s*=\s*DXGKDDI_WDDMv2_9') 'consistent with UMD'
    Check 'DeviceTypeCaps not discrete' ($src -match 'pTypeCaps->Discrete\s*=\s*0') 'integrated/render-only classification'
    Check 'adapter perf caps present' ($src -match 'DXGKQAITYPE_ADAPTERPERFDATA_CAPS') 'Task Manager clock/bandwidth'
    $schedSafe = ($src -match 'PreemptionAware\s*=\s*FALSE') -and
                 ($src -match 'NoDmaPatching\s*=\s*TRUE') -and
                 ($src -match 'CancelCommandAware\s*=\s*FALSE') -and
                 ($src -match 'LowIrqlPreemptCommand\s*=\s*FALSE') -and
                 ($src -match 'HwQueuePacketCap\s*=\s*0')
    Check 'scheduling caps match registered DDIs' $schedSafe 'no preempt/cancel/patch/hwqueue callback owed'
}

$umdC = Join-Path (Split-Path -Parent $SrcDir) 'umd\MaliWddmUmd.c'
if (Test-Path -LiteralPath $umdC) {
    $src = Get-Content -LiteralPath $umdC -Raw
    Check 'UMD supports WDDM2.9' ($src -match 'D3DWDDM2_9_DDI_SUPPORTED') 'aligned with KMD'
}

if (Test-Path -LiteralPath $Inf) {
    $src = Get-Content -LiteralPath $Inf -Raw
    Check 'INF has UMDDriverName' ($src -match 'UMDDriverName.*maliwddmumd\.dll') 'UMD wired'
    Check 'INF copies UMD' ($src -match 'maliwddmumd\.dll\s*=\s*1') 'SourceDisksFiles'
}

if ($fail -eq 0) {
    Write-Host ''
    Write-Host 'WDDM PACKAGE VERIFICATION: PASS' -ForegroundColor Green
    exit 0
} else {
    Write-Host ''
    Write-Host ("WDDM PACKAGE VERIFICATION: FAIL ({0})" -f $fail) -ForegroundColor Red
    exit 1
}
