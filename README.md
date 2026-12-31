# K15+ — Zero-Flash Companion Suite for the FiiO K15

> [!WARNING]
> **EXPERIMENTAL PROOF OF CONCEPT — USE ENTIRELY AT YOUR OWN RISK.**
>
> **K15+** is an unofficial, independent hobby experiment and proof of concept. It is **not affiliated with, endorsed by, or supported by FiiO Electronics Technology Co., Ltd., Spotify AB, or Govee**.
>
> **NO WARRANTY / NO LIABILITY:** The software, documentation, and scripts are provided **"AS IS"** without warranty of any kind. The authors and contributors are **not responsible or liable** for any bricked devices, damaged hardware, blown headphones/IEMs/speakers (always test with volume low!), firmware instability, data loss, voided warranties, network exposure, or third-party account issues. Read [SECURITY.md](SECURITY.md) before proceeding.

---

**K15+** turns the **FiiO K15** desktop DAC/headphone amplifier into a standalone wireless & ambient centerpiece with **zero firmware flashing**:

- **Native Spotify Connect** running directly on the K15's Linux SoC (PC stays off!) with **stock FiiO UI**, album art, touchscreen & **FiiO IR remote** control, and **live dual analog VU meters**
- **50 fps Stereo L/R Hz/dB FFT Spectrum Analyzer** styled with FiiO's built-in font, live top bar, translucent **Volume HUD**, and all **7 system themes**
- **Album-Art Ambient Lighting** for the K15's **6 front knob WS2812 RGB LEDs** (`Gradient` / `Split` / `Solid`) plus **ON-only Govee LAN room lights** with persistent per-device roles (`Auto` / `Primary` / `Accent` / `Blend`), optional local aliases, and a non-blocking FiiO-styled **`Lights`** picker
- **Native Rust Windows USB DAC Companion** (~1.1 MB `.exe`, event-driven sticky SMTC, automatic K15 WASAPI endpoint targeting, adaptive hi-res FFT, LRCLIB synced lyrics) bringing pixel-faithful FiiO **USB Now Playing** (with **Simplified Synced Lyrics view**, optional blurred ambient backdrop, speed-aware progress, and tap-to-cycle Album / Source / Format), **50 fps Stereo FFT**, **knob/Govee Ambilight**, and **FiiO IR remote control** to any PC app (Spotify, YouTube, TIDAL, VLC, etc.)

Tested on FiiO K15 firmware **v159** (Ingenic X2000, Linux `4.4.94`, glibc `2.29`).

## Screenshots

The K15+ v1.4.1 renderer produced these 1020 × 240 previews with sample data. On the K15, FiiO’s live status bar fills the space at the top.

**USB Now Playing** · Drag the progress bar to seek. Tap the third row to switch between album, source and audio format.

![USB playback controls with track details, Windows mix rate and seek bar](docs/screenshots/usb-now-playing.png)

**Simple mode** · Tap the cover to show synced lyrics. Tap the lyrics to bring the controls back.

![Simple mode with the current line wrapped above the next line and track details on the left](docs/screenshots/simple-lyrics.png)

**Stereo spectrum** · Tap the graph to switch between bars and curves.

![Paired left and right channel bars on a frequency scale from bass to treble](docs/screenshots/fft-bars.png)

**Lights** · Choose a knob lighting style and set a colour role for each Govee light. Sync only updates lights that are already on.

![Gradient knob lighting selected beside two Govee lights with their power states and colour roles](docs/screenshots/lights.png)

<details>
<summary>More views — spectrum curves, volume overlays and the multi-light layout</summary>

**Spectrum curves**

![Spectrum in curves mode with matching left and right sample signals](docs/screenshots/fft-curves.png)

**Volume in Simple mode**

![Volume overlay on the left with both lyric lines still visible on the right](docs/screenshots/simple-volume.png)

**Lights with multiple devices**

![First of two pages showing four Govee lights with different colour roles](docs/screenshots/lights-page.png)

**Volume in Lights**

![Compact volume indicator in the Lights header above the lighting controls](docs/screenshots/lights-volume.png)

</details>

## Features

- **Zero Firmware Modification & Fully Reversible:** K15+ runs entirely in userspace without flashing firmware, modifying the root filesystem, or replacing FiiO's `mq_ui`/`mq_player` binaries. Application files and persistent configuration reside in `/usr/data/spotify/`, with ephemeral runtime files in `/tmp` and `/dev/shm`. Native Spotify album artwork uses FiiO's existing `/usr/data/fiio/cover.jpg` location (as required by stock `mq_ui`). Rebooting stops K15+ immediately; deleting `/usr/data/spotify/` removes it cleanly.
- **24/7 NAND & RAM Endurance:** Persistent configuration in `/usr/data/spotify/` is limited to Spotify `credentials.json`, `volume` (~334 bytes), and optional `lights.conf` (~200 bytes), alongside native 240×240 Baseline JPEG cover updates written to `/usr/data/fiio/cover.jpg` on Spotify track changes. `librespot`'s `offline/` cache is symlinked to `/tmp/k15-spotify-offline` (RAM tmpfs) and automatically pruned by `k15-spotbridge` (>30 min age & 1 MB cap), while all daemon logs are size-capped in `/tmp`.
- **Bit-Perfect Native 24-bit Audio Path:** Streams 320 kbps Ogg Vorbis decoded via hard-float `librespot` as native **`S24_3LE` @ 44.1 kHz** directly into `hw:0,4` (the K15's dual AKM AK4497S DACs), automatically managing GPIO `PC28` (SoC → DAC mute/enable) and releasing `hw:0,4` when paused.
- **Auto-Input Switching:** Hitting Play in Spotify on your phone or laptop automatically switches the K15 to `Streaming` (`INPUT_MODE 7`)—even if it was left on USB DAC, Bluetooth, Optical, or Coaxial—and frees `hw:0,4` if a paused local song was holding it.
- **Native FiiO Stock UI Integration (`k15-spotbridge`):**
  - Pushes track title, artist, album, duration, `PCM 44K / 24bit` format, play/pause state, and millisecond progress bar directly into FiiO's native `mq_ui` over the `/ui` POSIX message queue.
  - Re-encodes Spotify album art to a **240×240 Baseline JPEG** (`/usr/data/fiio/cover.jpg`) so LVGL's TJpgDec renders it crisply without crashing on progressive JPEGs.
  - Forwards FiiO's **native stock touchscreen controls** (Play/Pause, Next, Previous, and progress bar Seek) directly to `librespot`.
  - Keeps FiiO's native top bar, volume knob overlay, PEQ, themes, and swipe menus 100% intact.
- **FiiO IR Remote Control:** Play/Pause (`0xbebb08`), Next (`0xbebb09`), and Previous (`0xbebb07`) on the stock FiiO remote control Spotify directly.
- **Live Native Dual VU Meters (`k15-vumeter`):** Bit-perfect `S24_3LE` passthrough tap between `librespot` and `aplay` that computes real-time stereo RMS dBFS and feeds FiiO's native dual VU needles via `/ui` (`a644`).
- **Tap-to-Open 50 fps Stereo L/R Hz/dB FFT Spectrum Analyzer (`k15-spec`):**
  - Tap anywhere on the stock VU meters to slide open a real-time **32-band stereo L|R split FFT** (`28 Hz – 18 kHz`, `-60..0 dB`) rendered on `/dev/fb0` pages 1–2.
  - Uses FiiO's exact built-in **`SourceHanSans-Regular.ttc`** font (via read-only `mmap`), preserves FiiO's **live native top bar** (live volume, EQ, input, LAN), and automatically follows all **7 FiiO system themes** (both dark and light).
  - Tap inside the FFT to toggle between **Stereo Split Bars** and **Dual Stereo Curves**; swipe any direction (or press Menu) to slide back to the VU meter.
  - FFT math turns off automatically when closed, and throttles down to 2 fps automatically when left open in silence (snapping straight back to 50 fps the moment audio resumes).
- **Album-Art Ambient Knob LEDs & Govee LAN Room Sync (`k15_lights.h` + `Lights` UI):**
  - Extracts vibrant **Primary + Accent** colors directly from the decoded 240×240 album cover (zero extra decode overhead) and smoothly crossfades all **6 addressable WS2812 knob LEDs** (`/dev/ws2812_pwm`) in **Gradient** (6-LED gradient), **Split** (left/right dual-tone), or **Solid** mode while respecting FiiO's `RGB_LEVEL` brightness.
  - Optionally syncs **Govee LAN-enabled room lights** directly from the K15 over local UDP (zero cloud, PC stays off) — strictly checking each light's live `devStatus` (`onOff == 1`) first so lights that are turned off are never woken up. Supports persistent per-device color roles (**`Auto`**, **`Primary`**, **`Accent`**, **`Blend`**) so turning off one light never flips another lamp's color, plus optional local friendly aliases in `lights.conf`.
  - Dedicated **`Lights`** button in the top-right corner of the FFT (or USB Now Playing) opens a non-blocking FiiO-styled touchscreen control panel with live color previews, knob mode tiles, background Govee LAN discovery (DHCP-proof hardware device IDs), per-device role cycling, and 2-page toggles for up to 8 lights (saved locally to `/usr/data/spotify/lights.conf`).
- **Windows PC USB DAC Companion (`pc/k15-pc-sync/` in Rust + PowerShell fallback):**
  - Native **Rust** silent Windows background app (`k15-pc-sync.exe`, ~1.1 MB binary, event-driven sticky WinRT SMTC session selector, `#![windows_subsystem = "windows"]` with zero console window — staged into `%LOCALAPPDATA%\FiiO-K15-Sync` with Task Scheduler auto-recovery, plus a zero-compiler PowerShell fallback in `pc/k15-pc-sync.ps1`).
  - Automatically targets the **FiiO K15** Windows audio endpoint for WASAPI loopback FFT (`--device k15`, falling back cleanly to the default output; override with `--device <name|auto>` or pin a player with `--app <name>`), with adaptive FFT window sizing (`1024`–`8192`) for high sample rates (`48`–`384 kHz`).
  - Streams track title, artist, album, source app, playback rate, seekability, progress, and square-cropped 240×240 album art over LAN (`TCP 15442`) from **any** Windows media app whenever the K15 is on **USB DAC** mode.
  - Drives the exact same **WS2812 knob LEDs** and **ON-only Govee LAN room lights** in USB mode, adds a pixel-faithful stock-FiiO **USB Now Playing** screen (edge-to-edge 240×240 cover with smooth crossfades, full UTF-8 typography, smooth pause-freezing marquee, speed-aware **tap- and drag-to-seek progress bar**, tap 3rd metadata row to cycle **Album / Source / Format**, **tap album art to toggle Simplified Synced Lyrics view** with song-title-sized live LRCLIB lyrics on the right and left-side scrub bar, optional `auto_usb=1` & `ambient_bg=1` in `lights.conf`, live FiiO top bar, translucent **live Volume HUD**, and `Lights` / `FFT` icons), routes **FiiO IR remote** buttons straight back to Windows playback control, and streams on-demand **50 fps Stereo FFT** over UDP (`15443`) calibrated identically to the native Spotify FFT.

---

## Architecture

```text
Phone / Laptop (Spotify App)          Windows PC (USB DAC Mode, optional)
    │ Spotify Connect (mDNS/LAN)          │ k15-pc-sync.exe (Rust, ~2.8 MB RAM)
    │                                     │ TCP :15442 (SMTC art/meta + IR cmds)
    ▼                                     │ UDP :15443 (on-demand 50fps WASAPI FFT)
┌─────────────────────────────────────────┼───────────────────────────────────┐
│ K15+ on FiiO K15 (Ingenic X2000 MIPS32r2 FP64 NaN-2008, Linux 4.4.94)       │
│                                         ▼                                   │
│  librespot (Linux 4.4 patched) ──▶ k15-vumeter ──▶ aplay (hw:0,4 → AK4497S) │
│   │                                  ├──▶ /ui mq (native dual VU meters)    │
│   │                                  └──▶ /dev/shm/k15-fft.bin (50fps L/R)  │
│   │                                                                         │
│   └──▶ k15-spotbridge (352 KB RAM) ◀── TCP :15442 / UDP :15443 (PC USB)     │
│          ├──▶ /ui mq (stock UI track, cover, progress)                      │
│          ├──▶ /dev/ws2812_pwm (6 front knob RGB LEDs, smooth crossfade)     │
│          ├──▶ UDP :4003 (Govee LAN ON-only room lights)                     │
│          ├──◀ fiio_ui.log (touch controls) & /dev/input/event0 (IR remote)  │
│          └──◀ /tmp/k15-pc-ctl.sock (USB Now Playing touch controls)         │
│                                                                             │
│  k15-spec (1.7 MB RAM, /dev/fb0 pages 1–2, SourceHanSans, all 7 themes)     │
│    ├── 50 fps Stereo L/R Hz/dB FFT (Streaming & USB DAC modes)              │
│    ├── Pixel-faithful FiiO USB Now Playing screen + live Volume HUD         │
│    └── Minimalist FiiO Lights picker UI (Knobs + Govee LAN discovery)       │
└─────────────────────────────────────────────────────────────────────────────┘
```

For full protocol details, ABI notes, and the MIPS32 binary patch writeup, see [docs/TECHNICAL.md](docs/TECHNICAL.md).

---

## Prerequisites

- **FiiO K15** on your local network (tested on firmware **v159**; check *Settings → Network* for its IP address).
- **Spotify Premium** account (required by `librespot` for Spotify Connect).
- **Build machine** (Windows, Linux, or macOS) with:
  - **Python 3.10+** (used for `patch_librespot.py` and the pure-Python `adb-shell` deployer)
  - **Zig** (tested with Zig `0.17.1`; `build.ps1` / `build.sh` can use an installed `zig` or download a portable copy automatically—no Docker or WSL needed!)
  - Internet access during build to fetch `stb_image.h`, `stb_image_write.h`, `stb_truetype.h`, and the upstream [`DiamondBond/q2-librespot`](https://github.com/DiamondBond/q2-librespot/releases) release zip (this repo redistributes **no** FiiO proprietary files and **no** prebuilt third-party binaries).

---

## Quick Start

### 1. Clone & Build

**Windows (PowerShell):**
```powershell
git clone https://github.com/Bepsiii/fiio-k15-plus.git
cd fiio-k15-plus
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

**Linux / macOS:**
```bash
git clone https://github.com/Bepsiii/fiio-k15-plus.git
cd fiio-k15-plus
./build.sh
```

This builds all 4 static MIPS32r2 FP64 NaN-2008 binaries (`k15-spotctl`, `k15-spotbridge`, `k15-vumeter`, `k15-spec`) and patches `q2-librespot` into `out/`.

### 2. Deploy to Your K15 (Zero-Flash)

Set `K15_HOST` to your K15's IP address (*Settings → Network* on the K15), then install:

**Windows (PowerShell):**
```powershell
$env:K15_HOST = "YOUR_K15_IP"
powershell -ExecutionPolicy Bypass -File .\deploy.ps1 install
```

**Linux / macOS:**
```bash
export K15_HOST=YOUR_K15_IP
./deploy.sh install
```

> [!TIP]
> Start with **low volume** on your K15 the first time you cast!

### 3. Cast & Enjoy

1. Open Spotify on your phone or laptop (same network) → **Devices / Connect** → select **FiiO K15**.
2. Hit Play—your K15 automatically switches to `Streaming`, displays the cover art & track metadata on FiiO's native UI, and plays 24-bit `S24_3LE` audio through the AK4497S DACs.
3. Once running, **your PC can stay completely off**.

### Day-to-Day Controls

| Where | Action | Result |
|---|---|---|
| **Stock Streaming Screen** | Tap Prev / Play-Pause / Next, or drag progress bar | Controls Spotify directly |
| **FiiO IR Remote** | Play/Pause, Next, Previous | Controls Spotify directly (even from other screens) |
| **Stock VU Meter Screen** | **Tap** anywhere below the top bar | Slides open the 50 fps Stereo L/R Hz/dB FFT |
| **FFT Screen** | **Tap** anywhere (outside `Lights`) | Toggles Stereo Split Bars ↔ Stereo Dual Curves |
| **FFT Screen** | Tap **`Lights`** (top-right pill) | Opens the Knob LED & Govee LAN Lights control panel |
| **FFT / Lights Screen** | **Swipe** (any direction) or press **Menu** | Slides back to the stock VU meter |
| **USB DAC Screen** | **Double-tap** below top bar (or single-tap VU meter) | Opens the FiiO-styled **USB PC Now Playing** screen (tap/drag progress bar to seek, tap 3rd row to cycle Album/Source/Format, tap cover art for Simplified Synced Lyrics view) |
| **Lights Screen (Govee cards)** | Tap card / tap the role pill on the right | Toggles sync for that light, or cycles its persistent color role (`Auto` / `Prim` / `Acc` / `Mix`) |
| **USB DAC Mode (IR Remote)** | Play/Pause, Next, Previous | Controls active Windows PC media playback via SMTC |

Tap the cover to switch between transport controls and Simple mode. Tap the lyrics pane to reveal the controls again. In Simple mode, the volume overlay keeps lyrics visible. The left progress bar previews the matching line as you scrub.

The native Windows companion looks up track metadata on LRCLIB over HTTPS when tracks change, including when the lyrics panel is hidden. Start it with `--no-lyrics` to disable lookups. See [Security & Safety Notes](SECURITY.md) for details.

With `auto_usb=1`, closing the player keeps it closed across pause/resume and brief reconnects. A stop of at least 1.5 seconds or an input change rearms automatic opening. The Format row reports the Windows shared mix rate, which can differ from the recording's sample rate.

If discovery finds a different device at a saved address, the old entry keeps its alias and role with `-` as its unresolved address. Scan again when the original light is reachable. The picker never sends a power command.

### Optional: Windows PC USB DAC Companion (Auto-Start Silently on Login)

To sync your PC's currently playing track, album art, knob LEDs, Govee lights, 50 fps USB FFT, and FiiO IR remote while in **USB DAC** mode (automatically compiles & installs the native **Rust** `k15-pc-sync.exe` if Cargo is installed, or falls back to PowerShell):

```powershell
# Build (if Rust/Cargo is present), install & launch silent Windows Scheduled Task:
powershell -ExecutionPolicy Bypass -File .\pc\install-autostart.ps1 -K15Host YOUR_K15_IP

# Remove autostart and stop helper:
powershell -ExecutionPolicy Bypass -File .\pc\uninstall-autostart.ps1
```

### Managing / Uninstalling

```powershell
# Restart after a K15 reboot or power outage:
.\deploy.ps1 start

# Check running processes, RAM, and logs:
.\deploy.ps1 status

# Stop without deleting files:
.\deploy.ps1 stop

# Completely remove /usr/data/spotify/ (100% back to stock):
.\deploy.ps1 uninstall
```
*(Same subcommands work with `./deploy.sh` on Linux/macOS.)*

---

## Known Limitations

- **Does not auto-start after a full K15 reboot:** By design, no firmware or init scripts are modified. If the K15 loses power or reboots, run `deploy.ps1 start` / `deploy.sh start` once (takes ~2 seconds).
- **Top-left icon reads `ROON`:** `k15-spotbridge` reports `"work_mode": "ROON"` to FiiO's stock `mq_ui` because that is the stock Streaming work mode that enables all four native transport controls (Previous, Play/Pause, Next, and Seek).
- **Liked Songs / large playlist track selection bug (upstream `librespot`):** In `librespot 0.8.0` ([librespot #1849](https://github.com/librespot-org/librespot/issues/1849)), tapping a track deep inside a large Liked Songs list from the mobile Spotify app may start from the first track instead (`Failed to resolve index by Some(Uri(""))`). **Workaround:** use **Add to Queue** on the track or start playback from an album/desktop client until upstream merges a fix.
- **No lossless Spotify (24-bit/44.1 kHz FLAC):** Upstream `librespot` supports up to 320 kbps Ogg Vorbis (decoded and dithered to native 24-bit `S24_3LE` for the K15's DAC). Spotify's official headless *Soloist* client does not ship MIPS binaries.

---

## Credits & Acknowledgements

This project builds on the awesome reverse-engineering and open-source work of others:

- **[`aundhe1m/fiio-k15-doom`](https://github.com/aundhe1m/fiio-k15-doom)** — Documented the FiiO K15's Ingenic X2000 ABI (`MIPS32r2, o32, FP64, NaN-2008`), `/dev/fb0` 3-page layout, `axs_ts` touch mapping, `hw:0,4` `S24_3LE` audio sink, GPIO `PC28` DAC enable, `/player` POSIX message queue input switching, and stock ADB access.
- **[`DiamondBond/q2-librespot`](https://github.com/DiamondBond/q2-librespot)** & **[`librespot-org/librespot`](https://github.com/librespot-org/librespot)** — Hard-float Ingenic X2000 `librespot` build with `--control-socket` and `--status-file` (plus automatic cover fetching).
- **[`nothings/stb`](https://github.com/nothings/stb)** — `stb_image.h`, `stb_image_write.h`, and `stb_truetype.h` (MIT / Public Domain).

## License

MIT License — see [LICENSE](LICENSE).
