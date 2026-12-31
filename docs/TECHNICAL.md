# K15+ technical reference

[Home](../README.md) · [Findings and provenance](FINDINGS.md) · [Tests](TESTING.md) · [User guide](GUIDE.md)

This reference follows the **v1.4.1** implementation on FiiO K15 **v159**. Credit for the underlying platform research goes to [aundhe1m’s FiiO K15 DOOM project](https://github.com/aundhe1m/fiio-k15-doom) and its [device notes](https://github.com/aundhe1m/fiio-k15-doom/blob/main/docs/technical/device.md). The [findings record](FINDINGS.md) explains which behaviour we investigated for K15+.

## Runtime architecture

```mermaid
flowchart TD
    S[librespot] -->|Packed PCM| M[k15-vumeter]
    M -->|Same PCM| A[aplay]
    M -->|VU levels| U[FiiO UI]
    S -->|State and artwork| B[k15-spotbridge]
    B -->|Metadata and progress| U
    B -->|Transport| S
    W[Windows companion] <-->|TCP| B
    W -->|UDP spectrum| B
    M -->|Spotify bands| D[k15-spec]
    B -->|USB state and bands| D
    D -->|Touch commands| B
    B -->|Cover colours| L[Knobs and selected lights]
```

USB audio travels separately from the PC to the DAC. The diagram shows the software paths only. [run.sh](../scripts/run.sh) starts three supervised processes. [k15-spotctl](../src/k15-spotctl.c) and [k15-vumeter](../src/k15-vumeter.c) run as needed. [stop.sh](../scripts/stop.sh) stops the supervisors first, checks process ownership by command line, requests a graceful exit and waits up to three seconds before escalating for remaining matching processes.

## Platform and ABI

| Property | Observed or required value |
|---|---|
| SoC | Ingenic X2000, dual-core XBurst2, little-endian MIPS32r2, o32, hard float, FP64, NaN-2008 and ABS-2008 |
| System | Linux 4.4.94 SMP PREEMPT, glibc 2.29, loader `/lib/ld-linux-mipsn8.so.1` |
| Memory | 128 MB installed, approximately 117 MB usable. Available memory changes with workload. |
| Filesystems | Read-only SquashFS root, writable UBIFS under `/usr/data`, RAM-backed `/tmp` and `/dev/shm` |
| System configuration | `/usr/data/fiio/db/sysconfig.db` opened with `immutable=1` for `SYSCONFIG.INPUT_MODE` and `RGB_LEVEL` |
| Inputs used | USB DAC 1, Streaming 7, Local Play 8 |
| Display | `/dev/fb0`, portrait 240 × 1020, virtual height 3060, 32-bit BGRX |
| Font and theme | Read-only mapping of `/usr/project/config/fonts/SourceHanSans-Regular.ttc` and theme index 0–6 from `/usr/data/fiio/theme` |
| Audio | ALSA `hw:0,4`, stereo packed `S24_3LE`, 44,100 Hz for the Connect subprocess |

The four helpers are statically linked against musl. The downloaded player uses the stock dynamic loader. A legacy-NaN toolchain can produce a MIPS executable that the device rejects. CI checks ELF class, endianness, static linkage, o32, MIPS32r2 and NaN-2008. The CPU selection also specifies FP64 and ABS-2008.

```sh
zig cc -target mipsel-linux-musleabihf -mcpu=mips32r2+fp64+nan2008+abs2008 \
  -O2 -s -static -Wall -Wextra -Wno-unused-function -Ithird_party -Isrc \
  -o out/k15-spec src/k15-spec.c -lm
```

## Clock compatibility

[DiamondBond/q2-librespot](https://github.com/DiamondBond/q2-librespot) targets a newer kernel on a compatible processor. Its `__clock_gettime64` shim invokes MIPS o32 syscall 4403. Linux 4.4.94 returns `ENOSYS`. [The host patcher](../tools/patch_librespot.py) requires one matching syscall signature and checks the surrounding PIC prologue and function tail. It replaces the 84-byte slot with a 14-instruction shim plus padding. If the checks fail, stop and review the upstream binary.

The replacement invokes syscall 4263, widens the 32-bit seconds field with sign extension and moves nanoseconds into the expected 64-bit layout. This retains the signed 32-bit time limit in January 2038. The patch affects only the player copy under `out/`.

```mips
addiu $v0, $zero, 4263   # __NR_clock_gettime (MIPS o32)
syscall                  # fills 32-bit {tv_sec, tv_nsec} at 0($a1), 4($a1)
bnez  $a3, err           # kernel sets $a3 != 0 on error
nop
lw    $t0, 4($a1)        # t0 = 32-bit tv_nsec
lw    $t1, 0($a1)        # t1 = 32-bit tv_sec
sra   $t1, $t1, 31       # sign-extend tv_sec into upper 32 bits
sw    $t1, 4($a1)        # tv_sec high 32 bits
sw    $t0, 8($a1)        # tv_nsec low 32 bits
sw    $zero, 12($a1)     # tv_nsec high 32 bits
jr    $ra
addiu $v0, $zero, 0      # return 0
err:
jr    $ra
addiu $v0, $zero, -1     # return -1
```

## Stock player and UI

The stock queues carry ASCII messages. A four-character command and four uppercase hexadecimal digits encoding total byte length form the first eight bytes. Some commands have another four-character field. K15+ opens queues for non-blocking writes. A third consumer reading these queues would take messages intended for FiiO.

[aplay-k15.sh](../scripts/aplay-k15.sh) checks input and `/proc/asound/card0/pcm4p/sub0/status`. On a known input outside 7 or 8 it requests Streaming. When a paused player holds the PCM in 7 or 8, it requests the other compatible input. The `/player` requests are `0657000C0007` and `0657000C0008` respectively. It polls for release for up to 25 intervals of 100 ms. The sink script maintains PC28 while playback is alive. The existing v159 route uses register `0x10010244` and mask `0x10000000`. This is a hardware-specific detail of the script.

### Messages to `/ui`

| Command | Framing | Purpose |
|---|---|---|
| **`a202`** | `a202<len:4X><json>` | Updates track title, artist, album, duration (ms), sample rate/bit depth (`44100` / `24`), and play state (`0` = playing / pause icon, `1` = paused / play icon, `2` = stopped). Uses `"work_mode":"ROON"` so `mq_ui` accepts the payload on `Streaming` mode and enables Prev/Play/Next/Seek. |
| **`a103`** | `a1030010<pos_ms:08X>` | Updates elapsed playback time and progress slider position (in **milliseconds**). |
| **`aa05`** | `aa05000C0001` / `aa05000C0000` | Tells `mq_ui` to reload (or clear) album cover art from `/usr/data/fiio/cover.jpg`. |
| **`a644`** | `a644<len:4X>0000{"left_db":<int>,"right_db":<int>}` | Drives FiiO's native dual analog VU needles (`-100` = rest/silence, `-60..0` = dBFS). |

The `song` field in `a202` is an escaped JSON string inside the outer JSON object. [k15-spotbridge](../src/k15-spotbridge.c) checks formatted lengths, debounces rapid changes and separates metadata and cover delivery. Typical delays are 300 ms for new metadata and 450 ms for artwork. A stop has a 1.5 second grace period. Delays can extend while waiting for artwork or queue availability.

The Spotify source is `/tmp/k15-spotify.state.jpg`. The bridge bounds the file at 2 MiB and checks dimensions up to 2048 × 2048 before decoding. It resizes to 240 × 240, encodes a baseline JPEG in `/usr/data/spotify/cover.jpg.tmp` and renames it over `/usr/data/fiio/cover.jpg` before notifying the stock UI. Baseline encoding avoids the progressive JPEG failure observed on v159. The destination inode and modification time participate in duplicate suppression.

### Events read from FiiO logs

The bridge and renderer watch `/usr/data/fiio/log/fiio_ui.log`.

| Log Pattern | Meaning | Action Taken |
|---|---|---|
| `[UI SEND]: 0201000C0000` | Stock touchscreen Play/Pause | Send `'p'` to `/tmp/k15-spotify.sock` |
| `[UI SEND]: 0201000C0001` | Stock touchscreen Next | Send `'n'` to `/tmp/k15-spotify.sock` |
| `[UI SEND]: 0201000C0002` | Stock touchscreen Previous | Send `'b'` to `/tmp/k15-spotify.sock` |
| `send pick song time msg:01030010<ms:8X>` | Stock progress bar seek | Send `'S<ms>'` to `/tmp/k15-spotify.sock` |
| `[UI SEND]: 01050008` | UI entered Streaming screen | Re-push `a202`, `a103`, and `aa05` |
| `[UI SEND]: 0644000C0001` / `0000` | Stock VU meter opened / closed | Tracks `vu_on` state for tap-to-open FFT |

The renderer reads `get mcu report volume:`, `spi send [SET_DEVICE_VOL]:` and `input_mode_switch:` from `/usr/data/fiio/log/fiio_player.log`. It also checks input through the configuration database. These strings and their interpretation are specific to the tested firmware.

### IR and touch

`/dev/input/event0` supplies `gpio_ir_recv` events. Transport goes to the active Streaming player or the USB companion according to input.

| Button | NEC `MSC_SCAN` Code | Command |
|---|---|---|
| Play / Pause | `0x00bebb08` | `'p'` |
| Next | `0x00bebb09` | `'n'` |
| Previous | `0x00bebb07` | `'b'` |

`/dev/input/event1` is `x2000_key` with Menu code 249. `/dev/input/event2` is the `axs_ts` multitouch device. The logical point is `x = raw_y`, `y = 239 - raw_x`. K15+ observes taps while the stock page is visible and requests exclusive touch delivery while a custom view is open. The top 42 pixels are reserved. On stock USB, the second tap must fall within 480 ms and within 70 pixels on each axis. A VU page has a 200 ms settling interval.

## Display pipeline

[k15-spec](../src/k15-spec.c) composes a 1020 × 240 landscape canvas. [k15_fb.h](../src/k15_fb.h) maps each pixel to the portrait page at pixel index `x * 240 + (239 - y)`. One page is 979,200 bytes. FiiO owns page 0. K15+ normally alternates pages 1 and 2. It pans back to page 0 on close or graceful shutdown.

- On USB the 240 × 240 cover fills the left edge. The status strip copies source columns 38–369 to 254–585 and preserves columns 620–1019. Other views use the full-width top bar.
- A changed rectangle is clipped and merged into a bounding box for each back page. The next page is rotated in 16 × 16 tiles. Successful presentation clears only that page’s pending box. A failed pan marks both pages for repaint. A bounding box can include unchanged pixels between distant edits.
- The marquee reuses a cached alpha strip and freezes while paused. Art transitions last about 240 ms. The optional backdrop uses a 32 × 16 colour grid with two blur passes. The grid takes 2 KiB, excluding the canvas, cover data and other caches.
- Simple mode reserves the right pane for current and upcoming timed text. The seek preview uses the candidate time. Release checks the track before sending a command. A metadata-row tap has a separate hit region from the progress control.
- The volume display lasts approximately 1.8 seconds. Page transitions, changes in layout and removal of overlays must restore underlying pixels on both pages.

## Audio and spectrum

The Connect subprocess uses `S24_3`. The meter forwards six bytes per stereo frame to `aplay` with a 400 ms buffer and 50 ms period request. It reads up to 512 frames per chunk, carries incomplete frames between reads and propagates the child exit status. It computes stereo RMS for the stock `a644` meters approximately every 55 ms.

The `/tmp/k15-spec.on` flag requests spectrum work. The Spotify producer advances 882 frames per hop at 44.1 kHz. A Hann window precedes a 1024-point transform with left in the real part and right in the imaginary part. Conjugate pairs recover the separate channel spectra. The native PC producer varies transform size with the endpoint rate.

| Shared mix rate | Transform points | Bin spacing |
|---|---:|---:|
| 44.1 kHz | 1024 | 43.07 Hz |
| 48 kHz | 1024 | 46.88 Hz |
| 96 kHz | 2048 | 46.88 Hz |
| 192 kHz | 4096 | 46.88 Hz |
| 384 kHz | 8192 | 46.88 Hz |

These examples show calculated bin spacing. They do not establish hardware support. Both producers use 64 logarithmic bands per channel from 28 Hz to 18 kHz. Narrow bands use interpolation. Wider bands combine 45% mean and 55% peak power. The visual scale adds 8 dB and a 2.8 dB/octave tilt above 180 Hz. The display draws 32 pairs of bars or curves. This weighting affects the graph only.

[Shared memory](../src/k15_fft.h) keeps one writer per path. Spotify uses `/dev/shm/k15-fft.bin` and USB uses `/dev/shm/k15-fft-usb.bin`. Each snapshot carries a magic value, sequence, monotonic timestamp, two level fields and two 64-float arrays. An odd sequence means writing is in progress. Readers require the same even sequence before and after copying. The shared structure has more fields than a UDP packet.

## Windows companion protocol

[Native Rust companion](../pc/k15-pc-sync/src/main.rs) · [PowerShell fallback](../pc/k15-pc-sync.ps1) · [Receiver](../src/k15-spotbridge.c)

One PC connection supplies the active session on **TCP 15442**. Commands are LF-terminated. Text fields use UTF-8. A header announcing binary content is followed immediately by the specified number of bytes, with no extra separator. Lengths are decimal bytes. A receiver must carry incomplete headers and bodies across reads. The native client sends a heartbeat approximately every five seconds. The bridge drops a connection after 25 seconds without input and resynchronises the FFT request on handover.

### PC to K15

```text
STATE playing
INFO 1000|1|Example Player|Windows Mix 48K
META 225000|90000|Example Track|Example Artist|Example Album
COVER 0
LYRICS 0
PING
```

| Header | Meaning |
|---|---|
| `STATE` | One of `playing`, `paused` or `stopped` |
| `INFO` | Playback speed in thousandths (250–4000), seek flag (0 or 1), source and format. Normal speed is 1000. |
| `META` | Duration and position in milliseconds followed by title, artist and album. The sender cleans separators and line breaks. |
| `COVER n` | Image body up to 256 KiB with dimensions checked against 512 × 512. The native sender prepares a square JPEG. Zero clears the cover. |
| `LYRICS n` | Timed UTF-8 body up to 32 KiB at the receiver. Each record is decimal milliseconds, a tab, text and LF. Zero clears the text. |
| `PING` | Keepalive |

The bridge has a 1024-byte line buffer and a 64 KiB read budget per drain. It publishes `/tmp/k15-pc.state`, `/tmp/k15-pc.jpg` and `/tmp/k15-pc.lrc`. The state timestamp anchors local position extrapolation. A rate change first accounts for elapsed time at the previous speed. The state file records `state`, `title`, `artist`, `album`, `duration`, `position`, `at`, `cover`, `rate`, `seek`, `source`, `format` and `lyrics` as newline-separated key/value pairs. The renderer advances from `position` and `at` locally, so steady playback can continue between updates.

The native companion handles Windows media events, retries delayed artwork and checks the timeline after seeks. Its lyric worker queries LRCLIB over HTTPS, converts timed lines to the wire format and limits output to 256 lines and 28 KiB. It clears the in-memory cache at its 32-entry limit. The K15 uses a binary search with a 150 ms lead to select the current line. [Privacy and opt-out](../SECURITY.md#lyrics).

### K15 to PC

| Message | Purpose |
|---|---|
| `CMD p`, `CMD n`, `CMD b` | Toggle playback, next or previous |
| `CMD S90000` | Example seek to 90,000 ms. The local command grammar allows S followed by 1–10 decimal digits. |
| `FFT 1`, `FFT 0` | Start or stop on-demand WASAPI loopback analysis |

The renderer submits commands on `/tmp/k15-pc-ctl.sock`, a local Unix datagram socket with mode `0600`. The bridge validates the command, adds the TCP framing and uses a bounded 512-byte transmit buffer. Partial sends retain their offset for writable polling. The queue does not provide delivery acknowledgement across disconnects.

### Spectrum datagrams

The PC sends a **516-byte** little-endian packet on **UDP 15443**. Offset 0 holds the 32-bit value `0x4B313553`, offset 4 holds 64 left-channel float32 levels and offset 260 holds 64 right-channel levels. Each array occupies 256 bytes. The bridge checks active TCP peer address, USB input, exact length and magic. It processes up to 16 packets per drain, replaces non-finite values with −72 dB and clamps finite levels to −72 through 0 dB. Peer filtering cannot authenticate the sender. See [network boundaries](../SECURITY.md).

## Lighting

[Hardware and LAN driver](../src/k15_lights.h) · [Device reconciliation](../src/k15_govee.h) · [Configuration](GUIDE.md#settings)

The bridge extracts primary and accent colours from decoded art using a 24-bin hue analysis. It scales the knob output by FiiO brightness and interpolates between palettes over roughly half a second. The six WS2812 LEDs are arranged as two groups of three.

The v159 driver uses `/dev/ws2812_pwm` and ioctl `0x8004ef03`. The command has two 32-bit fields (index and count) followed by four bytes (red, green, blue and padding). The driver submits indices 0–5 with count 1. Under `/sys/devices/platform/ahb2/134c0000.pwm/` the latch sequence uses `config` value `1 2 2`, `enable` value `1`, a 5 ms wait and `enable` value `0`. The helper writes 20-byte zero-padded buffers. These are device-driver operations. No firmware image is written.

The picker scans via multicast `239.255.255.250:4001` and receives replies on UDP 4002. A short-lived worker returns results through a pipe. Scans reconcile hardware IDs and preserve local preferences. A different known ID reusing an address invalidates the old address. Unresolved and duplicate destinations are excluded from dispatch.

Colour sync uses short-lived workers, a file lock and a generation check. The bridge requests `devStatus` on UDP 4003 and checks a fresh `onOff` value of 1 before sending `colorwc`. It rereads settings after the query and verifies the selection, identity, address and role. No power command is sent. A status reply and a subsequent colour command are separate LAN operations.

## Storage and supervision

The launcher uses `setsid`, ignores hangup and detaches standard streams so closing the ADB terminal does not end playback. Each watchdog backs off across short failures. A reboot ends these sessions. When the reported year is earlier than 2025, the existing launcher requests a restart of the stock time service. It installs no init hook.

The player disables its audio cache. `cache/offline` points to `/tmp/k15-spotify-offline` for metadata and artwork. The bridge runs maintenance about every five minutes, prunes files older than 30 minutes, targets a 1 MiB cache and checks the three service logs against 256 KiB thresholds. These are periodic checks, so instantaneous usage can be higher. The supervisors also shorten large logs before relaunch. Credentials, player volume and lighting preferences can persist. The [storage table](../SECURITY.md#storage-and-removal) lists the stock artwork exception and cleanup boundaries.
