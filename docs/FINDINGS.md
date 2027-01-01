# Notes from Hacking on the FiiO K15 (v159)

[Home](../README.md) · [Technical reference](TECHNICAL.md) · [Testing & dev notes](TESTING.md)

Everything here is what we ran into and figured out while building K15+ on stock firmware **v159**. Other firmware versions might move things around.

## Standing on `aundhe1m`'s shoulders

The whole project started from **[aundhe1m's FiiO K15 DOOM](https://github.com/aundhe1m/fiio-k15-doom)** research ([device.md](https://github.com/aundhe1m/fiio-k15-doom/blob/main/docs/technical/device.md), [development.md](https://github.com/aundhe1m/fiio-k15-doom/blob/main/docs/technical/development.md), [design.md](https://github.com/aundhe1m/fiio-k15-doom/blob/main/docs/technical/design.md)). That groundwork saved weeks of blind poking:

| What `aundhe1m` mapped out | How K15+ uses it |
|---|---|
| X2000 CPU/ABI (`MIPS32r2 o32 FP64 NaN-2008`) & stock network ADB | Cross-compiling static binaries on a PC and pushing them into `/usr/data` |
| 3-page `/dev/fb0` portrait layout & `axs_ts` touch mapping | Leaving page 0 to FiiO and rendering custom screens on pages 1–2 |
| `/player` POSIX message queue & input mode IDs | Auto-switching the K15 to `Streaming` when Spotify starts |
| `hw:0,4` `S24_3LE` sink, GPIO `PC28` DAC enable, & paused-player lockup | Playing 24-bit audio cleanly without killing FiiO's stock player |

K15+ doesn't need the DOOM firmware or launcher — everything below is what we added on top for music playback, visuals, and lighting.

## Stock UI tricks & quirks

### Driving FiiO's native Streaming UI from Spotify
FiiO's `mq_ui` is happy to render track metadata, cover art, progress, and VU needles even when `librespot` is supplying the actual audio. Sending `a202` with `"work_mode": "ROON"` unlocks all four native transport buttons (Prev, Play/Pause, Next, and Seek) on the Streaming screen — that's why the corner badge says `ROON` while Spotify is playing.

Pairing `a202` with `a103` (progress), `aa05` (cover reload), and `a644` (VU needles) gives a completely native-looking Spotify player. For stock touch buttons, watching `/usr/data/fiio/log/fiio_ui.log` lets us react to taps without fighting `mq_player` for messages on `/player`.

### Cover art needs 240×240 Baseline JPEG
`mq_ui` loads Streaming album art from `/usr/data/fiio/cover.jpg`. Feeding it large or progressive JPEGs makes LVGL's TJpgDec choke or fail to draw, so `k15-spotbridge` decodes the image, resizes to 240×240, writes a Baseline JPEG to `/usr/data/spotify/cover.jpg.tmp`, and atomically renames it into place before sending `aa05`.

To avoid rewriting the exact same cover on back-to-back tracks from the same album, the bridge hashes the source image and checks `cover.jpg`'s inode/mtime so it still rewrites if another stock player replaced the file. Cover retries are also decoupled from metadata so a broken image can't freeze the progress bar.

### Why USB Now Playing, FFT, and Lights use `/dev/fb0`
Stock `mq_ui` has fixed screens for media info and VU meters, but no way to draw a custom spectrum, synced lyrics, or a Govee picker. Drawing on `/dev/fb0` pages 1 and 2 while copying FiiO's live top bar off page 0 keeps the stock UI untouched underneath — closing the overlay just pans back to page 0.

One sneaky gotcha with alternating pages 1 and 2: if you only repaint a changed rectangle (like a scrolling title, seek thumb, or disappearing volume popup) onto the current back page, the *other* page still has pixels from two frames ago, causing flickering ghost frames. `k15_fb.h` fixes this by keeping a separate dirty bounding box for each back page and only clearing a page's damage after `FBIOPAN_DISPLAY` actually succeeds.

### Showing FiiO's real `Current Volume` screen during overlays
When you turn the volume knob while a custom K15+ screen is displayed on page 1/2, `mq_ui` still draws FiiO's native full-width `Current Volume` screen onto page 0 (replacing the normal top status bar). `k15-spec` watches volume updates in `fiio_player.log` and checks page 0's right-side top-bar region (`x=740..995, y=12..33`) against the sampled background: once the status bar disappears, it temporarily pans `/dev/fb0` to page 0 so the real FiiO volume screen shows cleanly, and pans back to page 1/2 once two consecutive checks confirm the top bar has returned (or after a timeout or a deliberate screen tap, which consumes that first tap so it doesn't accidentally hit an underlying control).

*(Side note on framebuffer dumps: one full landscape/portrait page is `1020 × 240 × 4 = 979,200` bytes, and all three virtual pages are `2,937,600` bytes. Dumping page 0 alone will just show the stock screen even while a K15+ overlay is up on page 1 or 2.)*

## Audio & Windows quirks

### `q2-librespot` vs Linux 4.4.94
`DiamondBond/q2-librespot` matches the X2000 ABI, but its musl `__clock_gettime64` wrapper calls MIPS o32 syscall `4403`, which didn't exist yet in Linux 4.4.94 (`ENOSYS`). `tools/patch_librespot.py` verifies the exact instruction signature in the downloaded binary and patches that 84-byte slot to call 32-bit `clock_gettime` (syscall `4263`) and sign-extend `tv_sec` into 64 bits. Nothing on the K15's rootfs or kernel is touched.

### Bit-perfect passthrough metering
`k15-vumeter` sits inline between `librespot` and `aplay` and copies the raw 6-byte stereo `S24_3LE` frames untouched to `stdout` (carrying partial frames across reads). VU RMS and FFT math run on separate float copies. Advancing the FFT by an exact 882-frame hop at 44.1 kHz gives a steady 50 Hz visual cadence regardless of pipe read chunk sizes. *(Here "bit-perfect" just means `k15-vumeter` doesn't alter the PCM bytes flowing from `librespot` to `aplay`.)*

### USB audio vs Windows metadata
Over USB, the K15 only receives raw PCM — it has no idea what song or app is playing on your PC. On Windows, the active **media session** (SMTC, which gives track info & transport buttons) and the **audio output endpoint** (WASAPI loopback, which feeds the FFT) are completely independent. That's why `k15-pc-sync` lets you pin `--app` and `--device` separately.

## Other v159 details worth knowing

| Finding | How K15+ handles it |
|---|---|
| Input switches, volume changes, and VU screen state show up in `fiio_ui.log` / `fiio_player.log` | Lets `k15-spec` show a live Volume HUD and auto-close overlays on input switch without polling screen pixels |
| Front knob WS2812 LEDs need a PWM latch pulse after setting all 6 LEDs | Handled cleanly inside `k15_lights.h` (`ioctl 0x8004ef03` + `1 2 2` PWM trigger) |
| Closing an ADB shell sends `SIGHUP` and kills background jobs | `run.sh` detaches every daemon with `setsid` and ignores `SIGHUP` |
| Only ~117 MB usable RAM total | Offline cache lives in RAM tmpfs with a 30-min / 1 MB cap, and daemon logs are capped at 256 KiB |

Everything else — the TCP/UDP companion protocol, seqlock FFT shared memory, LRCLIB lyric sync, Govee roles, and `lights.conf` — is K15+'s own plumbing, documented in [TECHNICAL.md](TECHNICAL.md).
