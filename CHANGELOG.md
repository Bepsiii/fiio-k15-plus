# Changelog

[Home](README.md) · [User guide](docs/GUIDE.md) · [GitHub tags](https://github.com/Bepsiii/fiio-k15-plus/tags)

## [v1.5.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.4.1...v1.5.0)

- Added an ultra-lightweight embedded LAN web configurator at `http://<K15_IP>:15444` inside `k15-spotbridge` (zero extra daemons, 0% idle CPU, zero heap allocations, `X-K15: 1` CSRF protection, and `web_enable=0` opt-out).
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
