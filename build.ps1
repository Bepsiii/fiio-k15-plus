# Build script for FiiO K15 Spotify Connect (Windows PowerShell)
# Cross-compiles all 4 MIPS32r2 FP64 NaN-2008 C helpers with Zig and patches q2-librespot for Linux 4.4.
#
# Usage:
#   .\build.ps1
#   .\build.ps1 -Q2Zip path\to\q2-librespot-*.zip   # optional: use a local q2-librespot release zip

param(
    [string]$Q2Zip = "",
    [string]$ZigPath = ""
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$Root = $PSScriptRoot
$OutDir = Join-Path $Root "out"
$ThirdParty = Join-Path $Root "third_party"
$ToolsDir = Join-Path $Root "tools"
$DlDir = Join-Path $Root "dl"

New-Item -ItemType Directory -Force $OutDir, $ThirdParty, $DlDir | Out-Null

# 1. Locate or download portable Zig
if (-not $ZigPath) {
    $cmd = Get-Command zig -ErrorAction SilentlyContinue
    if ($cmd) {
        $ZigPath = $cmd.Source
    } else {
        $existing = Get-ChildItem (Join-Path $ToolsDir "zig-unpacked") -Recurse -Filter zig.exe -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($existing) {
            $ZigPath = $existing.FullName
        } else {
            Write-Host "Fetching portable Zig..."
            $idx = Invoke-RestMethod "https://ziglang.org/download/index.json"
            $ver = $idx.PSObject.Properties | Where-Object { $_.Name -ne "master" } | Select-Object -First 1
            $url = $ver.Value."x86_64-windows".tarball
            $zip = Join-Path $DlDir "zig.zip"
            Write-Host "Downloading Zig $($ver.Name) from $url"
            Invoke-WebRequest -Uri $url -OutFile $zip
            Expand-Archive -Path $zip -DestinationPath (Join-Path $ToolsDir "zig-unpacked") -Force
            Remove-Item $zip
            $ZigPath = (Get-ChildItem (Join-Path $ToolsDir "zig-unpacked") -Recurse -Filter zig.exe | Select-Object -First 1).FullName
        }
    }
}
Write-Host "Using Zig: $ZigPath"

# 2. Fetch pinned stb single-header libraries (MIT / Public Domain)
$StbCommit = "21866938dc8288aec83f31bb02e655a0d3847cd7"
foreach ($hdr in @("stb_image.h", "stb_image_write.h", "stb_truetype.h")) {
    $dst = Join-Path $ThirdParty $hdr
    if (-not (Test-Path $dst)) {
        Write-Host "Fetching $hdr (pinned $StbCommit)..."
        Invoke-WebRequest -Uri "https://raw.githubusercontent.com/nothings/stb/$StbCommit/$hdr" -OutFile $dst
    }
}

# 3. Cross-compile all 4 MIPS32r2 FP64 NaN-2008 static binaries
$ZigFlags = @("cc", "-target", "mipsel-linux-musleabihf", "-mcpu=mips32r2+fp64+nan2008+abs2008", "-O2", "-s", "-static", "-Wall", "-Wextra", "-Wno-unused-function", "-I$ThirdParty", "-I$(Join-Path $Root 'src')")
$Targets = @(
    @{ Name = "k15-spotctl";    Src = "src\k15-spotctl.c";    Libs = @() },
    @{ Name = "k15-spotbridge"; Src = "src\k15-spotbridge.c"; Libs = @("-lm") },
    @{ Name = "k15-vumeter";    Src = "src\k15-vumeter.c";    Libs = @("-lm") },
    @{ Name = "k15-spec";       Src = "src\k15-spec.c";       Libs = @("-lm") }
)

foreach ($t in $Targets) {
    $outBin = Join-Path $OutDir $t.Name
    $srcPath = Join-Path $Root $t.Src
    Write-Host "Building $($t.Name)..."
    & $ZigPath @ZigFlags -o $outBin $srcPath @($t.Libs)
    if ($LASTEXITCODE -ne 0) { throw "Failed building $($t.Name)" }
}

# 4. Download & patch DiamondBond/q2-librespot for Linux 4.4
if (-not $Q2Zip) {
    $Q2Zip = Join-Path $DlDir "q2-librespot-latest.zip"
    if (-not (Test-Path $Q2Zip)) {
        Write-Host "Fetching latest DiamondBond/q2-librespot release..."
        $rel = Invoke-RestMethod "https://api.github.com/repos/DiamondBond/q2-librespot/releases/latest"
        $asset = $rel.assets | Where-Object { $_.name -like "*.zip" } | Select-Object -First 1
        if (-not $asset) { throw "Could not find zip asset in latest q2-librespot release" }
        Write-Host "Downloading $($asset.name)..."
        Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $Q2Zip
    }
}

$Q2Extracted = Join-Path $DlDir "q2-extracted"
if (Test-Path $Q2Extracted) { Remove-Item -Recurse -Force $Q2Extracted }
Expand-Archive -Path $Q2Zip -DestinationPath $Q2Extracted -Force

$RawLibrespot = Join-Path $Q2Extracted ".spotify\librespot"
if (-not (Test-Path $RawLibrespot)) {
    $RawLibrespot = Join-Path $Q2Extracted ".librespot\q2-librespot"
}
if (-not (Test-Path $RawLibrespot)) {
    throw "Could not locate librespot binary inside $Q2Zip"
}

Write-Host "Patching librespot __clock_gettime64 for Linux 4.4..."
python (Join-Path $ToolsDir "patch_librespot.py") $RawLibrespot (Join-Path $OutDir "librespot")
if ($LASTEXITCODE -ne 0) { throw "patch_librespot.py failed" }

Write-Host ""
Write-Host "Build complete! Artifacts in $OutDir :"
Get-ChildItem $OutDir | Select-Object Name, Length | Format-Table -AutoSize
