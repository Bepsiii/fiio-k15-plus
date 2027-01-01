# Security & Privacy

[Home](README.md) · [User guide](docs/GUIDE.md) · [Technical reference](docs/TECHNICAL.md)

K15+ is meant for a **trusted home network**. Start with your physical volume low — `librespot` launches at software volume 100 so you can control loudness cleanly from the K15's own knob.

## Local network exposure

As documented in [aundhe1m's K15 notes](https://github.com/aundhe1m/fiio-k15-doom/blob/main/docs/technical/development.md), stock K15 firmware v159 already exposes unauthenticated root ADB on TCP `5555`. K15+ uses that existing service to deploy and leaves it untouched when stopped.

Don't expose your K15 to untrusted networks or forward any of these ports to the internet. K15+'s companion and web protocols have no login or encryption — anyone on the same LAN can view live status (Now Playing, K15 CPU/RAM, and configured Govee lights while Govee is enabled), change `lights.conf` settings, scan/rename/forget Govee devices, send playback commands, or take over the active companion slot. Only run one PC companion at a time. To turn off the web server completely, set `web_enable=0` in `/usr/data/spotify/lights.conf`. The bridge normally checks for edits every 200 ms. On a successful reload it closes TCP `15444` and active web connections.

| Port / Socket | Used for |
|---|---|
| **Stock TCP 5555** | Stock FiiO network ADB (used by `deploy.ps1` / `deploy.sh`) |
| **K15 TCP 15442** | Windows companion metadata, cover art, lyrics, and K15→PC transport commands |
| **K15 UDP 15443** | On-demand stereo FFT bands (filtered to the active TCP peer IP) |
| **K15 TCP 15444** | Embedded LAN web configurator (`POST` requires `X-K15: 1` CSRF header; set `web_enable=0` in `lights.conf` to disable) |
| **Govee UDP 4001–4003** | Optional local LAN discovery, power status checks, and color updates |
| **Unix `/tmp/k15-pc-ctl.sock`** | Local touch commands from `k15-spec` to `k15-spotbridge` (`0600`) |

WASAPI loopback only runs while the FFT screen is open and sends frequency band levels (not raw audio).

## Lyrics

By default, the native Windows companion queries **[LRCLIB](https://lrclib.net/)** over HTTPS whenever the active track changes (even if Simple mode isn't open), sending the track title and artist (plus album and duration for exact matches). Results are cached in RAM on your PC and sent over LAN to `/tmp/k15-pc.lrc`.

To turn this off completely, pass `-NoLyrics` to `pc\install-autostart.ps1` (or `--no-lyrics` when running `k15-pc-sync.exe` directly — see the [user guide](docs/GUIDE.md#launching-without-lyrics)).

## What touches storage & how to clean up

"Zero-flash" means **no firmware flashing** — K15+ never modifies firmware partitions, rootfs, boot scripts, `mq_ui`, or `mq_player`. It does still write its own files and settings in userspace:

| Path | What's stored & how it's cleaned up |
|---|---|
| `/usr/data/spotify/` | K15+ binaries, scripts, `lights.conf`, and `cache/`. Deleted completely by `deploy.ps1 uninstall` / `deploy.sh uninstall`. |
| `/usr/data/spotify/cache/` | Spotify `credentials.json` and saved volume (survives reboots). `cache/offline` is symlinked into RAM (`/tmp`). |
| `/usr/data/fiio/cover.jpg` | Stock FiiO Streaming artwork file, updated on Spotify track changes (left as-is on uninstall, overwritten next time stock Streaming plays). |
| `/tmp` and `/dev/shm` | Ephemeral state, PC cover/lyrics, logs, sockets, lockfiles (`/tmp/k15-cfg.lock`, `/tmp/k15-govee.lock`), and FFT buffers (wiped automatically on reboot). |
| **Windows PC** | Login task `FiiO-K15-PC-Sync` and `%LOCALAPPDATA%\FiiO-K15-Sync` — removed by [`pc/uninstall-autostart.ps1`](pc/uninstall-autostart.ps1). |

Rebooting the K15 stops K15+ right away while keeping your install and Spotify login ready for next time you run `start`. To sign out of Spotify without uninstalling, stop K15+, delete `/usr/data/spotify/cache/credentials.json`, and start again.

## Quick safety rules

- Never touch firmware partitions, rootfs, init scripts, or `mq_ui` / `mq_player` — and don't create FiiO's ADB-disable flag or you'll lock yourself out of network ADB.
- Keep your `.adbkey`, Spotify `credentials.json`, `lights.conf` (device IDs/aliases), local IPs, and logs private before posting bug reports.
- If anything acts up, run `stop` or reboot the K15 and confirm stock playback works first.
