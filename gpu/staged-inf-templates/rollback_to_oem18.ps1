# Automatic Rollback Watchdog -> restores verified baseline oem18.inf (0.2.146.57)
# Uses DIIRFLAG_INSTALL_AS_SET | DIIRFLAG_FORCE_INF (0x42) so DWM is never hot-stopped.
$ErrorActionPreference = "Stop"

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class NewDevRollback {
    [DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool DiInstallDriverW(IntPtr hwndParent, string FullInfPath, uint Flags, out bool NeedReboot);
}
"@

$oemInf = "C:\Windows\INF\oem18.inf"
$needReboot = $false
$ok = [NewDevRollback]::DiInstallDriverW([IntPtr]::Zero, $oemInf, 0x42, [ref]$needReboot)
$err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
"$(Get-Date -Format o) ROLLBACK oem18.inf ok=$ok needReboot=$needReboot err=$err" | Out-File -Append "C:\Temp\StageA_DirectNative\rollback.log"

# Disarm self so it does not loop
Unregister-ScheduledTask -TaskName "P13Rollback14658" -Confirm:$false -ErrorAction SilentlyContinue
if ($ok) {
    & shutdown.exe /r /t 3 /f
}
