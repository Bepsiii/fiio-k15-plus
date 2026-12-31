#!/usr/bin/env bash
# Build script for FiiO K15 Spotify Connect (Linux / macOS)
# Requires: zig, python3, curl, unzip
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT="$ROOT/out"
TP="$ROOT/third_party"
DL="$ROOT/dl"
Q2_ZIP="${1:-}"

mkdir -p "$OUT" "$TP" "$DL"

command -v zig >/dev/null || { echo "Error: 'zig' not found in PATH (https://ziglang.org/download/)" >&2; exit 1; }
command -v python3 >/dev/null || { echo "Error: 'python3' not found in PATH" >&2; exit 1; }

# 1. Fetch pinned stb single-header libraries (MIT / Public Domain)
STB_COMMIT="21866938dc8288aec83f31bb02e655a0d3847cd7"
for hdr in stb_image.h stb_image_write.h stb_truetype.h; do
    if [ ! -f "$TP/$hdr" ]; then
        echo "Fetching $hdr (pinned $STB_COMMIT)..."
        curl -fsSL "https://raw.githubusercontent.com/nothings/stb/$STB_COMMIT/$hdr" -o "$TP/$hdr"
    fi
done

# 2. Cross-compile all 4 MIPS32r2 FP64 NaN-2008 static binaries
ZIG_FLAGS=(cc -target mipsel-linux-musleabihf -mcpu=mips32r2+fp64+nan2008+abs2008 -O2 -s -static -Wall -Wextra -Wno-unused-function "-I$TP" "-I$ROOT/src")
echo "Building k15-spotctl..."
zig "${ZIG_FLAGS[@]}" -o "$OUT/k15-spotctl"    "$ROOT/src/k15-spotctl.c"
echo "Building k15-spotbridge..."
zig "${ZIG_FLAGS[@]}" -o "$OUT/k15-spotbridge" "$ROOT/src/k15-spotbridge.c" -lm
echo "Building k15-vumeter..."
zig "${ZIG_FLAGS[@]}" -o "$OUT/k15-vumeter"    "$ROOT/src/k15-vumeter.c" -lm
echo "Building k15-spec..."
zig "${ZIG_FLAGS[@]}" -o "$OUT/k15-spec"       "$ROOT/src/k15-spec.c" -lm

# 3. Download & patch DiamondBond/q2-librespot for Linux 4.4
if [ -z "$Q2_ZIP" ]; then
    Q2_ZIP="$DL/q2-librespot-latest.zip"
    if [ ! -f "$Q2_ZIP" ]; then
        echo "Fetching latest DiamondBond/q2-librespot release..."
        URL="$(python3 -c "import json,urllib.request; d=json.loads(urllib.request.urlopen('https://api.github.com/repos/DiamondBond/q2-librespot/releases/latest').read()); print(next(a['browser_download_url'] for a in d['assets'] if a['name'].endswith('.zip')))")"
        curl -fsSL "$URL" -o "$Q2_ZIP"
    fi
fi

rm -rf "$DL/q2-extracted"
unzip -q "$Q2_ZIP" -d "$DL/q2-extracted"

RAW="$DL/q2-extracted/.spotify/librespot"
[ -f "$RAW" ] || RAW="$DL/q2-extracted/.librespot/q2-librespot"
[ -f "$RAW" ] || { echo "Error: could not locate librespot inside $Q2_ZIP" >&2; exit 1; }

echo "Patching librespot __clock_gettime64 for Linux 4.4..."
python3 "$ROOT/tools/patch_librespot.py" "$RAW" "$OUT/librespot"

echo ""
echo "Build complete! Artifacts in $OUT:"
ls -lh "$OUT"
