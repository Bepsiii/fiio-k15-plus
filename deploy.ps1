# Zero-flash deploy & control helper for FiiO K15 Spotify Connect (Windows PowerShell)
# Usage:
#   $env:K15_HOST = "192.168.1.50"
#   .\deploy.ps1 install     # push binaries & scripts to /usr/data/spotify/ and start
#   .\deploy.ps1 start       # start after a K15 reboot
#   .\deploy.ps1 stop        # stop cleanly without removing files
#   .\deploy.ps1 status      # inspect processes, RAM, disk, and recent logs
#   .\deploy.ps1 uninstall   # stop and delete /usr/data/spotify/ (100% back to stock)

param(
    [Parameter(Mandatory = $true)]
    [ValidateSet("install", "start", "stop", "status", "uninstall")]
    [string]$Action,
    [string]$K15Host = $env:K15_HOST
)

$ErrorActionPreference = "Stop"
if (-not $K15Host) { throw "Set `$env:K15_HOST to your K15 IP address or pass -K15Host <ip>" }

$Root = $PSScriptRoot
$VenvPy = Join-Path $Root ".venv\Scripts\python.exe"
$Adb = Join-Path $Root "tools\k15adb.py"

if (-not (Test-Path $VenvPy)) {
    Write-Host "Creating isolated Python venv and installing adb-shell..."
    python -m venv (Join-Path $Root ".venv")
    & (Join-Path $Root ".venv\Scripts\pip.exe") install -r (Join-Path $Root "tools\requirements.txt")
}

function Invoke-Adb {
    param([string[]]$ArgsList)
    & $VenvPy $Adb --host $K15Host @ArgsList
    if ($LASTEXITCODE -ne 0) { throw "k15adb failed" }
}

switch ($Action) {
    "install" {
        $OutDir = Join-Path $Root "out"
        foreach ($bin in @("librespot", "k15-spotctl", "k15-spotbridge", "k15-vumeter", "k15-spec")) {
            if (-not (Test-Path (Join-Path $OutDir $bin))) {
                throw "Missing out\$bin — run .\build.ps1 first"
            }
        }
        Write-Host "Stopping any prior instance and preparing /usr/data/spotify..."
        Invoke-Adb @("shell", "/usr/data/spotify/stop.sh 2>/dev/null; mkdir -p /usr/data/spotify/cache && echo ok")

        foreach ($bin in @("librespot", "k15-spotctl", "k15-spotbridge", "k15-vumeter", "k15-spec")) {
            Invoke-Adb @("push", (Join-Path $OutDir $bin), "/usr/data/spotify/$bin")
        }
        foreach ($sh in @("aplay-k15.sh", "run.sh", "stop.sh")) {
            Invoke-Adb @("push", (Join-Path $Root "scripts\$sh"), "/usr/data/spotify/$sh")
        }
        Invoke-Adb @("shell", "sed -i 's/\r$//' /usr/data/spotify/*.sh && chmod +x /usr/data/spotify/librespot /usr/data/spotify/k15-* /usr/data/spotify/*.sh && setsid /usr/data/spotify/run.sh </dev/null >/dev/null 2>&1 & sleep 3; ps | grep -E 'librespot|k15-spot|k15-spec'")
        Write-Host "`nInstalled and running! Cast to 'FiiO K15' from Spotify (start with low volume)."
    }
    "start" {
        Invoke-Adb @("shell", "setsid /usr/data/spotify/run.sh </dev/null >/dev/null 2>&1 & sleep 3; ps | grep -E 'librespot|k15-spot|k15-spec'")
    }
    "stop" {
        Invoke-Adb @("shell", "/usr/data/spotify/stop.sh 2>/dev/null; echo stopped")
    }
    "status" {
        Invoke-Adb @("shell", "ps | grep -E 'librespot|k15-spot|k15-spec|k15-vumeter|aplay'; echo ---MEM---; free -m; df -h /usr/data; echo ---STATE---; cat /tmp/k15-spotify.state 2>/dev/null; echo ---LOG---; tail -n 10 /tmp/k15-spotify.log 2>/dev/null; echo ---DONE---")
    }
    "uninstall" {
        Invoke-Adb @("shell", "/usr/data/spotify/stop.sh 2>/dev/null; rm -rf /usr/data/spotify /tmp/k15-spotify* /tmp/k15-spotbridge* /tmp/k15-spec* /dev/shm/k15-fft.bin; echo 'Uninstalled cleanly (100% stock)'")
    }
}
