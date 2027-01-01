# K15+ for the FiiO K15

[![K15+ CI](https://github.com/Bepsiii/fiio-k15-plus/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Bepsiii/fiio-k15-plus/actions/workflows/ci.yml) · [v1.6.2 changes](CHANGELOG.md) · Stock firmware v159 · [MIT](LICENSE)

Play Spotify straight from the K15 with your PC off, or give the USB DAC screen album art, touch controls and synced lyrics from Windows. Both modes include a stereo spectrum visualiser and lighting that follows the artwork.

![USB Now Playing with original Northern Lights artwork, track details, seek bar and playback controls](docs/screenshots/usb-now-playing.png)

**[Install K15+](docs/INSTALL.md)** · [Features](#features) · [Screenshots](#screenshots) · [Quick start](#quick-start) · [Q&A](#qa) · [Troubleshooting](docs/GUIDE.md#troubleshooting) · [Technical notes](docs/TECHNICAL.md)

> [!IMPORTANT]
> **Turn the volume down before first playback.** Use a trusted home network. The LAN controls have no login or encryption. Read [Security and privacy](SECURITY.md) before installing.
>
> K15+ is an unofficial hobby project, provided as-is without warranty or affiliation with FiiO, Spotify or Govee. It runs in userspace without flashing firmware. A full reboot stops it.

## Features

| | Spotify Connect | USB DAC with Windows |
|---|---|---|
| **What you need** | Spotify Premium and a network connection | A USB cable, the Windows companion and a LAN connection |
| **Playback** | Pick **FiiO K15** in Spotify. Your PC can stay off. | Windows sends audio over USB. The companion sends screen data over the LAN. |
| **Now Playing** | FiiO's Streaming screen with artwork and progress | Scrolling titles, artwork crossfades and an optional blurred backdrop |
| **Controls** | Touch, seek and the FiiO IR remote | Touch, drag-to-seek and IR where the Windows app supports them |
| **Lyrics** | Unavailable on the stock Streaming screen | Simple mode shows the current and next lines as you play or scrub |
| **Visuals** | Stock VU meters and 50 fps stereo FFT | On-demand stereo FFT from Windows loopback |
| **Lighting** | Six knob LEDs and up to eight Govee lights | The same lighting options using artwork from Windows |

The Windows companion looks up lyrics on [LRCLIB](https://lrclib.net/) by default, even when Simple mode is closed. Add `-NoLyrics` to the installer to [opt out before first launch](docs/GUIDE.md#launching-without-lyrics).

## Screenshots

These previews use the v1.6.2 renderer at **1020 × 240** with sample artwork, text, lighting and audio data. The K15 supplies the live status bar on the device. The browser preview uses the embedded page with simulated readings.

### Simple mode

Tap the cover to show lyrics. The plain background is the default. Tap the lyrics to return to the controls, or tap the third line of track details to cycle through album, source and Windows mix format.

![Simple mode with a plain background, current and upcoming text, and a left-side scrub bar](docs/screenshots/simple-lyrics.png)

### Stereo spectrum

Tap the plot to switch between bars and curves. The K15 remembers your choice.

![Stereo frequency bars and peak indicators](docs/screenshots/fft-bars.png)

### Lights

Pick **Gradient**, **Split** or **Solid** for the knobs. Assign Primary, Accent, Blend or Auto to each room light. K15+ checks power before sending colour updates and skips lights that are off or unreachable.

![Knob lighting controls and two sample room lights](docs/screenshots/lights.png)

<details>
<summary>More display previews · Curves, compact volume and alternative Lights layouts</summary>

**Stereo curves**

![Left and right frequency curves](docs/screenshots/fft-curves.png)

**Compact volume in Simple mode**

![Compact volume display leaving both lyric lines visible](docs/screenshots/simple-volume.png)

**Knob lighting with Govee hidden**

![Centred knob controls with Govee disabled](docs/screenshots/knob-only.png)

**Eight-light layout**

![First page of a two-page light list](docs/screenshots/lights-page.png)

**Compact volume in Lights**

![Volume indicator in the Lights header](docs/screenshots/lights-volume.png)

</details>

### Web configurator

Open `http://YOUR_K15_IP:15444` on your home network. Choose the stock volume screen, a compact overlay or the top bar. Adjust lyric timing and backdrop strength, preview custom LED colours, manage Govee lights, or check CPU, memory and uptime.

<details>
<summary>View the web configurator and Color Studio</summary>

![Web configurator with example system readings, playback, display options and six-LED preview](docs/screenshots/web-configurator.png)

</details>

## Quick start

For a first installation, follow the **[step-by-step guide](docs/INSTALL.md)**. It covers prerequisites, finding the K15 and checking playback.

With Git and Python 3.10+ installed, clone the repo and replace `YOUR_K15_IP` with the IP shown in **Settings → About K15** (or in the **FiiO Control** app):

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

For the optional Windows companion, install Rust, Visual Studio C++ Build Tools and the Windows SDK. This command also enables automatic startup at login.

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

### Does K15+ change the audio?

**USB DAC** audio still travels directly from Windows to the K15 over USB. The companion reads Windows media controls and uses a WASAPI loopback copy while the spectrum is open. Your player, Windows mixer and DAC settings still determine the output format.

**Spotify Connect** uses `librespot` to decode a stream of up to 320 kbps into 24-bit PCM. The `k15-vumeter` tap forwards those PCM bytes unchanged to ALSA `hw:0,4`. The Spotify volume slider can still change software gain before the tap. Start with the K15 volume low.

### Do I need the Windows companion?

Only for the extra USB DAC features. Spotify Connect runs on the K15. For USB playback, the companion can [target the K15 audio endpoint or prefer a particular app](docs/GUIDE.md) with `--device k15` and `--app spotify`.

### Does it affect Roon Ready or other inputs?

K15+ leaves the stock input software, filters and PEQ in place. Spotify and Roon Ready can compete for the same playback device. Stop or disconnect one before starting the other.

### What gets installed, and what happens after a reboot?

K15+ lives in `/usr/data/spotify/` and uses `/tmp` and `/dev/shm` for runtime data. Spotify artwork also uses FiiO's existing `/usr/data/fiio/cover.jpg`. Firmware partitions and startup scripts stay unchanged.

After a full reboot, run the deploy script with `start`. Use `uninstall` to remove the K15+ directory. The [cleanup guide](SECURITY.md) covers the separate Windows login task. Future firmware changes may require a K15+ update.

### How much memory and storage does it use?

Earlier v159 idle and web checks recorded roughly 0.4 MiB resident for the bridge, 1.8 MiB for the renderer and 9.7 MiB for `librespot`. These are examples. Playback, artwork and other FiiO services affect memory use.

The bridge samples system readings at most once a second and stops after ten seconds without web requests. Audio caching is disabled. Logs and temporary offline data use RAM. Persistent writes include Spotify credentials and volume, saved settings and changed Spotify covers.

### Can I turn off optional features?

- **Govee** — Switch off **Enable Govee** in the browser to hide the device list and expand the knob controls.
- **Lyrics** — Use `-NoLyrics` with the Windows installer or `--no-lyrics` with the executable.
- **Web configurator** — Set `web_enable=0` in `/usr/data/spotify/lights.conf`. The bridge closes the listener and existing web clients when it loads the change.
- **Spotify** — Leave the K15 unselected in Spotify to use USB features alone. The Spotify service stays idle.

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

## License

MIT — see [LICENSE](LICENSE). Third-party projects keep their own licenses.
