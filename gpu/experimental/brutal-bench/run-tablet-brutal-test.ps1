# SPDX-License-Identifier: MIT
# 1-Click Safe Brutal Direct API Test Runner for ARM Mali-G57 MC2 on Windows 11 ARM64.
#
# Runs completely in user-mode (ZERO global INF replacement, ZERO risk to DWM):
#   Phase 1: ARM64 native brutal suite (Active OS Direct3D + Zero-Risk Experimental Silicon)
#   Phase 2: x64 Prism brutal suite    (Active OS Direct3D + Zero-Risk Experimental Silicon)
#   Phase 3: x86 WoW64 brutal suite    (Active OS Direct3D + Zero-Risk Experimental Silicon)
#   Phase 4: 7-API Smoke Check         (ARM64 + x64 + x86)
# Saves timestamped text + JSON logs into .\results\ for clean A/B comparison.

param(
    [ValidateSet("quick", "normal", "brutal", "torture")]
    [string]$Level = "brutal",
    [ValidateSet("relevant", "all", "swgap", "blitter", "d3d11", "d3d10", "d3d9", "d3d12")]
    [string]$Api = "relevant",
    [ValidateSet("auto", "system", "silicon-exp")]
    [string]$Mode = "auto",
    [string]$MaliCtrlExe = ""
)

$ErrorActionPreference = "Continue"
$Root = $PSScriptRoot
$Stamp = Get-Date -Format "yyyyMMdd-HHmmss"
$ResDir = Join-Path $Root "results\$Stamp"
New-Item -ItemType Directory -Force -Path $ResDir | Out-Null

Write-Host "=============================================================================="
Write-Host " MALI-G57 MC2 DIRECT API BRUTAL TEST KIT  (Mode=$Mode  Api=$Api  Level=$Level)"
Write-Host " Results folder: $ResDir"
Write-Host "=============================================================================="

$MaliCtrl = $null
if ($MaliCtrlExe -and (Test-Path $MaliCtrlExe)) {
    $MaliCtrl = Get-Item $MaliCtrlExe
} else {
    $cmd = Get-Command "mali_ctrl_cli.exe" -ErrorAction SilentlyContinue
    if ($cmd) { $MaliCtrl = Get-Item $cmd.Source }
    elseif (Test-Path (Join-Path $Root "mali_ctrl_cli.exe")) { $MaliCtrl = Get-Item (Join-Path $Root "mali_ctrl_cli.exe") }
}
if ($MaliCtrl) {
    Write-Host "--- Pre-test KMD telemetry ---"
    & $MaliCtrl.FullName status | Tee-Object -FilePath (Join-Path $ResDir "kmd-pre.txt")
}

$Arches = @("arm64", "x64", "x86")
$AnyFail = 0
foreach ($a in $Arches) {
    $dir = Join-Path $Root $a
    $exe = Join-Path $dir "mali_direct_brutal.exe"
    if (-not (Test-Path $exe)) {
        Write-Host "[SKIP] Missing $exe"
        continue
    }
    Write-Host ""
    Write-Host ">>> [$a] Running mali_direct_brutal.exe --mode $Mode --api $Api --level $Level <<<"
    & $exe --mode $Mode --api $Api --level $Level --dll-dir $dir |
        Tee-Object -FilePath (Join-Path $ResDir "brutal-$a.txt")
    if ($LASTEXITCODE -ne 0) { $AnyFail = 1 }

    & $exe --mode $Mode --api $Api --level $Level --dll-dir $dir --json |
        Out-File -FilePath (Join-Path $ResDir "brutal-$a.json") -Encoding utf8

    $smoke = Join-Path $dir "mali_7api_smoke.exe"
    if (Test-Path $smoke) {
        Write-Host ">>> [$a] Running mali_7api_smoke.exe <<<"
        & $smoke | Tee-Object -FilePath (Join-Path $ResDir "smoke-$a.txt")
    }
}

if ($MaliCtrl) {
    Write-Host ""
    Write-Host "--- Post-test KMD telemetry (verify Faults=+0, Resets=+0) ---"
    & $MaliCtrl.FullName status | Tee-Object -FilePath (Join-Path $ResDir "kmd-post.txt")
}

Write-Host ""
if ($AnyFail -eq 0) {
    Write-Host "BRUTAL TEST KIT COMPLETED: ALL EXECUTED SUITES PASSED (logs in $ResDir)" -ForegroundColor Green
} else {
    Write-Host "BRUTAL TEST KIT COMPLETED WITH FAILURES — inspect $ResDir" -ForegroundColor Yellow
}
exit $AnyFail
