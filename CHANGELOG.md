# Changelog

[Home](README.md) · [User guide](docs/GUIDE.md) · [GitHub tags](https://github.com/Bepsiii/fiio-k15-plus/tags)

## v1.6.2

- Apply configuration changes consistently after file edits, browser saves and discovery. Disabling the web configurator closes existing clients as well as the listener.
- Keep the last good settings on read errors and retry the load. Initialise defaults only for a missing file.
- Keep forgotten lights out of pending scan results. Bind each browser control to its original device, including legacy IP-only entries.
- Cancel the entire active gesture when FiiO takes over the volume screen.
- Reject missing or ambiguous form media types on non-empty POSTs and oversized decoded fields.
- Add two-process and socket lifecycle tests, refresh the display previews and document the browser settings.

## [v1.6.1](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.6.0...v1.6.1)

- **Transactional `lights.conf` locking & atomic saves:** Added shared `/tmp/k15-cfg.lock` read-modify-write transactions with PID-unique temp files across `k15-spotbridge`, `k15_web.h`, and `k15-spec` so concurrent web and touchscreen edits never clobber one another, and disk write failures return HTTP `500` instead of falsely reporting `Saved`.
- **Unified raw Govee discovery & complete `govee_ui=0` disable:** Both touchscreen and web Govee workers now return only freshly observed LAN devices and reconcile once under lock (preventing forgotten lamps from reappearing mid-scan). Turning Govee off now immediately cancels running scans/syncs, enforces `govee_ui` inside the sync worker, omits saved devices from `/api/status`, and expands Knob Lighting cleanly across the K15 Lights screen.
- **Volume screen handoff & 50 fps FFT polish:** Consumed the first touch used to dismiss FiiO's native `Current Volume` screen (and cancelled in-progress drags on volume handoff) so underlying buttons can't be accidentally tapped. Added 2-sample topbar stability checks, `fb_pan` retry handling, theme/input topbar cache invalidation, `MAX_VOL` fallback, and decoupled volume polling so Compact/Top Bar modes never throttle 50 fps FFT or suppress drag redraws.
- **Web configurator hardening & lighting consistency:** Switched `/proc` CPU/RAM telemetry to demand-driven polling (stops 10 s after browser disconnect), added queued non-blocking `/api/ctl` transport checks (`409` when no active source), tightened HTTP/1.0–1.1 framing/`Content-Type` (`415`)/strict percent-decoding, added `Content-Security-Policy` and pure-DOM Govee/preset rendering, aligned backdrop slider min to `5%`, and kept Custom Static Colors independent of playback pauses/input switches while keeping touchscreen palette previews in sync.
- **Installer, tests & docs:** Added `-NoLyrics` switch to `pc/install-autostart.ps1`, expanded C tests (HTTP framing/`415`, percent-decoding, lyric offset boundaries, 8-device DHCP collisions, and POSIX transactional config rollback), and sharpened documentation accuracy across `README.md`, `docs/INSTALL.md`, `docs/GUIDE.md`, `docs/FINDINGS.md`, `docs/TECHNICAL.md`, `docs/TESTING.md`, and `SECURITY.md`.

## [v1.6.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.5.0...v1.6.0)

- Blended FiiO's live top status bar directly over the blurred ambient artwork backdrop (removing the grey top stripe) and added an adjustable backdrop intensity slider (`8%–45%`).
- Restored FiiO's original `Current Volume` screen as the default (`vol_style=0`, instant page-0 handoff while adjusting volume), fixed Compact HUD bar scaling to read real `MAX_VOL` (`0–100`) from `sysconfig.db`, and added a `Top Bar Only` option.
- Upgraded the Web Configurator with live K15 CPU % / RAM / Uptime gauges, an Album Art vs. Custom Static Color Studio (dual pickers, swap, 7 presets, live 6-LED knob preview), and a clean toggle to disable & hide Govee completely (`govee_ui=0`).

## [v1.5.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.4.1...v1.5.0)

- Added an ultra-lightweight embedded LAN web configurator at `http://<K15_IP>:15444` inside `k15-spotbridge` (zero extra daemons, fixed client buffers, `X-K15: 1` CSRF protection, and `web_enable=0` opt-out).
- Manage display toggles, knob lighting, Govee LAN scanning, live status, color roles, friendly aliases, and forgetting stale lamps right from a phone or PC browser, plus live Now Playing + quick transport controls.
- Added `simple_default` (open USB straight into Simple Lyrics view) and `lyrics_offset` (`-2000..+2000 ms` timing fine-tune) in `lights.conf` and `k15-spec`.

## [v1.4.1](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.4.0...v1.4.1)

- Polished typography, contrast, and spacing across USB Now Playing, Simple mode, FFT, and Lights; compact volume HUDs stay out of the way of lyrics and lighting controls.
- Extracted framebuffer rotation and per-page dirty-rect logic into `k15_fb.h` with host tests covering page flips and failed pans.
- Added `--no-lyrics` option to the Windows companion.

## [v1.4.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.3.1...v1.4.0)

- Added live synced lyrics from LRCLIB to Simple mode (song-title size, next-line preview, live scrubbing).
- Kept track info and the scrub bar on the left side in Simple mode so the right half is dedicated to lyrics.

## [v1.3.1](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.3.0...v1.3.1)

- Refined FiiO-style USB controls, `auto_usb` session handling, and Windows companion preferences.
- Extracted Govee ID matching and ON-only dispatch checks into `k15_govee.h` with unit tests.

## [v1.3.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.2.0...v1.3.0)

- Added per-light Govee color roles (`Auto`, `Primary`, `Accent`, `Blend`) and local aliases, optional blurred artwork backdrop (`ambient_bg=1`), and tap-cover Simple USB mode.

## [v1.2.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.1.0...v1.2.0)

- Added automatic K15 Windows endpoint targeting (`--device k15`), adaptive hi-res FFT sizing (1024–8192), sticky SMTC session selection (`--app`), playback-speed-aware progress, tap-to-cycle Album/Source/Format row, and optional `auto_usb=1`.

## [v1.1.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.0.1...v1.1.0)

- Matched stock FiiO palette and progress-rail geometry, added per-page dirty-rect `/dev/fb0` updates, touch-down button feedback, pause-freezing title marquee, and 240 ms cover crossfades.

## [v1.0.1](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.0.0...v1.0.1)

- Hardened Spotify cover retries, Govee ID/cancel handling, scan worker cleanup, track-locked seeking, elapsed-time FFT peak decay, event-scoped Rust wakeups, shared header tests, and stricter MIPS ELF ABI checks in CI.

## [v1.0.0](https://github.com/Bepsiii/fiio-k15-plus/tree/v1.0.0)

- Initial full release: on-device Spotify Connect with stock FiiO UI & VU meters, 50 fps stereo FFT, album-art knob LEDs + ON-only Govee LAN sync, native Rust Windows USB companion, pinned deps, tests, and GitHub Actions CI.
