# K15+ for the FiiO K15

[![K15+ CI](https://github.com/Bepsiii/fiio-k15-plus/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Bepsiii/fiio-k15-plus/actions/workflows/ci.yml) · [v1.6.0](CHANGELOG.md) · Tested on stock firmware **v159**

An unofficial companion mod for the **FiiO K15** that adds standalone Spotify Connect, a 50 fps stereo FFT visualiser, album-art ambient lighting (knob LEDs + Govee LAN), a lightweight on-device web configurator, and a Windows USB DAC companion with synced lyrics — all running in userspace without flashing firmware or modifying FiiO's system files.

[Features](#features) · [Screenshots](#screenshots) · [Quick start](#quick-start) · [User guide](docs/GUIDE.md) · [Troubleshooting](docs/GUIDE.md#troubleshooting) · [K15 notes](docs/FINDINGS.md) · [Technical reference](docs/TECHNICAL.md)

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
- **Built-in Web Configurator (`http://YOUR_K15_IP:15444`):** Embedded directly inside `k15-spotbridge` (zero extra daemons, ~0% idle CPU, ~420 KB total bridge RAM). Shows live K15 CPU/RAM/uptime, Now Playing + transport controls, volume display style (`Stock FiiO` / `Compact` / `Top Bar`), blurred backdrop intensity, custom static lighting Color Studio with live 6-LED knob preview + presets, and full Govee LAN management (or one click to hide/disable Govee completely).
- **Windows companion:** Tiny native Rust app (~1.2 MB, no console window) that can auto-start silently at login, target your K15 audio output (`--device k15`), or prefer a specific player (`--app spotify`).
- **Easy to revert:** Runs entirely from `/usr/data/spotify/` and `/tmp`. Rebooting the K15 stops it cleanly, and `uninstall` wipes it back to stock.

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

You'll need a FiiO K15 on your home network, Git, and Python 3.10+ (with `venv`). Spotify Connect requires Spotify Premium. For the native Windows USB companion, install Rust/Cargo and the MSVC build tools (or use the PowerShell fallback — see the [user guide](docs/GUIDE.md#installation)).

Clone the repo and replace `YOUR_K15_IP` with the IP shown in **Settings → Network** on your K15:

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

## Docs

| Doc | What's inside |
|---|---|
| [User guide](docs/GUIDE.md) | Setup, gestures, Windows flags, Govee setup, `lights.conf`, updates, and troubleshooting |
| [K15 notes](docs/FINDINGS.md) | What we figured out on stock v159 and what builds on `aundhe1m`'s earlier work |
| [Technical reference](docs/TECHNICAL.md) | ABI, clock patch, stock queues, framebuffer layout, audio/FFT, LAN protocol, lighting |
| [Testing & dev notes](docs/TESTING.md) | Source map, local C/Rust test commands, CI coverage, and hardware test checklist |
| [Security & privacy](SECURITY.md) | Local network exposure, LRCLIB lyric lookups, storage locations, and full cleanup |
| [Changelog](CHANGELOG.md) | Release history from v1.0.0 to v1.6.0 |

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
