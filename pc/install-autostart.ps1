# Installs silent Windows login autostart for k15-pc-sync (native Rust .exe preferred; PowerShell fallback).
# Builds the Rust companion (when Cargo is installed) before replacing any running instance,
# stages the binary into %LOCALAPPDATA%\FiiO-K15-Sync so repo cleans never break autostart,
# and configures automatic Task Scheduler restart-on-failure recovery.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File .\pc\install-autostart.ps1 -K15Host 192.168.1.50
#   powershell -ExecutionPolicy Bypass -File .\pc\install-autostart.ps1 -K15Host 192.168.1.50 -NoLyrics

param(
    [Parameter(Mandatory = $true)]
    [string]$K15Host,
    [switch]$NoLyrics
)

$ErrorActionPreference = "Stop"
$TaskName   = "FiiO-K15-PC-Sync"
$RustDir    = Join-Path $PSScriptRoot "k15-pc-sync"
$RustExe    = Join-Path $RustDir "target\release\k15-pc-sync.exe"
$PsScript   = (Resolve-Path (Join-Path $PSScriptRoot "k15-pc-sync.ps1")).Path
$AppDir     = Join-Path $env:LOCALAPPDATA "FiiO-K15-Sync"
$StagedExe  = Join-Path $AppDir "k15-pc-sync.exe"
$OldStartup = Join-Path ([Environment]::GetFolderPath("Startup")) "k15-pc-sync.vbs"
if (Test-Path $OldStartup) { Remove-Item -Force $OldStartup -ErrorAction SilentlyContinue }

# 1. Build fresh native Rust binary FIRST (while any existing working installation stays alive!)
$HaveCargo = [bool](Get-Command cargo -ErrorAction SilentlyContinue)
if (-not $HaveCargo -and (Test-Path "$env:USERPROFILE\.cargo\bin\cargo.exe")) {
    $env:PATH = "$env:USERPROFILE\.cargo\bin;$env:PATH"
    $HaveCargo = $true
}

if ($HaveCargo) {
    Write-Host "Building native Rust k15-pc-sync.exe (--release --locked)..."
    # Only stop a running process if it is running directly out of target\release (legacy install)
    Get-CimInstance Win32_Process -Filter "Name='k15-pc-sync.exe'" | Where-Object {
        $_.ExecutablePath -and ($_.ExecutablePath -ieq $RustExe)
    } | ForEach-Object {
        Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue
    }
    Push-Location $RustDir
    try {
        cargo build --release --locked
        if ($LASTEXITCODE -ne 0) { throw "cargo build failed" }
    } finally {
        Pop-Location
    }
}

# 2. Stop prior Rust / PowerShell companion instances now that build succeeded
Stop-Process -Name "k15-pc-sync" -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300
Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object {
    $_.CommandLine -like "*k15-pc-sync.ps1*"
} | ForEach-Object {
    Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue
}

New-Item -ItemType Directory -Force $AppDir | Out-Null

$trigger  = New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME
$settings = New-ScheduledTaskSettingsSet `
    -AllowStartIfOnBatteries `
    -DontStopIfGoingOnBatteries `
    -ExecutionTimeLimit ([TimeSpan]::Zero) `
    -MultipleInstances IgnoreNew `
    -RestartCount 3 `
    -RestartInterval (New-TimeSpan -Minutes 1)

if (Test-Path $RustExe) {
    Copy-Item -Force $RustExe $StagedExe
    $RustArgs = "--host $K15Host"
    if ($NoLyrics) { $RustArgs += " --no-lyrics" }
    $action = New-ScheduledTaskAction -Execute $StagedExe -Argument $RustArgs
    Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Settings $settings -Force | Out-Null
    Start-ScheduledTask -TaskName $TaskName
    Write-Host "Installed & started native Rust task: $TaskName"
    Write-Host "Staged binary: $StagedExe $RustArgs (zero console window, ~2.5 MB RAM)"
} else {
    $VbsPath = Join-Path $AppDir "k15-pc-sync.vbs"
    $vbs = "CreateObject(""WScript.Shell"").Run ""powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "" & Chr(34) & ""$PsScript"" & Chr(34) & "" -K15Host $K15Host"", 0, False`r`n"
    [System.IO.File]::WriteAllText($VbsPath, $vbs, (New-Object System.Text.UTF8Encoding $false))
    $action = New-ScheduledTaskAction -Execute "wscript.exe" -Argument "`"$VbsPath`""
    Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Settings $settings -Force | Out-Null
    Start-ScheduledTask -TaskName $TaskName
    Write-Host "Installed & started PowerShell fallback task: $TaskName -> ${K15Host}:15442"
}
