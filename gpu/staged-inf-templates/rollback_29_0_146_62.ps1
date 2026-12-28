$ErrorActionPreference = "Continue"
$BaseDir = "C:\Temp\StageA_HLK_29_0_146_62"
$Disarm  = Join-Path $BaseDir "DISARM.flag"
$LogFile = Join-Path $BaseDir "rollback_29_0_146_62.log"
if (Test-Path $Disarm) { exit 0 }
"[$(Get-Date -Format o)] Rollback 29.0.146.62 triggered" | Out-File -Append $LogFile
$enum = (& pnputil /enum-drivers | Out-String)
foreach ($blk in ($enum -split '(?=\r?\nPublished Name\s*:)')) {
    if ($blk -match 'Published Name\s*:\s*(oem\d+\.inf)' -and $blk -match '29\.0\.146\.62') {
        $oem = $Matches[1]
        if ($oem -ne 'oem21.inf') {
            (& pnputil /delete-driver $oem /uninstall /force | Out-String) | Out-File -Append $LogFile
        }
    }
}
& pnputil /scan-devices | Out-Null
Unregister-ScheduledTask -TaskName "P13Rollback14662" -Confirm:$false -ErrorAction SilentlyContinue
Start-Sleep -Seconds 3
& shutdown.exe /r /t 5 /f
