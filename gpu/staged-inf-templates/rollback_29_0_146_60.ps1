# Bulletproof Rollback Watchdog for 29.0.146.60 -> oem21.inf (0.2.146.58)
# Uses pnputil /delete-driver <29.0.146.60 oem> /uninstall /force so Windows PnP
# ACTUALLY downgrades from higher-ranked FeatureScore=D1 back to FeatureScore=FF oem21.inf.
$ErrorActionPreference = "Continue"
$BaseDir   = "C:\Temp\StageA_HLK_29_0_146_60"
$Disarm    = Join-Path $BaseDir "DISARM.flag"
$LogFile   = Join-Path $BaseDir "rollback_29_0_146_60.log"

if (Test-Path $Disarm) {
    "[$(Get-Date -Format o)] DISARM.flag present — exiting cleanly." | Out-File -Append $LogFile
    exit 0
}

"[$(Get-Date -Format o)] Rollback watchdog triggered — removing 29.0.146.60 INF(s)..." | Out-File -Append $LogFile
$enum = (& pnputil /enum-drivers | Out-String)
$blocks = $enum -split '(?=\r?\nPublished Name\s*:)'
foreach ($blk in $blocks) {
    if ($blk -match 'Published Name\s*:\s*(oem\d+\.inf)' -and $blk -match '29\.0\.146\.60') {
        $oem = $Matches[1]
        if ($oem -ne 'oem21.inf') {
            "[$(Get-Date -Format o)] Deleting $oem (/uninstall /force)..." | Out-File -Append $LogFile
            (& pnputil /delete-driver $oem /uninstall /force | Out-String) | Out-File -Append $LogFile
        }
    }
}
(& pnputil /scan-devices | Out-String) | Out-File -Append $LogFile
(& pnputil /enum-devices /instanceid "ACPI\SANI0062\0" | Out-String) | Out-File -Append $LogFile
Unregister-ScheduledTask -TaskName "P13Rollback14660" -Confirm:$false -ErrorAction SilentlyContinue
Start-Sleep -Seconds 3
& shutdown.exe /r /t 5 /f /c "P13001L auto-rollback from 29.0.146.60 to oem21.inf 0.2.146.58"
