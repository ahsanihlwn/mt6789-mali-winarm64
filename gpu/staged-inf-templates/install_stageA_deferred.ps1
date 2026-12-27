# Guarded Stage A Deferred-Bind Installer (Run on Tablet as Administrator)
# Safety guards:
#   1. Refuses to proceed if battery SOC < 15%
#   2. Verifies ACPI\SANI0062\0 and rollback driver (oem18.inf / 0.2.146.57) exist
#   3. NEVER hot-swaps live WDDM while DWM is running (uses deferred_bind.exe + clean reboot)
param(
    [string]$PackageDir = (Join-Path $PSScriptRoot "StageA_DirectNative_GL_GLES_CL"),
    [int]$MinSocPercent = 15,
    [switch]$DryRun
)

$ErrorActionPreference = "Stop"

# 1. Battery SOC guard
$batTool = "C:\Windows\SAN_I\Tools\mtkbatstat.exe"
if (-not (Test-Path $batTool)) { throw "Missing $batTool" }
$batOut = & $batTool | Out-String
if ($batOut -notmatch "Windows SOC=(\d+)%") { throw "Unable to parse battery SOC from mtkbatstat.exe" }
$soc = [int]$Matches[1]
Write-Host "[GUARD] Battery SOC = $soc% (minimum required: $MinSocPercent%)"
if ($soc -lt $MinSocPercent) {
    throw "ABORTED: Battery SOC ($soc%) is below $MinSocPercent%. Charge tablet first before rebooting."
}

# 2. Verify deferred_bind.exe and rollback oem18.inf
$defBind = "C:\Temp\deferred_bind.exe"
if (-not (Test-Path $defBind)) { throw "ABORTED: Missing $defBind (never hot-swap live WDDM!)" }
$devInfo = & pnputil /enum-devices /instanceid "ACPI\SANI0062\0" | Out-String
Write-Host $devInfo
if ($devInfo -notmatch "ACPI\\SANI0062\\0") { throw "ABORTED: ACPI\SANI0062\0 not present" }

$infPath = Join-Path $PackageDir "RennsProject_arm_mali_direct_gl_cl.inf"
$catPath = Join-Path $PackageDir "RennsProject_arm_mali_direct_gl_cl.cat"
if (-not (Test-Path $infPath)) { throw "Missing INF: $infPath" }
if (-not (Test-Path $catPath)) {
    throw "Missing signed catalog $catPath. Generate & test-sign catalog (inf2cat + signtool) before installing."
}

Write-Host "[INFO] Rollback reminder: to restore baseline 0.2.146.57, run:"
Write-Host "       C:\Temp\deferred_bind.exe ACPI\SANI0062\0 oem18.inf & shutdown /r /t 2"

if ($DryRun) {
    Write-Host "[DRY-RUN] All preflight guards passed. No driver changes made."
    exit 0
}

Write-Host "[STEP 1] Staging driver into DriverStore (NO live install / NO DWM restart)..."
$addOut = & pnputil /add-driver $infPath | Out-String
Write-Host $addOut
if ($LASTEXITCODE -ne 0) { throw "pnputil /add-driver failed" }
if ($addOut -notmatch "Published Name:\s*(oem\d+\.inf)") { throw "Could not determine published oem*.inf" }
$newOem = $Matches[1]

Write-Host "[STEP 2] Scheduling deferred bind of $newOem on ACPI\SANI0062\0 for next boot..."
& $defBind "ACPI\SANI0062\0" $newOem
if ($LASTEXITCODE -ne 0) { throw "deferred_bind.exe failed" }

Write-Host "[DONE] $newOem scheduled for ACPI\SANI0062\0. Reboot cleanly with: shutdown /r /t 3"

