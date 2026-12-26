# PrismVJ

PrismVJ is a free, open-source alternative to Resolume™ Arena for live video performance on Windows. It does as much as possible on the GPU: HAP and DXV movies decode straight to textures, and mixing, effects and projection mapping run in shaders. A C++ engine (`engine/`, Direct3D 11) renders and drives every output; the app (`ui/`, Qt 6) runs in its own process and controls it, so a UI problem never stops the outputs. It plays along with CDJs over Pro DJ Link, runs thousands of community shaders from the ISF library, shares video with other apps over Spout and NDI®, and has Ableton Link, DMX (Art-Net and sACN), MIDI, OSC and SMPTE timecode.

![PrismVJ playing the Neon Nights example](docs/screenshots/main.png)

## Example

![Six looks from the Neon Nights example](docs/screenshots/looks.jpg)

[Neon Nights](docs/examples/Neon%20Nights.prismvj) is a composition made only with PrismVJ's own generators, effects and text, so it needs no media files. Download it, open it with Composition → Open and click a column to play its look. All the pictures on this page except the ISF Library show it.

## Features

### Playback and media
- **GPU-decoded HAP and DXV.** Hap, Hap Alpha, Hap Q, Hap Q Alpha, Hap Alpha-Only and DXV3 (normal and high quality, with or without alpha) play from the original file. Compressed DXT/BC textures go straight to the GPU, and reverse, speed changes and scrubbing are instant.
- **Other formats.** ProRes, Animation, H.264, H.265 and other movies play from the original file through FFmpeg, keeping alpha and audio. Animated GIFs, still images and numbered image sequences also play.
- **Clip transport:** forward, reverse, pause, loop, ping-pong, random (with interval and distance), play once and eject, play once and hold. Also speed, in/out trimming, six cues, BeatLoopr, and restart or pick-up when you return to a clip.
- **Timing:** Timeline, BPM Sync and SMPTE timecode transport modes, plus beat snap and quantized triggering.
- **Audio:** each clip has its own soundtrack with volume and pan. You can pair a separate audio file with any visual, and Linked AV faders move audio and video together.
- **Recording and snapshots:** record the output with mixed audio, or save a PNG of the output or of a single clip. New recordings and snapshots drop into the clip bank.

### Converter
- **Built-in HAP converter**, in the style of Resolume Alley: drop in files, folders or image sequences and they convert to **HAP**, or to **HAP Alpha** when the clip actually uses transparency. A clip that merely has an alpha channel but is fully opaque gets plain HAP and stays half the size. HAP Q and an Auto High Quality preset are there too.
- **Settings:** size (fit, fill or stretch), frame rate, trim, sound (Linear PCM), and the output folder.
- **Fast:** two files encode at a time, sharing all CPU cores, each using multithreaded HAP compression.

![HAP converter](docs/screenshots/converter.png)

### Composition
- **Decks, layers and columns.** Multiple decks with renameable columns, and clips can persist across decks.
- **Layers** have their own blend mode, opacity, audio, bypass and solo, plus mask mode, locking and auto-transitions.
- **Groups** work as sub-compositions with their own effects, transform, faders and column triggers.
- **Crossfader:** A/B buses with Overlap, Linear, Smooth or Cut curves, and Fade, Jump, Jump & Return or Cut behaviours.
- **Effect clips:** a slot can hold an effect that processes every layer beneath it.
- **Video Router:** route the layers below, or a chosen layer or group, back in as a source.
- **Preview monitor:** cue clips and effects before they go live.
- **Dashboards:** eight assignable dials on the composition, each layer and each clip.
- **Saving:** save and open compositions, autosave and crash recovery, missing-file relinking, and undo/redo.

### Effects and sources
- **100+ GPU video effects**, including every effect in the Resolume manual's effect list: colour, distortion, blur, stylize, keying, glitch, feedback and time effects (Stop Motion, Delay RGB, Freeze), tiling, Cube Tiles, Videowall, Luma Waves, Pixels In Space and more. Each has opacity, blend mode, bypass, presets and drag-to-reorder, on any clip, layer, group or the whole composition.
- **19 audio effects:** EQ, filters, delay, reverb, distortion, compressor, limiter, chorus, phaser, flanger, auto pan and more.
- **40 generators:** shapes, patterns, fractals, particles, lasers, audio spectrum and waveform, colour bars and a test card.
- **Text Animator** with per-character animation.
- **Live inputs** from capture devices, screen capture, Spout senders and NDI® sources. The Sources browser lists the Spout senders and NDI sources it finds.
- **ISF Library**: search, preview and install over 10,000 effects, generators and transitions from [editor.isf.video](https://editor.isf.video/shaders) straight from the effects browser. Installed shaders load every time PrismVJ starts.
- **Full ISF support**: multi-pass, persistent and float buffers, custom pass sizes, vertex shaders, audio waveform and FFT inputs, extra image inputs, imported images and transitions, which work as layer blend modes, clip transitions and crossfader mixes. Shaders also import from `.fs` files and folders.

![ISF Library](docs/screenshots/isf-library.png)

### Parameter animation
- Any parameter can run on **Timeline**, **BPM Sync**, **Clip Position**, a **Dashboard** dial, or **Audio Analysis** (FFT of the composition, a group, a layer, a clip or an external input).
- Each animation has its own transport: loop, bounce, random or once. You set duration in seconds or beats, drag the range directly on the slider, and can draw envelope curves.
- **Audio-reactive control** has adjustable band, gain, fall and response.

![A clip's effects, one of them moving with the beat](docs/screenshots/effects.png)

### Projection mapping (Advanced Output)
- Multiple screens with rectangular and polygon slices, slice masks, and a layer or group as each slice's input.
- Perspective, grid and bezier warping.
- Soft-edge blending with gamma, power and luminance.
- Per-slice colour correction, a test card, identify, output delay, and presets.
- Output windows get the composition from the GPU every frame.
- A screen can also be a Spout sender or an NDI® source, with its own name and resolution.

### Sharing video with other apps
- **Spout output (Windows):** the composition goes out as the Spout sender "PrismVJ", for TouchDesigner, Resolume, OBS and other Spout apps on the same computer.
- **NDI® output:** the composition goes out as the NDI source "PrismVJ" on the network.
- **Spout and NDI inputs:** any Spout sender or NDI source plays in a clip slot like a camera.
- Switch the composition senders on in the Output menu. They stay on until you switch them off.
- NDI needs the free NDI Runtime from [ndi.video](https://ndi.video/). Spout is Windows-only and needs nothing extra.

![Advanced Output with three slices](docs/screenshots/advanced-output.png)

### Control and sync
- **Pro DJ Link (CDJ / XDJ / DJM):** PrismVJ joins the DJ network as a virtual player. It shows what every deck is playing (title, artist, BPM, pitch, playhead, on-air and master) and can follow the master player's tempo and beat.
- **Track triggers:** map a song to a clip and that clip plays whenever the song plays on any deck, locked to the track's playhead and pitch. It holds when the DJ pauses and stops when the track is unloaded. Matching works by title and artist, so it follows the song across USB sticks.
- **Ableton Link:** tempo and beat phase stay in sync with Ableton Live, Traktor and other Link apps on the network, with optional start/stop sync.
- **Akai APC40 and APC20 support:** plug in a first-generation APC40 or an APC20 and it works with no setup. PrismVJ switches it to host mode and the clip pads mirror your clip grid: amber for a clip, green when playing, blinking when queued. Tracks control layers and scene rows control columns. Clip stop, track select, activator, solo, crossfader A/B, faders, master and crossfader all work, and the bank buttons scroll through bigger compositions. On the APC40, the knobs drive the dashboards with their LED rings, plus transport, tap tempo, nudge and deck select.
- **MIDI:** learn mode, controller feedback, BPM from MIDI clock, and value, toggle, momentary, trigger, set and relative (encoder) modes.
- **OSC** input and feedback output.
- **DMX:** pixel-mapped fixture output over Art-Net or sACN, and DMX input for shortcuts.
- **SMPTE LTC** timecode input.
- **Keyboard shortcuts** for any control. Shortcut sets save as presets and can target a specific item or whatever is selected.
- **Tap tempo, resync** and global speed.

## Download

**Windows (x64):** this version has no release yet: the [latest release](https://github.com/jwfeniello/prismvj/releases/latest), 0.2.0, is still the earlier Electron app. Until 0.3.0, open the newest green run on the [Actions](https://github.com/jwfeniello/prismvj/actions/workflows/build.yml?query=branch%3Amain) page and download its `PrismVJ-win-x64` artifact (you need to be signed in to GitHub). Extract it, and the zip inside it, anywhere and run `prism-ui.exe`. FFmpeg is included (in `tools`). Settings are stored under the `PrismVJ` key of the current user's registry, logs and the ISF Library in `%LOCALAPPDATA%\PrismVJ\prism-ui`, and recordings in `Videos\PrismVJ`. For NDI, also install the [NDI Runtime](https://ndi.link/NDIRedistV6).

**Linux:** there is no Linux build of this version. The engine builds and passes its tests on Linux, but its Linux GPU layer (Vulkan) is not written yet. The last Linux package is the one of the earlier Electron app.

## Building from source

Windows 10 or later with Visual Studio 2022 (C++), CMake 3.24+, Ninja, Qt 6.10 (msvc2022_64) and, for the tests, Node.js 22+. FFmpeg (a shared development build such as BtbN's win64-gpl-shared) adds movie decoding and recording; without it the engine plays HAP, DXV, images and GIFs. `engine/README.md` and `ui/README.md` have the details and every build option.

Run these in a Developer PowerShell for VS 2022 (x64). Configuring the engine downloads Diligent Core and the shader compilers it uses.

```powershell
git submodule update --init --recursive
cmake -S engine -B build-engine -G Ninja -DCMAKE_BUILD_TYPE=Release -DPRISM_FFMPEG_DIR=C:\path\to\ffmpeg
cmake --build build-engine
cmake -S ui -B build-ui -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:\Qt\6.10.3\msvc2022_64 -DPRISM_ENGINE_BINARY=$PWD\build-engine\prism-engine.exe
cmake --build build-ui
cmake --install build-ui --prefix release\prismvj
```

Then start `release\prismvj\prism-ui.exe`, or `Launch PrismVJ.cmd`, which keeps the profile beside the project.

| Command | Result |
| --- | --- |
| `npm ci` | Installs the test tools (Playwright, for the shader suites in Chrome) |
| `npm test` | The engine suites (set `PRISM_ENGINE_PATH` to the built `prism-engine.exe`) and the reference suites |
| `npm run test:native` | The pixel suites against the engine |
| `npm run test:spec` | The logic suites against the C++ ports (build the binding first with `npm run build:native`) |
| `npm run package -- release\prismvj` | The release zip in `release/`: the installed folder, ffmpeg and ffprobe from beside `PRISM_FFMPEG_PATH` in `tools`, and the licenses |

`reference/` holds the JavaScript that PrismVJ was first written in (it ran in Electron until version 0.2.0). It is not part of the app: the tests compare the C++ against it, and `scripts/export-catalog.mjs` builds the engine's effect and shader catalog (`engine/catalog/fx-catalog.json`) from its definitions.

GitHub Actions builds and tests the Windows zip for every push and pull request. Pushing a tag that matches the version in `package.json` (for example `v0.3.0`) publishes it as a release.

## Keyboard

| Key | Action |
| --- | --- |
| Ctrl+N / Ctrl+O | New / open composition |
| Ctrl+S / Ctrl+Shift+S | Save / save as |
| Ctrl+Z / Ctrl+Y | Undo / redo |
| Ctrl+C / Ctrl+X / Ctrl+V / Delete | Copy / cut / paste / remove clips |
| Ctrl+Shift+A | Advanced Output |
| Ctrl+R | Start or stop recording |
| Ctrl+Shift+P | Snapshot of the output |
| Ctrl+, | Preferences |

Any other control can get a key, a MIDI message, an OSC address or a DMX channel under Shortcuts → Keyboard, MIDI, OSC and DMX. The fixed keys of the Electron app (layer select, clip and column triggers, cues, BeatLoopr, transport and blackout keys) are not in this version.

## License

PrismVJ is free software released under the [GNU General Public License v3.0 or later](LICENSE).

## Third-party software

PrismVJ includes [Ableton Link](https://github.com/Ableton/link) (GPLv2+), [Qt](https://www.qt.io/) (LGPLv3), [Diligent Engine](https://github.com/DiligentGraphics/DiligentCore) (Apache 2.0) and the shader compilers it builds in, [Spout](https://spout.zeal.co/)'s SpoutDX (BSD 2-Clause), the NDI® SDK headers (MIT) and, in release builds, [FFmpeg](https://ffmpeg.org/) (GPL). The NDI runtime is not included: PrismVJ loads the NDI Runtime you install from NDI. NDI® is a registered trademark of Vizrt NDI AB. The Pro DJ Link support is based on Deep Symmetry's [dysentery](https://github.com/Deep-Symmetry/dysentery) protocol analysis and [prolink-connect](https://github.com/evanpurkhiser/prolink-connect) (MIT). Shaders from editor.isf.video belong to their authors. The licenses are in the `licenses` folder of each release.

Resolume is a trademark of Resolume BV. PrismVJ is not affiliated with or endorsed by Resolume.
