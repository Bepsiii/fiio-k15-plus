# K15+ for the FiiO K15

[![K15+ CI](https://github.com/Bepsiii/fiio-k15-plus/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Bepsiii/fiio-k15-plus/actions/workflows/ci.yml) · [v1.6.1](CHANGELOG.md) · Tested on stock firmware **v159**

An unofficial companion mod for the **FiiO K15** that adds standalone Spotify Connect, a 50 fps stereo FFT visualiser, album-art ambient lighting (knob LEDs + Govee LAN), a lightweight on-device web configurator, and a Windows USB DAC companion with synced lyrics — all running in userspace without flashing firmware or modifying FiiO's system files.

[Features](#features) · [Screenshots](#screenshots) · [Install guide](docs/INSTALL.md) · [Q&A](#qa) · [User guide](docs/GUIDE.md) · [Troubleshooting](docs/GUIDE.md#troubleshooting) · [Technical reference](docs/TECHNICAL.md)

> [!WARNING]
> **Hobby project / use at your own risk.**
>
> K15+ is an unofficial experiment and is not affiliated with FiiO, Spotify, or Govee. It's provided as-is with no warranty — I'm not responsible for bricked hardware, blown headphones/speakers, firmware quirks, or account issues. **Always start with the volume low**, only run it on a trusted home network, and skim [SECURITY.md](SECURITY.md) before installing.

> **Heads up on lyrics:** The Windows companion fetches synced lyrics from [LRCLIB](https://lrclib.net/) by default when tracks change (even if the lyrics screen isn't open). You can turn this off with `--no-lyrics` — see [SECURITY.md](SECURITY.md#lyrics).

## Features

| Feature | Spotify Connect (on the K15) | USB DAC (with Windows companion) |
|---|---|---|
| **Playback** | Pick **FiiO K15** in Spotify — streams straight on the DAC with your PC off | Normal USB audio from Windows; companion syncs display/controls over LAN |
| **Now Playing** | Uses FiiO's stock Streaming screen (cover art, track info, progress bar) | FiiO-styled USB Now Playing screen (art crossfades, scrolling titles, album/app/mix-rate row) |
| **Controls** | Stock touchscreen, seek slider, and FiiO IR remote | Touch controls, drag-to-seek preview, and FiiO IR remote |
| **Lyrics** | Not available on the stock Streaming screen | **Simple mode** shows live synced lyrics + next line (updates while scrubbing) |
| **Visuals** | Stock dual analog VU meters + 50 fps stereo FFT | On-demand 50 fps stereo FFT from Windows loopback |
| **Lighting** | 6 front knob RGB LEDs + optional Govee LAN room lights | Same knob LEDs + Govee sync driven by your PC's album art |

**A few extra touches:**

- **Spectrum visualiser:** Tap to switch between 32 L/R split bars and overlaid stereo curves (saved automatically). Uses FiiO's built-in font, live status bar, all 7 light/dark themes, and a volume HUD that stays out of the way of lyrics and lighting controls.
- **Lighting:** Knob modes for **Gradient**, **Split**, or **Solid**, plus up to 8 Govee LAN lights with per-light color roles (**Auto**, **Primary**, **Accent**, **Blend**). Strictly checks live power first so lights that are switched off stay off.
- **Built-in Web Configurator (`http://YOUR_K15_IP:15444`):** Embedded directly inside `k15-spotbridge` (no extra daemon, demand-driven `/proc` telemetry, ~420 KB bridge RAM on v159). Shows live K15 CPU/RAM/uptime, Now Playing + transport controls, volume display style (`Stock FiiO` / `Compact` / `Top Bar`), blurred backdrop intensity, custom static lighting Color Studio with live 6-LED knob preview + presets, and full Govee LAN management (or one click to disable & hide Govee completely).
- **Windows companion:** Tiny native Rust app (~1.2 MB, no console window) that can auto-start silently at login, target your K15 audio output (`--device k15`), prefer a specific player (`--app spotify`), or run with lyrics disabled (`-NoLyrics` / `--no-lyrics`).
- **Easy to revert:** Runs entirely in userspace from `/usr/data/spotify/`, `/tmp`, and `/dev/shm` (plus FiiO's existing `/usr/data/fiio/cover.jpg` for Spotify art). Rebooting the K15 stops it cleanly, and `uninstall` removes `/usr/data/spotify/`.

## Screenshots

Rendered by K15+ v1.4.1 at the K15's native 1020 × 240 resolution using sample track/light data (on the real device, FiiO's live top status bar sits across the top).

**USB Now Playing** — Drag the progress bar to seek, or tap the third line to cycle between album, source app, and Windows mix rate.

![USB playback controls with track details, Windows mix rate and seek bar](docs/screenshots/usb-now-playing.png)

**Simple mode** — Tap the album cover for synced lyrics on the right and a left-side scrub bar. Tap the lyrics to bring the buttons back.

![Simple mode with the current line wrapped above the next line and track details on the left](docs/screenshots/simple-lyrics.png)

**Stereo spectrum** — Tap anywhere on the plot to toggle between bars and curves.

![Paired left and right channel bars on a frequency scale from bass to treble](docs/screenshots/fft-bars.png)

**Lights** — Pick a knob lighting mode and set individual color roles for your Govee lights (only lights that are already ON get updated).

![Gradient knob lighting selected beside two Govee lights with their power states and colour roles](docs/screenshots/lights.png)

<details>
<summary>More screenshots — spectrum curves, volume HUDs, and multi-light layout</summary>

**Spectrum curves**

![Spectrum in curves mode with matching left and right sample signals](docs/screenshots/fft-curves.png)

**Volume overlay in Simple mode**

![Volume overlay on the left with both lyric lines still visible on the right](docs/screenshots/simple-volume.png)

**Lights (multi-device 2-page view)**

![First of two pages showing four Govee lights with different colour roles](docs/screenshots/lights-page.png)

**Volume overlay in Lights**

![Compact volume indicator in the Lights header above the lighting controls](docs/screenshots/lights-volume.png)

</details>

## Quick start

**New to Git/PowerShell?** Follow the plain-English **[Step-by-Step Install Guide](docs/INSTALL.md)** instead.

Already have Git and Python 3.10+ installed? Clone the repo and replace `YOUR_K15_IP` with the IP shown in **Settings → About K15** (or in the **FiiO Control** app):

```sh
git clone https://github.com/Bepsiii/fiio-k15-plus.git
cd fiio-k15-plus
```

### Windows (PowerShell)

```powershell
$env:K15_HOST = "YOUR_K15_IP"
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File .\deploy.ps1 install
powershell -NoProfile -ExecutionPolicy Bypass -File .\deploy.ps1 status
```

To also install the silent Windows USB companion (auto-starts at login):

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\pc\install-autostart.ps1 -K15Host $env:K15_HOST
```

### Linux or macOS

Make sure Zig (`0.17.1` matches CI) is on your `PATH`, then:

```bash
export K15_HOST=YOUR_K15_IP
bash build.sh
bash deploy.sh install
bash deploy.sh status
```

### Trying it out

- **Spotify Connect:** Pick **FiiO K15** in your Spotify app. Open the stock VU meters and tap below the top bar to slide open the spectrum.
- **USB DAC:** Switch the K15 to USB DAC, play something on Windows, and double-tap below the top bar to open USB Now Playing. Tap the album art for synced lyrics.
- **Lights:** Tap **Lights** from the spectrum or USB screen, hit **Scan**, and toggle the lights you want synced.
- **Web configurator:** Open `http://YOUR_K15_IP:15444` in any browser on your LAN to tweak UI options, lyric offset, knob modes, and Govee light aliases/roles without touching ADB.

## Q&A

### Does K15+ touch my normal USB audio signal or degrade sound quality?
**No — not at all.** In USB DAC mode, your PC's audio goes directly over the USB cable into the K15's USB receiver and dual AK4497S DACs completely untouched. The Windows companion (`k15-pc-sync`) never sits in your audio path — it only reads Windows' "Now Playing" metadata (SMTC) and, *only while the FFT screen is open*, listens to a read-only Windows WASAPI loopback copy to send spectrum bars over Wi-Fi/Ethernet.

In standalone Spotify Connect mode, `librespot` decodes 320 kbps Ogg Vorbis to native 24-bit `S24_3LE` PCM (launching at full software volume `100` so you can control loudness cleanly from the K15's knob; Spotify's in-app volume slider still adjusts `librespot`'s software gain if you turn it down). From there, `k15-vumeter` forwards every PCM byte straight through to ALSA `hw:0,4` untouched — zero resampling and zero extra DSP.

### Why run in userspace / RAM instead of flashing custom firmware?
Two big reasons: **lower risk** and **clean FiiO firmware updates**.
- **No firmware flashing & easy to remove:** K15+ never modifies firmware partitions, the root filesystem, boot scripts, or FiiO's `mq_ui` / `mq_player` binaries. Runtime state, caches, logs, and spectrum buffers live in RAM (`/tmp` and `/dev/shm`), and K15+ files stay isolated in `/usr/data/spotify/` (aside from updating FiiO's existing `/usr/data/fiio/cover.jpg` when Spotify art changes). Rebooting the K15 stops K15+ right away; running `uninstall` removes `/usr/data/spotify/`.
- **Clean across official FiiO updates:** Because nothing in the firmware or boot sequence is modified, official FiiO OTA/local firmware updates aren't blocked by a custom firmware image. *(If a future FiiO update changes internal logs, framebuffer layout, or device drivers, K15+ may need an update to match — meanwhile stock playback keeps working normally.)*

### How much of the K15's CPU, RAM, and flash storage does it use?
Very little — the suite was tuned for continuous operation on the K15's 128 MB RAM (~117 MB usable):
- **RAM:** Measured on stock v159 during normal idle/web use, `k15-spotbridge` (bridge + IR + PC server + lighting + embedded web configurator) uses **~420 KB**, `k15-spec` (screen renderer) uses **~1.8 MB**, and `librespot` uses **~9.7 MB** — typically leaving **~50+ MB of available RAM** (exact free RAM varies with active FiiO services and playback).
- **CPU:** Very low idle load. The FFT stops completely when the spectrum screen is closed, `k15-spotbridge` sleeps in `poll()` between lightweight idle checks, web `/proc` telemetry only runs while a browser has polled within the last 10 seconds, and screen updates use per-page dirty rectangles so only changed regions repaint.
- **Flash/NAND care:** `librespot`'s audio cache is disabled, its offline cache is symlinked into RAM (`/tmp`, auto-pruned past 30 min / 1 MB), and logs are size-capped in `/tmp`. The persistent writes on `/usr/data` are your Spotify login + saved Spotify player volume, `lights.conf`, and 240×240 Spotify cover art (`/usr/data/fiio/cover.jpg`, with duplicate-write suppression for unchanged album covers).

### How does desktop / PC usage work? Does my PC need to stay on?
- **For Spotify Connect:** **No — your PC can stay completely off.** Spotify runs directly on the K15's Linux SoC, controlled from your phone/laptop or the K15's touchscreen and IR remote.
- **For USB DAC mode:** Run the optional Windows companion (`k15-pc-sync.exe`). It's a tiny native Rust app (~1.2 MB `.exe`, zero console window, event-driven so ~0% CPU when idle, ~15–20 MB Windows working set) that auto-starts silently at login and streams track info, cover art, synced lyrics, and on-demand FFT from Windows media apps that report to Windows SMTC (such as Spotify Desktop, YouTube/Chrome, TIDAL, Apple Music, VLC, etc.) to the K15 over your LAN.

### Does this affect Roon Ready, AirPlay, Bluetooth, Optical/Coax, or PEQ?
**No.** FiiO's built-in inputs, PEQ, filters, and Roon Ready daemon are untouched. When Spotify Connect is stopped, `librespot` releases `hw:0,4` and stops updating the Streaming UI so Roon Ready and other inputs work normally. (Stop or disconnect Spotify before starting Roon Ready playback, and vice versa.)

### What if I don't own Govee lights (or don't use Spotify)?
Everything is modular:
- **No Govee lights?** Open the Web Configurator (`http://YOUR_K15_IP:15444`) and flip **Enable Govee** off — it cancels any active Govee scan/sync, omits device info from status, disables Govee traffic, and expands Knob Lighting cleanly across the K15's Lights screen.
- **Only want USB DAC mode (no Spotify)?** Just never connect to the K15 in Spotify — `librespot` sits idle in the background while USB Now Playing, Lyrics, FFT, and lighting work normally.

### What happens if the K15 loses power or reboots?
Because K15+ doesn't modify boot scripts, it won't auto-start after a full K15 reboot. Just run `deploy.ps1 start` (or `bash deploy.sh start`) from your computer — takes ~2 seconds and remembers your Spotify login and `lights.conf` settings.

### Can I disable online lyric lookups or the Web Configurator?
Yes to both:
- **Disable lyrics:** Pass `-NoLyrics` to `pc\install-autostart.ps1` (or `--no-lyrics` directly to `k15-pc-sync.exe` — see [SECURITY.md](SECURITY.md#lyrics)).
- **Disable Web Configurator:** Set `web_enable=0` in `/usr/data/spotify/lights.conf` to close port `15444` completely.

## Docs

| Doc | What's inside |
|---|---|
| [Step-by-step install guide](docs/INSTALL.md) | Beginner-friendly walkthrough from finding your K15 IP to opening the Web Configurator |
| [User guide](docs/GUIDE.md) | Gestures, Windows flags, Govee setup, `lights.conf`, updates, and troubleshooting |
| [K15 notes](docs/FINDINGS.md) | What we figured out on stock v159 and what builds on `aundhe1m`'s earlier work |
| [Technical reference](docs/TECHNICAL.md) | ABI, clock patch, stock queues, framebuffer layout, audio/FFT, LAN protocol, lighting |
| [Testing & dev notes](docs/TESTING.md) | Source map, local C/Rust test commands, CI coverage, and hardware test checklist |
| [Security & privacy](SECURITY.md) | Local network exposure, LRCLIB lyric lookups, storage locations, and full cleanup |
| [Changelog](CHANGELOG.md) | Release history from v1.0.0 to v1.6.1 |

## Known quirks & limitations

- **Doesn't auto-start on K15 reboot:** Because nothing in firmware/init is touched, you'll need to run `deploy.ps1 start` / `deploy.sh start` after a full K15 reboot or power cut.
- **Top-left icon says `ROON`:** FiiO's stock Streaming screen only turns on full transport + seek controls in `ROON` work mode, so the bridge uses that label while playing Spotify.
- **320 kbps Spotify:** `librespot` streams 320 kbps Ogg Vorbis and decodes it to 24-bit PCM for the DAC (not lossless FLAC).
- **Windows app quirks:** Metadata, art, seeking, and lyrics depend on what each Windows app reports to SMTC, and the shown mix rate is the Windows shared-mode output rate.
- **Liked Songs bug (upstream `librespot`):** Picking a song deep in a huge Liked Songs list from mobile Spotify can sometimes jump to the first track ([librespot #1849](https://github.com/librespot-org/librespot/issues/1849)). Queueing the track or starting from an album avoids it.

## Credits

**Huge thanks to [aundhe1m](https://github.com/aundhe1m) for [FiiO K15 DOOM](https://github.com/aundhe1m/fiio-k15-doom).** Their [technical docs](https://github.com/aundhe1m/fiio-k15-doom/tree/main/docs/technical) mapped out the X2000 ABI, stock ADB access, framebuffer pages, touch coordinates, message queues, `hw:0,4` audio path, and PC28 DAC enable — none of this would have happened nearly as fast without that groundwork. (You don't need the DOOM firmware installed to run K15+.)

- [DiamondBond/q2-librespot](https://github.com/DiamondBond/q2-librespot) and [librespot](https://github.com/librespot-org/librespot) for the X2000 Spotify Connect build and control/status hooks.
- [nothings/stb](https://github.com/nothings/stb) for image decoding, JPEG encoding, and TrueType font rendering.
- [LRCLIB](https://lrclib.net/) for free, keyless synced lyrics.

## License

MIT — see [LICENSE](LICENSE). Third-party projects keep their own licenses.
