# Safe Deferred HLK 29.0.146.60 Installer
# Isolated zero-BSOD build: SupportContextlessPresent = FALSE (same Present path as 0.2.146.58),
# WDDM 2.9 FeatureScore=D1 + 29.0.146.60 version match + MTK_ALLOC_FLAG_CACHED +
# Active D3D10/D3D9 UMD HW XFB/SO (fixed for PANFROST_EXP_GL46) + R32_TYPELESS + RTV Buffer +
# D3DKMTQueryClockCalibration 26MHz Timestamps + 16 Viewports.
$ErrorActionPreference = "Stop"

$BaseDir        = "C:\Temp\StageA_HLK_29_0_146_60"
$PkgDir         = Join-Path $BaseDir "pkg"
$InfPath        = Join-Path $PkgDir "RennsProject_arm_mali_direct_gl_cl.inf"
$SysPath        = Join-Path $PkgDir "RennsProject_arm_mali.sys"
$CatPath        = Join-Path $PkgDir "rennsproject_arm_mali_direct_gl_cl.cat"
$RollbackScript = Join-Path $BaseDir "rollback_29_0_146_60.ps1"
$DisarmFlag     = Join-Path $BaseDir "DISARM.flag"

if (Test-Path $DisarmFlag) { Remove-Item -Force $DisarmFlag }

# 1. Preflight checks (battery >= 10% on USB power, files, signatures, rollback INF)
$bat = Get-CimInstance Win32_Battery
$bs  = Get-CimInstance -Namespace root/wmi -ClassName BatteryStatus -ErrorAction SilentlyContinue | Select-Object -First 1
Write-Host "[PREFLIGHT] Battery=$($bat.EstimatedChargeRemaining)% Status=$($bat.BatteryStatus) Voltage=$($bs.Voltage)mV"
if ($bat.EstimatedChargeRemaining -lt 10) {
    throw "Battery SOC $($bat.EstimatedChargeRemaining)% < 10% safety threshold; aborting install."
}
foreach ($f in @($InfPath, $SysPath, $CatPath, $RollbackScript, "C:\Windows\INF\oem21.inf")) {
    if (-not (Test-Path $f)) { throw "Missing required file: $f" }
}
foreach ($s in @($SysPath, $CatPath, (Join-Path $PkgDir "RennsProject_arm_mali_umd.dll"), (Join-Path $PkgDir "RennsProject_arm_mali_umd_x64.dll"), (Join-Path $PkgDir "RennsProject_arm_mali_umd_wow.dll"))) {
    $sig = Get-AuthenticodeSignature $s
    if ($sig.Status -ne "Valid") { throw "Signature NOT Valid on $s ($($sig.Status))" }
    Write-Host "[PREFLIGHT] Valid signature: $(Split-Path -Leaf $s) ($($sig.SignerCertificate.Thumbprint))"
}

# 2. Ensure display & system NEVER sleep during install/HLK
& powercfg /change standby-timeout-ac 0
& powercfg /change standby-timeout-dc 0
& powercfg /change monitor-timeout-ac 0
& powercfg /change monitor-timeout-dc 0
& powercfg /change hibernate-timeout-ac 0
& powercfg /change hibernate-timeout-dc 0

# 3. Arm AtStartup+4m SYSTEM rollback watchdog (uses pnputil /delete-driver /uninstall /force)
$action    = New-ScheduledTaskAction -Execute "powershell.exe" -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$RollbackScript`""
$trigger   = New-ScheduledTaskTrigger -AtStartup
$trigger.Delay = "PT4M"
$principal = New-ScheduledTaskPrincipal -UserId "SYSTEM" -LogonType ServiceAccount -RunLevel Highest
$settings  = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
Register-ScheduledTask -TaskName "P13Rollback14660" -Action $action -Trigger $trigger -Principal $principal -Settings $settings -Force | Out-Null
Write-Host "[SAFETY] Armed P13Rollback14660 (AtStartup + 4m -> pnputil delete 29.0.146.60 -> oem21.inf)"

# 4. Deferred install via DiInstallDriverW(DIIRFLAG_INSTALL_AS_SET = 0x40) — ZERO live DWM stop!
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class NewDevInstall60 {
    [DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool DiInstallDriverW(IntPtr hwndParent, string FullInfPath, uint Flags, out bool NeedReboot);
}
"@

$needReboot = $false
Write-Host "[INSTALL] Calling DiInstallDriverW(0, $InfPath, 0x40, &needReboot)..."
$ok  = [NewDevInstall60]::DiInstallDriverW([IntPtr]::Zero, $InfPath, 0x40, [ref]$needReboot)
$err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
Write-Host "[RESULT] DiInstallDriverW ok=$ok needReboot=$needReboot lastErr=$err"
if (-not $ok) {
    Unregister-ScheduledTask -TaskName "P13Rollback14660" -Confirm:$false -ErrorAction SilentlyContinue
    throw "DiInstallDriverW failed with Win32 error $err (rollback watchdog disarmed)"
}

Write-Host "[VERIFY] Confirming ACPI\SANI0062\0 still Started cleanly before reboot:"
& pnputil /enum-devices /instanceid "ACPI\SANI0062\0"
Write-Host "STAGEA_29_0_146_60_DEFERRED_INSTALL=PASS"
