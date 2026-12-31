# K15+ security and privacy

[Home](README.md) · [User guide](docs/GUIDE.md) · [Technical reference](docs/TECHNICAL.md)

K15+ is an unofficial experiment for a K15 on a **trusted private network**. Start with the physical volume low. The Connect launcher requests an initial software volume of 100. Confirm the selected output and level before listening.

## Network boundaries

[aundhe1m’s K15 development notes](https://github.com/aundhe1m/fiio-k15-doom/blob/main/docs/technical/development.md) document stock network ADB access. On the tested v159 setup, a host that can reach TCP 5555 can obtain a privileged shell without a password. K15+ uses this existing service for deployment. Stopping K15+ leaves stock ADB running.

Keep untrusted devices off this network. Do not forward these ports to the internet. The companion protocol has no login or transport encryption. Anyone with network access to the bridge could interfere with the display or replace the current companion connection. Use one companion at a time.

| Interface | What crosses it |
|---|---|
| Stock TCP 5555 | Privileged deployment and diagnostics over network ADB |
| K15 TCP 15442 | Active PC sends metadata, timing, artwork and optional lyrics. K15 sends transport commands and requests spectrum updates. |
| K15 UDP 15443 | Stereo frequency levels. The active TCP peer address must match. This filter does not establish identity. |
| Govee UDP 4001–4003 | Optional multicast discovery, replies, status queries and colours on the LAN |
| Local Unix socket `/tmp/k15-pc-ctl.sock` | Renderer commands to the bridge, mode `0600` |

The Windows companion analyses the selected output only when the spectrum is requested. Its UDP payload contains levels from the endpoint mix, which may include other apps. The USB audio stream goes directly to the DAC. Neither this packet nor a lyric lookup contains raw PCM.

## Lyrics

The native Windows companion contacts **[LRCLIB](https://lrclib.net/)** over HTTPS when tracks change, even with Simple mode closed. The exact lookup sends title and artist, with album and duration when available. Fallback search sends title and artist. Results are cached in PC memory. Timed text goes over the local TCP connection to `/tmp/k15-pc.lrc`.

To disable lookups, add `--no-lyrics` to the native executable’s arguments. The installer starts the default configuration immediately. If you require **no lookups from first use**, use the [manual launch instructions](docs/GUIDE.md#manual-launch-without-lyrics) and skip the standard installer. For a scheduled task, retain the option in its action and check it after reinstalls. See [Windows settings](docs/GUIDE.md#windows-companion).

## Storage and removal

“Zero-flash” means **no firmware flashing**. It does not mean zero writes to data storage. The K15 software runs in userspace, interacts with the display, input, audio and lighting drivers and leaves stock executable files, boot scripts and firmware partitions in place.

| Location | Contents and cleanup |
|---|---|
| `/usr/data/spotify/` | K15+ binaries, launcher scripts, `lights.conf` and the player cache. The K15 uninstaller deletes this directory, including preferences and saved sign-in. |
| `/usr/data/spotify/cache/` | Player credentials and volume can persist across reboots. The offline cache links into RAM. |
| `/usr/data/fiio/cover.jpg` | Stock Streaming artwork location. A cover may remain or be replaced by the stock player. Uninstall does not restore a previous cover. |
| `/tmp` and `/dev/shm` | Playback state, covers, timed text, sockets, logs, temporary cache and spectrum buffers. Some temporary data can remain after stop or uninstall until reboot. |
| Windows | The sign-in task and staged files under `%LOCALAPPDATA%\FiiO-K15-Sync` are removed by [the separate PC uninstaller](pc/uninstall-autostart.ps1). |
| Build computer | Local deployment keys, downloads, Python environment, build outputs and any backups remain under your control. |

Rebooting the DAC ends K15+ until the next start. A reboot leaves installed files and saved credentials intact. To forget the saved Spotify login while keeping the install, stop K15+, remove only `/usr/data/spotify/cache/credentials.json` on your own unit and start K15+ again. See [maintenance and removal](docs/GUIDE.md#maintenance-and-removal).

## Safe diagnostics

- Do not modify firmware partitions, root filesystems, boot scripts, `mq_ui` or `mq_player`. Avoid creating the stock ADB-disable flag, which can prevent further access after boot.
- Keep ADB keys, the player cache, access tokens, light identities and aliases, local addresses, raw captures and playback logs private. The status command can include track metadata.
- Use sample data for public screenshots. Check filenames, visible text and embedded metadata. The [README gallery](README.md#screenshots) uses sample data from the renderer.
- If something goes wrong, stop the suite or reboot the K15, then check stock playback before retrying. Report a minimal, redacted description with firmware and K15+ versions.
