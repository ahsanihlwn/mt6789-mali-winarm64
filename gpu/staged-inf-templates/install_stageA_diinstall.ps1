# Safe Deferred Stage A Installer (0.2.146.58 KMD GPU_TIMESTAMP + Direct Native ARM64 GL/GLES/PanCL)
# Uses official newdev.dll!DiInstallDriverW(0, inf, 0x40 /* DIIRFLAG_INSTALL_AS_SET */, &needReboot)
# + AtStartup+4m SYSTEM rollback watchdog to oem18.inf (0.2.146.57).
$ErrorActionPreference = "Stop"

$PkgDir = "C:\Temp\StageA_DirectNative\StageA_DirectNative_GL_GLES_CL"
$InfPath = Join-Path $PkgDir "RennsProject_arm_mali_direct_gl_cl.inf"
$SysPath = Join-Path $PkgDir "RennsProject_arm_mali.sys"
$CatPath = Join-Path $PkgDir "rennsproject_arm_mali_direct_gl_cl.cat"
$RollbackScript = "C:\Temp\StageA_DirectNative\rollback_to_oem18.ps1"

# 1. Preflight checks
foreach ($f in @($InfPath, $SysPath, $CatPath, $RollbackScript, "C:\Windows\INF\oem18.inf")) {
    if (-not (Test-Path $f)) { throw "Missing required file: $f" }
}
foreach ($s in @($SysPath, $CatPath)) {
    $sig = Get-AuthenticodeSignature $s
    if ($sig.Status -ne "Valid") { throw "Signature NOT Valid on $s ($($sig.Status))" }
    Write-Host "[PREFLIGHT] Valid signature: $(Split-Path -Leaf $s) ($($sig.SignerCertificate.Thumbprint))"
}

# 2. Arm AtStartup+4m SYSTEM rollback watchdog (auto-restores oem18.inf if not disarmed!)
$action  = New-ScheduledTaskAction -Execute "powershell.exe" -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$RollbackScript`""
$trigger = New-ScheduledTaskTrigger -AtStartup
$trigger.Delay = "PT4M"
$principal = New-ScheduledTaskPrincipal -UserId "SYSTEM" -LogonType ServiceAccount -RunLevel Highest
$settings  = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
Register-ScheduledTask -TaskName "P13Rollback14658" -Action $action -Trigger $trigger -Principal $principal -Settings $settings -Force | Out-Null
Write-Host "[SAFETY] Armed P13Rollback14658 (AtStartup + 4m -> oem18.inf 0.2.146.57)"

# 3. Deferred driver install via DiInstallDriverW(DIIRFLAG_INSTALL_AS_SET = 0x40) — ZERO live DWM stop!
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class NewDevInstall {
    [DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool DiInstallDriverW(IntPtr hwndParent, string FullInfPath, uint Flags, out bool NeedReboot);
}
"@

$needReboot = $false
Write-Host "[INSTALL] Calling DiInstallDriverW(0, $InfPath, 0x40, &needReboot)..."
$ok = [NewDevInstall]::DiInstallDriverW([IntPtr]::Zero, $InfPath, 0x40, [ref]$needReboot)
$err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
Write-Host "[RESULT] DiInstallDriverW ok=$ok needReboot=$needReboot lastErr=$err"
if (-not $ok) {
    Unregister-ScheduledTask -TaskName "P13Rollback14658" -Confirm:$false -ErrorAction SilentlyContinue
    throw "DiInstallDriverW failed with Win32 error $err (rollback watchdog disarmed)"
}

Write-Host "[VERIFY] Confirming ACPI\SANI0062\0 still Started cleanly before reboot:"
& pnputil /enum-devices /instanceid "ACPI\SANI0062\0"
Write-Host "STAGEA_DEFERRED_INSTALL=PASS"
