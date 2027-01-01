# K15+ for the FiiO K15

[![K15+ CI](https://github.com/Bepsiii/fiio-k15-plus/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Bepsiii/fiio-k15-plus/actions/workflows/ci.yml) · [v1.6.2](CHANGELOG.md) · Tested on stock firmware **v159** · [MIT](LICENSE)

Play Spotify straight on the FiiO K15 with your PC off, or upgrade USB DAC mode with album art, touch controls, and synced lyrics from Windows — plus a 50 fps stereo FFT visualiser, artwork-matched lighting, and a lightweight web configurator, all running in userspace without flashing firmware.

![K15+ running on a FiiO K15 with album-art-matched knob LEDs and Govee room lighting](docs/screenshots/hero.jpg)

**[Install guide](docs/INSTALL.md)** · [Features](#features) · [Screenshots](#screenshots) · [Quick start](#quick-start) · [Q&A](#qa) · [Troubleshooting](docs/GUIDE.md#troubleshooting) · [Technical reference](docs/TECHNICAL.md)

> [!IMPORTANT]
> **Start with the volume low** and only run K15+ on a trusted home network (its LAN controls have no login or encryption — skim [SECURITY.md](SECURITY.md) first).
>
> K15+ is an unofficial hobby project provided as-is with no warranty, and isn't affiliated with FiiO, Spotify, or Govee. It runs entirely in userspace without flashing firmware, so a full reboot stops it cleanly.

## Features

| | Spotify Connect (on the K15) | USB DAC (with Windows companion) |
|---|---|---|
| **What you need** | Spotify Premium + home Wi-Fi/Ethernet | Normal USB cable + Windows companion on the same LAN |
| **Playback** | Pick **FiiO K15** in Spotify — streams right on the DAC with your PC off | Normal USB audio from Windows; companion handles screen data over LAN |
| **Now Playing** | FiiO's stock Streaming screen with cover art and progress | Scrolling titles, artwork crossfades, and an optional blurred backdrop |
| **Controls** | Stock touch buttons, seek slider, and FiiO IR remote | Touch controls, drag-to-seek, and FiiO IR remote (where supported by your app) |
| **Lyrics** | Not available on FiiO's stock Streaming screen | **Simple mode** shows live synced lyrics + next line (updates while scrubbing) |
| **Visuals** | Stock dual analog VU meters + 50 fps stereo FFT | On-demand 50 fps stereo FFT from Windows loopback |
| **Lighting** | 6 front knob LEDs + up to 8 Govee LAN room lights | Same knob LEDs + Govee sync driven by your PC's album art |

> **Heads up on lyrics:** The Windows companion fetches synced lyrics from [LRCLIB](https://lrclib.net/) by default when tracks change, even if Simple mode isn't open. Add `-NoLyrics` to the installer to [turn this off from first launch](docs/GUIDE.md#launching-without-lyrics).

## Screenshots

Rendered with the v1.6.2 UI at the K15's native **1020 × 240** resolution using sample artwork, text, lighting, and audio data (on the real DAC, FiiO's live status bar sits across the top; the browser preview uses simulated readings).

### USB Now Playing

Drag the progress bar to seek, tap the third line to cycle between album, source app, and Windows mix format, or tap the cover art to switch to Simple lyrics mode.

![USB Now Playing with Northern Lights sample artwork, track details, seek bar and playback controls](docs/screenshots/usb-now-playing.png)

### Simple mode

Tap the cover art for synced lyrics on the right and a left-side scrub bar (plain background is the default). Tap the lyrics to bring full controls back, or tap the third metadata line to cycle between album, source app, and Windows mix format.

![Simple mode with a plain background, current and upcoming lyrics, and a left-side scrub bar](docs/screenshots/simple-lyrics.png)

### Stereo spectrum

Tap anywhere on the plot to toggle between split L/R bars and overlaid stereo curves — your choice is saved automatically.

![Stereo frequency bars and peak indicators](docs/screenshots/fft-bars.png)

### Lights

Choose **Gradient**, **Split**, or **Solid** for the front knobs, and set per-light color roles (**Auto**, **Primary**, **Accent**, or **Blend**) for your Govee room lights. K15+ checks live power first and skips any light that is off or unreachable.

![Knob lighting controls and two sample room lights](docs/screenshots/lights.png)

<details>
<summary>More display previews — curves, compact volume, and extra Lights layouts</summary>

**Stereo curves**

![Left and right frequency curves](docs/screenshots/fft-curves.png)

**Compact volume in Simple mode**

![Compact volume overlay leaving both lyric lines visible](docs/screenshots/simple-volume.png)

**Knob lighting with Govee hidden**

![Centered knob controls with Govee disabled](docs/screenshots/knob-only.png)

**Eight-light layout**

![First page of a two-page light list](docs/screenshots/lights-page.png)

**Compact volume in Lights**

![Volume indicator in the Lights header](docs/screenshots/lights-volume.png)

</details>

### Web configurator

Open `http://YOUR_K15_IP:15444` from any phone or PC on your home network to switch volume styles (`Stock FiiO` / `Compact` / `Top Bar`), dial in lyric timing and backdrop glow, pick custom static LED colors with a live 6-LED preview, manage Govee lights, or glance at live K15 CPU, RAM, and uptime.

<details>
<summary>Preview the web configurator and Color Studio</summary>

![Web configurator with sample system readings, playback, display options, and 6-LED preview](docs/screenshots/web-configurator.png)

</details>

## Quick start

**New to Git or PowerShell?** Follow the plain-English **[step-by-step install guide](docs/INSTALL.md)** instead — it walks through everything from finding your K15's IP to verifying playback.

Already have Git and Python 3.10+ installed? Clone the repo and swap `YOUR_K15_IP` for the IP shown in **Settings → About K15** (or the **FiiO Control** app):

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

To also install the optional silent Windows USB companion (auto-starts at login; requires Rust, Visual Studio C++ Build Tools, and the Windows SDK for the native `.exe`):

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

### Does K15+ touch my audio or degrade sound quality?

**USB DAC mode:** Not at all. Audio still goes straight from Windows to the K15 over USB — the companion only reads Windows media info (SMTC) and taps a read-only WASAPI loopback copy *while the FFT screen is open*. Your player, Windows mixer, and DAC settings stay completely in charge of the audio.

**Spotify Connect mode:** `librespot` decodes up to 320 kbps Ogg Vorbis into 24-bit PCM, and `k15-vumeter` passes every PCM byte untouched to ALSA `hw:0,4` (no resampling or extra DSP). Spotify's in-app volume slider still adjusts `librespot`'s software gain if you turn it down, so leave it at 100 and start with the K15 knob low.

### Do I need the Windows companion?

Only if you want the extra USB DAC screen features. Spotify Connect runs straight on the K15 with your PC off. For USB mode, the companion also supports `--device k15` and `--app spotify` to target your K15 output or prefer a specific player (see the [user guide](docs/GUIDE.md#windows-companion)).

### Does it affect Roon Ready or other inputs?

Nope — FiiO's built-in inputs, filters, and PEQ stay untouched. Because Spotify Connect and Roon Ready share the same playback hardware, just stop or disconnect one before starting the other.

### Why run in userspace instead of flashing custom firmware?

Safety and easy updates. Everything lives in `/usr/data/spotify/` with temporary runtime files in RAM (`/tmp` and `/dev/shm`), plus FiiO's existing `/usr/data/fiio/cover.jpg` for Spotify artwork — firmware partitions and startup scripts are never touched.

That means a full reboot stops K15+ right away (run `deploy` with `start` to bring it back), `uninstall` wipes `/usr/data/spotify/` cleanly (see [SECURITY.md](SECURITY.md) for removing the separate Windows task), and official FiiO firmware updates won't get tripped up by a modded image (though future FiiO updates may need a K15+ update to match).

### How much RAM and storage does it use?

Very little — on stock v159 during light idle/web use, the bridge sits around ~0.4 MB, the renderer around ~1.8 MB, and `librespot` around ~9.7 MB (actual usage varies with playback, artwork, and active FiiO services).

Web CPU/RAM readings are only sampled while a browser is open (stopping 10 seconds after you close the tab). Audio caching is disabled and logs/offline caches stay in RAM; the only persistent writes are your Spotify login + saved volume, `lights.conf`, and changed 240×240 Spotify covers.

### Can I turn off features I don't use?

- **Govee:** Flip **Enable Govee** off in the web configurator to hide Govee controls, stop scans/syncs, and give knob lighting the full width of the Lights screen.
- **Lyrics:** Pass `-NoLyrics` to `pc\install-autostart.ps1` (or `--no-lyrics` to `k15-pc-sync.exe`).
- **Web configurator:** Set `web_enable=0` in `/usr/data/spotify/lights.conf` — once reloaded, the bridge closes port `15444` and any active browser connections.
- **Spotify:** Simply don't pick the K15 in Spotify if you only want USB DAC features — `librespot` just sits idle.

## Docs

| Doc | What's inside |
|---|---|
| [Step-by-step install guide](docs/INSTALL.md) | Beginner-friendly walkthrough from finding your K15 IP to opening the Web Configurator |
| [User guide](docs/GUIDE.md) | Gestures, Windows flags, Govee setup, `lights.conf`, updates, and troubleshooting |
| [K15 notes](docs/FINDINGS.md) | What we figured out on stock v159 and what builds on `aundhe1m`'s earlier work |
| [Technical reference](docs/TECHNICAL.md) | ABI, clock patch, stock queues, framebuffer layout, audio/FFT, LAN protocol, lighting |
| [Testing & dev notes](docs/TESTING.md) | Source map, local C/Rust test commands, CI coverage, and hardware test checklist |
| [Security & privacy](SECURITY.md) | Local network exposure, LRCLIB lyric lookups, storage locations, and full cleanup |
| [Changelog](CHANGELOG.md) | Release history and maintenance notes |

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

## Support (optional)

K15+ is completely free and open source — donations are **100% optional** and never required to use any part of it. If it's been useful on your desk and you'd like to buy me a coffee, you can leave a tip on [Ko-fi](https://ko-fi.com/bepsiiiiiiii) *(just an optional tip, never paid support or a warranty)*.

## License

MIT — see [LICENSE](LICENSE). Third-party projects keep their own licenses.
