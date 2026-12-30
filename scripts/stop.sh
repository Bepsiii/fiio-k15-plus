#!/bin/sh
# Cleanly stop Spotify Connect + Stock UI bridge + VU meter + Hz/dB visualizer
for pf in /tmp/k15-spotify.pid /tmp/k15-spotbridge.pid /tmp/k15-spec.pid /tmp/k15-spotui.pid; do
    if [ -f "$pf" ]; then
        kill "$(cat "$pf" 2>/dev/null)" 2>/dev/null
        rm -f "$pf"
    fi
done
killall k15-spec 2>/dev/null
killall k15-spotbridge 2>/dev/null
killall k15-vumeter 2>/dev/null
killall k15-spotui 2>/dev/null
killall librespot 2>/dev/null
sleep 1
rm -rf /tmp/k15-spotify-offline
rm -f /tmp/k15-spotify.sock /tmp/k15-spec.on /dev/shm/k15-fft.bin
