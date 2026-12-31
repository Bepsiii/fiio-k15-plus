# Using K15+

[Home](../README.md) · [Screenshots](../README.md#screenshots) · [Windows](#windows-companion) · [Lights](#lights) · [Settings](#settings) · [Recovery](#maintenance-and-removal)

## Choose a playback path

**Spotify Connect** runs on the K15. A phone or desktop app selects music. The PC can shut down once the installation is running. The FiiO Streaming page and VU needles belong to the stock player interface.

**USB DAC** uses two connections. USB carries Windows audio. The network carries the artwork, media session, control messages, optional lyrics and spectrum levels. Selecting a media app in K15+ cannot change where Windows sends audio. Ordinary USB playback can work even if the companion is offline.

## Installation

Read [Security and privacy](../SECURITY.md) first. These instructions target the stock K15 on v159. No firmware ZIP, DOOM installation or boot modification is required.

| Component | What to install or check |
|---|---|
| K15 | Connect it to a trusted home network. Find its current address in **Settings → Network**. Lower the physical volume before first playback. |
| Build computer | Git, Python 3.10+ with pip and venv, and internet access for dependencies. Run the commands from the checkout root. |
| Windows build | PowerShell and `python` on PATH. The builder accepts `-ZigPath`, checks PATH and its portable tools folder, then attempts a Zig download. Specify Zig 0.17.1 to match CI. |
| Linux or macOS build | Bash, Zig 0.17.1 on PATH, `python3`, `curl` and `unzip`. Invoke the host scripts with Bash. |
| Spotify | A Premium account for the Connect player. Sign in through Spotify on your own device. |
| Windows USB companion | Windows 11, Rust with Cargo, the MSVC C++ build tools and Windows SDK for the native build. A PowerShell fallback is available. |
| Room lights | Optional Govee devices with LAN control support enabled. Discovery needs local multicast connectivity. |

Follow the [quick start](../README.md#quick-start) to build, install and check status. Set `K15_HOST` again in a fresh terminal. The builder fetches missing pinned stb headers and a q2-librespot archive. For a previously downloaded compatible archive, use `.\build.ps1 -Q2Zip .\player.zip` or `bash build.sh ./player.zip`. This replaces only the player download. The deployer creates a Python environment under `.venv` on first use.

The expected `out/` files are `librespot`, `k15-spotbridge`, `k15-spec`, `k15-spotctl` and `k15-vumeter`. The installer transfers them with the three BusyBox scripts. A healthy idle installation normally shows `librespot`, `k15-spotbridge` and `k15-spec`. The meter and `aplay` run with the Spotify audio pipeline. The control helper runs briefly when needed.

## Controls

| Screen | Action | Result |
|---|---|---|
| Stock Streaming | Use previous, play/pause, next or the slider | Controls the active Spotify session |
| Stock VU meters | Wait for the page to settle, then tap below the top bar | Opens the spectrum on Streaming or Now Playing on USB |
| Stock USB DAC | Double-tap the same spot below the status bar | Opens USB Now Playing |
| USB Now Playing | Tap the cover or placeholder | Toggles Simple mode |
| USB Now Playing | Tap the third line of metadata | Cycles through album, source app and Windows mix format |
| USB Now Playing | Tap or drag the progress bar | Previews a position and seeks on release if the app supports it |
| USB Now Playing | Tap the spectrum icon, light icon or × | Opens FFT, opens Lights or returns to the stock screen |
| Simple mode | Drag the left progress bar | Previews the timed line at the new position if available |
| Simple mode | Tap the lyrics pane | Reveals the normal controls |
| Spectrum | Tap the plot | Switches between bars and curves and saves the choice |
| Spectrum on USB | Tap **USB** | Returns to Now Playing and stops the spectrum request |
| Spectrum | Tap **Lights** | Opens lighting controls |
| Lights | Tap the back arrow | Returns to the page that opened Lights |
| Custom pages | Press Menu or swipe away from the seek bar | Closes the overlay and returns to FiiO |
| IR remote | Use previous, play/pause or next | Routes transport to Spotify on Streaming or the PC on USB |
| Volume knob or remote | Change volume | Shows the FiiO volume for about 1.8 seconds. Simple mode leaves the lyrics visible. |

The USB seek gesture belongs to the track it started on. If the song changes mid-drag, release and start a new gesture. A live stream or an app without a usable timeline may have no seekable position.

## Windows companion

The [installer](../pc/install-autostart.ps1) builds the native helper with `cargo build --release --locked` when Cargo is available. It stages the release executable under `%LOCALAPPDATA%\FiiO-K15-Sync` and registers `FiiO-K15-PC-Sync` at sign-in. The scheduled task permits three restarts at one-minute intervals after failure. A Rust build failure stops the installation. If Cargo is absent, the installer can still use an existing release executable. Otherwise it launches the [PowerShell fallback](../pc/k15-pc-sync.ps1) from the checkout through a staged launcher. Keep the checkout in place for that fallback.

| Capability | Native Rust | PowerShell fallback |
|---|---|---|
| Metadata, cover and basic transport | Yes | Yes |
| On-demand USB spectrum | Adaptive transform size and device preference | Basic loopback spectrum |
| Synced lyrics, app preference and extended format information | Yes | No |

### Choose an app or output

The following options belong to the **native executable**. The installer takes `-K15Host`. For persistent custom options, edit the existing task’s **Actions → Edit → Add arguments** field. Keep `--host YOUR_K15_IP`, substituting your own address. Restart the task once to apply the change. Reinstalling recreates the action with the host only. Avoid running a second companion alongside the task.

```text
--host YOUR_K15_IP --device k15 --app spotify
```

| Option | Behaviour |
|---|---|
| `--host` or `-h` | K15 address. Also reads `K15_HOST`. |
| `--device k15` | Default. Prefers an active output with a separate K15 token in its name. Falls back to the Windows default output and periodically checks for the preferred device while analysing. |
| `--device default` or `--device auto` | Uses the Windows default render endpoint. A different string matches part of a friendly name, ignoring case. Also reads `K15_DEVICE`. |
| `--app spotify` | Prefers a matching Windows media app ID, including a matching paused app. If absent, normal selection resumes. Also reads `K15_APP`. |
| `--no-lyrics` | Disables the native lyric lookup worker. Use it if you do not want metadata sent to LRCLIB. |
| `--port` and `--fft-port` | TCP and UDP destinations. Leave at 15442 and 15443 for the shipped bridge. |
| `--version` or `-V` | Requests the companion version and exits. |

Without an app preference, the selector keeps a playing app, then favours a playing music app over a browser and considers the Windows current session and other sessions. The selected app supplies **metadata and controls**. Loopback measures the **whole selected output**, including other applications audible there. Exclusive output can leave loopback silent. The Format row reports the shared mix rate. It cannot establish the source bit depth or whether the app is playing losslessly.

### Manual launch without lyrics

To keep lyric requests disabled from the first launch, skip the sign-in installer. With no other companion running, use PowerShell from the repository root with `K15_HOST` set.

```powershell
cargo build --release --locked --manifest-path pc/k15-pc-sync/Cargo.toml
if ($LASTEXITCODE -ne 0) { throw "Companion build failed" }
.\pc\k15-pc-sync\target\release\k15-pc-sync.exe --host $env:K15_HOST --no-lyrics
```

This runs the native helper without registering a task. It has no console window. The normal sign-in installer starts with lyrics enabled, so use a task with custom arguments if you require this preference at every sign-in.

### Simple mode and lyrics

The Windows helper requests timed lyrics when the track changes, even with the panel hidden. It tries an exact match before searching. The K15 follows the playback timeline, including pauses, seeks and playback speed. Missing timestamps, inconsistent metadata or a different recording can produce missing or mistimed text. **No synced lyrics** does not indicate a USB audio failure. See [data sent to LRCLIB](../SECURITY.md#lyrics).

## Lights

1. Open **Lights** from USB Now Playing or the spectrum. Choose **Gradient** for a six-LED sweep, **Split** for one colour per knob or **Solid** for the primary colour everywhere. Selecting a style enables knob sync.
2. Enable LAN control on each compatible light and tap **Scan**. The scan runs in the background. A newly discovered light starts unselected.
3. Enable the Govee master switch and tap the card for each light to include. The switch controls participation in music sync. The power indicator reports the lamp’s state.
4. Tap the small role label to cycle through the choices below. With more than four entries, tap **1 / 2** or **2 / 2** to change page. Up to eight entries are stored.

| Role | Saved value | Colour |
|---|---|---|
| Auto | 0 | Alternates primary and accent across eligible lights. Solid uses primary. |
| Prim | 1 | Primary |
| Acc | 2 | Accent |
| Mix | 3 | Equal blend of primary and accent |

The bridge asks for current power status before sending colour. Off, unknown and unresponsive lights are skipped. K15+ sends no power command. If an address changes, rescan. A different hardware ID at an old address leaves the original record unresolved with `-` in its address field. Its alias and role stay with the original ID. Check the selected lights after any network change.

## Settings

K15+ shares `/usr/data/spotify/lights.conf` between the display and bridge. Changing the spectrum style or a lighting option creates the file. These are the defaults before any devices are added.

```ini
knob_enable=1
knob_mode=0
govee_enable=1
fft_curve=0
auto_usb=0
ambient_bg=0
```

| Key | Choices |
|---|---|
| `knob_enable` | 0 off, 1 follow artwork |
| `knob_mode` | 0 Gradient, 1 Split, 2 Solid |
| `govee_enable` | 0 disable room sync, 1 allow selected lights |
| `fft_curve` | 0 paired bars, 1 curves |
| `auto_usb` | 0 manual, 1 open on titled USB playback |
| `ambient_bg` | 0 plain background, 1 soft artwork backdrop |

With automatic opening enabled, dismissing the USB player keeps it closed through a track change, pause/resume or brief reconnect. A stopped or inactive period of at least 1.5 seconds rearms it. Changing input or changing the setting also resets this state. Opening waits until the current touch finishes.

### Personalise the file privately

Keep the existing file, including its device rows. The optional final fields of a device row are the numeric role and local alias. The order is `govee=address|model|enabled|device_id|role|alias`. Keep aliases to 23 UTF-8 bytes or fewer and avoid delimiters and line breaks. Leave hardware IDs intact. The UI rewrites recognised fields when saving, so comments and extra keys may disappear.

For manual changes, use the deployer’s existing environment. On Windows, run the first block from the repository root after creating the config on the K15. Store the copy outside the checkout. Avoid changing settings on the display during this process.

```powershell
$copy = Join-Path $env:TEMP "k15-lights.conf"
$py = ".\.venv\Scripts\python.exe"
& $py tools\k15adb.py pull /usr/data/spotify/lights.conf $copy
```

Check that the pull succeeded. Keep a private backup, then edit the copy as UTF-8 without a byte order mark. Change only the desired keys. To apply it, stage the file alongside the original and rename it after a successful transfer.

```powershell
& $py tools\k15adb.py push $copy /usr/data/spotify/lights.conf.new
if ($LASTEXITCODE -eq 0) {
    & $py tools\k15adb.py shell 'mv /usr/data/spotify/lights.conf.new /usr/data/spotify/lights.conf'
}
```

On Linux or macOS, use `.venv/bin/python tools/k15adb.py` with the same arguments. The renderer watches the config for changes. Reopen the page and confirm your preferences. Keep backup copies and any logs private.

## Maintenance and removal

Run the appropriate command with `K15_HOST` set. These examples use PowerShell with script execution allowed for this checkout. Alternatively use the invocation from the quick start with the same action.

| Task | Windows | Linux or macOS |
|---|---|---|
| Check processes, RAM, storage and recent logs | `.\deploy.ps1 status` | `bash deploy.sh status` |
| Start after a reboot or restart installed components | `.\deploy.ps1 start` | `bash deploy.sh start` |
| Stop playback services and retain settings | `.\deploy.ps1 stop` | `bash deploy.sh stop` |
| Replace installed files from the current build | `.\deploy.ps1 install` | `bash deploy.sh install` |
| Delete the K15+ installation, settings and cached sign-in | `.\deploy.ps1 uninstall` | `bash deploy.sh uninstall` |

**Update** — Pause playback, back up your preferences privately, update the checkout, rebuild and run install. Rerun the Windows installer for companion changes. The standard installer transfers files individually. If interrupted, rebuild if necessary and repeat install before resuming playback. To return to an earlier version, build a known working tag in a separate checkout and reinstall both matching components.

**Remove Windows autostart** — Run `powershell -NoProfile -ExecutionPolicy Bypass -File .\pc\uninstall-autostart.ps1` separately. This removes the task and its staged folder. Removing one side of the connection leaves the other installed. See [cleanup boundaries](../SECURITY.md#storage-and-removal).

## Troubleshooting

| Symptom | First check |
|---|---|
| K15 disappeared after a power cut | Check the address and run **start**, then **status**. The PC task does not start software on the DAC. |
| Spotify plays but the screen shows Local Play | Select Streaming and resume. Both inputs can route the PCM, but the stock metadata bridge targets Streaming. |
| Spotify fails at startup | Check network connectivity, the device clock and free storage. Verify the player archive passed the clock patch checks. |
| USB sound but no metadata | Check the media app exposes Windows media controls. Check the scheduled task and LAN connection below. |
| Correct title but wrong spectrum | Check the Windows output, endpoint preference and default-device fallback. The app preference selects metadata only. |
| Spectrum works but the controls do nothing | Try a player with Windows media controls. Transport support and loopback capture are independent. |
| No lyrics or incorrect lines | Check the native companion, lyric preference, internet access and track metadata. Try a different recording. |
| No lighting change | Check cover availability, knob brightness, master and per-light selections, LAN control and live power. Rescan after address changes. |
| Missing overlay after a firmware update | Stop K15+ and confirm the stock display works. Treat other firmware versions as unverified. |

On the Windows playback PC, these checks show the task and connection state without printing the K15 address.

```powershell
Get-ScheduledTask -TaskName FiiO-K15-PC-Sync | Select-Object TaskName, State
Get-NetTCPConnection -RemotePort 15442 -State Established | Select-Object State, OwningProcess
```

If asking for help, share the version, input, action and observed result. Review diagnostics locally and remove private information before posting.
