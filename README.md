# K15+ for the FiiO K15

[![K15+ CI](https://github.com/Bepsiii/fiio-k15-plus/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Bepsiii/fiio-k15-plus/actions/workflows/ci.yml) · [v1.4.1](CHANGELOG.md) · Tested on stock firmware **v159**

Play Spotify directly on the K15 with the PC switched off, or use the K15 display and remote to control a Windows music app over your home network. K15+ runs in userspace. It leaves the stock firmware, boot sequence and FiiO applications in place.

[Features](#features) · [Screenshots](#screenshots) · [Quick start](#quick-start) · [Controls and settings](docs/GUIDE.md) · [Troubleshooting](docs/GUIDE.md#troubleshooting) · [K15 findings](docs/FINDINGS.md) · [Technical reference](docs/TECHNICAL.md)

> [!WARNING]
> **EXPERIMENTAL PROOF OF CONCEPT — USE ENTIRELY AT YOUR OWN RISK.**
>
> **K15+** is an unofficial, independent hobby experiment and proof of concept. It is **not affiliated with, endorsed by, or supported by FiiO Electronics Technology Co., Ltd., Spotify AB, or Govee**.
>
> **NO WARRANTY / NO LIABILITY:** The software, documentation, and scripts are provided **"AS IS"** without warranty of any kind. The authors and contributors are **not responsible or liable** for any bricked devices, damaged hardware, blown headphones/IEMs/speakers (always test with volume low!), firmware instability, data loss, voided warranties, network exposure, or third-party account issues. Read [SECURITY.md](SECURITY.md) before proceeding.

> Use a trusted private network. Read [Security and privacy](SECURITY.md) before installing. Start with the physical volume low. The native Windows companion looks up lyrics online by default, even when the lyrics view is closed.

## Features

| What you can do | Spotify Connect on the K15 | Windows USB DAC with the Rust companion |
|---|---|---|
| Play music | Choose **FiiO K15** in Spotify. The K15 streams directly. | Windows sends audio over USB. The companion sends display data over the LAN. |
| See what is playing | FiiO’s own Streaming screen with cover, track details and progress | USB Now Playing with artwork transitions, scrolling titles and a switchable album, app or mix-rate row |
| Control playback | Stock touchscreen, progress slider and FiiO IR remote | Touch controls, seek preview and IR remote where the Windows app supports them |
| Follow lyrics | Unavailable on the stock Streaming page | **Simple mode** shows the current and next line, with a lyric preview while seeking |
| Watch levels | Native dual VU needles plus a 50 fps stereo spectrum | On-demand stereo spectrum from Windows audio loopback |
| Match the room to the cover | Six knob LEDs and optional Govee colour sync | Same lighting controls using the Windows artwork |

**Display and controls**

- Switch between 32 pairs of spectrum bars and overlaid left and right curves. K15+ remembers the view.
- Keep the live FiiO status bar, system font and theme colours on the custom pages. The volume overlay moves out of the way of lyrics and lighting controls.
- Enable automatic USB opening or a soft artwork backdrop independently. Both are off by default.

**Lighting and everyday use**

- Pick Gradient, Split or Solid for the knobs. Assign Auto, Primary, Accent or Blend to each of up to eight Govee lights. Only lights reporting that they are on receive colours.
- Prefer a Windows output and media app independently. The native companion can start silently at sign-in.
- Stop K15+ without removing the installation. After a full K15 reboot, run the start command again.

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

## Quick start

You need a K15 on a trusted LAN, Git, Python 3.10+ with venv support and a build host. Spotify Connect requires Premium. For full USB features use Windows 11 with Rust, Cargo and the MSVC build tools. The [installation guide](docs/GUIDE.md#installation) covers dependencies, the fallback companion and local player archives.

Clone the repository and run the following commands from its root. Replace `YOUR_K15_IP` with the address displayed in **Settings → Network**.

```sh
git clone https://github.com/Bepsiii/fiio-k15-plus.git
cd fiio-k15-plus
```

### Windows PowerShell

```powershell
$env:K15_HOST = "YOUR_K15_IP"
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File .\deploy.ps1 install
powershell -NoProfile -ExecutionPolicy Bypass -File .\deploy.ps1 status
```

For Windows USB playback, install the optional sign-in task on the PC connected to the K15.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\pc\install-autostart.ps1 -K15Host $env:K15_HOST
```

### Linux or macOS

Install Zig on your path first. CI uses `0.17.1`. These commands build and deploy the K15 software.

```bash
export K15_HOST=YOUR_K15_IP
bash build.sh
bash deploy.sh install
bash deploy.sh status
```

### First listen

- **Spotify** — Choose **FiiO K15** in the Spotify device picker. Open the stock VU meters and tap below the status bar for the spectrum.
- **USB** — Select USB DAC on the K15 and send Windows audio to it. Start playback, then double-tap below the status bar. Tap the cover for lyrics.
- **Lights** — Open Lights from the spectrum or USB player. Scan and select the lights you want to follow the cover.

## Documentation

| Guide | What it covers |
|---|---|
| [User guide](docs/GUIDE.md) | Installation, gestures, Windows preferences, lights, upgrades, recovery and removal |
| [Findings on stock v159](docs/FINDINGS.md) | Earlier hardware research, what K15+ observed during playback and how to verify it |
| [Technical reference](docs/TECHNICAL.md) | ABI, clock compatibility, native queues, display geometry, audio, USB protocol and lighting |
| [Development and testing](docs/TESTING.md) | Source map, reproducible checks, CI boundaries and a hardware test checklist |
| [Security and privacy](SECURITY.md) | Network access, lyric requests, persistent data and cleanup |
| [Release history](CHANGELOG.md) | Milestones from v1.0.0 through v1.4.1 |

## Known limitations

- **Reboot** — K15+ does not start at boot. The Windows sign-in task starts the companion only.
- **ROON label** — The stock Streaming screen enables its transport controls for this work mode. Spotify remains the source.
- **Source quality** — The launcher requests 320 kbps Spotify audio. The 24-bit PCM output describes the decoded samples. It does not imply a lossless Spotify stream.
- **App support** — Windows playback controls, metadata, artwork, seeking and synced lyrics depend on the source. The mix rate can differ from the file rate.
- **Large playlists** — If selecting a track deep in Liked Songs starts the first entry, try adding the track to the queue or starting from an album. See [librespot issue #1849](https://github.com/librespot-org/librespot/issues/1849).

## Credits and acknowledgements

**Special thanks to [aundhe1m](https://github.com/aundhe1m) for [FiiO K15 DOOM](https://github.com/aundhe1m/fiio-k15-doom).** Their [technical notes](https://github.com/aundhe1m/fiio-k15-doom/tree/main/docs/technical) documented the K15’s processor and ABI, stock network access, display pages, touch input, message queues, audio routing and PC28 DAC enable. That hardware work gave K15+ a starting point. K15+ runs on stock v159 without installing the DOOM firmware. The [findings record](docs/FINDINGS.md) distinguishes the two projects’ work.

- [DiamondBond/q2-librespot](https://github.com/DiamondBond/q2-librespot) and [librespot](https://github.com/librespot-org/librespot) provide the X2000 player build, status and control interfaces and Spotify Connect implementation.
- [stb](https://github.com/nothings/stb) provides image decoding, JPEG encoding and font rendering.
- [LRCLIB](https://lrclib.net/) supplies synced lyrics when available.

## License

K15+ is released under the [MIT License](LICENSE). The linked projects and third-party components retain their own licences.
