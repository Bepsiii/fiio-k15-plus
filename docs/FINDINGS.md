# What we learned on the FiiO K15

[Home](../README.md) · [Technical reference](TECHNICAL.md) · [Verification checklist](TESTING.md)

This record covers the K15 on stock **v159**. It separates the hardware research we relied on from the playback behaviour we investigated and the conventions we designed for K15+. It is a record of this implementation, with no claim of priority or compatibility across firmware versions.

## Groundwork by aundhe1m

The starting point was **[aundhe1m’s FiiO K15 DOOM project](https://github.com/aundhe1m/fiio-k15-doom)**. Their [device research](https://github.com/aundhe1m/fiio-k15-doom/blob/main/docs/technical/device.md), [development notes](https://github.com/aundhe1m/fiio-k15-doom/blob/main/docs/technical/development.md) and [design and test record](https://github.com/aundhe1m/fiio-k15-doom/blob/main/docs/technical/design.md) made it practical to work with the K15’s existing Linux environment. Please credit that work when reusing these hardware details.

| Earlier research | How K15+ uses it |
|---|---|
| X2000 architecture, floating-point ABI and stock network development access | Build compatible executables on a separate computer and transfer them to writable data storage. |
| Three display pages, portrait memory layout and touch coordinates | Leave the first page to FiiO and present temporary views on the other pages. |
| FiiO player queues and input selection | Request an input that routes the Linux PCM stream to the DAC. |
| Stereo packed 24-bit PCM, PC28 enable and a paused player retaining the PCM | Open the correct sink, maintain its route and handle an occupied device without terminating the stock player. |

The DOOM project has its own firmware builder, game integration and documentation. K15+ does not require its image, launcher or game files. The following sections cover work on music playback and the companion interface.

## What the stock software can display

### Streaming can act as a Spotify front end

The useful distinction is between what draws the page and what supplies the music. FiiO’s `mq_ui` can draw the track, cover, timeline and VU needles while the Connect player supplies audio. In the tested Streaming mode, an `a202` message carrying `work_mode=ROON` exposes previous, play/pause, next and seek. That explains the ROON label even though Spotify is playing.

The bridge pairs this with `a103` progress, `aa05` cover reload and `a644` meter messages. Native touch actions appear in the UI log. Watching those lines means the bridge can respond without becoming a second consumer of FiiO’s queues. The [message tables](TECHNICAL.md#stock-player-and-ui) record the fields and direction.

**How to check** — Start a Spotify track, seek on the stock display and watch the position in the Spotify app. Open the native meters and pause. The needles should settle. The Streaming input is the relevant test for metadata. Local Play can carry PCM without providing the same integration.

### A cover is a file and a notification

On v159 the stock UI reads `/usr/data/fiio/cover.jpg`. Sending the notification without preparing the file can leave the old art on screen. Large or progressive JPEG input caused reliability problems in the stock decoder. K15+ decodes and resizes the cover, writes a 240 × 240 baseline JPEG to its own staging path and renames the complete file into place.

The same artwork can occur on consecutive tracks. A cached match alone is insufficient because another stock source can replace the destination. The bridge checks the file’s identity and modification time before skipping a duplicate write. Metadata and art have independent retry timing so delayed artwork need not delay the title.

**How to check** — Skip between tracks on the same album, change albums, leave Streaming and return. Check whether the final title and art agree. Never feed experimental images directly to the stock decoder.

### USB, spectrum and Lights need a different approach

We have working messages for the stock media fields and VU needles. We have not established a stock command for laying out an arbitrary page with custom controls, a spectrum or a lyrics panel. K15+ therefore draws these views on the spare framebuffer pages and reuses the device font, theme and live top bar. This keeps the original interface available underneath.

A full logical frame is **1020 × 240 × 4 = 979,200 bytes**. All three pages together occupy **2,937,600 bytes**. A capture helper returning a single page is valid at the smaller size. To interpret a capture, check whether the helper returned the active page or the whole mapping before applying any page offset. A page-zero capture can show the stock screen even when an overlay is visible.

A second display issue only appears during alternating updates. A marquee, seek thumb or disappearing volume overlay can leave an old image on every other frame if just one page receives its changed region. The production renderer accumulates each change for both back pages and clears only the page it presented successfully. [Host tests](../tests/test_k15.c) exercise the same rotation and damage code.

**How to check** — Let a long title scroll, adjust volume and wait for the overlay to disappear. Try the same sequence in Simple mode, then change inputs. Look for alternating old text, a stale slider or an overlay remaining over the stock page.

## What the music path revealed

### A matching CPU does not guarantee a working player

The [q2-librespot build](https://github.com/DiamondBond/q2-librespot) matches the X2000 ABI. Its clock shim expects a newer kernel interface. The stock K15 kernel returns `ENOSYS` for that call, so the player can fail before it opens an audio device. The build tool checks the expected function layout and adapts that downloaded player copy on the build host. FiiO’s libraries and kernel stay in place. See [clock compatibility](TECHNICAL.md#clock-compatibility).

### Metering can follow the same bytes that reach the sink

The Spotify meter reads packed stereo samples from the player subprocess and forwards the byte stream to `aplay`. Level and spectrum calculations operate on decoded copies. The analog needle update is separate from the spectrum clock. At 44,100 frames per second, advancing 882 frames gives a 20 ms hop even when read boundaries fall elsewhere. This distinction avoids tying visual cadence to pipe chunk size.

The term **bit-perfect** here describes the PCM pass-through at the meter. It makes no assertion about the original streaming codec, player volume, USB mixer or downstream analogue output.

### The USB cable and Windows session answer different questions

The K15 can play USB audio without knowing the media title or app. Windows media sessions supply that information and handle transport commands. WASAPI loopback supplies samples for analysis from an output endpoint. The active media session and default audio output can refer to different things. This is why K15+ exposes both `--app` and `--device`.

**How to check** — Play music on the K15 while another app owns the Windows default output. Check title, controls and spectrum separately. The shared mix rate is a Windows endpoint property. A displayed rate alone does not prove the encoding or rate of the recording.

## Other v159 observations

| Observation | Consequence for K15+ |
|---|---|
| USB mode changes, knob activity and VU visibility appear in stock logs | K15+ can close its page on input change and show a live volume overlay without polling the screen for digits. The patterns are firmware dependent. |
| The knob driver needs a timed PWM latch after the six LED commands | The driver keeps that sequence together. The artwork palette is computed from the decoded cover, independently of PCM playback. |
| A shell launched through network ADB can lose its children when the terminal closes | Each supervised service detaches and ignores hangup. Supervisors restart failed processes during the current boot. |
| Album caches and logs compete with playback for a small amount of RAM | The launcher keeps temporary caches in RAM, and the bridge prunes cached files and limits log growth. Space and available memory still need checking during long sessions. |

## What belongs to K15+

The LAN messages, FFT shared-memory layout, Windows session preference, LRCLIB timing, colour roles and `lights.conf` format are K15+ design choices. They are not stock FiiO protocols. Govee discovery and live status are separate from the K15’s own knob driver. The [technical reference](TECHNICAL.md) documents the boundaries and the [user guide](GUIDE.md) covers the settings.

## Limits of the evidence

Automated tests exercise parsers, state changes, rendering maths and builds. They cannot confirm a physical panel’s colours, speaker output, Windows application behaviour or the power state of a lamp. A new firmware build needs fresh checks of input routing, queue messages, log formats, display geometry and the lighting driver. Keep private captures, logs, configuration files and device identities out of public reports.
