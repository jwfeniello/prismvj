# C++ port plan

This is the plan for moving PrismVJ from Electron and JavaScript to C++. It contains no code. It is based on the code at commit `b2c7512` (version 0.2.0 plus the Advanced Output editor fixes) and on the `linux-build` branch for the Linux build.

The goal is a C++ application with stable output timing and low latency, without breaking a working app at any point along the way. The approach:

1. **Stage 0 – preparation** in the existing JavaScript code: put the engine behind an interface, make the tests independent of WebGL, and measure today's latency.
2. **Stage 1 – native engine.** A C++ engine process renders, decodes, plays audio and drives every output. The existing Electron UI controls it.
3. **Stage 2 – backend services.** The project model, transport clock, timecode, Link, Pro DJ Link, MIDI, OSC, DMX, project files, media library and converter backend move into C++. The Electron UI becomes a client of state held in C++.
4. **Stage 3 – UI replacement.** A native UI replaces Electron.

The process split introduced in stage 1 (engine process plus UI process) is meant to stay. A UI crash or hang then never stops the outputs, and stage 3 swaps the UI client without touching the engine.

## Contents

1. [How the app works today](#1-how-the-app-works-today)
2. [Subsystem inventory](#2-subsystem-inventory)
3. [Recommended C++ stack](#3-recommended-c-stack)
4. [Stage 1 engine/UI boundary](#4-stage-1-engineui-boundary)
5. [Test strategy](#5-test-strategy)
6. [Stages and milestones](#6-stages-and-milestones)
7. [Latency and performance targets](#7-latency-and-performance-targets)
8. [Risks and open questions](#8-risks-and-open-questions)
9. [Proposed repository layout](#9-proposed-repository-layout)

---

## 1. How the app works today

Almost everything runs in one Electron renderer (the editor window), on one JavaScript thread, once per `requestAnimationFrame` (`frame()` in `reference/app.js`):

1. `transport.tick(t)` (`reference/model.js`, class `Transport`) works out which clips play, at what media time, with what weight and transition.
2. `applyAnimations()` (`reference/automation.js`, `reference/animation.js`) writes animated parameter values into the project object.
3. Timecode and Pro DJ Link following adjust the transport.
4. `engine.render(project, frames, t)` (`reference/engine.js`, `LiveEngine`) composites everything in WebGL2. On Windows that is ANGLE on Direct3D 11. Video comes from `<video>` elements, HAP/DXV from `src/gpu-video/` workers, and audio from Web Audio.
5. `outputs.present(t)` (`reference/output/windows.js`) uploads the composition canvas into each output window. Each window comes from `window.open` in the same process and has its own WebGL2 context and an `OutputMapper` (`reference/output/mapper.js`).
6. `shareOutputs.present(t)` reads the composition back through a WebGPU worker (`reference/output/share-worker.js`). It hands the pixels to the preload, which passes them to the native Spout/NDI module (`native/video/prism_video.cc`).
7. DMX pixel sampling (`engine.readRegion` plus `reference/dmx.js`), OSC feedback, the preview monitor (a second `LiveEngine` with its own WebGL context) and DOM updates follow.

The Electron main process (`electron/main.cjs`) handles file dialogs and the `prism-media:` protocol (ranged file serving). It also runs FFmpeg as a CLI for playback copies, reverse copies, thumbnails and the HAP converter, owns the UDP sockets for OSC, DMX and Pro DJ Link, and hosts Ableton Link through an N-API module (`native/link/link.cc`), polled every 33 ms.

What this costs, from measurements in [IMPLEMENTATION-STATUS.md](IMPLEMENTATION-STATUS.md):

- Output timing depends on Chromium's frame scheduling and on garbage collection in the UI thread. A slow inspector rebuild can delay a frame on the projector.
- Spout and NDI output need a GPU-to-CPU readback, because Chromium cannot hand a WebGL texture to native code. That is 24–25 ms of latency at 1080p. The editor window also had to drop the OS sandbox to reach 60 fps.
- Link tempo and phase reach the transport at 30 Hz, through IPC.
- Media formats the browser cannot play (ProRes, Animation and other MOVs) need FFmpeg-converted playback copies on disk.

## 2. Subsystem inventory

Sizes are lines of code and kilobytes in the current tree, excluding vendored Spout, NDI and Link sources. Files that mix subsystems (`engine.js`, `main.cjs`) were split by function, so treat the figures as approximate. `reference/app.js` is dense, about 110 characters a line, so kilobytes describe the UI better than line counts. Total: about 23,000 lines, 1.4 MB. The tests and scripts add about 12,100 lines.

How each part ports:

- **Direct**: pure logic. It translates function by function, and its existing unit tests apply unchanged (see [Test strategy](#5-test-strategy)).
- **Re-target**: the same design and the same shaders on a different API underneath (WebGL2 to the GPU layer, Web Audio to a native audio graph).
- **Replace**: a browser facility gives way to a library (`<video>` to FFmpeg, Web MIDI to RtMidi, MediaRecorder to libavcodec).
- **Retire**: exists only to work around browser limits, so it goes away.
- **Rewrite**: UI code with no direct equivalent.

| # | Subsystem | Where it is now | Size | Ports | Stage |
| --- | --- | --- | --- | --- | --- |
| 1 | Rendering and compositing: render graph, targets, layers, groups, A/B crossfader buses, masks, XYZ transforms, effect clips, Video Router, layer caches and readbacks, context-loss recovery | `reference/engine.js` (compositor parts), `reference/blends.js`, `reference/gif-playback.js` | ~1,800 lines, 88 KB | Re-target. The GLSL is reused unchanged. | 1 |
| 2 | Effects and sources catalog: 112 video effects (2 multi-pass, 3 with feedback), 40 shader generators, 39 blend modes (37 also usable as transitions), shared GLSL contract | `reference/fx/video-effects.js`, `manual-effects.js`, `sources.js`, `shader-template.js`, `registry.js`, `builtins.js` | ~2,640 lines, 125 KB (mostly GLSL) | Data port. The GLSL bodies and metadata are exported as data and compiled ahead of time. | 1 |
| 3 | Text Animator: Canvas 2D text with per-character animation | `reference/fx/text-animator.js` | ~250 lines, 12 KB | Rewrite on FreeType and HarfBuzz | 1 |
| 4 | ISF runtime: passes, persistent and float buffers, audio and FFT textures, imported images, transitions | `reference/fx/isf-runtime.js` | ~420 lines, 21 KB | Re-target | 1 |
| 5 | ISF parser and GLSL 1.x to GLSL ES 3.00 translator | `reference/fx/isf.js` | ~640 lines, 37 KB | Direct. JavaScript keeps translating during stage 1. | 2 |
| 6 | ISF library: folder scan, editor.isf.video search and install | `electron/isf-library.cjs`, `isf-online.cjs` | ~290 lines, 15 KB | Direct, with an HTTP client | 2 |
| 7 | HAP and DXV on the GPU: MOV index, Snappy, HAP sections, DXV (LGPL port of FFmpeg), prefetch, compressed upload and conversion pass | `src/gpu-video/*` | ~1,150 lines, 55 KB | Direct (decompression) plus re-target (upload) | 1 |
| 8 | Other video and audio playback: `<video>`/`<audio>` elements, media-clock sync, reverse via reverse files | `reference/engine.js` (media prepare/sync) | ~490 lines, 28 KB | Replace with FFmpeg (libavformat, libavcodec, hardware decode) | 1 |
| 9 | FFmpeg-converted cache: playback copies for MOV/ProRes/etc., image-sequence copies, reverse copies for long-GOP files, opaque-DXV migration, thumbnails, keyframe probe | `reference/node/media-converter.cjs`, `image-sequence.cjs`, media parts of `main.cjs` | ~1,370 lines, 74 KB | Retire the playback copies (the engine decodes the originals). Keep reverse copies for long-GOP files, plus thumbnails, as FFmpeg jobs. | 1 and 2 |
| 10 | Audio: clip voices, layer/group/master buses, pan, limiter, meters, 64-band analysers, external input, output device | `reference/engine.js` (audio parts) | ~190 lines, 10 KB | Replace (device I/O) plus re-target (graph) | 1 |
| 11 | Audio effects: 19 effects built from Web Audio nodes (biquads, delays, convolver, compressor, waveshaper) | `reference/audio-fx.js` | ~520 lines, 28 KB | Re-target onto a Web Audio-style C++ graph | 1 |
| 12 | Project model and transport: schema, validation, serialization, decks/layers/columns, groups, persistent clips, `Transport` (quantize, BPM sync, loop modes, cues, BeatLoopr, transitions, autopilot, piano voices) | `reference/model.js`, `composition.js`, `persistent-clips.js` | ~1,160 lines, 67 KB | Direct | 2 |
| 13 | Parameter animation and paths: timeline/BPM/clip/FFT/dashboard modes, envelopes, path addressing, expressions, dashboards | `reference/animation.js`, `automation.js`, `params.js`, `expression.js`, `dashboard.js` | ~460 lines, 24 KB | Direct | 2 |
| 14 | SMPTE LTC timecode: decoder (AudioWorklet), generator, timecode maths, clip mapping | `reference/smpte.js`, `reference/ltc-worklet.js` | ~590 lines, 27 KB | Direct. The decoder runs on the audio input thread. | 2 |
| 15 | Advanced Output mapping: screens, slices, perspective/grid/bezier warps, masks, soft edges, colour, test card, output delay | `reference/output/mapper.js`, `geometry.js`, `output-model.js` | ~1,300 lines, 69 KB | `geometry.js` and `output-model.js` direct; `mapper.js` re-target | 1 |
| 16 | Output windows: one window per display screen, placement, fullscreen; JPEG compatibility window | `reference/output/windows.js`, output parts of `main.cjs` | ~120 lines plus main | Replace with native windows. The JPEG compatibility path is retired. | 1 |
| 17 | Advanced Output editor (UI) | `reference/output/editor.js`, CSS | ~1,410 lines, 92 KB | Rewrite. It stays in Electron until stage 3. | 3 |
| 18 | Spout and NDI, native side: sender/receiver threads, NDI runtime loading | `native/video/prism_video.cc` | ~570 lines, 26 KB | Move into the engine. Spout switches from CPU images to D3D11 textures. | 1 |
| 19 | Spout and NDI, JavaScript side: WebGPU readback worker, preload frame bridge, page plumbing | `reference/output/video-share.js`, `share-worker.js`, `electron/preload.cjs` | ~520 lines, 25 KB | Retire | 1 |
| 20 | Ableton Link | `native/link/link.cc`, `electron/link.cjs` | ~195 lines, 7 KB | Move the existing C++ in-process, next to the transport | 2 |
| 21 | Pro DJ Link and track triggers: virtual CDJ, status/beat/position packets, database queries | `reference/node/prolink.cjs`, `reference/track-triggers.js` | ~430 lines, 24 KB | Direct, on asio | 2 |
| 22 | DMX: Art-Net 4 and sACN framing and sockets, fixture config, pixel sampling | `reference/node/dmx-network.cjs`, `reference/dmx.js` | ~870 lines, 48 KB | Direct, on asio. Sampling moves to the GPU. | Output 1, input 2 |
| 23 | MIDI and shortcuts: learn, feedback, MIDI clock, APC40/APC20 host mode | `reference/ui/shortcuts.js`, `src/controllers/*` | ~700 lines, 42 KB | Web MIDI replaced by RtMidi; mapping logic direct; keyboard capture stays in the UI | 2 |
| 24 | OSC: packet codec, UDP in/out, address routes | OSC parts of `main.cjs`, `reference/controls.js` | ~320 lines, 17 KB | Direct, on asio | 2 |
| 25 | HAP converter: backend queue | `reference/node/hap-converter.cjs` | ~450 lines, 28 KB | Direct. Keep FFmpeg as a separate process per job. | 2 |
| 26 | HAP converter: UI | `src/converter/*` | ~500 lines, 38 KB | Rewrite | 3 |
| 27 | Project save/load: atomic writes, autosave, recovery, reconnect/relink, preferences | `main.cjs` (project parts), `reference/preferences.js`, validation in `model.js` | ~200 lines plus model | Direct | 2 |
| 28 | Files browser: roots, listings, bookmarks, thumbnails | `reference/files-browser.js`, browse parts of `main.cjs`, `reference/thumbnails.js` | ~240 lines, 16 KB | Backend direct (`std::filesystem`); UI rewrite | 2 and 3 |
| 29 | Recording and snapshots: MediaRecorder WebM with chunked writes; PNG of output or clip | `engine.js` (`recordingStream`, `capturePNG`), `app.js`, `main.cjs` | ~150 lines | Replace with a libavcodec encoder and a PNG writer | 1 |
| 30 | Live inputs: capture devices and screen capture | `engine.js` (`_prepareCapture`), `app.js` | ~80 lines | Replace with native capture | 1 |
| 31 | UI panels: clip bank, decks, layers, inspectors, parameter controls, animation strips, effects browser, dialogs, layout | `reference/app.js`, `layout.js`, `inspector-fields.js`, `reference/ui/param-controls.js`, `animation-strip.js`, CSS | ~2,900 lines, 306 KB | Rewrite | 3 |
| 32 | Electron shell: windows, IPC, startup checks, logging | rest of `main.cjs`, `preload.cjs`, `startup.cjs` | ~570 lines, 31 KB | Shrinks in stage 2; removed in stage 3 | 3 |

Things that disappear because the browser is gone:

- The converted playback cache for MOVs and image sequences. FFmpeg decodes ProRes, Animation, PNG and EXR sequences directly. `scripts/smoke-opaque-dxv-migration.mjs` and the opaque-DXV cache migration become obsolete.
- The S3TC fallback (`?converted=1`). Every Direct3D 11 feature level 11_0 GPU supports BC1–BC7.
- The `prism-media:` protocol and ranged serving. The engine opens files itself; the UI keeps it until stage 3 for thumbnails.
- The WebGPU readback worker, the preload frame bridge and the JPEG compatibility output window.
- `KHR_parallel_shader_compile` prewarming, replaced by compiling on worker threads with a disk cache.

## 3. Recommended C++ stack

Every component below that PrismVJ would ship has a license compatible with GPL-3.0-or-later; the NDI runtime is not shipped, as today. Apache-2.0 components can be combined with GPLv3 but not with GPLv2-only code. That is no problem here: PrismVJ is GPL-3.0-or-later and Ableton Link is GPLv2-or-later, usable under GPLv3.

| Area | Choice | Why | License |
| --- | --- | --- | --- |
| Language and build | C++20, CMake, vcpkg manifest mode; MSVC 2022 on Windows, GCC 13 or Clang 17 on Linux | Matches the existing native modules (MSVC, C++17) and CI runners. vcpkg pins every dependency. Keep vcpkg's binary cache and build trees on `E:` (C: is nearly full) | — |
| GPU layer | **Diligent Core**, behind a small PrismVJ facade (`prism::gpu`). Direct3D 11 first, Vulkan second. | See the comparison below | Apache-2.0 |
| Windows, displays, input, file dialogs | **SDL3** (windowing only, not SDL's GPU API) | Lists displays, opens borderless or fullscreen windows on a chosen display, exposes native window handles for swap chains, and has native file dialogs | zlib |
| Shader pipeline | **glslang** (GLSL to SPIR-V) plus **SPIRV-Cross** (SPIR-V to HLSL/MSL/GLSL), at build time for the catalog and at run time for ISF. D3D11 HLSL compiles with D3DCompiler (FXC). Compiled shaders go into a disk cache keyed by source hash and compiler version. | The catalog and ISF shaders are GLSL ES 3.00 today, so they keep a single source. ISF must compile on the user's machine, so the compiler ships in the app. | glslang: BSD-3/MIT/Apache-2.0 mix; SPIRV-Cross: Apache-2.0 |
| Video decode | **FFmpeg** libavformat and libavcodec, with hardware decode (D3D11VA on Windows, VAAPI or Vulkan Video on Linux, VideoToolbox on macOS) straight into GPU textures; libswresample for audio | Plays the originals that need playback copies today. The FFmpeg hardware device is created on the engine's own D3D11 device, so decoded NV12/P010 frames are sampled with no copy. | LGPL-2.1+ or GPL-2+, depending on build options. Never `--enable-nonfree`. Ship the build configuration and source offer as today. |
| HAP and DXV | Port of `src/gpu-video/` to C++: FFmpeg's MOV demuxer for packets, **Snappy** for HAP, the existing DXV code (already an LGPL port of FFmpeg's `dxv.c`). BC blocks upload as compressed textures; the existing conversion shader is reused. | Keeps everything measured and verified in `gpu-video.webgl.test.mjs`. Native Snappy and memory-mapped reads remove the 6–8 ms per-frame fetch. | Snappy: BSD-3; DXV port: LGPL-2.1+ (keep the file header) |
| Images | FFmpeg image decoders (PNG, JPEG, EXR, GIF with disposal, numbered sequences via the image2 demuxer); stb_image_write or libpng for snapshots | One decode path for everything | FFmpeg as above; stb: public domain/MIT; libpng: libpng license |
| Audio I/O | **miniaudio** (WASAPI, Core Audio, ALSA, PulseAudio, JACK) | Single file, low latency, input and output | Public domain or MIT-0 |
| Audio graph and effects | **LabSound**, a C++ port of WebKit's Web Audio engine, on the miniaudio backend | `audio-fx.js` is built from Web Audio nodes (BiquadFilter, Delay, Convolver, DynamicsCompressor, WaveShaper, StereoPanner, Analyser), so the effects port node for node. If LabSound turns out too heavy or unmaintained, write those few node types directly; each is small. | BSD-2-Clause |
| ASIO (optional) | RtAudio with the ASIO SDK, only if multichannel pro-audio interfaces become a requirement | Since October 2025 Steinberg also offers the ASIO SDK under GPLv3, so a GPL build can include it. The ASIO name and logo stay under Steinberg's trademark rules. | RtAudio: MIT-style; ASIO SDK: GPLv3 option |
| MIDI | **RtMidi** | Ports, SysEx (the APC handshake uses identity requests), virtual ports on Linux and macOS | MIT-style |
| Networking (Pro DJ Link, DMX, OSC) | **asio** (standalone) | Already in the tree: Ableton Link depends on it. UDP and TCP (Pro DJ Link database queries), timers, one I/O thread. | Boost Software License 1.0 |
| Ableton Link | Existing `native/link` vendor submodule, linked into the engine | Already C++ | GPLv2-or-later |
| Spout | Existing vendored SpoutDX 2.007.018, switched from `SendImage`/`ReceiveImage` to texture send and receive | Zero-copy on the engine's D3D11 device | BSD-2-Clause |
| NDI | Existing runtime loading of the user's NDI Runtime | Unchanged | MIT headers; proprietary runtime not shipped (see [Risks](#8-risks-and-open-questions)) |
| Text | **FreeType** plus **HarfBuzz**; system fonts found through DirectWrite (Windows), fontconfig (Linux), Core Text (macOS) | Text Animator, test card, identify and FPS overlays | FreeType: FTL (GPLv3-compatible) or GPLv2; HarfBuzz: MIT |
| Project files and IPC messages | **nlohmann/json** (or simdjson for parsing if profiling demands it) | The project format stays the same JSON (`.prism.json`, `version: 1`) | MIT; simdjson: Apache-2.0/MIT |
| HTTP (ISF library) | libcurl, using the OS TLS stack (Schannel on Windows) | Search and install from editor.isf.video | curl license (MIT-style) |
| Logging, profiling, tests | spdlog and fmt; Tracy for frame and GPU timing; doctest for unit tests; node-addon-api for the test binding | Tracy shows CPU and GPU frame timelines while measuring latency | MIT / BSD-3 / MIT / MIT |
| UI (stage 3) | **Qt 6** (Qt Quick for the performance surface, Qt Widgets where forms are simpler), in its own process | See the UI comparison below | LGPLv3 / GPLv3 |
| Engine debug overlay | Dear ImGui, drawn into a debug window or overlay of the engine | Frame timing, decoder queues and GPU timings, with no dependency on the UI process | MIT |

### GPU layer comparison

What the code needs from the GPU layer:

- **Run-time shader compilation** of user-supplied GLSL. ISF imports and the 10,000+ shader online library compile on the user's machine, with prewarming.
- **Native texture interop:**
  - Spout uses D3D11 shared textures.
  - Hardware video decode produces D3D11, VAAPI and VideoToolbox surfaces.
  - The stage 1 monitors need textures shareable across processes: NT handles on Windows, DMA-BUF on Linux, IOSurface on macOS.
- **BC1–BC7 compressed textures** for HAP and DXV, plus RGBA16F/RGBA32F targets for ISF `FLOAT` buffers.
- **Many small passes per frame.** 32 layers, each with effects, some multi-pass, means hundreds of full-screen passes. The layer must not add a frame of latency.
- **Several swap chains** on several displays.

| Option | Backends | Run-time GLSL | Native interop | Verdict |
| --- | --- | --- | --- | --- |
| SDL3 GPU | Vulkan, D3D12, Metal (no D3D11) | Through SDL_shadercross (SPIR-V to HLSL/DXIL/MSL), but D3D12 then needs DXC at run time | No supported way to wrap or export native textures | Rejected. Spout, D3D11VA and cross-process monitors all need native handles. Re-check if a later SDL release adds interop. |
| bgfx | D3D11, D3D12, Vulkan, Metal, GL | No. Shaders use bgfx's own dialect and offline `shaderc`, and embedding `shaderc` for 10,000 ISF shaders is awkward. | Yes (`overrideInternal`) | Rejected: the run-time compile path is the core ISF feature. Its default view limit (256 per frame) and multithreaded frame pipelining also work against a compositor with hundreds of passes and tight latency. |
| **Diligent Core** | D3D11, D3D12, Vulkan, GL; Metal only under a commercial license | Yes: GLSL to SPIR-V for Vulkan, HLSL for D3D (fed from SPIRV-Cross) | Yes. Every backend exposes its native objects and can wrap external ones. | **Recommended.** Mature D3D11 backend, explicit control over submission and presentation, Apache-2.0. Use Vulkan through MoltenVK on macOS rather than the commercial Metal backend. |
| Dawn (native WebGPU) | D3D11, D3D12, Vulkan, Metal | WGSL natively; SPIR-V through Tint's reader, which accepts a subset | Yes (`SharedTextureMemory`, the same mechanism Chromium uses) | Runner-up. One more translation step (SPIR-V to Tint) is a compatibility risk for arbitrary ISF code, and building it is heavy. |
| Qt RHI | D3D11, D3D12, Vulkan, Metal, GL | Yes, via Qt Shader Tools | Yes | Not for the engine: its public API carries limited compatibility guarantees, and it would tie the engine to Qt. Reconsider only if the UI and engine ever merge into one Qt process. |
| Own thin layer | Whatever we write | Yes | Full | Fallback if Diligent disappoints. The engine's GPU use is narrow (full-screen passes, render targets, a mesh pass for the mapper, compressed uploads, readbacks), so a D3D11-only layer is a few thousand lines. Vulkan with its barriers and memory management is much more. |

Why Direct3D 11 first: Spout is a D3D11 API, FFmpeg's best-tested Windows hardware decoder is D3D11VA, Chromium's GPU process (which imports the monitor textures in stage 1) runs on D3D11, and the current app already renders through ANGLE on D3D11. Shader compatibility today is therefore already bounded by FXC, so the native path starts from the same constraints. Vulkan follows for Linux, and later macOS through MoltenVK. D3D12 is only worth adding if FXC compile times or Shader Model 5 limits become the bottleneck (see [Risks](#8-risks-and-open-questions)).

The facade (`prism::gpu`) exposes what the compositor uses: textures and render targets, compressed uploads, full-screen and mesh passes, uniform blocks, blend states, fences, async readback, swap chains, and shared-texture export. Nothing outside it includes Diligent headers. Changing the backend later then touches one directory.

### Shader pipeline

- **Catalog shaders** (built-in effects, sources, blends, the HAP/DXV conversion pass, mapper shaders) compile at build time with glslang, SPIRV-Cross and FXC/DXC into a shader pack per backend. Startup then compiles nothing.
- **ISF shaders** compile at run time on a thread pool. In stage 1 the engine receives ISF already translated to GLSL ES 3.00 by `reference/fx/isf.js`; stage 2 ports the translator. The path is: glslang (ES 300 profile, relaxed Vulkan rules so loose uniforms land in a default uniform block), SPIR-V, SPIRV-Cross, HLSL 5.0, FXC. The result goes into the disk cache.
- **Line mapping.** The translator keeps a map from output lines to input lines, so compile errors point at the user's `.fs` file.

### UI: Qt 6 or Dear ImGui

| | Qt 6 (Quick plus Widgets) | Dear ImGui |
| --- | --- | --- |
| Fits | Dense inspectors, forms, Unicode text and IME, native dialogs, accessibility, high-DPI, long virtualized lists (2,000-entry folder listings, the 10,000-shader ISF library), several windows | Tools and overlays; custom drawing (clip grid, warp editor) is easy |
| Monitors | Imports the engine's shared textures into its own scene graph through QRhi (`QQuickRhiItem`) | Simplest if it runs inside the engine on the same device, which couples UI stability to the outputs |
| Weak points | Large dependency (deploy size, moc, build time); its scene graph thread needs care to stay at 60 fps | No accessibility; limited text layout and IME; styling takes effort; docking lives on a branch |
| License | LGPLv3/GPLv3, fine for a GPLv3 app | MIT |

**Recommendation: Qt 6 for the product UI, in its own process.** Dear ImGui is for the engine's own diagnostics. The ACCEPTANCE plan already requires Unicode names, numeric entry, keyboard behaviour in focused text fields and real file dialogs, and Qt does all of that out of the box. The separate UI process also means the UI does not have to share the engine's GPU device. Confirm with a two-week spike at the start of stage 3: clip grid with thumbnails, one inspector with parameter controls and animation strips, and a live monitor.

## 4. Stage 1 engine/UI boundary

### 4.1 Process layout

```
Electron main ── spawns, supervises ──> prism-engine (C++)
   │  ▲                                    │   render thread (vsync-paced)
   │  │ shared-texture handles             │   decode threads (FFmpeg, HAP/DXV)
   │  │ (Windows: NT handles)              │   audio thread (miniaudio)
   │  └────────────────────────────────────┤   IPC thread (asio)
   │                                       │   output windows (SDL3) on displays
   ▼                                       │   Spout / NDI senders and receivers
Editor renderer (UI, transport, model)     │   DMX pixel output
   preload: prism_engine_client.node ◄─────┘   pipe: commands and events
                                               shared memory: status block, CPU frame ring
```

- **Electron main** starts `prism-engine` at launch with a random pipe name, shared-memory names and its own process ID. It restarts the engine if it exits, and is the only process that can import shared textures into Chromium (the `sharedTexture` module is main-only).
- **The editor's preload** loads a small N-API client addon (`native/engine-client`). It connects to the engine's pipe directly, so per-frame traffic never passes through the main process's event loop. The editor already runs with `sandbox: false` and a native preload module (for Spout/NDI today), so this adds no new exposure. The page talks to the preload over the existing private `MessageChannel`, which moves buffers without copying.
- **The engine** owns every GPU resource and every output. Output windows, Spout/NDI senders and DMX output keep running while the Electron UI reloads, hangs or crashes.

### 4.2 What crosses the boundary

The UI is the authority for project state and the transport clock in stage 1. The engine is a renderer and output server with its own vsync-paced clock.

**UI to engine (commands, on the pipe):**

| Message | Content | Sent when | Replaces today |
| --- | --- | --- | --- |
| `hello` | Protocol version and client kind; the engine answers with its version and capabilities (backend, GPU, BC/float support, NDI status) | Connect, and every reconnect | — |
| `project.load` | Full serialized project (`serializeProject`, file paths only, no session URLs) | Open, new, recover, engine restart | the `project` argument of `render()` |
| `project.patch` | List of `{op: set/insert/remove/move, path, value}`, using the path addressing from `reference/params.js` plus ids for structure (decks, layers, clips, effects, screens) | After edits. `changed()` is called at about 100 places in `app.js`, and one diff against the last sent snapshot per animation frame covers them all without instrumenting each one. | in-place mutation read by `render()` |
| `fx.define` / `fx.remove` | Effect, source or transition definition: id, params, passes, GLSL (catalog) or translated ISF source plus images | Startup (catalog version check only, since the engine ships the pack), ISF import or install | `registerEffect`, `prewarm` |
| `transport.frame` | Clock stamp, beat, voices (`layerId, clipId, voiceId, sourceLayerId, time, position, rate, direction, weight`, transition fields), resolved values of animated parameters by path | Every UI frame | the `frames` argument of `render()`, `applyAnimations` writes |
| `view.preview` | Preview project and its own transport frames, or `null` | Preview start/stop, effect preview | second `LiveEngine` |
| `media.prepare` / `media.remove` / `mask.prepare` / `mask.remove` | Clip id, voice id | As today | `engine.prepare/remove/prepareMask/removeMask` |
| `output.open` / `output.close` / `output.options` | Which screens are live; test card, identify, FPS/info overlays | Output dialog | `OutputWindows.sync`, `setOptions` |
| `share.config` | Composition Spout/NDI senders on or off, names | Output dialog | `ShareOutputs.sync` |
| `monitor.subscribe` | View (`program`, `preview`, `layer:<id>`, `group:<id>`, `screen:<id>`), pixel size, maximum rate | Monitor resize, output editor open | `setReadbacks`, canvas sharing |
| `snapshot` | Output or clip, with or without alpha | Snapshot button | `capturePNG` |
| `record.start` / `record.stop` | Target path, format | Record button | `recordingStream` plus MediaRecorder |
| `audio.config` | Output device, external FFT input device, buffer size | Preferences | `setSinkId`, `setExternalAudioInput` |
| `dmx.output` | DMX config and network target | Preferences, DMX panel | `readRegion` plus `sendDMX` |
| `displays.query` | — | Output dialog | `desktop.getDisplays` |
| `test.*` | Render now at a given time, read a region, render one effect/source/screen on a supplied image | Tests only, with `--test-mode` | `engine.gl.readPixels` in tests |

**Engine to UI, status block (shared memory, rewritten every engine frame, read by the preload on each animation frame):** engine frame counter and clock, frames per second, CPU and GPU frame time, missed presents; per voice the media time actually shown and its ready/failed state; meters (master and per layer: peak, RMS); the 64-band spectra the UI asked for (FFT animation sources); monitor and readback versions. A sequence counter around each write (seqlock) lets the reader detect a torn read without a lock. Electron's V8 memory sandbox does not allow external ArrayBuffers, so the addon copies the block (a few kilobytes) into a JS-owned buffer, as `prism_video.node` already does for frames.

**Engine to UI, events (pipe):** `media.ready` (duration, size, frame rate, codec, alpha), `media.error`, `error` (becomes a toast), `snapshot.done`, `record.done`, `displays.changed`, `share.sources` (Spout senders and NDI sources found), `output.closed` (for example on Escape in an output window).

`window.prismDiagnostics()` keeps working. It merges the JS transport state with the engine's status block, so UI tests that read it are unaffected.

### 4.3 Transport and encoding

- **Control channel:** a Windows named pipe, or a Unix domain socket in a directory only the user can read. Both are served by asio. Each message is a 4-byte length, a 2-byte type and a JSON body. JSON keeps both ends simple and debuggable, and the volume is small: a `transport.frame` with 32 voices is about 3 KB, roughly 180 KB/s at 60 fps. If profiling shows parse cost, switch `transport.frame` to a fixed binary layout first.
- **Security:** the pipe name is random per launch and passed on the command line, and the pipe's access list allows only the current user. The engine opens only paths that arrive in project data or commands; it never runs shell commands.
- **Clock:** the engine and the client addon read the same monotonic clock (QueryPerformanceCounter on Windows, `CLOCK_MONOTONIC` on Linux). JavaScript stamps each `transport.frame` with `addon.now()` instead of `performance.now()`, whose origin differs per process.
- **Versioning:** the `hello` handshake carries a protocol version. Electron refuses to drive an engine with a different major version, so a stale engine binary cannot silently misread messages.

### 4.4 How frames reach the preview monitors

The composition and preview monitors, the output editor's live slice previews and the layer readbacks all become **monitor views**. The engine renders each one at its on-screen pixel size, not the composition size: a 1080p composition shown in a 640×360 monitor is downscaled on the GPU first, which cuts the transfer cost tenfold.

**Primary path: shared textures.** Electron 44 ships an experimental `sharedTexture` module, checked in `node_modules/electron/electron.d.ts`. The main process imports a texture from a native handle (`ntHandle` on Windows, `nativePixmap` (DMA-BUF) on Linux, `ioSurface` on macOS) with `importSharedTexture`, and sends it to a renderer frame with `sendSharedTexture`. The renderer receives a `VideoFrame`.

1. For each monitor the engine keeps a ring of three textures created with `D3D11_RESOURCE_MISC_SHARED_NTHANDLE`.
2. After rendering into one, the engine flushes, waits on a fence or query until the GPU has finished, and duplicates the NT handle into the Electron main process with `DuplicateHandle` (the engine has main's process ID). It sends the handle value and the view metadata over a second pipe, to a small helper addon in main.
3. Main calls `importSharedTexture` and `sendSharedTexture` to the editor's main frame. The preload receives the `VideoFrame` and transfers it to the page over the `MessageChannel`.
4. The page draws it into the monitor `<canvas>` (`drawImage`, or `texImage2D` into the existing monitor WebGL context), then calls `close()`.
5. `allReferencesReleased` tells the engine that slot is free again. A slot is never rewritten before it is released, so no keyed mutex is needed (RGBA shared textures from this API have none).

On Linux the same flow uses DMA-BUF file descriptors passed with `SCM_RIGHTS`. On macOS it uses IOSurfaces from Vulkan images through MoltenVK's `VK_EXT_metal_objects` (later).

**Fallback path: CPU ring.** The engine copies the monitor view to a staging texture, maps it asynchronously one or two frames later and writes it into a shared-memory ring. The preload copies the newest slot into a JS-owned `ArrayBuffer` and the page uploads it with `texSubImage2D`. Today the Spout input path does exactly this at 1080p for 0.7 ms on the render thread; a 640×360 monitor is about 0.9 MB per frame. This path is built first (it needs nothing experimental) and stays as the automatic fallback if `sharedTexture` fails or is too slow.

The effect preview's "composition" source (`compositionFeed`, which reads `#output-canvas` today) becomes an engine-native source, since the engine already holds the composition texture.

### 4.5 Timing model in stage 1

- **The engine renders on its own clock,** paced by the vsync of the primary output display (waitable flip-model swap chain), or by a timer when no output window is open.
- **Extrapolation:** for each voice the engine computes `time = frame.time + rate × direction × (renderTime − frame.stamp)` and applies the clip's in/out and loop mode (loop, ping-pong, once). If the UI stops sending frames (garbage collection, a slow rebuild, a reload), playback continues smoothly for up to a configurable window (default 2 s), then holds. Generators already have their own continuous clock (`_generatorTime`), which the engine keeps.
- **Triggers** still travel keyboard/MIDI/OSC → JS `Transport` → next `transport.frame` → engine, which is the same number of hops as today plus one pipe write. Up to one frame of phase difference between the UI's animation frame and the engine's vsync adds latency; measure it (see [section 7](#7-latency-and-performance-targets)). Stage 2 removes it by moving the transport into the engine.
- **FFT-driven animations** read spectra from the status block, so they lag the audio by one engine frame. That is acceptable for stage 1.

### 4.6 What moves into the engine in stage 1, and what stays

Moves, because it consumes rendered frames or media: compositing, catalog effects and sources, the ISF runtime, the Text Animator, all media decode, audio playback and effects, meters and spectra, external FFT input, the preview monitor, Advanced Output mapping and output windows, Spout and NDI, DMX pixel output (sampling plus the Art-Net/sACN sender), snapshots, recording, capture devices and screen capture.

Stays in JavaScript and Electron until stage 2: the project model and validation, `Transport`, parameter animation, the LTC decoder (AudioWorklet), Link, Pro DJ Link, MIDI (Web MIDI), OSC, DMX input, project files, the media browser, thumbnails, the ISF parser and library, and the converter backend. All UI stays.

The JavaScript `LiveEngine` stays in the tree, frozen, behind the same interface, for browser development mode and as a fallback switch for one release. It is deleted at the end of stage 2.

## 5. Test strategy

The existing tests are the acceptance spec. Four mechanisms let them check C++ code without rewriting their assertions.

1. **Engine interface for the WebGL suites.** Stage 0 changes the pixel tests to read pixels through `engine.readRegion()` instead of reaching into `engine.gl` (about 28 uses, mostly for `readPixels`, in five test files) and to create the engine through a factory. Run in Chrome, the factory returns `LiveEngine`. Run in Electron with `ENGINE=native`, it returns the preload's engine client, talking to an engine started with `--test-mode`. Test mode renders offscreen only when asked, at the time given, and returns after the GPU finishes, so pixel reads are deterministic. The scenario bodies and expected values stay the same.
2. **Component render commands.** `fx-effects`, `fx-sources`, `isf.webgl` and `output-mapper.webgl` drive modules with their own WebGL context. For the native engine they call `test.renderComponent`: render one effect, source, ISF instance or Advanced Output screen on a supplied image with given params and time, and return the pixels. The same expected values apply.
3. **A spec binding for pure logic.** `native/spec` is an N-API addon that exposes the C++ ports of pure-logic modules with the same JavaScript API: `Transport`, `validateProject`/`serializeProject`, composition operations, `Animator`, path functions, `parseISF`, geometry, output-model normalization, the DMX and OSC codecs, Pro DJ Link parsers, SMPTE maths, track triggers, converter settings. Test files pick the implementation with `PRISM_IMPL=js|native`, so `model.test.mjs` (59 tests) and the other logic suites run unchanged against both. The binding converts the JavaScript project object on every call, mirroring how the JS `Transport` resyncs from `this.project` in `_sync()`.
4. **Differential golden images.** A script renders every catalog effect and source, every blend at five opacities, every transition at five progress values, and the ISF fixtures, at fixed times and parameters, on both engines. It compares the images:
   - Deterministic shaders: mean error at most 0.5 levels, worst pixel at most 3 levels.
   - Hash- or time-noise generators: per-entry tolerances recorded in a table.

   Nothing is stored in git: the JavaScript engine produces the reference in the same run.

CI runs the native engine on software rasterizers: WARP (the D3D11 software device) on `windows-latest`, and lavapipe (Mesa's software Vulkan) on `ubuntu-24.04`. The JavaScript references keep using SwiftShader, as `npm test` does now. Performance numbers come only from hardware runs on the reference machine.

Some cases inspect browser objects directly and are rewritten against engine status instead of `HTMLMediaElement` and `AudioContext`: about 20 media and 9 audio-context references in `engine.webgl.test.mjs`, 13 media references in `gpu-video.webgl.test.mjs`, and the audio context in `audio-fx.webgl.test.mjs`. Audio tests need an offline render command (the equivalent of `OfflineAudioContext`): the engine renders N seconds of audio faster than real time and returns the samples.

## 6. Stages and milestones

Each milestone ends with every listed suite green on both CI platforms. Each stage ends with a packaged build that passes `scripts/smoke-package.mjs` and a session on the reference machine.

### Stage 0 – Preparation (JavaScript only)

| Step | Work |
| --- | --- |
| 0.1 | `EngineClient` interface in `src/`. `app.js`, `output/windows.js`, `output/video-share.js` and the effect preview call only that interface. `LiveEngine` is its first implementation. The surface is small: `render`, `prepare`, `remove`, `prepareMask`, `removeMask`, `resize`, `prewarm`, `flushPrograms`, `setReadbacks`, `readback`, `readRegion`, `spectrum`, `getStats`, `getMedia`/`getAudio` (reduced to the media state the UI needs), `capturePNG`, `recordingStream`, `setExternalAudioInput`, `audioContext` (only for LTC and device selection). |
| 0.2 | Engine-agnostic pixel reads and the engine factory in the WebGL tests (see [Test strategy](#5-test-strategy)). Add `PRISM_IMPL` switching to the logic test files. |
| 0.3 | `scripts/export-catalog.mjs`: dump the registry (effects, sources, blends, transitions, audio effects) to `build/fx-catalog.json`. A CI check fails if it is stale. The JavaScript files stay the single source. |
| 0.4 | Golden-image script (renders and compares; the comparison side is used from stage 1). |
| 0.5 | ISF corpus: a local, uncommitted cache of shaders from editor.isf.video (they belong to their authors). Record which ones compile and render non-empty on today's ANGLE/D3D11 build. That list is the compatibility floor for stage 1. |
| 0.6 | Latency harness and baseline numbers on the reference machine (Ryzen 9 5900XT, RTX 2060 SUPER, Windows 10, 60 Hz displays), written to `docs/perf-baseline.md`. See [section 7](#7-latency-and-performance-targets). |
| 0.7 | Write the protocol down (`docs/engine-protocol.md`): message list, JSON shapes, status-block layout, versioning. |

Acceptance: `npm test`, `npm run test:ui` and `npm run test:desktop` pass unchanged. The app behaves exactly as before.

### Stage 1 – Native engine behind the Electron UI

| Milestone | Scope | Acceptance (existing tests) |
| --- | --- | --- |
| **1A** Skeleton and spike | CMake/vcpkg project, `prism-engine` with the D3D11 backend through Diligent, Windows and Linux CI jobs. Pipe protocol, status block, engine client addon, CPU monitor path. Engine spawn and restart in `main.cjs`. **Spike, before committing to Diligent:** render the blend catalog, one multi-pass ISF shader and one HAP clip, send the result to Spout as a texture, and show it in an Electron monitor through `sharedTexture`. Measure each step. | `startup.test.mjs` (engine spawn added to the preflight and the hidden-launch checks); `dev-startup.webgl.test.mjs` keeps passing in browser mode on the JavaScript engine |
| **1B** Compositor core | Targets, solid and legacy generators, all blends and transitions, opacity, groups, A/B buses and crossfader curves, masks (clip, layer, composition), mask layers, XYZ transforms and dimensions, fit modes, RGB/alpha channels, effect clips, Video Router, layer caches, blackout/bypass/solo, resize, device-loss recovery | `engine.webgl.test.mjs` (compositing cases), `blends.webgl.test.mjs`, `engine-features.webgl.test.mjs` (groups, sources, routers) |
| **1C** Effects, sources and ISF runtime | Catalog shader pack built in CMake from `fx-catalog.json`; params and uniforms; multi-pass and feedback; legacy effects. ISF runtime: passes, `PERSISTENT`, `FLOAT`, custom sizes, vertex shaders, audio and FFT textures, imported images, transitions as blends and crossfader mixes. Run-time compile pool and disk cache. Text Animator on FreeType/HarfBuzz. | `fx-effects.webgl.test.mjs`, `fx-sources.webgl.test.mjs`, `isf.webgl.test.mjs` (through `test.renderComponent`), golden images for the whole catalog, ISF corpus compile rate at or above the stage 0 floor |
| **1D** Media | FFmpeg demux and decode with D3D11VA (NV12/P010 to RGB with the right matrix and range); images, GIF, EXR, numbered sequences read in place; HAP/DXV port (Snappy, chunks, DXT1/DXT5/YCG6/YG10, prefetch along the playback direction, at most 12 decoded frames per clip, nearest-frame fallback); reverse and scrub for intra-only codecs; reverse playback for long-GOP files from the existing reverse copies; media eviction. `main.cjs` registration stops making playback copies when the native engine is active. | `gpu-video.webgl.test.mjs`, the media cases of `engine.webgl.test.mjs`, `gpu-video-desktop.test.mjs`, `long-gop-desktop.test.mjs`, `media-desktop.test.mjs` (playback parts), `image-sequence.test.mjs` (playback parts), `scripts/smoke-mov.mjs`, `smoke-reverse-mov.mjs`, `smoke-gif.mjs` |
| **1E** Audio | miniaudio output and input, clip voices positioned by transport time and kept in sync by slight resampling (no seeking), paired soundtracks, embedded HAP/DXV soundtracks forward and reversed, layer/group/master buses, pan, limiter, meters, 64-band spectra, external FFT input, the 19 audio effects on LabSound, offline render for tests | `audio-fx.webgl.test.mjs` (rewritten onto offline render, same assertions), audio cases of `engine.webgl.test.mjs`, A/V skew measurement |
| **1F** Outputs | Port `geometry.js` and `output-model.js` (through the spec binding) and `mapper.js`; output windows with SDL3 on chosen displays (placement, fullscreen, Escape, identify, test card, FPS/info overlays, output delay); Spout and NDI senders and receivers inside the engine (Spout via textures; receivers as clip sources; sender and source lists); Advanced Output screens as Spout/NDI senders; DMX pixel output (GPU downsample plus async readback, `sampleFixtures` port, Art-Net/sACN sender); snapshots; recording through libavcodec (hardware H.264 via NVENC/AMF/QSV/Media Foundation, libx264 fallback, HAP as an option) with the mixed audio | `output-geometry.test.mjs`, `output-model.test.mjs`, `output-mapper.webgl.test.mjs`, `output-desktop.test.mjs`, `video-share.test.mjs` (moved to engine tests), `video-share-desktop.test.mjs`, `dmx.test.mjs` (sampling), the encoder half of `dmx-network.test.mjs`, `tests/ui/snapshot.spec.js` and `scripts/smoke-snapshot.mjs` (through Electron), the output parts of `desktop.test.mjs`, the recording case of `tests/ui/workspace.spec.js` |
| **1G** Inputs, preview, cutover | Capture devices and screen capture (libavdevice first: dshow, v4l2, ddagrab, x11grab; native APIs later if latency requires); preview view; effect preview over the composition; shared-texture monitors as default where supported; native engine on by default; JavaScript engine behind `PRISM_ENGINE=js` for one release. Playwright UI specs switch to running inside Electron (Playwright's Electron launcher) so they exercise the native engine. | All of `npm run test:ui` inside Electron, all of `npm run test:desktop`, `bench-video-share.mjs`, the stage 1 latency table |

**Still working at the end of stage 1:** everything users have today, with the same UI, project files, shortcuts, controllers, Link, Pro DJ Link, OSC, DMX input, timecode and converter. The difference: outputs, Spout, NDI and DMX output keep running when the UI stalls, and the converted playback cache is no longer needed.

**Removed at the end of stage 1:** `reference/output/share-worker.js`, the preload frame bridge, the JPEG compatibility output window, the opaque-DXV migration, and the S3TC fallback.

### Stage 2 – Backend services and state authority

The engine becomes the owner of project state and of the clock. The UI turns into a client: it sends intents and receives state. The patch format from stage 1 reverses direction: the engine sends patches, and the UI's project object becomes a mirror.

| Milestone | Scope | Acceptance |
| --- | --- | --- |
| **2A** Model and clock | C++ project schema, `validateProject`, `serializeProject` (same JSON, same version), composition operations, groups, persistent clips, `Transport` (quantize, BPM sync, all loop modes, cues, BeatLoopr, transitions, autopilot, piano voices and release identities, routing, group speed), path addressing, `Animator` and `applyAnimations`, expressions, dashboards, undo/redo (snapshot-based, as today). UI edits become commands; `transport.frame` messages stop; playheads come from the status block. | Through the spec binding: `model.test.mjs`, `composition.test.mjs`, `groups-shortcuts.test.mjs`, `persistent-clips.test.mjs`, `animation.test.mjs`, `dashboard.test.mjs`. In the app: `tests/ui/editing.spec.js`, `transport-smoothness.spec.js`, `persistent-clips.spec.js`, `dashboard.spec.js`, `features.spec.js` |
| **2B** Clock sources | Ableton Link in-process, read every engine frame and fed to the transport; LTC decoder on the audio input thread (port of `ltc-worklet.js` and `TimecodeInput`); Pro DJ Link on asio (virtual player, status, beat and absolute-position packets, database queries); track triggers. | `smpte.test.mjs`; `smpte.webgl.test.mjs` (same generated LTC fed to the native decoder); `prolink.test.mjs` and `track-triggers.test.mjs` (spec binding); `link-desktop.test.mjs`; `prolink-desktop.test.mjs`; the LTC half of `features-desktop.test.mjs` |
| **2C** Control I/O | MIDI through RtMidi (learn, feedback, clock, modes), APC40/APC20 host mode, OSC in and out (codec, routes, bundles, rate limit), DMX input. Keyboard events still come from the UI as shortcut triggers. | `controllers.test.mjs`, `controls.test.mjs`, `dmx-network.test.mjs`, `dmx.test.mjs` (config parts), the OSC part of `desktop.test.mjs` |
| **2D** Files and library | Project save/open/autosave/recovery with atomic writes; reconnect and relink with the current limits; media browser listings; thumbnails, keyframe probe and reverse copies (FFmpeg as a separate process, as now); ISF parser and translator port; ISF folder scan and online library; HAP converter backend (FFmpeg processes, parallel queue). | `isf.test.mjs`, `hap-converter.test.mjs`, `media-converter.test.mjs`, `keyframes.test.mjs`, `image-sequence.test.mjs` through the spec binding or as engine tests; `media-desktop.test.mjs`, `isf-library-desktop.test.mjs`, `converter-desktop.test.mjs`, `desktop.test.mjs` (persistence and recovery), `features-desktop.test.mjs` (folder import) |

**Still working at the end of stage 2:** the full app with the unchanged Electron UI. `electron/main.cjs` is reduced to windows, dialogs and the shared-texture bridge. The JavaScript model, transport, engine and services are deleted; their test files keep running against C++ through the spec binding.

### Stage 3 – UI replacement

| Milestone | Scope | Acceptance |
| --- | --- | --- |
| **3A** Spike and shell | Two-week Qt 6 spike (clip grid, one inspector, live monitor through shared textures), then the decision. Main window, layout and splitters, monitors, toasts, preferences, file dialogs. | The layout cases of `tests/ui/reference-layout.spec.js` and `workspace.spec.js`, re-expressed as UI automation |
| **3B** Panels | Clip bank and decks, layer rows, inspectors and parameter controls, animation strips and envelopes, effects/sources/ISF browsers, files browser, Advanced Output editor, converter, Pro DJ Link panel, shortcut mapping. | Every scenario in `tests/ui/*.spec.js` and `files-browser.test.mjs`, re-expressed against the Qt UI. Scenario logic that only touches state becomes protocol-level tests that drive the engine directly. |
| **3C** Electron removal | Packaging with CMake install plus `windeployqt` / `linuxdeploy`; CI builds and releases; the startup rules from `startup.test.mjs` (hidden automated launches, no native dialogs in tests, logs under the profile); the launcher. | Packaged smoke test, a two-hour soak (ACCEPTANCE V16), the latency table |

**3C status (2026-12-20):** done. The Electron shell, the web UI, the Electron N-API addons (`native/link`, `native/video`; their vendored Link, Spout and NDI sources stay, for prism-ui and the engine), the Playwright UI specs, the Electron desktop tests and the Electron packaging are removed, and `electron` is no longer a dependency. The release zip is the installed Qt build with ffmpeg and ffprobe in `tools` (`scripts/package-qt.mjs`); CI signs and publishes it. The JavaScript the C++ was checked against moved to `reference/`: the logic suites, `spec-parity` and the pixel suites still compare against it, and the effect catalog is still exported from it. The Node test host moved to `tests/engine-host.cjs`.

Given up with Electron, for now: a Linux package (the engine has no Vulkan layer yet, so there is no Linux app), the fixed keyboard keys of the old editor (layer select, clip and column triggers, cues, BeatLoopr, transport and blackout; any control can still get a key under Shortcuts), the offer to convert long-GOP movies or make reverse copies of them, and the test that read the engine's Spout sender through the Electron addon (`engine-live` still sends from one engine and receives in another).

UI automation for Qt Quick: Spix (MIT) or Qt's own `QTest`. Keep scenario names identical to the Playwright specs so coverage can be compared line by line.

### Rough size

Estimates, to be corrected after the 1A spike:

- Stage 1: about 25,000–30,000 lines of C++. The largest parts are media decode, the GPU facade and shader pipeline, outputs and IPC.
- Stage 2: about 8,000–10,000 lines.
- Stage 3: depends on the toolkit, but the current UI is the largest single part of the codebase (about 400 KB of JavaScript and CSS, including the output editor and converter UI).

## 7. Latency and performance targets

Measure everything in stage 0, then again at the end of stages 1, 2 and 3, on the same machine with the same composition. The reference workload is the one in ACCEPTANCE V16: three 1920×1080 video layers at 30 fps, audio playback, two effects per layer, a composition effect, one output window and an active preview. Add a HAP 1080p layer and a Spout output for the sharing numbers.

| Metric | How it is measured | Today | Target after stage 1 |
| --- | --- | --- | --- |
| Engine frame time, p50 and p99 (CPU and GPU) | JS: `getStats().frameMs` plus `EXT_disjoint_timer_query_webgl2` where available. Native: CPU timestamps and GPU timestamp queries (Tracy) | Measure in stage 0 | GPU p99 below 8 ms at the reference workload, leaving half the 60 Hz budget free |
| Missed presents over a two-hour soak | JS: gaps between animation frames over 1.5× the refresh interval. Native: DXGI frame statistics (present count against refresh count) | Measure | 0 at the reference workload |
| Trigger to photon (MIDI note-on to first frame on the projector showing the clip) | Automated: virtual MIDI port sends the note; event timestamp to present timestamp. Manual: photodiode on the display read by an audio interface input next to the MIDI loopback. | Measure | Internal part at most 2 refresh intervals (33 ms at 60 Hz) in stage 1; at most 1.5 in stage 2 |
| Composition to Spout receiver | `scripts/bench-video-share.mjs`, `video-share-desktop.test.mjs` | Readback 24–25 ms plus send→receive 5–6 ms median | Under one frame (16.7 ms), GPU copy only |
| Composition to NDI receiver | Same | Readback 25 ms, NDI send 4.7 ms, send→receive 23 ms median | Readback replaced by an async copy of at most 2 ms; NDI encode unchanged |
| Spout sender to clip | Same | Receive 3–5 ms plus upload 0.7 ms; renderer +41% CPU | GPU copy, no CPU round trip, under 2% of a core |
| HAP decode, 1080p Hap Q | Engine decode stats | Fetch 6–8 ms plus Snappy/parse 5 ms per frame in a worker; upload 0.15 ms | Under 3 ms per frame on one core |
| Output window latency (composition finished to scan-out) | Native: present statistics. Today: animation frame to presentation of the child window, from Chromium tracing | Measure (expected 1–3 frames) | 1 frame with flip-model swap chains |
| Monitor cost in the UI | Frame metadata timestamps; process CPU | Same process today | At most 1 frame of added delay; under 5% of a core per 640×360 monitor at 60 fps |
| Audio output latency | Device-reported latency plus impulse loopback | Web Audio `interactive` (measure) | At most 20 ms in WASAPI shared mode |
| A/V skew | ACCEPTANCE V03 impulse fixture, loopback capture, including loops, seeks and reverse | Measure | Within ±1 video frame over 10 minutes |
| Link phase error | A second Link peer on the same machine sampling phase against PrismVJ's beat | State polled at 30 Hz through IPC | Under 1 ms (stage 2) |
| Startup to first frame; ISF library load | Timestamps in the log | Measure | No slower than today; second launch compiles nothing (disk cache) |
| Memory and handles over the soak | Process counters every minute | Measure | Flat after warm-up |

### Measured at the end of stage 3

On the reference machine (32-thread CPU, RTX 2060 SUPER, Windows 10), 2026-12-19 and 20, with the Qt UI. `ui/README.md` says how to repeat it. The soak below ran for two and a half hours with a hidden output window, a clip change every 10 seconds, a deck change every 75, and a recording every 5 minutes. Its frame times are from 1,200 samples a minute.

| Metric | Measured | Target | |
| --- | --- | --- | --- |
| Engine GPU time at the reference workload | Median 2.6 ms. p99 was 5.7 ms in a typical minute and at most 6.5 ms in all 146 minutes | p99 below 8 ms | Met. 7 of 175,779 samples took 8 ms or more, the longest 9.4 ms |
| Missed frames over two hours | 0 of about 540,000 in this run, by the engine's own clock (frames that started late), not by the display's. Two other runs of the same build had 1 each | 0 | Met in this run, not in every run; see below |
| MIDI note to the first frame drawn with its clip | Median 14 to 15 ms, 99% within 29 ms (two runs of 120 notes, `latency` in `ui/tests`) | 33 ms | Met |
| Composition to Spout | Sent as a texture in 0.2 ms | Under one frame, GPU copy only | Met |
| HAP decode, 1080p Hap Q | Median 1.8 ms, 99% 2.8 ms, one core | Under 3 ms | Met |
| Audio output latency | 23 ms as the device reports it | 20 ms | Missed by 3 ms |
| Startup to the third frame in the window | 2.2 to 2.4 s; the engine alone answers after 0.25 s | No slower than before | Not compared with Electron |
| Memory and handles over the soak | Engine memory 1,978 MB after half an hour, 2,051 MB at the end, never over 2,066 MB. After half an hour, handles stayed between 5,004 and 5,012 | Flat after warm-up | Met |

Rare missed frames: about every 2 hours 37 minutes (2:36 to 2:40 between the last five) this PC stalls for a moment, and the engine's timer can return 11 to 20 ms late while the engine is idle. Of the last five stalls, four cost the engine one frame: three with the build measured here or the one before it, one with a copy that records what each processor core does. That copy showed five cores in driver-level work (deferred procedure calls and interrupts) during the gap, where there is normally none. In the fifth stall a separate program's timer was 17 ms late and the engine, running beside it, missed nothing. So the stall is the PC's, not the engine's. Its source is not known: Windows logs nothing at those moments, and finding the driver needs a kernel trace with administrator rights. Scheduling the render thread as a multimedia thread does not prevent it.

Earlier runs failed for causes that are fixed: output windows waited for a desktop that another program kept busy (15 late frames), and the end of a frame was not handed to the GPU while no output was open (p99 up to 17.6 ms). When another program holds the GPU for longer, a window still skips a picture, and it counts as missed.

Not measured: light from a real display (a photodiode), A/V skew through a loopback cable, the Link phase error against a second peer (the tests never join a session on the network), and the NDI path with the real runtime.

## 8. Risks and open questions

### Spout and the GPU backend

Spout shares D3D11 textures. With the D3D11 backend this is straightforward: SpoutDX copies the engine's texture into the sender's shared texture on the GPU. A later D3D12 or Vulkan backend on Windows would need D3D11On12 (Spout ships a D3D12 variant built on it) or Vulkan's import of D3D11 KMT handles, whose driver support varies. This is the main reason to start with D3D11 and keep it as the Windows default.

### Electron `sharedTexture` is experimental

- It is marked experimental, and `sendSharedTexture` has a 1000 ms timeout per call.
- Throughput for two or three monitors at 60 fps has not been measured. RGBA textures carry no keyed mutex, so correctness depends on the release callbacks.
- The NT handle has to be duplicated into the main process.

Mitigation: the CPU ring is built first and stays as the fallback, and spike 1A measures both. If neither meets the monitor target, render the monitors at lower resolution or rate. Monitors do not affect the outputs.

### macOS, Metal and Syphon

There is no macOS build, CI job or test hardware today.

- **GPU:** Diligent's Metal backend is commercial, so the open path is Vulkan through MoltenVK (Apache-2.0).
- **Syphon (BSD):** needs an IOSurface-backed `MTLTexture`. MoltenVK's `VK_EXT_metal_objects` can export the Metal texture or import an IOSurface, but this has to be proven in a spike.
- **Monitors:** Electron's `sharedTexture` takes IOSurfaces on macOS; the handle is local to a process, so it travels by Mach port.
- **Media:** HAP and DXV need BC formats, which Apple Silicon Macs support.
- **Distribution:** code signing and notarization are required.

Open question: is macOS a goal for the first native release, or later?

### Linux

The Linux build (branch `linux-build`) has no Spout (Windows-only) but does have NDI.

- **Windows on Wayland:** applications cannot place a window at a position on a chosen output, only make it fullscreen on that output. That suits output windows, but not windowed output on a second display.
- **Hardware decode:** VAAPI to DMA-BUF to Vulkan import needs care with DRM format modifiers. Fall back to software decode.
- **CI:** Linux is verified through CI only (WSL is not usable on the development machine), so the Linux engine relies on lavapipe and Xvfb runs.

### ISF features that are hard to cross-compile

The translator in `isf.js` already handles the GLSL 1.x idioms: reserved words, `texture2D`, varyings, `gl_FragColor`, non-constant global initializers (hoisted). It targets GLSL ES 3.00, which glslang accepts. The remaining risks are in SPIR-V to HLSL and in FXC:

- **`gl_FragCoord` and derivatives.** Direct3D's origin is top-left; GL's is bottom-left. The plan keeps the whole engine bottom-up like today and has the ISF preamble define `gl_FragCoord` from `isf_FragNormCoord × RENDERSIZE`, so it agrees on every backend. `dFdy` changes sign with orientation; the golden images catch shaders that depend on it.
- **Loose uniforms and booleans.** User shaders declare their own uniforms, which read as zero. They go into a default uniform block with glslang's relaxed Vulkan rules. Booleans in uniform blocks become 32-bit integers.
- **Loops and dynamic indexing under FXC (Shader Model 5).** Unbounded or data-dependent loops can fail to compile or take seconds to unroll. ANGLE faces the same limits today, so the stage 0 compatibility floor is the fair comparison. Mitigations: compile on worker threads with a time limit, use the disk cache, and keep a per-shader failure report. If too many shaders fail, D3D12 with DXC is the escape hatch, at the Spout cost above.
- **Combined image samplers** become separate texture and sampler objects in HLSL. SPIRV-Cross does this, but `IMG_SIZE` (`textureSize`) and LOD functions need checking on every pass type.
- **Precision and undefined behaviour.** `pow` of negative numbers, division by zero, uninitialized variables and NaN propagation differ between ANGLE and native drivers. Expect a "known divergent" list with relaxed tolerances.
- **Float buffers** need RGBA16F/RGBA32F render targets with blending disabled; any D3D11 feature level 11_0 device has them.
- **Compile time at scale.** The online library has more than 10,000 shaders. Prewarm only installed shaders, in the background, and let the disk cache absorb the cost after the first run.

### Media parity

- **HAP/DXV:** DXV high quality (YCG6/YG10) is verified only with synthetic frames, and Hap R (BC7) and Hap HDR (BC6H) have no fixtures. The port inherits these gaps; collecting real files is an open task.
- **Colour:** Chromium and FFmpeg differ slightly in YUV to RGB conversion (matrix, range, chroma siting). Pixel tests on H.264/VP9 fixtures need tolerances; the HAP/DXV ones do not.
- **Long-GOP reverse:** reverse playback of long-GOP files without a reverse copy would need a GOP buffer (decode a group of pictures forward, show it backwards). That costs memory at 4K, so reverse copies stay for files with long keyframe intervals.
- **Video sync:** the audio and video sync model changes from "seek media elements toward the transport" to "decode to the transport time and resample audio". This is better, but the V03 skew test has to pass before release.

### Process split and state

- In stages 1 and 2 the model is replicated between processes. Patch bugs show up as "UI shows one thing, output another". Mitigation: a debug command that compares the engine's serialized project with the UI's after every edit in test runs.
- Engine restarts must restore playback state; stage 1 resends `project.load` and the latest `transport.frame`.
- Two implementations of the model exist during stage 2 (until the JavaScript one is deleted). The spec binding running the same tests against both keeps them aligned.

### Licensing

- **NDI:** the open question in IMPLEMENTATION-STATUS (whether running against the proprietary NDI runtime makes a combined work, and whether to grant a GPLv3 section 7 additional permission) is unchanged by the port. The copyright holders still need to decide it.
- **FFmpeg:** linking libav* instead of running the CLI changes nothing for a GPLv3 application, as long as the build has no `--enable-nonfree` parts. The release must carry the FFmpeg source offer and build configuration. The CI action pins a BtbN GPL build today; the engine needs the "shared" variant of the same build, or a project-built FFmpeg.
- **Qt:** open-source use under LGPLv3/GPLv3 is satisfied by releasing PrismVJ under the GPL.
- **ISF shaders** stay their authors' property. The corpus used for testing is cached locally and never committed.

### Other technical risks

- **Several GPUs:** on hybrid-graphics laptops or two-GPU machines, an output on a display driven by another adapter costs a cross-adapter copy. Detect it and warn.
- **Mixed refresh rates:** with outputs at different refresh rates, one display drives the clock and the others drop or repeat frames. Make the master display selectable.
- **Text rendering:** Canvas 2D and FreeType/HarfBuzz render text slightly differently. Text Animator tests should check layout and animation, not exact pixels.

### Questions for the user

1. Platform order: Windows, then Linux, then macOS? Is macOS needed for the first native release?
2. Keep the engine and UI as separate processes permanently (recommended)?
3. Confirm Qt 6 for stage 3, after the spike?
4. NDI: will the copyright holders grant a GPLv3 section 7 permission for the NDI runtime?
5. Recording format: hardware H.264 MP4 by default, with HAP as the option for clips meant for reuse?
6. Minimum system: Windows 10 and a D3D11 feature level 11_0 GPU (which every GPU that runs the current app meets)?
7. Keep browser-only development mode (Vite in Chrome without Electron) through stage 2? Keeping it means keeping the frozen JavaScript engine until then.
8. Converter and thumbnails: keep FFmpeg as separate processes (an FFmpeg crash cannot take down the engine; recommended), or link it in-process?

## 9. Proposed repository layout

```
engine/                      C++ engine (CMake project, builds prism-engine)
  CMakeLists.txt, vcpkg.json
  src/core/                  clock, logging, threads, job system
  src/gpu/                   prism::gpu facade over Diligent, shared-texture export
  src/shaders/               glslang + SPIRV-Cross pipeline, disk cache, catalog pack build
  src/compositor/            render graph, blends, transforms, masks, groups, buses
  src/fx/                    catalog loader, ISF runtime, Text Animator
  src/media/                 FFmpeg demux/decode, HAP/DXV, images, sequences, capture
  src/audio/                 devices, voices, buses, effects, analysis
  src/output/                mapper, geometry, windows, DMX output, snapshots, recording
  src/share/                 Spout, NDI (from native/video)
  src/ipc/                   protocol, pipe server, status block, monitor rings
  src/model/                 stage 2: project, transport, animation, undo
  src/services/              stage 2: Link, Pro DJ Link, MIDI, OSC, DMX input, LTC, ISF library, project I/O
  tests/                     doctest unit tests
native/engine-client/        N-API addon used by the Electron preload and main (stages 1–2)
native/spec/                 N-API binding of the C++ logic for the existing JavaScript tests
native/link, native/video    existing modules, retired once their code lives in engine/
docs/engine-protocol.md      the stage 1 protocol, versioned
```

`native/link` and `native/video` keep building until milestones 2B and 1F move their code into `engine/`, so every intermediate commit still produces a working app.
