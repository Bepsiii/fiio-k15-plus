# Development and verification

[Home](../README.md) · [User guide](GUIDE.md) · [Technical reference](TECHNICAL.md) · [CI workflow](../.github/workflows/ci.yml)

## Source map

| Start here | Responsibility |
|---|---|
| [run.sh](../scripts/run.sh), [stop.sh](../scripts/stop.sh) | Detachment, process supervision, cache setup and shutdown |
| [aplay-k15.sh](../scripts/aplay-k15.sh), [k15-spotctl.c](../src/k15-spotctl.c) | Stock input selection, control helper and Connect audio sink |
| [k15-spotbridge.c](../src/k15-spotbridge.c) | Spotify state, native queue messages, artwork, IR, PC connection and lighting dispatch |
| [k15-vumeter.c](../src/k15-vumeter.c), [k15_fft.h](../src/k15_fft.h) | Packed PCM forwarding, VU levels, FFT and single-writer shared buffers |
| [k15-spec.c](../src/k15-spec.c), [k15_fb.h](../src/k15_fb.h) | Page layout, text, gestures, transitions, dirty regions and presentation |
| [k15_common.h](../src/k15_common.h) | Shared parsing, playback policy, touch boundaries and sample decoding |
| [k15_lights.h](../src/k15_lights.h), [k15_govee.h](../src/k15_govee.h) | Lighting preferences, hardware driver, network operations, device identity and dispatch policy |
| [main.rs](../pc/k15-pc-sync/src/main.rs) | Windows media sessions, artwork, timeline, lyrics, WASAPI loopback and TCP/UDP |
| [C tests](../tests/test_k15.c), [CI](../.github/workflows/ci.yml) | Host checks, cross-compilation, ELF validation, Rust tests and release build |

## Local checks

Run from the repository root. Match the CI toolchain with Zig 0.17.1. The following checks do not deploy or contact the DAC.

### C tests on Windows

```powershell
New-Item -ItemType Directory -Force out | Out-Null
zig cc -O2 -Wall -Wextra -I src -o out\test_k15.exe tests\test_k15.c -lm
if ($LASTEXITCODE -ne 0) { throw "C test build failed" }
.\out\test_k15.exe
if ($LASTEXITCODE -ne 0) { throw "C tests failed" }
```

### C tests on Linux

```bash
mkdir -p out
zig cc -O2 -Wall -Wextra -Isrc -o out/test_k15 tests/test_k15.c -lm && ./out/test_k15
```

The tests use the shipping headers for signed 24-bit conversion, USB commands, UTF-8, device matching, lighting policy, timed text, touch regions and playback transitions. The POSIX shared-memory test runs on Linux and is excluded on Windows. The framebuffer test compares every presented pixel against the logical image over 60 frames for each buffer configuration, injects a pan failure and checks that page zero stays untouched.

### Windows companion

```powershell
cargo test --locked --manifest-path pc/k15-pc-sync/Cargo.toml
cargo build --release --locked --manifest-path pc/k15-pc-sync/Cargo.toml
```

Tests cover message boundaries, field cleanup, source names, endpoint matching, adaptive FFT sizes, channel isolation, timed text and JSON escapes. The live lyrics smoke test is ignored by default. A normal CI run does not establish live service availability.

### Target binaries

The [PowerShell builder](../build.ps1) and [Bash builder](../build.sh) fetch missing headers at a pinned stb revision, cross-compile the four static helpers and prepare a separate copy of the upstream player. To repeat a particular build, record the Zig version, upstream player archive and revision of this repository. The automatic player download follows the upstream release when a local archive is absent. The scripts reuse headers that already exist.

CI checks shell syntax and line endings, a limited set of sensitive filenames and strings, MIPS ELF properties, Linux C tests and the Windows Rust build and tests. It does not install the player, validate a new upstream archive, run a Windows login session or test a physical K15. A green build cannot replace the checks below.

## Hardware checklist

This is a procedure for a release candidate. It does not imply these checks ran for each documentation change. Keep the volume low and use the owner’s trusted test network.

| Check | Expected observation |
|---|---|
| Startup and detachment | After closing the deployment terminal, a separate status call still shows the player, bridge and renderer. Confirm matching helper versions and record available memory. |
| Spotify handoff | The Streaming page follows the selected title, progress and artwork. Test pause, resume, track skips and a same-album change. Observe the VU needles returning to rest. |
| USB transport | Compare the PC and K15 positions. Seek forward, then change tracks during a drag. The previous track’s target must not apply to the new track. Check a non-seekable source. |
| USB automation | With automatic opening enabled, dismiss the player, pause and resume. It should stay closed. After a sustained stop and new playback it should open again. |
| Simple mode | Compare a timed track, a track without timed text and disabled lookups. Check long text, seek preview, the next line and the volume overlay. |
| Framebuffer | Alternate bars, curves, Lights and USB. Trigger volume during scrolling and artwork transitions. Verify both dark and light themes, restored pixels and return to the stock screen after changing input. |
| Endpoint selection | Change the default Windows output while the K15 remains active. Reconnect USB and check the preferred endpoint. Test the media app selection independently. |
| Lighting | With permission, test a selected lamp that is on, an off lamp and an unreachable entry. Only the eligible light should receive colour. Verify disabling sync, rescanning, aliases, roles and both pages. |
| Recovery and endurance | Close the spectrum, sleep and resume the PC, then check reconnection. Compare available memory, temporary storage and log sizes at similar points in a longer session. Check stop and subsequent start. |

## Publishing changes

- For a software release, align [the C version](../src/k15_version.h), [Cargo manifest](../pc/k15-pc-sync/Cargo.toml) and lockfile. Record the scope in [release history](../CHANGELOG.md). Keep published tags immutable.
- Check the staged diff and tracked filenames. Keep keys, credentials, downloaded third-party files, local device records, player logs and original display captures out of the commit.
- For gallery changes use sample track and lamp data, verify each image at 1020 × 240, check metadata and link the images with relative paths. Do not redistribute the device font.
- Run the applicable checks and report automated results separately from hardware observations.
