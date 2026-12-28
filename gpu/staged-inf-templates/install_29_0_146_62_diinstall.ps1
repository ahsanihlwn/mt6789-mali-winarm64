$ErrorActionPreference = "Stop"
$BaseDir        = "C:\Temp\StageA_HLK_29_0_146_62"
$PkgDir         = Join-Path $BaseDir "pkg"
$InfPath        = Join-Path $PkgDir "RennsProject_arm_mali_direct_gl_cl.inf"
$SysPath        = Join-Path $PkgDir "RennsProject_arm_mali.sys"
$CatPath        = Join-Path $PkgDir "rennsproject_arm_mali_direct_gl_cl.cat"
$RollbackScript = Join-Path $BaseDir "rollback_29_0_146_62.ps1"
$DisarmFlag     = Join-Path $BaseDir "DISARM.flag"

if (Test-Path $DisarmFlag) { Remove-Item -Force $DisarmFlag }
$bat = Get-CimInstance Win32_Battery
$bs  = Get-CimInstance -Namespace root/wmi -ClassName BatteryStatus -EA 0 | Select-Object -First 1
Write-Host "[PREFLIGHT] Battery=$($bat.EstimatedChargeRemaining)% St=$($bat.BatteryStatus) V=$($bs.Voltage)mV"
if ($bs.Voltage -gt 0 -and $bs.Voltage -lt 3520) { throw "Voltage too low: $($bs.Voltage)mV" }

foreach ($s in @($SysPath, $CatPath, (Join-Path $PkgDir "RennsProject_arm_mali_umd.dll"), (Join-Path $PkgDir "RennsProject_arm_mali_umd_x64.dll"), (Join-Path $PkgDir "RennsProject_arm_mali_umd_wow.dll"))) {
    $sig = Get-AuthenticodeSignature $s
    if ($sig.Status -ne "Valid") { throw "Signature NOT Valid on $s ($($sig.Status))" }
}

# Clean up any old rollback tasks and env workarounds
Unregister-ScheduledTask -TaskName "P13Rollback14661" -Confirm:$false -EA 0
Unregister-ScheduledTask -TaskName "P13Rollback14660" -Confirm:$false -EA 0
[Environment]::SetEnvironmentVariable('PANFROST_EXP_GL46', $null, 'Machine')

$action    = New-ScheduledTaskAction -Execute "powershell.exe" -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$RollbackScript`""
$trigger   = New-ScheduledTaskTrigger -AtStartup
$trigger.Delay = "PT4M"
$principal = New-ScheduledTaskPrincipal -UserId "SYSTEM" -LogonType ServiceAccount -RunLevel Highest
$settings  = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
Register-ScheduledTask -TaskName "P13Rollback14662" -Action $action -Trigger $trigger -Principal $principal -Settings $settings -Force | Out-Null

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class NewDevInstall62 {
    [DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool DiInstallDriverW(IntPtr hwndParent, string FullInfPath, uint Flags, out bool NeedReboot);
}
"@
$needReboot = $false
$ok  = [NewDevInstall62]::DiInstallDriverW([IntPtr]::Zero, $InfPath, 0x40, [ref]$needReboot)
$err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
Write-Host "[RESULT] DiInstallDriverW ok=$ok needReboot=$needReboot lastErr=$err"
if (-not $ok) {
    Unregister-ScheduledTask -TaskName "P13Rollback14662" -Confirm:$false -EA 0
    throw "DiInstallDriverW failed err=$err"
}
Write-Host "STAGEA_29_0_146_62_DEFERRED_INSTALL=PASS"
