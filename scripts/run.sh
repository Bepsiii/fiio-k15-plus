#!/bin/sh
# Standalone Spotify Connect + Native Stock UI Bridge + IR remote + Hz/dB Visualizer runner for FiiO K15
SPOTDIR=/usr/data/spotify
STATE=/tmp/k15-spotify.state
SOCK=/tmp/k15-spotify.sock
LOG=/tmp/k15-spotify.log
BRLOG=/tmp/k15-spotbridge.log
SPECLOG=/tmp/k15-spec.log
PIDFILE=/tmp/k15-spotify.pid
BRPID=/tmp/k15-spotbridge.pid
SPECPID=/tmp/k15-spec.pid

# Stop any prior instance cleanly before touching cache/tmp
"$SPOTDIR/stop.sh" >/dev/null 2>&1

mkdir -p "$SPOTDIR/cache" /tmp/k15-spotify-tmp /tmp/k15-spotify-offline

# Keep credentials.json & volume on /usr/data, but keep offline art/metadata cache in RAM tmpfs
cur_link=$(readlink "$SPOTDIR/cache/offline" 2>/dev/null)
if [ "$cur_link" != "/tmp/k15-spotify-offline" ]; then
    rm -rf "$SPOTDIR/cache/offline"
    ln -s /tmp/k15-spotify-offline "$SPOTDIR/cache/offline" || exit 1
fi
[ -L "$SPOTDIR/cache/offline" ] || exit 1

# Start librespot watchdog loop in a detached session (survives adb shell exit)
setsid /bin/sh -c '
    trap "" HUP
    wait=3
    while :; do
        start=$(date +%s)
        [ "$(date +%Y)" -lt 2025 ] && /etc/init.d/S49ntp restart >/dev/null 2>&1
        rm -rf /tmp/k15-spotify-tmp
        mkdir -p /tmp/k15-spotify-tmp /tmp/k15-spotify-offline
        [ -L "'"$SPOTDIR"'/cache/offline" ] || { rm -rf "'"$SPOTDIR"'/cache/offline"; ln -s /tmp/k15-spotify-offline "'"$SPOTDIR"'/cache/offline"; }
        [ -f "'"$LOG"'" ] && [ "$(wc -c < "'"$LOG"'")" -gt 65536 ] && tail -n 100 "'"$LOG"'" > "'"$LOG"'.tmp" && mv -f "'"$LOG"'.tmp" "'"$LOG"'"
        nice -n -5 "'"$SPOTDIR"'/librespot" \
            -q \
            -n "FiiO K15" \
            -b 320 \
            -f S24_3 \
            -G \
            -C "'"$SPOTDIR"'/cache" \
            -t /tmp/k15-spotify-tmp \
            -B subprocess \
            --device "/bin/sh '"$SPOTDIR"'/aplay-k15.sh" \
            --volume-ctrl log \
            --initial-volume 100 \
            --control-socket "'"$SOCK"'" \
            --status-file "'"$STATE"'" >> "'"$LOG"'" 2>&1
        rc=$?
        echo "$(date "+%F %T") librespot exited rc=$rc" >> "'"$LOG"'"
        if [ $(($(date +%s) - start)) -gt 60 ]; then
            wait=3
        elif [ $wait -lt 30 ]; then
            wait=$((wait * 2))
        fi
        sleep $wait
    done
' </dev/null >/dev/null 2>&1 &
echo $! > "$PIDFILE"

# Start native Stock UI bridge + IR remote daemon
if [ -x "$SPOTDIR/k15-spotbridge" ]; then
    setsid /bin/sh -c '
        trap "" HUP
        wait=2
        while :; do
            start=$(date +%s)
            [ -f "'"$BRLOG"'" ] && [ "$(wc -c < "'"$BRLOG"'")" -gt 65536 ] && tail -n 100 "'"$BRLOG"'" > "'"$BRLOG"'.tmp" && mv -f "'"$BRLOG"'.tmp" "'"$BRLOG"'"
            nice -n 2 "'"$SPOTDIR"'/k15-spotbridge" >> "'"$BRLOG"'" 2>&1
            if [ $(($(date +%s) - start)) -gt 60 ]; then
                wait=2
            elif [ $wait -lt 15 ]; then
                wait=$((wait * 2))
            fi
            sleep $wait
        done
    ' </dev/null >/dev/null 2>&1 &
    echo $! > "$BRPID"
fi

# Start tap-to-open Hz/dB FFT Spectrum Visualizer
if [ -x "$SPOTDIR/k15-spec" ]; then
    setsid /bin/sh -c '
        trap "" HUP
        wait=2
        while :; do
            start=$(date +%s)
            [ -f "'"$SPECLOG"'" ] && [ "$(wc -c < "'"$SPECLOG"'")" -gt 65536 ] && tail -n 100 "'"$SPECLOG"'" > "'"$SPECLOG"'.tmp" && mv -f "'"$SPECLOG"'.tmp" "'"$SPECLOG"'"
            nice -n 10 "'"$SPOTDIR"'/k15-spec" >> "'"$SPECLOG"'" 2>&1
            if [ $(($(date +%s) - start)) -gt 60 ]; then
                wait=2
            elif [ $wait -lt 15 ]; then
                wait=$((wait * 2))
            fi
            sleep $wait
        done
    ' </dev/null >/dev/null 2>&1 &
    echo $! > "$SPECPID"
fi

# Give detached setsid children a moment to enter their new sessions before caller exits
sleep 1
