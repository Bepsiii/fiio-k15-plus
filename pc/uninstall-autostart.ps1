# Stops k15-pc-sync (Rust or PowerShell) and removes its Windows login scheduled task.
$StartupVbs = Join-Path ([Environment]::GetFolderPath("Startup")) "k15-pc-sync.vbs"
$AppDir     = Join-Path $env:LOCALAPPDATA "FiiO-K15-Sync"
$TaskName   = "FiiO-K15-PC-Sync"

Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false -ErrorAction SilentlyContinue
Stop-Process -Name "k15-pc-sync" -Force -ErrorAction SilentlyContinue

Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object {
    $_.CommandLine -like "*k15-pc-sync.ps1*"
} | ForEach-Object {
    Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue
}

if (Test-Path $StartupVbs) { Remove-Item -Force $StartupVbs }
if (Test-Path $AppDir)     { Remove-Item -Recurse -Force $AppDir }
Write-Host "Stopped k15-pc-sync and removed autostart cleanly."
