#!/bin/sh
# Cleanly stop Spotify Connect + Stock UI bridge + VU meter + Hz/dB visualizer

# 1. Stop watchdog shells only if PID still belongs to a K15+ watchdog
for pf in /tmp/k15-spotify.pid /tmp/k15-spotbridge.pid /tmp/k15-spec.pid /tmp/k15-spotui.pid; do
    if [ -f "$pf" ]; then
        pid=$(cat "$pf" 2>/dev/null)
        if [ -n "$pid" ] && [ -r "/proc/$pid/cmdline" ]; then
            if tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null | grep -q '/usr/data/spotify/'; then
                kill "$pid" 2>/dev/null
            fi
        fi
        rm -f "$pf"
    fi
done

# 2. Request graceful shutdown for K15+ daemons (lets k15-spec pan /dev/fb0 back to page 0)
for proc in k15-spec k15-spotbridge k15-vumeter k15-spotui librespot; do
    for p in $(pidof "$proc" 2>/dev/null); do
        if [ -r "/proc/$p/cmdline" ] && tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null | grep -q '/usr/data/spotify/'; then
            kill "$p" 2>/dev/null
        fi
    done
done

# 3. Wait up to 3 seconds for confirmed exit, then SIGKILL stragglers
i=0
while [ $i -lt 15 ]; do
    alive=0
    for proc in k15-spec k15-spotbridge k15-vumeter librespot; do
        for p in $(pidof "$proc" 2>/dev/null); do
            if [ -r "/proc/$p/cmdline" ] && tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null | grep -q '/usr/data/spotify/'; then
                alive=1
            fi
        done
    done
    [ "$alive" = "0" ] && break
    sleep 0.2
    i=$((i + 1))
done

if [ "$alive" = "1" ]; then
    for proc in k15-spec k15-spotbridge k15-vumeter librespot; do
        for p in $(pidof "$proc" 2>/dev/null); do
            if [ -r "/proc/$p/cmdline" ] && tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null | grep -q '/usr/data/spotify/'; then
                kill -9 "$p" 2>/dev/null
            fi
        done
    done
    sleep 0.2
fi

rm -rf /tmp/k15-spotify-offline
rm -f /tmp/k15-spotify.sock /tmp/k15-pc-ctl.sock /tmp/k15-spec.on /dev/shm/k15-fft.bin /dev/shm/k15-fft-usb.bin
