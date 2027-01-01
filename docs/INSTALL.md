# Step-by-Step Install Guide

[Home](../README.md) · [Q&A](../README.md#qa) · [Controls & Settings](GUIDE.md) · [Troubleshooting](GUIDE.md#troubleshooting)

This guide assumes **zero coding or Linux experience**. Everything runs from a normal Windows, Mac, or Linux computer on the same Wi-Fi/router as your FiiO K15, and **never flashes or modifies your K15's firmware**.

> **Before you start:** Turn the K15's physical volume knob down low, and make sure both your computer and K15 are connected to your **own private home network**. Spotify Connect requires a **Spotify Premium** account. (Everything has been tested on stock FiiO K15 firmware **v159**.)

---

## Step 1 — Find your K15's IP address

On the FiiO K15's touchscreen (or in the **FiiO Control** phone app, which detects the K15 over Wi-Fi/LAN and displays its IP):
1. On the K15, open **Settings → About K15** (or check the **FiiO Control** app).
2. Write down the IP address shown there (it will look something like `192.168.1.50` or `10.0.0.25`).
3. *(Optional tip)* In your router's settings, giving the K15 a **DHCP reservation / static IP** makes life easier so the IP never changes later.

---

## Step 2 — Install the free tools on your computer

### On Windows 10 / 11

You need two free tools to install K15+ on the DAC (**Git** and **Python**). If you also want the **USB DAC Windows companion** (synced lyrics, album art, and FFT for your PC's music), install **Rust** too.

Open **PowerShell** (press the Windows key, type `PowerShell`, click **Windows PowerShell**) and run:

```powershell
winget install --id Git.Git -e
winget install --id Python.Python.3.12 -e
```

*(Optional — only needed if you want the native fast Windows USB companion with synced lyrics:)*

```powershell
winget install --id Rustlang.Rustup -e
```

> **Important:** After installing Git/Python/Rust, **close PowerShell and open a brand-new PowerShell window** so Windows recognizes the new commands. Building the native Rust companion also needs **Visual Studio C++ Build Tools + Windows SDK** (Rustup prompts you to install them).
>
> **Good to know:** If you skip Rust completely, `install-autostart.ps1` uses the built-in PowerShell fallback instead (gives track info, cover art, basic controls, and basic FFT, without synced lyrics or `--app` pinning). If Rust/Cargo *is* installed but the C++ build tools are missing, the installer stops safely instead of silently replacing a working setup.

*(Notice you do **not** need to install Zig manually on Windows — `build.ps1` downloads a portable copy automatically!)*

### On macOS or Linux

Make sure you have `git`, `python3` (3.10+ with `venv`), `curl`, `unzip`, and **Zig `0.17.1`** installed on your `PATH`. *(Note: macOS and Linux can build and install everything that runs on the K15 — Spotify Connect, FFT, Lights, and the Web Configurator — while the optional USB DAC PC companion is Windows-only.)*

- **macOS (Homebrew):** `brew install git python` + Zig `0.17.1` from [ziglang.org](https://ziglang.org/download/) on `PATH`.
- **Ubuntu / Debian:** `sudo apt update && sudo apt install -y git python3 python3-venv curl unzip` + Zig `0.17.1` on `PATH`.

---

## Step 3 — Download, build, and install onto your K15

### Windows (PowerShell)

Copy and paste these commands one by one, replacing `YOUR_K15_IP` with the IP address from Step 1:

```powershell
git clone https://github.com/Bepsiii/fiio-k15-plus.git
cd fiio-k15-plus
$env:K15_HOST = "YOUR_K15_IP"
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File .\deploy.ps1 install
powershell -NoProfile -ExecutionPolicy Bypass -File .\deploy.ps1 status
```

**What those commands do:**
1. `build.ps1` downloads the needed open-source headers & `librespot`, compiles K15+'s tiny C helpers for the K15's CPU, and puts them in `out/`. *(Takes ~1–2 minutes the first time; ~10 seconds after that.)*
2. `deploy.ps1 install` creates a local Python `.venv` for the pure-Python ADB tool, copies K15+ into `/usr/data/spotify/` on your K15 over your local network, and starts it. *(If `.venv` ever gets interrupted mid-setup, just delete the `.venv` folder and re-run.)*
3. `deploy.ps1 status` prints the running daemons (`librespot`, `k15-spotbridge`, `k15-spec`), memory usage, and recent logs so you can verify everything came up cleanly.

### macOS or Linux (Terminal)

```bash
git clone https://github.com/Bepsiii/fiio-k15-plus.git
cd fiio-k15-plus
export K15_HOST=YOUR_K15_IP
bash build.sh
bash deploy.sh install
bash deploy.sh status
```

---

## Step 4 — (Optional) Install the Windows USB DAC Companion

If you plug your K15 into a Windows PC over USB and want **Now Playing art, synced lyrics, IR remote control, 50 fps FFT, and album-art lighting** for your PC's music (any player that reports to Windows SMTC — Spotify Desktop, YouTube/Chrome, TIDAL, Apple Music, VLC, etc.), run one more command inside the `fiio-k15-plus` folder.

> **Heads up on lyrics:** By default, the native Rust companion sends your current track title/artist/album to [LRCLIB](https://lrclib.net/) over HTTPS to fetch synced lyrics (see [SECURITY.md](../SECURITY.md#lyrics)). If you don't want online lyric lookups at all, add `-NoLyrics` to the command below!

```powershell
# Default (includes synced lyrics from LRCLIB):
powershell -NoProfile -ExecutionPolicy Bypass -File .\pc\install-autostart.ps1 -K15Host $env:K15_HOST

# Or install with online lyric lookups completely turned off:
powershell -NoProfile -ExecutionPolicy Bypass -File .\pc\install-autostart.ps1 -K15Host $env:K15_HOST -NoLyrics
```

This builds the tiny silent Rust helper (`k15-pc-sync.exe`), stages it into `%LOCALAPPDATA%\FiiO-K15-Sync`, starts it right away, and creates a login Scheduled Task (no black console window). Note that re-running `install-autostart.ps1` later resets any manual custom flags (like `--app` or `--device`) you added in Task Scheduler.

---

## Step 5 — Open the Web Configurator & Enjoy!

Open any web browser on your PC or phone (connected to the same Wi-Fi/LAN) and go to:

```text
http://YOUR_K15_IP:15444
```

From there you can:
- Check live K15 CPU, RAM, and Now Playing status.
- Pick your **Volume screen style** (`Stock FiiO`, `Compact`, or `Top Bar`).
- Turn on **Auto-open USB**, **Start in Simple Lyrics**, or the **Blurred Artwork Backdrop** (with an intensity slider).
- Customize **Knob LED patterns & custom colors** (with a live 6-LED preview and 1-click presets).
- Set up **Govee LAN room lights** (Scan, toggle, rename lamps, assign color roles) — or flip **Enable Govee** OFF if you don't own any.

### First things to try on the K15 screen
- **Spotify Connect:** Open Spotify on your phone or laptop → tap the speaker/devices icon → pick **FiiO K15** → hit Play! (Your PC can be completely off.)
- **Spectrum Visualiser:** On the stock VU meter screen, tap anywhere below the top bar to slide open the 50 fps stereo FFT. Tap again to toggle **Bars ↔ Curves**.
- **USB Now Playing & Synced Lyrics:** Switch the K15 to **USB DAC**, play a song on Windows, and **double-tap** below the top bar. Tap the **album art** to switch to **Simple Lyrics mode**; tap the lyrics to bring buttons back.
- **Close any K15+ screen:** Swipe away from the seek bar, tap `×`, or press the physical **Menu** button.

---

## Everyday commands (restart, update, uninstall)

Remember to set `$env:K15_HOST = "YOUR_K15_IP"` (Windows) or `export K15_HOST=YOUR_K15_IP` (macOS/Linux) if you opened a new terminal inside `fiio-k15-plus`.

| What you want to do | Windows (PowerShell) | macOS / Linux |
|---|---|---|
| **Start K15+ after a K15 reboot / power cut** | `powershell -NoProfile -ExecutionPolicy Bypass -File .\deploy.ps1 start` | `bash deploy.sh start` |
| **Stop K15+ temporarily** (keeps settings & login) | `powershell -NoProfile -ExecutionPolicy Bypass -File .\deploy.ps1 stop` | `bash deploy.sh stop` |
| **Update to a newer version** | `git pull` then re-run `build.ps1` + `deploy.ps1 install` (and `pc\install-autostart.ps1` on Windows) | `git pull` then re-run `build.sh` + `deploy.sh install` |
| **Completely uninstall from K15** (removes `/usr/data/spotify/`) | `powershell -NoProfile -ExecutionPolicy Bypass -File .\deploy.ps1 uninstall` | `bash deploy.sh uninstall` |
| **Completely uninstall Windows companion** | `powershell -NoProfile -ExecutionPolicy Bypass -File .\pc\uninstall-autostart.ps1` | *(Windows only)* |
