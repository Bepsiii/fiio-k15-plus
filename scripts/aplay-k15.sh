#!/bin/sh
# Audio sink for librespot on FiiO K15 (/usr/data/spotify/aplay-k15.sh)
# 1. Auto-switch input to Streaming (7) if not already on Streaming (7) or Local Play (8).
# 2. If another stock player holds hw:0,4, bounce 7 <-> 8 so mq_player closes it.
# 3. Raise and maintain GPIO PC28 (SoC -> DAC enable) while aplay runs.
# 4. Stream bit-perfect S24_3LE through k15-vumeter -> aplay to drive native VU meters.

SPOTDIR=/usr/data/spotify
MQSEND=$SPOTDIR/k15-spotctl
VUMETER=$SPOTDIR/k15-vumeter
DB='file:/usr/data/fiio/db/sysconfig.db?immutable=1'
PCM=/proc/asound/card0/pcm4p/sub0/status

cur_input() { sqlite3 "$DB" 'select INPUT_MODE from SYSCONFIG;' 2>/dev/null; }
pcm_busy() { [ -r "$PCM" ] && [ "$(head -n 1 "$PCM" 2>/dev/null)" != "closed" ]; }

if [ -x "$MQSEND" ]; then
    prev=$(cur_input)
    target=
    case "$prev" in
        7|8)
            if pcm_busy; then
                [ "$prev" = "7" ] && target=8 || target=7
            fi
            ;;
        "") ;;
        *) target=7 ;;
    esac

    if [ -n "$target" ]; then
        "$MQSEND" mq "$(printf '0657000C%04X' "$target")" >/dev/null 2>&1
        i=0
        while [ $i -lt 25 ]; do
            [ "$(cur_input)" = "$target" ] && ! pcm_busy && break
            sleep 0.1
            i=$((i + 1))
        done
    fi
fi

# Keep GPIO PC28 high while playback (same PID after exec) is alive
(
    while kill -0 $$ 2>/dev/null; do
        /sbin/devmem 0x10010244 32 0x10000000 >/dev/null 2>&1
        sleep 1
    done
) </dev/null >/dev/null 2>&1 &

/sbin/devmem 0x10010244 32 0x10000000 >/dev/null 2>&1
if [ -x "$VUMETER" ]; then
    exec nice -n -5 "$VUMETER" /usr/bin/aplay -q -D hw:0,4 -f S24_3LE -r 44100 -c 2 -t raw -B 400000 -F 50000 -
else
    exec nice -n -5 /usr/bin/aplay -q -D hw:0,4 -f S24_3LE -r 44100 -c 2 -t raw -B 400000 -F 50000 -
fi
