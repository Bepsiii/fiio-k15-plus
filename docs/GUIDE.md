# User Guide

[Home](../README.md) · [Screenshots](../README.md#screenshots) · [Windows companion](#windows-companion) · [Lights](#lights) · [Settings](#settings--web-configurator) · [Maintenance](#maintenance-and-removal)

## Two ways to use K15+

- **Spotify Connect** runs right on the K15. Pick **FiiO K15** on your phone or laptop and turn your PC off — FiiO's stock Streaming screen and VU meters handle the display.
- **USB DAC mode** uses USB for audio and your home LAN for everything else (album art, track info, controls, lyrics, and the spectrum). Changing the tracked app in K15+ doesn't change your Windows audio routing, and normal USB audio still works fine if the companion isn't running.

## Installation

Skim [Security & privacy](../SECURITY.md) first. Everything here targets stock K15 firmware **v159** — no firmware flashing or DOOM install needed.

| What you need | Details |
|---|---|
| **FiiO K15** | Connected to your home network. Grab its IP from **Settings → About K15** (or the **FiiO Control** app), and turn the physical volume down before your first test. |
| **Build machine** | Git, Python 3.10+ (`pip` + `venv`), and internet access to grab build dependencies. Run commands from the repo root. |
| **Windows host** | PowerShell + `python` on `PATH`. `build.ps1` accepts `-ZigPath`, checks `PATH` and its local tools folder, or downloads Zig (`0.17.1` matches CI). |
| **Linux / macOS host** | Bash, Zig `0.17.1` on `PATH`, `python3`, `curl`, and `unzip`. Run the `.sh` scripts with `bash`. |
| **Spotify** | Spotify Premium (required for Spotify Connect). |
| **Windows USB companion** | Windows 11 with Rust/Cargo, MSVC C++ build tools, and Windows SDK for the native `.exe` (a PowerShell fallback is also included). |
| **Govee lights (optional)** | Any Govee LAN-compatible lights with **LAN Control** turned on in the Govee app. |

Follow the [quick start](../README.md#quick-start) to build, deploy, and verify status. Remember to set `K15_HOST` again if you open a new terminal. `build.ps1` / `build.sh` automatically fetch pinned `stb` headers and the `q2-librespot` archive (or pass a local copy with `.\build.ps1 -Q2Zip .\player.zip` / `bash build.sh ./player.zip`). On first run, the deployer creates a local `.venv` for the pure-Python ADB tool.

After building, `out/` should contain `librespot`, `k15-spotbridge`, `k15-spec`, `k15-spotctl`, and `k15-vumeter`. Once installed, `status` should show `librespot`, `k15-spotbridge`, and `k15-spec` running (`k15-vumeter` and `aplay` spin up while Spotify is actively playing, and `k15-spotctl` only runs briefly on demand).

## Controls & gestures

| Screen | Action | What it does |
|---|---|---|
| **Stock Streaming** | Tap Prev / Play-Pause / Next, or drag slider | Controls Spotify directly |
| **Stock VU meters** | Wait a split second for the page to settle, then tap below the top bar | Opens the FFT spectrum (Streaming) or USB Now Playing (USB DAC) |
| **Stock USB DAC** | Double-tap below the top bar | Opens USB Now Playing |
| **USB Now Playing** | Tap the album cover (or placeholder) | Toggles **Simple mode** (synced lyrics) |
| **USB Now Playing** | Tap the 3rd metadata line | Cycles **Album → Source App → Windows Mix Rate** |
| **USB Now Playing** | Tap or drag the progress bar | Previews time live and seeks on release (when supported by the app) |
| **USB Now Playing** | Tap the FFT icon, Lights icon, or × | Opens FFT, opens Lights, or closes back to stock USB DAC |
| **Simple mode** | Drag the left progress bar | Scrubs time and previews the matching lyric line live |
| **Simple mode** | Tap the lyrics side | Returns to full USB Now Playing controls |
| **Spectrum** | Tap the graph | Switches between **Bars** and **Curves** (remembered automatically) |
| **Spectrum (USB)** | Tap **USB** | Goes back to USB Now Playing and stops WASAPI capture |
| **Spectrum** | Tap **Lights** | Opens the Lights panel |
| **Lights** | Tap the back arrow | Goes back to whichever screen opened it |
| **Any K15+ screen** | Press **Menu** or swipe away from the seek bar | Closes back to the stock FiiO screen |
| **FiiO IR remote** | Prev / Play-Pause / Next | Controls Spotify in Streaming mode, or Windows media in USB mode |
| **Volume knob / remote** | Turn volume | Shows FiiO's original `Current Volume` screen by default (switchable to Compact HUD or Top Bar Only in the Web Configurator) |

Seeking is locked to the track you started dragging on — if the song changes mid-drag, the stale seek is ignored. Live streams or apps that don't expose a timeline won't be seekable.

## Windows companion

Running [`pc/install-autostart.ps1`](../pc/install-autostart.ps1) compiles the native Rust binary (`cargo build --release --locked`), copies it to `%LOCALAPPDATA%\FiiO-K15-Sync`, and creates a silent login Scheduled Task (`FiiO-K15-PC-Sync`, configured to retry up to 3 times if it crashes). Pass `-NoLyrics` to disable online LRCLIB lyric lookups right from the first launch. If Cargo *is* installed and `cargo build` fails (for example, missing MSVC C++ build tools), the script stops safely without replacing an existing install. If Cargo is not installed at all, it reuses an existing release binary or falls back to [`pc/k15-pc-sync.ps1`](../pc/k15-pc-sync.ps1) (keep the repo folder in place if you use the PowerShell fallback).

| Feature | Native Rust | PowerShell fallback |
|---|---|---|
| Metadata, cover art, basic controls | Yes | Yes |
| On-demand USB spectrum | Adaptive FFT size + K15 output targeting | Basic loopback FFT |
| Synced lyrics, `--app` pinning, mix rate / speed | Yes | No |

### Companion flags (native Rust)

The installer sets `--host` (and `--no-lyrics` if `-NoLyrics` is passed). To add extra flags permanently, open Task Scheduler → `FiiO-K15-PC-Sync` → **Actions → Edit**, keep `--host YOUR_K15_IP`, append what you want, and restart the task. (Re-running the installer resets manual arguments back to `--host` / optional `--no-lyrics`. Don't run a second manual copy alongside the task.)

```text
--host YOUR_K15_IP --device k15 --app spotify
```

| Flag | What it does |
|---|---|
| `--host` / `-h` | K15 IP address (also reads `K15_HOST`). |
| `--device k15` | Default. Automatically prefers an active audio output with `k15` in its name, falling back to your Windows default output and switching back when the K15 shows up. |
| `--device default` / `auto` | Always captures the Windows default output. Any other string matches a substring of the device name (case-insensitive). Also reads `K15_DEVICE`. |
| `--app spotify` | Prefers a matching Windows media app (even while paused), falling back normally if it isn't open. Also reads `K15_APP`. |
| `--no-lyrics` | Turns off LRCLIB lyric lookups completely. |
| `--port` / `--fft-port` | Override TCP/UDP ports (default `15442` / `15443`). |
| `--version` / `-V` | Prints the version and exits. |

Without `--app`, the companion stays locked onto whichever app is currently playing, prefers dedicated music players over browsers, and remembers the last paused app so IR Play still works. Keep in mind that `--app` chooses where **metadata/controls** come from, while WASAPI loopback captures **all audio going to the selected output device** (and WASAPI Exclusive mode will make loopback silent). The Format row shows the Windows shared mix rate, not necessarily the file's native sample rate.

### Launching without lyrics

Pass `-NoLyrics` to the autostart installer (`.\pc\install-autostart.ps1 -K15Host $env:K15_HOST -NoLyrics`), or launch the binary manually:

```powershell
cargo build --release --locked --manifest-path pc/k15-pc-sync/Cargo.toml
if ($LASTEXITCODE -ne 0) { throw "Companion build failed" }
.\pc\k15-pc-sync\target\release\k15-pc-sync.exe --host $env:K15_HOST --no-lyrics
```

### Simple mode & lyrics

On track change, the Rust companion looks up synced lyrics from LRCLIB (exact match first, then a duration-matched search) and sends them once over LAN. The K15 syncs them locally against the playback clock (including pauses, speed changes, and live scrubbing). If LRCLIB doesn't have timed lyrics for a track — or if metadata doesn't match — it simply shows **No synced lyrics**. See [SECURITY.md](../SECURITY.md#lyrics) for privacy details.

## Lights

1. Open **Lights** from USB Now Playing or the spectrum. Pick **Gradient** (6-LED sweep), **Split** (one color per knob), or **Solid** (primary color on all 6 LEDs). Tapping a mode automatically turns knob sync on.
2. Make sure **LAN Control** is enabled in the Govee app for each light, then tap **Scan**. Scanning runs in the background so the screen stays responsive, and newly found lights start off until you select them.
3. Flip the **Govee** master switch on and tap each light card you want to include. The colored dot shows whether the light is currently on, off, or unreachable.
4. Tap the small role pill in the corner of a card to cycle its color role. If you have more than 4 lights (up to 8 stored), tap **1 / 2** or **2 / 2** to switch pages.

| Role | Config value | Color |
|---|---|---|
| **Auto** | `0` | Alternates Primary and Accent across lights (or Primary in Solid knob mode) |
| **Prim** | `1` | Always Primary |
| **Acc** | `2` | Always Accent |
| **Mix** | `3` | 50/50 blend of Primary and Accent |

Before sending any color, the bridge checks each light's live power state — lights that are OFF or don't reply are skipped, and K15+ never sends a power-on command. If your router reassigns an IP, just hit **Scan** again: K15+ matches lights by hardware ID so your selections, roles, and aliases stay attached to the right lamp (old stale IPs show `-` until rediscovered).

## Settings & Web Configurator

The easiest way to change settings is the built-in **Web Configurator** at `http://YOUR_K15_IP:15444` (works from any phone or PC on your home LAN, even with your Windows PC off). It runs inside `k15-spotbridge`'s existing event loop with no extra process and zero idle CPU, and lets you toggle UI options, tune lyric timing offset, control playback, scan Govee lights, rename aliases, pick color roles, or forget old lamps.

All settings are stored in `/usr/data/spotify/lights.conf` (hot-reloaded automatically by both `k15-spotbridge` and `k15-spec`):

```ini
knob_enable=1
knob_mode=0
govee_enable=1
govee_ui=1
fft_curve=0
auto_usb=0
ambient_bg=0
simple_default=0
lyrics_offset=0
vol_style=0
color_mode=0
custom_c1=008cff
custom_c2=61cfcc
web_enable=1
```

| Key | Values |
|---|---|
| `knob_enable` | `0` = off, `1` = enabled |
| `knob_mode` | `0` = Gradient, `1` = Split, `2` = Solid |
| `govee_enable` | `0` = off, `1` = sync selected Govee lights |
| `govee_ui` | `1` = show Govee controls (default), `0` = disable Govee completely, cancel active scans/syncs, omit devices from web status, and center Knob Lighting on the K15 Lights screen |
| `fft_curve` | `0` = split bars, `1` = stereo curves |
| `auto_usb` | `0` = manual open, `1` = auto-open USB Now Playing when a track starts playing |
| `ambient_bg` | `0` = plain stock background, `5–45` = soft blurred artwork backdrop strength (%) (scaled to `0.72×` on light FiiO themes for text readability) |
| `simple_default` | `0` = full controls on USB open, `1` = open straight into Simple Lyrics view |
| `lyrics_offset` | `-2000` to `+2000` ms fine-tune (`+` shows lyrics earlier, `-` shows them later, on top of the built-in 150 ms vocal downbeat lead) |
| `vol_style` | `0` = Stock FiiO volume screen (default), `1` = Compact HUD, `2` = Top Bar Only |
| `color_mode` | `0` = follow Album Art, `1` = lock to Custom Static Colors (`custom_c1` / `custom_c2`) |
| `custom_c1`, `custom_c2` | 6-digit hex RGB colors for Custom Color mode |
| `web_enable` | `1` = listen on TCP `15444` (default), `0` = disable the web configurator completely |

When `auto_usb=1` is on, manually closing USB Now Playing keeps it closed through track skips, pauses, or quick reconnects; it only re-arms after playback stops for at least 1.5 seconds (or after an input switch).

### Editing `lights.conf` (aliases, `auto_usb`, `ambient_bg`)

Govee lines look like `govee=ip|model|enabled|device_id|role|alias`. You can set a friendly alias (up to 23 UTF-8 bytes, no `|` or newlines) in the 6th field — just leave `device_id` alone. Note that saving from the Lights UI rewrites the file, so custom comments won't survive.

Pull it to a temp folder outside the repo, edit as UTF-8 (no BOM), and push it back atomically:

```powershell
$copy = Join-Path $env:TEMP "k15-lights.conf"
$py = ".\.venv\Scripts\python.exe"
& $py tools\k15adb.py pull /usr/data/spotify/lights.conf $copy
```

After editing:

```powershell
& $py tools\k15adb.py push $copy /usr/data/spotify/lights.conf.new
if ($LASTEXITCODE -eq 0) {
    & $py tools\k15adb.py shell 'mv /usr/data/spotify/lights.conf.new /usr/data/spotify/lights.conf'
}
```

On Linux/macOS, use `.venv/bin/python tools/k15adb.py` with the same commands. `k15-spec` picks up config changes automatically within a second.

## Maintenance and removal

With `K15_HOST` set:

| Task | Windows | Linux / macOS |
|---|---|---|
| Check running daemons, RAM, and logs | `.\deploy.ps1 status` | `bash deploy.sh status` |
| Start after a reboot or restart | `.\deploy.ps1 start` | `bash deploy.sh start` |
| Stop K15+ (keeps settings & login) | `.\deploy.ps1 stop` | `bash deploy.sh stop` |
| Upgrade / reinstall from current build | `.\deploy.ps1 install` | `bash deploy.sh install` |
| Full uninstall (removes `/usr/data/spotify/`) | `.\deploy.ps1 uninstall` | `bash deploy.sh uninstall` |

- **Upgrading:** Pause playback, pull the latest code, rebuild, and run `install` (plus re-run `pc\install-autostart.ps1` if the Windows companion changed).
- **Removing the Windows companion:** Run `powershell -NoProfile -ExecutionPolicy Bypass -File .\pc\uninstall-autostart.ps1` to remove the Scheduled Task and `%LOCALAPPDATA%\FiiO-K15-Sync`.

## Troubleshooting

| Problem | What to check |
|---|---|
| K15+ vanished after a reboot or power cut | Check the K15's IP and run `start`, then `status`. The Windows task doesn't start services on the K15. |
| Spotify plays audio, but the screen is on Local Play | Switch the K15 to **Streaming** — both inputs can play PCM, but the stock UI metadata bridge targets Streaming. |
| Spotify won't connect at startup | Check network access, system date/time, free space, and that `patch_librespot.py` succeeded during build. |
| USB audio plays, no track info on K15 | Make sure your player shows up in Windows' built-in media overlay (SMTC), and check the companion task + TCP connection below. |
| Right track title, wrong spectrum | Check which Windows audio device is active and your `--device` flag (`--app` only picks metadata, not audio capture). |
| Spectrum moves, but buttons don't work | The app may not support Windows SMTC transport controls (loopback audio and media controls are separate). |
| No lyrics or wrong timing | Check that you're running the native Rust companion without `--no-lyrics`, have internet access, and try a standard album release (live/remaster versions often differ). |
| Lights aren't updating | Check that cover art is showing, knob brightness isn't off, master + per-light switches are enabled, LAN Control is on, and the light is powered ON. Rescan if your router changed its IP. |
| Broken overlay after a FiiO firmware update | Stop K15+ and make sure stock playback works. Only v159 has been tested so far. |

Quick Windows companion health check (won't print your K15's IP):

```powershell
Get-ScheduledTask -TaskName FiiO-K15-PC-Sync | Select-Object TaskName, State
Get-NetTCPConnection -RemotePort 15442 -State Established | Select-Object State, OwningProcess
```
