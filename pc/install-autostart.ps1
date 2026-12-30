# Installs the silent Windows login autostart for k15-pc-sync.ps1 and launches it immediately.
# Usage:
#   powershell -ExecutionPolicy Bypass -File .\pc\install-autostart.ps1 -K15Host 192.168.1.50

param(
    [Parameter(Mandatory = $true)]
    [string]$K15Host
)

$ErrorActionPreference = "Stop"
$ScriptPath = (Resolve-Path (Join-Path $PSScriptRoot "k15-pc-sync.ps1")).Path
$AppDir     = Join-Path $env:LOCALAPPDATA "FiiO-K15-Sync"
New-Item -ItemType Directory -Force $AppDir | Out-Null
$VbsPath    = Join-Path $AppDir "k15-pc-sync.vbs"
$OldStartup = Join-Path ([Environment]::GetFolderPath("Startup")) "k15-pc-sync.vbs"
if (Test-Path $OldStartup) { Remove-Item -Force $OldStartup -ErrorAction SilentlyContinue }

# Stop any prior instance cleanly
Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object {
    $_.CommandLine -like "*k15-pc-sync.ps1*"
} | ForEach-Object {
    Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue
}

# Create a 100% silent VBScript wrapper (zero console flash on Windows login)
$vbs = "CreateObject(""WScript.Shell"").Run ""powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "" & Chr(34) & ""$ScriptPath"" & Chr(34) & "" -K15Host $K15Host"", 0, False`r`n"
[System.IO.File]::WriteAllText($VbsPath, $vbs, (New-Object System.Text.UTF8Encoding $false))

# Register per-user Scheduled Task (starts silently via Task Scheduler, survives terminal exit & runs on logon)
$TaskName = "FiiO-K15-PC-Sync"
$action   = New-ScheduledTaskAction -Execute "wscript.exe" -Argument "`"$VbsPath`""
$trigger  = New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew
try {
    Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Settings $settings -Force | Out-Null
    Start-ScheduledTask -TaskName $TaskName
    Write-Host "Installed & started silent scheduled task: $TaskName"
} catch {
    # Fallback if Task Scheduler is restricted: launch directly via wscript
    Start-Process -FilePath "wscript.exe" -ArgumentList "`"$VbsPath`"" -WindowStyle Hidden
    Write-Host "Installed silent startup launcher: $VbsPath"
}
Write-Host "Running silently in the background -> ${K15Host}:15442"
