# Technical Reference

[Home](../README.md) · [K15 notes](FINDINGS.md) · [Testing & dev notes](TESTING.md) · [User guide](GUIDE.md)

Architecture and protocol reference for **K15+ v1.6.2** on FiiO K15 **v159**. Platform groundwork by [aundhe1m/fiio-k15-doom](https://github.com/aundhe1m/fiio-k15-doom) ([device.md](https://github.com/aundhe1m/fiio-k15-doom/blob/main/docs/technical/device.md)).

## Runtime overview

```mermaid
flowchart TD
    S[librespot] -->|S24_3LE PCM| M[k15-vumeter]
    M -->|Same PCM| A[aplay hw:0,4]
    M -->|VU dBFS| U[FiiO mq_ui]
    S -->|State & art| B[k15-spotbridge]
    B -->|Meta & progress| U
    B -->|Controls| S
    W[Windows k15-pc-sync] <-->|TCP 15442| B
    W -->|UDP 15443 FFT| B
    M -->|Spotify FFT SHM| D[k15-spec]
    B -->|USB state & FFT SHM| D
    D -->|Touch cmds| B
    B -->|Album colors| L[Knob LEDs & Govee LAN]
```

USB audio goes directly over USB from Windows to the DAC; the diagram above shows the software control/display paths. [`run.sh`](../scripts/run.sh) supervises three long-running processes (`librespot`, `k15-spotbridge`, `k15-spec`), while [`k15-vumeter`](../src/k15-vumeter.c) and [`k15-spotctl`](../src/k15-spotctl.c) run on demand. [`stop.sh`](../scripts/stop.sh) shuts down supervisors first, verifies PIDs by cmdline, sends `SIGTERM`, and waits up to 3 seconds before escalating to `SIGKILL`.

## Hardware & ABI

| Component | Spec / Path |
|---|---|
| **SoC / ABI** | Ingenic X2000 (dual-core XBurst2), `mipsel`, `MIPS32r2`, `o32`, hard-float `FP64`, `NaN-2008`, `ABS-2008` |
| **OS** | Linux `4.4.94 SMP PREEMPT`, glibc `2.29`, dynamic loader `/lib/ld-linux-mipsn8.so.1` |
| **RAM** | 128 MB installed (~117 MB usable) |
| **Storage** | Read-only SquashFS root, writable UBIFS `/usr/data`, RAM tmpfs `/tmp` & `/dev/shm` |
| **Sysconfig DB** | `/usr/data/fiio/db/sysconfig.db` (opened read-only with `immutable=1` for `INPUT_MODE`, `RGB_LEVEL`, and `MAX_VOL` with fallback to `100`) |
| **Input IDs** | `1` = USB DAC, `7` = Streaming, `8` = Local Play |
| **Framebuffer** | `/dev/fb0`, 240 × 1020 physical portrait (3060 virtual height = 3 pages), 32-bit BGRX |
| **Font & themes** | `mmap` read-only `/usr/project/config/fonts/SourceHanSans-Regular.ttc`; theme index `0–6` in `/usr/data/fiio/theme` |
| **Audio sink** | ALSA `hw:0,4`, stereo `S24_3LE` @ 44.1 kHz |

All four C helpers are statically linked with musl via Zig (`0.17.1` in CI). Legacy-NaN binaries are rejected by the kernel, so CI explicitly checks ELF class, endianness, static linkage, `o32`, `MIPS32r2`, and `NaN-2008`:

```sh
zig cc -target mipsel-linux-musleabihf -mcpu=mips32r2+fp64+nan2008+abs2008 \
  -O2 -s -static -Wall -Wextra -Wno-unused-function -Ithird_party -Isrc \
  -o out/k15-spec src/k15-spec.c -lm
```

## `librespot` Linux 4.4 clock patch

[`DiamondBond/q2-librespot`](https://github.com/DiamondBond/q2-librespot) invokes MIPS o32 syscall `4403` (`clock_gettime64`), which returns `ENOSYS` on Linux 4.4.94. [`tools/patch_librespot.py`](../tools/patch_librespot.py) verifies the exact PIC prologue, syscall, and tail of that single function in the downloaded archive and patches the 84-byte slot to call 32-bit `clock_gettime` (`4263`) and widen `tv_sec` into the 64-bit struct:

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

## Stock FiiO queues, logs, IR & touch

FiiO's `/ui` and `/player` POSIX message queues use ASCII framing: a 4-char opcode + 4 uppercase hex digits for total byte length (and sometimes a 4-char sub-header). K15+ only opens them write-only/non-blocking so it never steals messages from FiiO's own daemons.

[`scripts/aplay-k15.sh`](../scripts/aplay-k15.sh) switches to `Streaming` (`0657000C0007` on `/player`) when another input is active, bounces to Local Play (`0657000C0008`) if a paused player is holding `hw:0,4`, waits up to 2.5 s for release, and keeps GPIO `PC28` enabled (`0x10010244`, mask `0x10000000`) while audio is playing.

### Messages sent to `/ui`

| Opcode | Format | What it does |
|---|---|---|
| **`a202`** | `a202<len:4X><json>` | Track title, artist, album, duration (ms), format (`44100` / `24`), play state (`0`=playing, `1`=paused, `2`=stopped). Uses `"work_mode":"ROON"` so `mq_ui` enables Prev/Play/Next/Seek. |
| **`a103`** | `a1030010<pos_ms:08X>` | Playback position in milliseconds. |
| **`aa05`** | `aa05000C0001` / `0000` | Reloads (or clears) `/usr/data/fiio/cover.jpg`. |
| **`a644`** | `a644<len:4X>0000{"left_db":<int>,"right_db":<int>}` | Native dual analog VU needles (`-100` = rest, `-60..0` = dBFS). |

`k15-spotbridge` debounces rapid track skips (~300 ms for metadata, ~450 ms for cover, 1.5 s stop grace), validates Spotify artwork up to 2 MiB / 2048×2048, resizes to 240×240 Baseline JPEG in `/usr/data/spotify/cover.jpg.tmp`, and renames it to `/usr/data/fiio/cover.jpg`.

### Events watched in FiiO logs

From `/usr/data/fiio/log/fiio_ui.log`:

| Log line | Meaning | Action |
|---|---|---|
| `[UI SEND]: 0201000C0000` | Touch Play/Pause | Send `p` to `/tmp/k15-spotify.sock` |
| `[UI SEND]: 0201000C0001` | Touch Next | Send `n` |
| `[UI SEND]: 0201000C0002` | Touch Previous | Send `b` |
| `send pick song time msg:01030010<ms:8X>` | Touch Seek | Send `S<ms>` |
| `[UI SEND]: 01050008` | Entered Streaming screen | Re-push `a202`, `a103`, `aa05` |
| `[UI SEND]: 0644000C0001` / `0000` | VU meter opened / closed | Tracks `vu_on` for tap-to-open FFT |

From `/usr/data/fiio/log/fiio_player.log`: `k15-spec` watches `get mcu report volume:`, `spi send [SET_DEVICE_VOL]:`, and `input_mode_switch:` to drive the live Volume HUD and auto-close overlays on input switch.

### IR remote & touchscreen

- **IR (`/dev/input/event0`, `gpio_ir_recv`):** Play/Pause `0x00bebb08` (`p`), Next `0x00bebb09` (`n`), Prev `0x00bebb07` (`b`) — routed to Spotify on Streaming or the Windows PC on USB DAC.
- **Menu key (`/dev/input/event1`, `x2000_key`):** Key code `249` closes any custom screen.
- **Touch (`/dev/input/event2`, `axs_ts`):** Maps raw coordinates to landscape via `x = raw_y`, `y = 239 - raw_x`. Top 42 px belong to FiiO's status bar. `k15-spec` passively watches touches while closed and grabs exclusive input (`EVIOCGRAB`) while a custom screen is open.

## Display pipeline

[`k15-spec`](../src/k15-spec.c) renders into a 1020 × 240 landscape canvas and rotates tiles via [`k15_fb.h`](../src/k15_fb.h) into portrait `/dev/fb0` pages 1 and 2 (`idx = x * 240 + (239 - y)`, 979,200 bytes/page), leaving page 0 to FiiO.

- **Live top bar & native volume handoff:** Copies FiiO's verified status bar off page 0 (on USB Now Playing, columns `38..369` shift to `254..585` to clear the 240×240 edge-to-edge cover while `620..1019` stay in place, chroma-blended cleanly over `ambient_bg`). When `vol_style=0` (default) and a volume event fires, `k15-spec` checks page 0's top-bar region and hands off to page 0 while FiiO displays `Current Volume`, panning back once two consecutive samples confirm the status bar returned (consuming any first tap used to dismiss it).
- **Per-page dirty rects:** Each back page tracks its own pending bounding box and rotates in 16×16 tiles. Only the presented page's damage clears after a successful `FBIOPAN_DISPLAY`, preventing stale ghost frames across page flips.
- **Cheap animations:** Title marquee uses a cached alpha strip (freezes cleanly on pause), cover art crossfades over 240 ms, and optional `ambient_bg` (`5–45%`, scaled `0.72×` on light themes) upscales a 2-pass blurred 32×16 color grid (2 KiB).

## Audio & spectrum math

`k15-vumeter` forwards 6-byte stereo `S24_3LE` frames untouched to `aplay` (400 ms buffer / 50 ms period), pushes VU levels to `a644` every ~55 ms, and only runs FFT math when `/tmp/k15-spec.on` exists.

Both the on-device Spotify producer (fixed 882-frame hop / 1024-pt at 44.1 kHz) and the Windows WASAPI producer use a Hann window + packed stereo complex FFT (left in real, right in imaginary, unpacked via conjugate symmetry) mapped to 64 log-spaced bands (`28 Hz – 18 kHz`, 45% mean / 55% peak power for wide bands, +8 dB gain + 2.8 dB/oct tilt above 180 Hz). The Windows companion scales NFFT with sample rate to keep bin resolution consistent:

| Windows mix rate | NFFT | Bin width |
|---|---:|---:|
| 44.1 kHz | 1024 | 43.07 Hz |
| 48 kHz | 1024 | 46.88 Hz |
| 96 kHz | 2048 | 46.88 Hz |
| 192 kHz | 4096 | 46.88 Hz |
| 384 kHz | 8192 | 46.88 Hz |

Shared memory ([`k15_fft.h`](../src/k15_fft.h)) uses separate single-writer seqlock buffers (`/dev/shm/k15-fft.bin` for Spotify, `/dev/shm/k15-fft-usb.bin` for USB) so `k15-spec` always reads tear-free frames.

## Windows companion protocol

[`main.rs`](../pc/k15-pc-sync/src/main.rs) · [`k15-pc-sync.ps1`](../pc/k15-pc-sync.ps1) · [`k15-spotbridge.c`](../src/k15-spotbridge.c)

One active PC connects over **TCP 15442** using LF-terminated UTF-8 commands (binary payloads follow their header byte-for-byte with no extra newline). Heartbeats go out every ~5 s; the bridge drops idle sessions after 25 s.

### PC → K15

```text
STATE playing
INFO 1000|1|Spotify|Windows Mix 48K
META 225000|90000|Example Track|Example Artist|Example Album
COVER 0
LYRICS 0
PING
```

| Command | Format |
|---|---|
| `STATE` | `playing`, `paused`, or `stopped` |
| `INFO` | `<rate_milli 250..4000>\|<can_seek 0\|1>\|<source>\|<format>` (`1000` = 1.0×) |
| `META` | `<duration_ms>\|<position_ms>\|<title>\|<artist>\|<album>` |
| `COVER n` | `0` to clear, or up to 256 KiB JPEG (checked ≤ 512×512 before decode) |
| `LYRICS n` | `0` to clear, or up to 32 KiB UTF-8 `<ms>\t<text>\n` lines (Rust caps at 256 lines / 28 KiB) |
| `PING` | Keepalive |

`k15-spotbridge` writes `/tmp/k15-pc.state`, `/tmp/k15-pc.jpg`, and `/tmp/k15-pc.lrc`. `k15-spec` extrapolates playback position locally from `position`, `at`, and `rate`, and binary-searches lyrics with a 150 ms lead so lines hit cleanly on the vocal downbeat.

### K15 → PC

- `CMD p` / `CMD n` / `CMD b` — Play/Pause, Next, Previous
- `CMD S<ms>` — Seek (1–10 decimal digits)
- `FFT 1` / `FFT 0` — Start or stop on-demand WASAPI loopback FFT

Touch actions go from `k15-spec` to `k15-spotbridge` via `/tmp/k15-pc-ctl.sock` (`0600`) and out through a non-blocking 512-byte TCP transmit buffer.

### UDP FFT packets (port 15443)

516-byte little-endian datagrams: 4-byte magic `0x4B313553` (`"K15S"`), 64 `float32` left bands (256 B), 64 `float32` right bands (256 B). Filtered to the active TCP peer IP and USB DAC mode, clamping bad/non-finite values into `-72..0 dB`.

## Lighting

[`k15_lights.h`](../src/k15_lights.h) · [`k15_govee.h`](../src/k15_govee.h)

- **Palette extraction:** 24-bin hue analysis over the decoded 240×240 cover extracts vibrant Primary and Accent colors, scaled by FiiO's `RGB_LEVEL` and crossfaded over ~500 ms.
- **Knob WS2812 driver:** Writes indices `0..5` to `/dev/ws2812_pwm` via `ioctl 0x8004ef03` (`{index, count=1, r, g, b, pad}`), then latches `/sys/devices/platform/ahb2/134c0000.pwm/` (`config="1 2 2"`, `enable="1"`, 5 ms, `enable="0"`).
- **Govee LAN & config transactions:** Multicast discovery (`239.255.255.250:4001`, replies on UDP `4002`) runs in a short-lived background child process, returns observations and the device identities known at scan start, and merges them under the shared configuration lock. Each writer reloads the latest settings under `/tmp/k15-cfg.lock` and atomically renames a PID-specific temporary file after a successful write. A lamp forgotten during a scan stays forgotten for that scan, even if it replied. A later scan can discover it again. Color updates run under `/tmp/k15-govee.lock` + generation counter, query live `devStatus` on UDP `4003`, re-check both `govee_ui` and `govee_enable`, and only send `colorwc` when `onOff == 1`.

## Embedded Web Configurator (TCP 15444)

[`k15_web.h`](../src/k15_web.h) · [`k15_web_proto.h`](../src/k15_web_proto.h)

Runs directly inside `k15-spotbridge`'s `poll()` loop with 4 fixed short-lived client slots (`Connection: close`, 3 s absolute connection lifetime, fixed static per-client buffers). `GET /` serves a self-contained ~19 KB dark HTML/CSS/JS UI directly from `.rodata` with no external dependencies, constructing dynamic Govee and preset controls via DOM APIs and sending `Content-Security-Policy` + `X-Content-Type-Options: nosniff`. `/proc` CPU/RAM/uptime telemetry is sampled on demand (at most 1 Hz) only while a browser has polled within the last 10 seconds.

- `GET /` — Web configurator UI (live K15 CPU/RAM/uptime gauges, Color Studio with 6-LED knob preview + presets, Display/Volume/Govee settings)
- `GET /api/status` — Live input, CPU %, RAM used/total, uptime, Now Playing info, colors, settings, and Govee devices (JSON; omits Govee devices when `govee_ui=0`)
- `POST /api/config` — Transactionally updates strictly validated `lights.conf` fields (`knob_enable`, `knob_mode`, `govee_enable`, `govee_ui`, `fft_curve`, `auto_usb`, `ambient_bg`, `simple_default`, `lyrics_offset`, `vol_style`, `color_mode`, `custom_c1`, `custom_c2`), returning `400` on invalid values and `500` if disk save fails
- `POST /api/govee` — Transactionally updates one Govee slot (`enabled`, `role`, sanitized `alias`, or `action=delete`) using the rendered row’s index and device ID (for legacy entries, an empty ID and matching IP) (`409` if disabled or mismatched)
- `POST /api/scan` — Spawns a short-lived non-blocking forked Govee scan / status worker over a pipe (`409` if `govee_ui=0`)
- `POST /api/ctl` — Queues validated `p`, `n`, or `b` transport commands (returns `409` when no active controllable playback source is available)

All `POST` requests require `X-K15: 1` (limiting cross-origin browser submissions, though not providing LAN authentication), and non-empty bodies must include a single `Content-Type: application/x-www-form-urlencoded` header (missing or unsupported types return `415`). Duplicate `Content-Type` / `Content-Length` headers, `Transfer-Encoding`, malformed percent-escapes, and oversized decoded fields return `400`, while bodies over 1024 bytes return `413`.

The bridge checks `lights.conf` every 200 ms and runs all runtime updates through the same handler after file edits, browser saves, or Govee discovery. Reloading `web_enable=0` closes both the listening socket and active web clients, transient read errors keep the previous settings and retry cleanly, and startup leaves the web listener closed if the config can't be read or initialized.

## Supervision & flash/RAM care

`run.sh` detaches each daemon with `setsid` and `SIGHUP` ignored, uses backoff on repeated crashes, and restarts FiiO's time service if the clock reads pre-2025. `librespot` runs with `--disable-audio-cache` and its `cache/offline` symlinked to `/tmp/k15-spotify-offline`. Every ~5 minutes `k15-spotbridge` prunes cached files older than 30 min (target ≤ 1 MiB) and caps daemon logs at 256 KiB.
