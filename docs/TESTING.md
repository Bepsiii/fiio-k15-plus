# Development & Testing

[Home](../README.md) · [User guide](GUIDE.md) · [Technical reference](TECHNICAL.md) · [CI workflow](../.github/workflows/ci.yml)

## Where things live

| Files | What they do |
|---|---|
| [`scripts/run.sh`](../scripts/run.sh), [`scripts/stop.sh`](../scripts/stop.sh) | Process detachment, watchdog loops, cache symlink, clean shutdown |
| [`scripts/aplay-k15.sh`](../scripts/aplay-k15.sh), [`src/k15-spotctl.c`](../src/k15-spotctl.c) | Auto input switching, control socket helper, `hw:0,4` audio sink |
| [`src/k15-spotbridge.c`](../src/k15-spotbridge.c) | Spotify bridge, `/ui` messages, cover re-encoding, IR remote, PC receiver, lighting |
| [`src/k15-vumeter.c`](../src/k15-vumeter.c), [`src/k15_fft.h`](../src/k15_fft.h) | Bit-perfect `S24_3LE` passthrough, VU levels, FFT math, seqlock SHM |
| [`src/k15-spec.c`](../src/k15-spec.c), [`src/k15_fb.h`](../src/k15_fb.h) | Framebuffer UI (FFT, USB Now Playing, Simple lyrics, Lights), touch, dirty rects |
| [`src/k15_common.h`](../src/k15_common.h) | Shared parsers, UTF-8, `S24_3LE`, touch hitboxes, lyric lookup, `auto_usb` state |
| [`src/k15_lights.h`](../src/k15_lights.h), [`src/k15_govee.h`](../src/k15_govee.h) | Config load/save, WS2812 driver, Govee LAN discovery, ID matching, ON-only sync |
| [`src/k15_web.h`](../src/k15_web.h), [`src/k15_web_proto.h`](../src/k15_web_proto.h) | Embedded non-blocking HTTP configurator (:15444), CSRF/form/JSON helpers |
| [`pc/k15-pc-sync/src/main.rs`](../pc/k15-pc-sync/src/main.rs) | Windows SMTC, cover crop/resize, LRCLIB lyrics, WASAPI loopback FFT, TCP/UDP |
| [`tests/test_k15.c`](../tests/test_k15.c), [`.github/workflows/ci.yml`](../.github/workflows/ci.yml) | C regression tests, Rust tests, MIPS cross-compile & ELF ABI checks |

## Running tests locally

Run these from the repo root (CI pins Zig `0.17.1` and `nothings/stb` at commit `21866938dc8288aec83f31bb02e655a0d3847cd7` inside `build.ps1` / `build.sh`). None of these tests touch the K15.

### C tests (Windows)

```powershell
New-Item -ItemType Directory -Force out | Out-Null
zig cc -O2 -Wall -Wextra -I src -o out\test_k15.exe tests\test_k15.c -lm
if ($LASTEXITCODE -ne 0) { throw "C test build failed" }
.\out\test_k15.exe
if ($LASTEXITCODE -ne 0) { throw "C tests failed" }
```

### C tests (Linux)

```bash
mkdir -p out
zig cc -O2 -Wall -Wextra -Isrc -o out/test_k15 tests/test_k15.c -lm && ./out/test_k15
```

This tests the real production headers directly: `S24_3LE` decoding, PC command validation, UTF-8 truncation, Govee ID/DHCP collision reconciliation and `govee_ui`/`govee_enable`/ON-only dispatch policy, synced lyric lookup (with signed offset underflow/overflow bounds), touch hitboxes, `auto_usb` transitions, strict HTTP/1.0–1.1 framing/CSRF/`415`/percent-decoding/JSON/alias parsing (`k15_web_proto.h`), framebuffer dirty-rect rotation + failed-pan recovery (verifying page 0 is never touched), and POSIX seqlock FFT SHM + locked transactional `lights.conf` concurrency/rollback on Linux.

The Linux suite starts two writers against a temporary config and checks that both edits survive. It also checks read failures, listener and client shutdown with local socket pairs, stale browser edits, and discovery replies from a lamp forgotten during the scan. Windows host C tests skip the POSIX-only cases.

### Rust companion tests & release build

```powershell
cargo test --locked --manifest-path pc/k15-pc-sync/Cargo.toml
cargo build --release --locked --manifest-path pc/k15-pc-sync/Cargo.toml
```

Covers line-length bounds, field sanitization, app/device matching, adaptive NFFT sizing, >60 dB stereo channel isolation, JSON unescaping, and LRC parsing. (The live LRCLIB network smoke test is marked `#[ignore]` so offline/CI test runs stay deterministic.)

### What CI covers vs. real hardware

GitHub Actions checks shell syntax/LF endings, catches accidentally staged secrets, cross-compiles all 4 MIPS binaries, verifies ELF ABI flags (`o32`, `MIPS32r2`, `LSB`, `NaN-2008`, static), runs the Linux C tests, and runs the Windows Rust tests + release build. Obviously CI doesn't have a real K15 or speakers attached, so real-device changes still need a quick sanity check on hardware.

## Release hardware checklist

Keep the volume low before testing audio changes:

- **Detachment & memory:** Close the deploy terminal, run `status` in a fresh one, and confirm `librespot`, `k15-spotbridge`, and `k15-spec` are up with matching `--version` and normal free RAM.
- **Spotify Connect:** Check track title, progress, cover art, pause/resume, skips, same-album track changes, and VU needles settling on pause.
- **USB controls & seek:** Drag the progress bar, verify seek accuracy, and test track-change-mid-drag (old seek shouldn't jump the new track).
- **Simple mode & lyrics:** Check a song with synced lyrics, an instrumental/unmatched track, live scrubbing, and volume HUD readability.
- **Framebuffer, volume & themes:** Cycle Bars, Curves, Lights, and USB; trigger volume during title scroll, art fade, and FFT (verify first tap on Stock FiiO volume screen dismisses it without activating underlying buttons, and Compact/Top Bar modes keep full 50 fps FFT pacing); switch inputs to confirm a clean return to page 0.
- **Concurrent changes** — While renaming a light, remove an earlier entry in another browser. Saving the old row should leave the replacement untouched. Forget a responding lamp during a full scan and confirm only a later scan can restore it.
- **Stock volume** — Start a swipe or touch a Lights control, then turn the knob before lifting your finger. Releasing should leave the underlying page and settings unchanged.
- **Web configurator:** Open `http://<K15_IP>:15444`, check live CPU/RAM gauges, toggle settings concurrently with K15 touchscreen edits, verify Govee hide/disable (`govee_ui=0`) centers Knob Lighting and omits Govee devices, and verify Custom Static Colors persist across pauses and input switches.
- **Endpoint & app targeting:** Switch Windows default output while K15 stays connected, and test `--app` / `--device` independently.
- **Lights:** Confirm only ON + selected Govee lights change color (OFF/unreachable lights stay untouched), and check role cycling, scanning, and disabling.
- **Endurance:** Sleep/wake the PC, verify clean reconnect, and check `/tmp` sizes after a longer listening session.

## Cutting a release

- Bump versions together in [`src/k15_version.h`](../src/k15_version.h) and [`pc/k15-pc-sync/Cargo.toml`](../pc/k15-pc-sync/Cargo.toml) (plus `Cargo.lock`), and add a short entry to [`CHANGELOG.md`](../CHANGELOG.md).
- Double-check `git status` and `git diff` so no keys, credentials, local IPs, Govee IDs/aliases, logs, or raw screenshots slip into a commit.
- Keep existing Git tags immutable and use sample data for any new gallery screenshots.
