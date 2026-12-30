# Installs silent Windows login autostart for k15-pc-sync (native Rust .exe preferred; PowerShell fallback).
# Usage:
#   powershell -ExecutionPolicy Bypass -File .\pc\install-autostart.ps1 -K15Host 192.168.1.50

param(
    [Parameter(Mandatory = $true)]
    [string]$K15Host
)

$ErrorActionPreference = "Stop"
$TaskName   = "FiiO-K15-PC-Sync"
$RustDir    = Join-Path $PSScriptRoot "k15-pc-sync"
$RustExe    = Join-Path $RustDir "target\release\k15-pc-sync.exe"
$PsScript   = (Resolve-Path (Join-Path $PSScriptRoot "k15-pc-sync.ps1")).Path
$AppDir     = Join-Path $env:LOCALAPPDATA "FiiO-K15-Sync"
$OldStartup = Join-Path ([Environment]::GetFolderPath("Startup")) "k15-pc-sync.vbs"
if (Test-Path $OldStartup) { Remove-Item -Force $OldStartup -ErrorAction SilentlyContinue }

# Stop any prior Rust or PowerShell instances cleanly
Stop-Process -Name "k15-pc-sync" -Force -ErrorAction SilentlyContinue
Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object {
    $_.CommandLine -like "*k15-pc-sync.ps1*"
} | ForEach-Object {
    Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue
}

# Build native Rust binary if Cargo is available and .exe is missing
if (-not (Test-Path $RustExe) -and (Get-Command cargo -ErrorAction SilentlyContinue)) {
    Write-Host "Building native Rust k15-pc-sync.exe..."
    Push-Location $RustDir
    try {
        cargo build --release
        if ($LASTEXITCODE -ne 0) { throw "cargo build failed" }
    } finally {
        Pop-Location
    }
}

$trigger  = New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew

if (Test-Path $RustExe) {
    $exePath = (Resolve-Path $RustExe).Path
    $action  = New-ScheduledTaskAction -Execute $exePath -Argument "--host $K15Host"
    Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Settings $settings -Force | Out-Null
    Start-ScheduledTask -TaskName $TaskName
    Write-Host "Installed & started native Rust task: $TaskName"
    Write-Host "Binary: $exePath --host $K15Host (zero console window, ~5 MB RAM)"
} else {
    New-Item -ItemType Directory -Force $AppDir | Out-Null
    $VbsPath = Join-Path $AppDir "k15-pc-sync.vbs"
    $vbs = "CreateObject(""WScript.Shell"").Run ""powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "" & Chr(34) & ""$PsScript"" & Chr(34) & "" -K15Host $K15Host"", 0, False`r`n"
    [System.IO.File]::WriteAllText($VbsPath, $vbs, (New-Object System.Text.UTF8Encoding $false))
    $action = New-ScheduledTaskAction -Execute "wscript.exe" -Argument "`"$VbsPath`""
    Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Settings $settings -Force | Out-Null
    Start-ScheduledTask -TaskName $TaskName
    Write-Host "Installed & started PowerShell fallback task: $TaskName -> ${K15Host}:15442"
}
