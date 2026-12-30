#!/usr/bin/env bash
# Zero-flash deploy & control helper for FiiO K15 Spotify Connect (Linux / macOS)
# Usage:
#   K15_HOST=192.168.1.50 ./deploy.sh install|start|stop|status|uninstall
set -euo pipefail

ACTION="${1:-}"
[ -n "$ACTION" ] || { echo "Usage: K15_HOST=<ip> $0 install|start|stop|status|uninstall" >&2; exit 2; }
: "${K15_HOST:?Set K15_HOST to your K15 IP address}"

ROOT="$(cd "$(dirname "$0")" && pwd)"
VENV_PY="$ROOT/.venv/bin/python"
ADB="$ROOT/tools/k15adb.py"

if [ ! -x "$VENV_PY" ]; then
    echo "Creating isolated Python venv and installing adb-shell..."
    python3 -m venv "$ROOT/.venv"
    "$ROOT/.venv/bin/pip" install -r "$ROOT/tools/requirements.txt"
fi

kadb() { "$VENV_PY" "$ADB" --host "$K15_HOST" "$@"; }

case "$ACTION" in
    install)
        for bin in librespot k15-spotctl k15-spotbridge k15-vumeter k15-spec; do
            [ -f "$ROOT/out/$bin" ] || { echo "Missing out/$bin — run ./build.sh first" >&2; exit 1; }
        done
        kadb shell "/usr/data/spotify/stop.sh 2>/dev/null; mkdir -p /usr/data/spotify/cache && echo ok"
        for bin in librespot k15-spotctl k15-spotbridge k15-vumeter k15-spec; do
            kadb push "$ROOT/out/$bin" "/usr/data/spotify/$bin"
        done
        for sh in aplay-k15.sh run.sh stop.sh; do
            kadb push "$ROOT/scripts/$sh" "/usr/data/spotify/$sh"
        done
        kadb shell "chmod +x /usr/data/spotify/librespot /usr/data/spotify/k15-* /usr/data/spotify/*.sh && setsid /usr/data/spotify/run.sh </dev/null >/dev/null 2>&1 & sleep 3; ps | grep -E 'librespot|k15-spot|k15-spec'"
        echo "Installed and running! Cast to 'FiiO K15' from Spotify (start with low volume)."
        ;;
    start)
        kadb shell "setsid /usr/data/spotify/run.sh </dev/null >/dev/null 2>&1 & sleep 3; ps | grep -E 'librespot|k15-spot|k15-spec'"
        ;;
    stop)
        kadb shell "/usr/data/spotify/stop.sh 2>/dev/null; echo stopped"
        ;;
    status)
        kadb shell "ps | grep -E 'librespot|k15-spot|k15-spec|k15-vumeter|aplay'; echo ---MEM---; free -m; df -h /usr/data; echo ---STATE---; cat /tmp/k15-spotify.state 2>/dev/null; echo ---LOG---; tail -n 10 /tmp/k15-spotify.log 2>/dev/null; echo ---DONE---"
        ;;
    uninstall)
        kadb shell "/usr/data/spotify/stop.sh 2>/dev/null; rm -rf /usr/data/spotify /tmp/k15-spotify* /tmp/k15-spotbridge* /tmp/k15-spec* /dev/shm/k15-fft.bin; echo 'Uninstalled cleanly (100% stock)'"
        ;;
    *)
        echo "Unknown action: $ACTION (expected install|start|stop|status|uninstall)" >&2
        exit 2
        ;;
esac
