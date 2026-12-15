<#
  build-and-stage.ps1 - Rebuild SYS + UMD, refresh out\put-wddm, verify package.
  Offline only; no tablet/bridge/hardware access.
#>
[CmdletBinding()]
param(
    [string]$WddmRoot = 'D:\PORT\iOS 27\MT6789__WINDRIVER\windrv\wddm',
    [string]$OutDir   = 'D:\PORT\iOS 27\MT6789__WINDRIVER\out\put-wddm'
)

$ErrorActionPreference = 'Stop'

function Invoke-BuildScript([string]$script) {
    Write-Host ("=== {0} ===" -f (Split-Path -Leaf $script))
    & powershell -NoProfile -ExecutionPolicy Bypass -File $script
    if ($LASTEXITCODE -ne 0) { throw ("failed: {0}" -f $script) }
}

Invoke-BuildScript (Join-Path $WddmRoot 'tools\build-wddm.ps1')
Invoke-BuildScript (Join-Path $WddmRoot 'umd\build-umd.ps1')

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$map = @(
    @{ Src = (Join-Path $WddmRoot 'build\MaliWddm.sys');       Dst = 'MALIWDDM.SYS' },
    @{ Src = (Join-Path $WddmRoot 'umd\build\MaliWddmUmd.dll'); Dst = 'MALIWDDMUMD.DLL' },
    @{ Src = (Join-Path $WddmRoot 'MaliWddm.inf');             Dst = 'MALIWDDM.INF' }
)

$newEntries = @()
foreach ($item in $map) {
    Copy-Item -LiteralPath $item.Src -Destination (Join-Path $OutDir $item.Dst) -Force
    $fi = Get-Item -LiteralPath (Join-Path $OutDir $item.Dst)
    $hash = (Get-FileHash -LiteralPath $fi.FullName -Algorithm SHA256).Hash
    $newEntries += ('{0,-16} {1,8}  {2}' -f $item.Dst, $fi.Length, $hash)
}

$sumsPath = Join-Path $OutDir 'SHA256SUMS.TXT'
$oldLines = @()
if (Test-Path -LiteralPath $sumsPath) {
    $oldLines = Get-Content -LiteralPath $sumsPath |
        Where-Object { $_ -notmatch '^(MALIWDDM\.SYS|MALIWDDMUMD\.DLL|MALIWDDM\.INF)\s' }
}
Set-Content -LiteralPath $sumsPath -Value ($newEntries + $oldLines)

Write-Host ''
Write-Host '=== refresh SHA256SUMS.TXT ==='
$newEntries | ForEach-Object { Write-Host $_ }

Invoke-BuildScript (Join-Path $WddmRoot 'tools\verify-wddm-package.ps1')
Write-Host ''
Write-Host 'BUILD + STAGE + VERIFY: PASS' -ForegroundColor Green
