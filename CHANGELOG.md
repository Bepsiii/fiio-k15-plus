# K15+ release history

[Home](README.md) · [User guide](docs/GUIDE.md) · [Tagged revisions](https://github.com/Bepsiii/fiio-k15-plus/tags)

These entries describe changes to the software. The screenshot gallery and expanded documentation on `main` do not require a firmware update or a reinstall.

## [v1.4.1](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.4.0...v1.4.1)

- Refined text, contrast and spacing across USB, Simple mode, spectrum and Lights. Compact volume overlays keep lyrics and lighting controls in view.
- Shared the production framebuffer rotation and damage code with the host tests. Added checks for page changes and failed presentation.
- Refined lyric handling and added the native `--no-lyrics` preference. See [lyrics privacy](SECURITY.md#lyrics).

## [v1.4.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.3.1...v1.4.0)

- Added timed LRCLIB lyrics to the simplified USB player using a background Windows worker.
- Kept track details and the seek bar on the left so the lyrics pane can stay visible.

## [v1.3.1](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.3.0...v1.3.1)

- Refined FiiO-style controls, USB session handling and Windows playback preferences.
- Separated Govee reconciliation and dispatch checks into a portable header. Added regression coverage for changed addresses and playback state.

## [v1.3.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.2.0...v1.3.0)

- Added persistent Govee colour roles and local aliases, a blurred artwork backdrop and a simplified tap-to-reveal USB layout.

## [v1.2.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.1.0...v1.2.0)

- Added preferred Windows endpoints, adaptive spectrum sizing, sticky media selection and app preferences.
- Added playback speed, seek support, source and format information plus optional automatic USB opening.

## [v1.1.0](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.0.1...v1.1.0)

- Matched slider geometry and colours to the stock display. Added per-page dirty regions, touch feedback, two-span title scrolling and artwork transitions.

## [v1.0.1](https://github.com/Bepsiii/fiio-k15-plus/compare/v1.0.0...v1.0.1)

- Improved artwork retries, light identity matching, scan cancellation, track-aware seeking, spectrum resets and Windows event handling.
- Moved shared behaviour into production headers exercised by tests and expanded MIPS ELF checks.

## [v1.0.0](https://github.com/Bepsiii/fiio-k15-plus/tree/v1.0.0)

- Established the versioned suite with Spotify Connect, stock playback integration, a packed PCM meter tap, stereo spectrum, USB Now Playing, the Windows companion and artwork-based lighting.
- Included separate spectrum buffers, Windows sign-in installation, pinned image and font headers, host tests and CI.
