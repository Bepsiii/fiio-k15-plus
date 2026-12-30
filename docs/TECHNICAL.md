# K15+ — Technical Architecture & Reverse-Engineering Notes

This document records the hardware, ABI, IPC protocol, and DSP details behind running native Spotify Connect, stock UI integration, live analog VU meters, and the 50 fps stereo FFT visualizer on the **FiiO K15** (tested on firmware **v159**).

---

## 1. FiiO K15 Linux Environment & ABI

| Component | Details |
|---|---|
| **SoC** | Ingenic X2000 (dual-core XBurst2, `MIPS32r2`, `o32`, `FP64`, `NaN-2008`, `abs2008`) |
| **Kernel** | Linux `4.4.94` SMP PREEMPT (`mips`) |
| **RAM** | 128 MB (~117 MB usable, ~55–65 MB free during Spotify playback) |
| **C Library** | glibc `2.29` (`/lib/ld-linux-mipsn8.so.1`) |
| **Storage** | Read-only LZO SquashFS rootfs + writable UBIFS `/usr/data` (~67 MB total) + tmpfs `/tmp` & `/dev/shm` |
| **Audio Sink** | ALSA `hw:0,4`, `S24_3LE`, `44100 Hz`, 2 channels (routed to dual AKM AK4497S DACs on `INPUT_MODE` `7` or `8`) |
| **DAC Enable GPIO** | Ingenic Port C pin 28 (`PC28`): set high via `devmem 0x10010244 32 0x10000000` (must be reasserted periodically while playing as `mq_player` can drop it) |
| **Display** | `/dev/fb0`, `240×1020` portrait mounted 90° CCW (`1020×240` landscape), 32 bpp `BGRX`, virtual height `3060` (3 pages; `mq_ui` only uses page 0) |
| **System Font** | `/usr/project/config/fonts/SourceHanSans-Regular.ttc` (standard TrueType `glyf` TTC, 21.3 MB, safe to `mmap` read-only) |
| **Input Devices** | `event0`: `gpio_ir_recv` (NEC `MSC_SCAN`), `event1`: `x2000_key` (front keys/knob, Menu=`249`), `event2`: `axs_ts` (multitouch Protocol B, `sx = raw_y`, `sy = 239 - raw_x`) |

### Cross-Compiling C Helpers with Zig

Standard Debian/Ubuntu `mipsel-linux-gnu` toolchains emit legacy-NaN binaries, which the XBurst2 kernel rejects (`ELF binary's NaN mode not supported by CPU`). Zig compiles musl from source with exact MIPS32r2 FP64 NaN-2008 flags in a single command (no Docker/WSL required):

```sh
zig cc -target mipsel-linux-musleabihf -mcpu=mips32r2+fp64+nan2008+abs2008 -O2 -s -static -o <out> <src.c> -lm
```

This produces `e_flags = 0x70001405` (`EF_MIPS_NAN2008` set) static binaries that run directly on Linux 4.4.94.

---

## 2. Running `q2-librespot` on Linux 4.4 (`__clock_gettime64` Binary Patch)

[`DiamondBond/q2-librespot`](https://github.com/DiamondBond/q2-librespot) ships a prebuilt hard-float `librespot` binary compiled for the exact same Ingenic X2000 CPU (`MIPS32r2, FP64, NaN-2008`) dynamically linked against `/lib/ld-linux-mipsn8.so.1` + glibc 2.28 (ABI-compatible with the K15's glibc 2.29).

However, the Shanling Q2 runs Linux 5.10, so `q2-librespot` links a small `__clock_gettime64` shim (`contrib/shanlingq2/nonshared.c`) that calls MIPS o32 syscall **`4403`** (`__NR_clock_gettime64`, added in Linux 5.1). On the K15's Linux 4.4.94, syscall `4403` fails with `ENOSYS` (errno 89), causing Rust's `std::time` to panic immediately on startup.

[`tools/patch_librespot.py`](../tools/patch_librespot.py) locates that exact 21-instruction (84-byte) function and replaces it in-place with a 14-instruction MIPS32 o32 shim calling **`4263`** (`__NR_clock_gettime`) and widening the returned 32-bit `struct timespec` into a 64-bit `__timespec64`:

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

*(Note: 32-bit signed `tv_sec` is valid through January 19, 2038.)*

---

## 3. FiiO K15 Stock UI IPC Protocol (`/ui`, `/player`, `fiio_ui.log`)

Stock `mq_ui` and `mq_player` communicate over two POSIX message queues (`/ui` and `/player`) using ASCII-framed messages:
- 8-char header: `<cmd:4><total_len:4X><payload>`
- 12-char header: `<cmd:4><total_len:4X><ext1:4X><payload>`

> **Important:** Never call `mq_receive()` on `/player` or `/ui` from a third process—doing so steals messages from `mq_player`/`mq_ui`. Writing to `/player` or `/ui` with `mq_send()` is safe, and outgoing UI actions can be observed non-destructively by tailing `/usr/data/fiio/log/fiio_ui.log`.

### Messages Sent to `/player` (Input Switching)

| Message | Effect |
|---|---|
| `0657000C0007` | Switch input to `Streaming` (`INPUT_MODE = 7`) |
| `0657000C0008` | Switch input to `Local Play` (`INPUT_MODE = 8`) |

Before `aplay` opens `hw:0,4`, `aplay-k15.sh` checks `SYSCONFIG.INPUT_MODE` and `/proc/asound/card0/pcm4p/sub0/status`. If the K15 is on another input, it switches to `7`. If `hw:0,4` is held busy by a paused stock player, it bounces `7 ↔ 8` so `mq_player` closes the PCM.

### Messages Sent to `/ui` (Native Stock Display & VU Meters)

| Command | Framing | Purpose |
|---|---|---|
| **`a202`** | `a202<len:4X><json>` | Updates track title, artist, album, duration (ms), sample rate/bit depth (`44100` / `24`), and play state (`0` = playing / pause icon, `1` = paused / play icon, `2` = stopped). Uses `"work_mode":"ROON"` so `mq_ui` accepts the payload on `Streaming` mode and enables Prev/Play/Next/Seek. |
| **`a103`** | `a1030010<pos_ms:08X>` | Updates elapsed playback time and progress slider position (in **milliseconds**). |
| **`aa05`** | `aa05000C0001` / `aa05000C0000` | Tells `mq_ui` to reload (or clear) album cover art from `/usr/data/fiio/cover.jpg`. |
| **`a644`** | `a644<len:4X>0000{"left_db":<int>,"right_db":<int>}` | Drives FiiO's native dual analog VU needles (`-100` = rest/silence, `-60..0` = dBFS). |

#### Critical Stability Note for `mq_ui` (LVGL + TJpgDec)

1. **Baseline JPEG required:** LVGL's TJpgDec cannot reliably decode progressive JPEGs or large 640×640 covers. `k15-spotbridge` decodes every Spotify cover with `stb_image.h`, bilinear-resizes it to `240×240`, and re-encodes a strict **Baseline JPEG** with `stb_image_write.h` before atomically renaming it into `/usr/data/fiio/cover.jpg`.
2. **Debounce & spacing:** Rapid track skipping without debouncing can race `mq_ui`'s `lv_async_call` handlers. `k15-spotbridge` debounces rapid track changes (300 ms metadata, 450 ms cover), waits 1.5 s before clearing on `stopped`/`none`, and spaces `/ui` messages by ≥100–150 ms.

### Events Observed in `/usr/data/fiio/log/fiio_ui.log`

| Log Pattern | Meaning | Action Taken |
|---|---|---|
| `[UI SEND]: 0201000C0000` | Stock touchscreen Play/Pause | Send `'p'` to `/tmp/k15-spotify.sock` |
| `[UI SEND]: 0201000C0001` | Stock touchscreen Next | Send `'n'` to `/tmp/k15-spotify.sock` |
| `[UI SEND]: 0201000C0002` | Stock touchscreen Previous | Send `'b'` to `/tmp/k15-spotify.sock` |
| `send pick song time msg:01030010<ms:8X>` | Stock progress bar seek | Send `'S<ms>'` to `/tmp/k15-spotify.sock` |
| `[UI SEND]: 01050008` | UI entered Streaming screen | Re-push `a202`, `a103`, and `aa05` |
| `[UI SEND]: 0644000C0001` / `0000` | Stock VU meter opened / closed | Tracks `vu_on` state for tap-to-open FFT |

### IR Remote Scan Codes (`/dev/input/event0`, `gpio_ir_recv`)

| Button | NEC `MSC_SCAN` Code | Command |
|---|---|---|
| Play / Pause | `0x00bebb08` | `'p'` |
| Next | `0x00bebb09` | `'n'` |
| Previous | `0x00bebb07` | `'b'` |

---

## 4. Bit-Perfect Stereo PCM Tap & Single-Pass Stereo FFT (`k15-vumeter` + `k15-spec`)

- `k15-vumeter` reads `512`-frame (~11.6 ms) chunks of `S24_3LE` stereo PCM from `librespot` and writes the **exact unmodified bytes** straight to `aplay`'s stdin.
- **VU meters:** Computes smoothed stereo RMS dBFS every `55 ms` (~18 fps) and pushes `a644` to `/ui` (drops to `-100, -100` on pause/exit).
- **On-demand 50 fps Stereo FFT:** Only runs while `/tmp/k15-spec.on` exists. Uses a single 1024-point Hann-windowed complex FFT with Left in the real part and Right in the imaginary part, unpacking both independent stereo spectra via Hermitian symmetry in one pass (`2×` faster than two FFTs). Maps bins to 64 log-spaced bands (`28 Hz – 18 kHz`) with a gentle `+2.8 dB/octave` perceptual tilt above `180 Hz`, written into `/dev/shm/k15-fft.bin`.
- **`k15-spec`:** Passively monitors `/dev/input/event2` (`axs_ts`). When the stock VU meter is active (`0644000C0001`), a clean tap below the top bar (`y >= 42`):
  1. Snapshots `/dev/fb0` page 0 and samples the active VU screen's background pixel.
  2. Reads `/usr/data/fiio/theme` (`0..6`) and selects the matching FiiO palette (auto-switching text/grid contrast for dark and light themes).
  3. Renders 32 paired stereo L|R bars (or overlaid L/R smooth curves on tap) at 50 fps onto `/dev/fb0` pages 1–2 while copying FiiO's real live top bar (`y = 0..41`) from page 0 each frame.
  4. On any swipe or Menu key (`249`), slides back down, ungrabs touch (`EVIOCGRAB=0`), pans `/dev/fb0` back to page `0`, and removes `/tmp/k15-spec.on`.

---

## 5. 24/7 Flash & RAM Endurance

Even with `-G` (`--disable-audio-cache`), `q2-librespot` caches per-track metadata and downloaded album cover JPEGs inside `<system-cache>/offline/` (including `offline/art/*.jpg`). On UBIFS `/usr/data` (~47 MB free), unbounded cover caching would gradually exhaust flash space and add unnecessary NAND wear during multi-week uptime.

To keep the setup safe for continuous 24/7 operation without reboots:
1. **`run.sh` symlinks `/usr/data/spotify/cache/offline` → `/tmp/k15-spotify-offline`** (RAM tmpfs), leaving only `credentials.json` and `volume` (~334 bytes) on `/usr/data`.
2. **`k15-spotbridge` runs a 5-minute maintenance tick** that unlinks any cached files older than **30 minutes** (`mtime < now - 1800`) inside `/tmp/k15-spotify-offline` (`art/`, `collections/`, and root), enforces a **1 MB total size cap** (evicting oldest files first by `mtime`), and truncates `/tmp/k15-spotify.log` if it ever exceeds `256 KB`.
3. **`librespot` runs with `-q` (`--quiet`)**, logging warnings and errors only.

---

## 6. Front Knob WS2812 RGB LEDs & Govee LAN Sync (`k15_lights.h`)

### K15 Front Knob WS2812 Hardware Interface
The FiiO K15's two front rotary knobs are illuminated by **6 individually addressable WS2812 RGB LEDs** (`index 0..5`: 3 per knob) exposed via `/dev/ws2812_pwm` (misc char device `10:59`) and latched via the Ingenic PWM sysfs controller:

1. Open `/dev/ws2812_pwm` (`O_RDWR`) and submit `ioctl(fd, 0x8004ef03, &cmd)` for each LED `index = 0..5` using `{ uint32_t index; uint32_t count; uint8_t r, g, b, pad; }` (`count = 1`).
2. Latch the framebuffer out to the LED chain by writing `"1 2 2"` (20-byte zero-padded buffer) to `/sys/devices/platform/ahb2/134c0000.pwm/config`, writing `"1"` to `/sys/devices/platform/ahb2/134c0000.pwm/enable`, sleeping `5 ms`, and writing `"0"` back to `enable`.

`k15-spotbridge` runs a 24-bin HSV-weighted perceptual color extractor directly on the already-decoded `240×240` cover buffer to extract vibrant **Primary** (`c1`) and **Accent** (`c2`) colors, scales them by FiiO's `SYSCONFIG.RGB_LEVEL` (`0..5`), and crossfades all 6 LEDs at ~30 fps (~480 ms ease-out) in **Combined** (6-LED gradient), **Split** (3+3), or **Primary** (solid) mode. Stopping Spotify fades the knobs softly back to stock blue.

### Govee LAN Control (ON-Only Guard)
- **Discovery (`Lights` UI → `Scan`):** Sends Govee's LAN multicast `scan` JSON packet to `239.255.255.250:4001`, listens on UDP `4002`, and saves discovered devices into `/usr/data/spotify/lights.conf` (`govee=<ip>|<sku>|<enabled>`).
- **Safe ON-only sync:** On track/config changes, `k15-spotbridge` forks a short-lived child process (zero main-loop blocking) that queries `devStatus` on UDP `4003` for each enabled light and **only** sends `colorwc` (`colorTemInKelvin: 0`) if that light's live reply reports `"onOff": 1`.

---

## 7. Windows PC USB DAC Bridge (`TCP :15442`, `UDP :15443`, Rust SMTC + WASAPI Loopback)

Because USB Audio Class 2.0 does not carry track metadata or album art over the USB-C cable (which connects to the K15's XMOS XU316 chip), the native Rust Windows companion (`pc/k15-pc-sync/`, ~1 MB `#![windows_subsystem = "windows"]` binary, ~2.8 MB private RAM, with a zero-compiler PowerShell fallback in `pc/k15-pc-sync.ps1`) bridges metadata, cover art, playback controls, and on-demand stereo FFT over LAN:

- **PC → K15 (`k15-spotbridge` on `TCP :15442`):**
  - Event-driven WinRT SMTC callbacks (`CurrentSessionChanged`, `SessionsChanged`, `MediaPropertiesChanged`, `PlaybackInfoChanged`, `TimelinePropertiesChanged`) for ~0% idle CPU.
  - `STATE <playing|paused|stopped>\n`, `META <duration_ms>|<position_ms>|<title>|<artist>|<album>\n`, `COVER <len>\n` + 240×240 center-cropped Baseline JPEG, and `PING\n` every 5 s (25 s timeout auto-clears state on PC sleep/disconnect).
- **K15 → PC (same TCP socket):**
  - `CMD p\n`, `CMD n\n`, `CMD b\n` — from FiiO IR remote (`/dev/input/event0`) or USB Now Playing touch controls (`/tmp/k15-pc-ctl.sock`), invoking Windows SMTC transport methods.
  - `FFT 1\n` / `FFT 0\n` — sent whenever `/tmp/k15-spec.on` is toggled in USB DAC mode, starting/stopping Windows **WASAPI Loopback** (`AUDCLNT_STREAMFLAGS_LOOPBACK`) on demand so the PC uses 0% CPU when the FFT screen is closed.
- **PC → K15 Stereo FFT (`UDP :15443`):**
  - 516-byte packets (`uint32 0x4B313553` + `float[64]` Left + `float[64]` Right dB bands matching `k15-vumeter`'s exact `28 Hz – 18 kHz` log bins & tilt) written directly into `/dev/shm/k15-fft.bin` at 50 fps.
- **Live Volume HUD & K15 Efficiency:**
  - `k15-spec` passively tails `/usr/data/fiio/log/fiio_player.log` (`get mcu report volume:` & `spi send [SET_DEVICE_VOL]:`) and composites a translucent FiiO-styled Volume HUD on top of USB Now Playing, FFT, and Lights for 1.8 s on every knob/IR volume change.
  - Both `k15-spotbridge` and `k15-spec` guard `sysconfig.db` reads with `stat()` mtime/size/inode caching (zero idle `sqlite3` forks), and `k15-spec` uses 16×16 L1 cache-tiled 90° framebuffer rotation with direct-to-backbuffer slide transitions.
