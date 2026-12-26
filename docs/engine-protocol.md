# Engine protocol (draft, version 0)

This is the protocol between the UI and the native engine process (`prism-engine`) for stage 1 of the [C++ port plan](cpp-port-plan.md). `engine/` implements the framing, the handshake, the status block and part of test mode (see the [engine README](../engine/README.md) for what exists). Version 0 means it may change without notice; version 1 is frozen when milestone 1A ships.

The protocol was written while the Electron app was the client. prism-ui (`ui/src/engine_connection.cpp`) now starts and drives the engine; where this page says Electron main or the editor, read prism-ui.

In stage 1 the UI owns the project and the transport clock; the engine renders, decodes, plays audio and drives every output. Stage 2 reverses the direction of project patches (see the plan, section 6).

## Channels

| Channel | Between | Carries |
| --- | --- | --- |
| Control pipe | Editor preload (`native/engine-client`) and engine | Commands (UI to engine) and events (engine to UI) |
| Status block | Engine writes, preload reads | Per-frame state: playheads, meters, spectra, statistics |
| Monitor frames | Engine to Electron main to editor | Shared textures (primary) or the CPU frame ring (fallback) |
| Supervisor pipe | Electron main and engine | Lifecycle, shared-texture handles |

Electron main starts the engine as:

```
prism-engine --pipe <name> --supervisor <name> --status <shm-name> --frames <shm-name> --parent <pid> [--test-mode] [--adapter hardware|software]
```

Implemented so far: `--pipe`, `--status`, `--frames`, `--catalog`, `--shader-cache` (the CPU ring; slots hold up to 1920×1080), `--parent`, `--test-mode`, `--adapter` (`software` forces WARP, for CI and reproducible pixels) and `--no-gpu`. The first line on stdout is `listening <address>`; everything else the engine or its libraries print goes to stderr.

Names are random per launch. On Windows they are named pipes and file mappings whose access list allows only the current user; on Linux, Unix domain sockets and `shm_open` objects in a directory with mode 0700.

## Framing

Every message on a pipe is:

| Bytes | Field |
| --- | --- |
| 4 | Body length in bytes, little-endian, at most 16 MiB |
| 2 | Message type, little-endian (table below) |
| 2 | Reserved, 0 |
| n | Body: UTF-8 JSON object |

Commands that expect an answer carry `"id": <integer>`; the answer is a `reply` event with the same id and either `"ok": true` plus a result or `"ok": false, "error": "<message>"`.

## Clock

All timestamps are seconds as doubles on one monotonic clock: QueryPerformanceCounter on Windows, `CLOCK_MONOTONIC` on Linux. The client addon exposes it as `now()`; the UI stamps messages with it instead of `performance.now()`, whose origin differs per process.

## Handshake

The first message on the control pipe is `hello`:

```json
{ "protocol": 0, "client": "electron-editor", "app": "0.2.0" }
```

The engine answers with a `hello` event:

```json
{ "protocol": 0, "engine": "0.1.0", "backend": "d3d11", "adapter": "NVIDIA GeForce RTX 2060 SUPER",
  "features": { "bc": true, "floatTargets": true, "spout": true, "ndi": { "available": false } } }
```

A different protocol number on either side closes the connection with an `error` event first.

## Commands (UI to engine)

| Type | Name | Body | Notes |
| --- | --- | --- | --- |
| 1 | `hello` | see above | First message |
| 2 | `project.load` | `{ "project": <serializeProject output> }` | Media as absolute paths; session URLs are dropped. Also sent after an engine restart. |
| 3 | `project.patch` | `{ "base": <revision>, "revision": <n>, "ops": [op...] }` | At most one per UI frame. The operations apply in order, all or none (`json::applyPatch`). A patch whose `base` is not the engine's current revision (`stale-base:<base>`), or with a path that names nothing (`patch-path:<path>`), fails and the engine sends `project.resync`. Replies `{ revision }`. `project.load` takes an optional `"revision"` (default 0) and replies with it |
| 4 | `fx.define` | `{ "definitions": [entry...] }` | Imported ISF shaders as catalog entries (the shape of `engine/catalog/fx-catalog.json`: `{ id, name, category, kind: "isf", params, isf: { kind, program, passes, uniforms, images, assets } }`), translated by `reference/fx/isf.js` or its port `src/logic/isf_parse.cpp` (`isf::catalogEntry`). Ids must start with `isf:`; ISF effects, generators and transitions join the catalog, replacing an earlier import with the same id, and stay across device resets. A transition is used as a `blend`, `transitionMode` or `crossfaderBlend` with its id. Replies `{ defined: [{ id, kind }], refused: [{ id, error }] }` |
| 5 | `fx.remove` | `{ "ids": [...] }` | Drops definitions `fx.define` added; replies `{ removed: [...] }` |
| 6 | `transport.frame` | see below | Every UI frame |
| 7 | `view.preview` | `{ "project": <project> \| null, "frame": <transport.frame body> }` | Preview monitor; `null` stops it |
| 8 | `media.prepare` | `{ "clip": { "id", "kind", "path", "key"?, "name"?, "url"?, "sequenceFps"? } }` | Replaces `engine.prepare`. `key` is the media id (a voice id for routed voices, else the clip id). Replies `{ nativeWidth, nativeHeight, hasAlpha }`, plus `frames` and `duration` for movies, animated GIFs and image sequences (`kind` "video" with `sequenceFps`), and `codec`, `fourcc`, `frameRate` for movies (`codec` is `hap`, `dxv` or, in an engine built with FFmpeg, `ffmpeg:<decoder>`). The reply comes when the file has been read; frames go on meanwhile |
| 9 | `media.remove` | `{ "clipId" }` | |
| 10 | `mask.prepare` / 11 `mask.remove` | `{ "ownerId" }` / `{ "maskId" }` | `mask.prepare` replies when the mask has been read |
| 12 | `output.open` | `{ "screens": [screenId...] \| "all" }` | Screens come from `project.advancedOutput`. Each open, enabled screen renders through the engine's mapper after every frame (composition, `layer:`/`group:` and `screen:` sources, the last for virtual screens, which render first). Spout devices send under their sender name; display devices get a window (see the engine README for where it goes; one closed by the user stays closed until opened again); NDI devices send under their sender name through the NDI runtime the user installed (without it an error says so). Open outputs follow project changes by themselves. `test.state` carries `screens: { <id>: { kind, name, frames, sent, drawn } }` |
| 13 | `output.close` | `{ "screens": [...] \| "all" }` | |
| 14 | `output.options` | `{ "testCard", "identify", "showFPS", "showInfo" }` | Drawn by the mapper with Direct2D/DirectWrite (`src/media/canvas2d.cpp`) |
| 15 | `share.config` | `{ "spout": { "enabled", "name" }, "ndi": { "enabled", "name" } }` | Composition senders |
| 16 | `monitor.subscribe` | `{ "view", "width", "height", "maxRate" }` | `view`: `program`, `preview`, `layer:<id>`, `group:<id>`, `screen:<id>`. Implemented so far: `program`, at most `maxRate` evenly spaced frames a second (default 30) from the engine's frame loop, through the CPU frame ring, or with `"transport": "texture"` through shared textures: each frame goes into a ring of four D3D11 textures whose NT handles are duplicated into `--parent` and announced with `monitor.frame` events once the GPU has drawn them; the UI gives a slot back with `monitor.release`, and a frame finding all four held is skipped. And `preview`, with textures only: `{ "view": "preview", "transport": "texture", "clipId" or "effect", "idle"?, "width", "height", "check"?, "maxRate"? }`, one clip where it plays or else playing for itself (not with `"idle": false`), or the composition through one more effect, `width` × `height` over a checkerboard with squares of `check` pixels; neither clears it. Other views answer `unimplemented:monitor-view:<view>`. Replies `{ view, transport, maxRate, maxPixels }`; `test.state` carries `monitor: { frames, skipped }`. The Qt UI (`ui/`) uses both |
| 17 | `monitor.unsubscribe` | `{ "view"? }` | Stops the view (default `program`) |
| 18 | `snapshot` | `{ "path", "kind"?: "output" \| "clip", "transparent"? }` | Writes the last finished frame as a PNG at `path` (absolute, `.png`, written atomically; Electron picks it as `prism:snapshot-save` does today) and replies `{ path, width, height }`. Opaque output, or with `transparent` the composition before master opacity, un-premultiplied (`LiveEngine.capturePNG`). With `"kind": "clip"` and `clipId` (and `time`, seconds), that clip with its effects, without its layer and transparent |
| 19 | `record.start` | `{ "path", "format"?, "fps"?, "audio"? }` | Records the program and the mix from the next frame on, one recording at a time: `format` `h264` (default, with AAC; `.mp4`), `prores` (422 HQ) or `hap`, both with 16-bit PCM in `.mov`; `fps` 1 to 240 (default 60; skipped frames repeat the one before). `path` is absolute with that extension. Replies `{ path, width, height, fps }`. Needs an engine built with FFmpeg |
| 20 | `record.stop` | `{}` | Replies `{ path }` when the last pictures have come back from the GPU (a frame or two); `record.finished` follows when the file is complete |
| 21 | `audio.config` | `{ "outputDevice"?, "bufferFrames"?, "externalInput"?, "timecodeInput"? }` | `outputDevice`: `"default"` or an output's id (`live.sources`) plays the mix there; one that is not connected is refused (WASAPI shared mode on Windows, 48 kHz stereo float, `bufferFrames` 128–8192, default 960); `null` or `"none"` stops it. Replies `{ active, device, latency, sampleRate }`. `externalInput`: an input device id (`live.sources`) or `"default"`, only analysed (the `external` spectrum); `null` closes it. `timecodeInput`: `{ "device", "channel" (0 first), "fps": "auto" or a rate }` reads SMPTE timecode (LTC), reported in the status block; `null` closes it. With only inputs named the output is left alone. No input is opened unless one is named. The mix (`src/audio/mixer.cpp`) follows each `transport.frame` / `test.render`: clip soundtracks (a movie's own audio or `clip.audio.path`, decoded by FFmpeg) at the voice's time and rate, clip volume × layer volume × A/V × weight × crossfader, silent for hidden layers and `useAudio: false`; clip and layer pan, group buses, master volume and pan, a −1 dB limiter, and the `audioEffects` of clips, layers, groups and the composition. `test.state` carries `audio: { voices, output, written }` |
| 22 | `dmx.output` | `{ "config": <project.dmx>, "protocol"?, "host"?, "port"?, "rate"?, "enabled"? }` | Starts or reconfigures DMX output; the fields default to the config's own. `enabled: false` (or no config) stops it, and sACN announces termination. Fixtures are sampled from each finished frame at the sender's rate (every frame in test mode); Lumiverse hosts route their universes. Replies `{ active, protocol, port, rate }`; `test.state` carries `dmx: { active, sent, keepAlive, errors, samples, builds }` |
| 23 | `displays.query` | `{}` | Replies `{ displays: [{ "id", "label", "x", "y", "width", "height", "refreshRate", "scale", "primary" }] }` in physical pixels, the primary display first; `id` is the monitor's device path and goes into a screen's `device.displayId`. From then on `displays.changed` events are sent |
| 24 | `spectrum.subscribe` | `{ "sources": [{ "source", "id" }...] }` | Which spectra the status block carries, replacing the earlier list; at most 64. `source` is `composition`, `group`, `layer` or `clip` (`external` is silent until audio input exists), `id` the group, layer or clip. Replies `{ count }`. `test.state` has them under `audio.spectra`, with `audio.levels` (low, middle, high, all: the shaders' `uAudio`) |
| 25 | `monitor.release` | `{ "view"?, "slot" }` | The UI no longer reads a shared texture of the view (default `program`); the engine may draw into it again |
| 26 | `dmx.input` | `{ "enabled"?, "protocol"?, "port"?, "bindAddress"?, "universes"?, "maxPacketsPerSecond"?, "pollReply"?, "reuseAddr"?, "multicast"? }` | Starts or restarts Art-Net / sACN input (DMX Shortcuts) with `DmxReceiver`'s options and checks; `enabled: false` stops it. Replies `{ active, protocol, port }` (the bound port, useful with port 0). Changed frames arrive as `dmx.input` events, ArtPolls as `dmx.poll` (answered with ArtPollReply when `pollReply` is set); `test.state` carries `dmxInput: { active, received, rejected, ignored, emitted }` |
| 27 | `prolink.start` | `{ "number"?, "name"?, "ports"?, "bindAddress"?, "lookups"?, "interfaces"? }` | Joins the Pro DJ Link network as a virtual CDJ (`ProLink` in `reference/node/prolink.cjs`, `src/logic/prolink_client.cpp`): follows players, beats and CDJ-3000 playheads and reads track names from the players' database servers. Replies with the first snapshot. `interfaces` (`[[name, entries]...]`, as `Object.entries(os.networkInterfaces())`) replaces the system list, for tests |
| 28 | `prolink.stop` | `{}` | Replies `{ running: false }` |
| 29 | `prolink.state` | `{}` | Replies with a snapshot now (positions extrapolated) |
| 30 | `osc.input` | `{ "enabled"?, "port"? (7000; 0 picks one), "bindAddress"? }` | An OSC receiver (`src/logic/osc_input.cpp`, the `parseOSC` port): every message, immediate bundles unpacked, arrives as an `osc.message` event; malformed packets are dropped. Replies `{ active, port }`; `enabled: false` stops it |
| 31 | `output.preview` | `{ "screen", "width"?, "height"? }` | What an Advanced Output screen shows, open or not, scaled to fit (default 640 × 360): `{ width, height, pixels }`, base64 RGBA, top row first |
| 33 | `clip.preview` | `{ "clipId", "time"?, "width"?, "height"? }` or `{ "effect", … }` | One clip (or the composition through one more effect) with its effects, playing or not, scaled to fit (default 640 × 360): `{ width, height, pixels }` as `output.preview`. A playing clip is shown where it plays, whatever `time` says. Refused while its media is not decoded yet |
| 34 | `audio.waveform` | `{ "path" }` | 256 peaks of a file's sound against its loudest, as base64 bytes: `{ peaks }`; `{ pending: true }` while it is decoded (ask again). Refused for files without sound |
| 32 | `live.sources` | `{}` | What live clips and the audio inputs can open: `{ cameras: [{ id, name }], displays, spout: [names], ndi: [names], ndiError, audioInputs: [{ id, name }], audioOutputs: [{ id, name }] }`. Opens nothing; the first call starts looking for NDI sources, so ask again |
| 100+ | `test.*` | see Test mode | Only with `--test-mode` |

### Patch operations

```json
{ "op": "set",    "path": "layers/<layerId>/opacity", "value": 0.5 }
{ "op": "insert", "path": "layers", "index": 2, "value": { ...layer } }
{ "op": "remove", "path": "layers/<layerId>" }
{ "op": "move",   "path": "layers/<layerId>", "index": 0 }
```

Paths name arrays of identified objects (decks, layers, groups, clips by deck and slot, effects, screens, slices) by id, not by index, so a patch applies to the same object even if another one moved. Properties use the names in `reference/model.js`.

### `transport.frame`

```json
{ "stamp": 1234567.8, "at": 1234.5678, "beat": 48.25, "bpm": 128, "paused": false,
  "voices": [
    { "layerId": "l1", "clipId": "c7", "voiceId": "c7", "sourceLayerId": "l1",
      "time": 3.204, "position": 0.4005, "rate": 1, "direction": 1, "weight": 1,
      "transitionProgress": null, "transitionIncoming": false, "transitionMode": null,
      "play": { "length": 8, "from": 0, "to": 1, "end": "loop" } }
  ],
  "params": { "layers/l1/effects/e3/params/amount": 0.73 } }
```

`voices` is exactly what `Transport.tick()` returns today, with object references replaced by ids. `params` holds this frame's values of animated parameters only, by the same paths as patches; the engine applies them to a copy of the project for that frame and reports paths that name nothing as `param-path:<path>`. `at` is when the voices were where they are said to be, on the shared clock. With it the engine moves every voice that has a `play`, its transition and the beat on to the time of each frame it draws (`engine/src/logic/playback.cpp`), so that movies go on evenly however unevenly the messages come: `length` is the clip's duration in seconds, `from` and `to` the part of it that plays, `fade` the length of a running transition in seconds, and `end` what happens at the end of that part: `loop`, `bounce`, `hold` (the position does not move by itself) or `stop` (wait there: the transport decides what follows). Without `at` voices are drawn as sent.

## Events (engine to UI)

| Type | Name | Body |
| --- | --- | --- |
| 1 | `hello` | see Handshake |
| 2 | `reply` | `{ "id", "ok", "result"? , "error"? }` |
| 3 | `media.ready` | `{ "clipId", "voiceId", "duration", "width", "height", "frameRate", "codec", "hasAlpha", "hasAudio" }` |
| 4 | `media.error` | `{ "clipId", "voiceId", "message" }` |
| 5 | `error` | `{ "key", "message" }`; the UI shows it once per key, like `LiveEngine.onError` |
| 6 | `displays.changed` | `{ "displays": [...] }` |
| 7 | `share.sources` | `{ "spout": [names], "ndi": [names] }` |
| 8 | `output.closed` | `{ "screenId", "reason" }` |
| 9 | `project.resync` | `{ "revision" }`: the engine wants a fresh `project.load` |
| 10 | `dmx.input` | `{ "universe", "length", "data": <base64 of length bytes>, "source", "sequence", "priority", "protocol" }`: a DMX frame that changed |
| 11 | `dmx.poll` | `{ "source", "port" }`: an ArtPoll arrived |
| 12 | `prolink.state` | `ProLink.snapshot()`: `{ running, number, joined, address, devices, players, at }`, after every announce tick (1.5 s) and when devices, players or track lookups change |
| 14 | `monitor.frame` | `{ "view", "slot", "handle": "0x…", "width", "height", "format": "rgba", "stamp" }`: a finished frame of the view in a shared texture (top row first), for `monitor.subscribe` with `"transport": "texture"`; `stamp` is when the engine began it |
| 16 | `record.finished` | `{ "path", "frames", "dropped", "seconds", "error" }`: a recording is complete, or stopped with `error`; `dropped` frames could not be encoded in time |
| 15 | `osc.message` | `{ "address", "args", "source", "port" }` from `osc.input` |
| 13 | `prolink.beat` | `{ "player", "beatInBar", "bpm", "master" }` per beat packet; Pro DJ Link warnings arrive as `error` events keyed `prolink:<message>` |

Events that are not replies (DMX input, errors from worker threads) are queued by the engine and written as soon as they are posted: the control pipe uses overlapped I/O (a socket with `poll` and a wake pipe on Linux and macOS), so a pending read is interrupted to write them. They go out only after `hello`; at most 1024 wait, and older ones are dropped.

## Status block

A shared-memory region rewritten after every engine frame. Layout (little-endian, 8-byte aligned):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | u32 | Magic `PRSM` |
| 4 | u32 | Layout version (0) |
| 8 | u64 | Sequence: odd while writing, even when complete (seqlock) |
| 16 | f64 | Engine time of the frame (shared clock) |
| 24 | u64 | Engine frame counter |
| 32 | f32 ×4 | Frames per second, CPU frame ms, GPU frame ms, project revision applied |
| 48 | u32 ×4 | Missed presents (frames that started more than 1.5 intervals after the one before, and frames an output window did not show because the desktop was busy; not counted in test mode), voice count, meter count, spectrum count |
| 64 | u32 | Offset of the JSON tail |
| 68 | u32 | Length of the JSON tail |
| 72 | | Binary arrays, one after the other: voices (none written yet), meters (4 × f32 each: peak L, peak R, RMS L, RMS R; at most 512), spectra (64 × f32 each, 0..1) |
| tail | UTF-8 | JSON naming the entries in order: `{ "meters": ["", "<layer id>"...], "spectra": ["<source>\|<id>"...] }`; `""` is the master. `{}` until something has been mixed. With a timecode input also `"timecode": { "locked", "seconds", "label", "fps", "rate" }` |

Readers copy the block, then check that the sequence was even and unchanged before and after the copy; otherwise they retry. Electron does not allow external `ArrayBuffer`s, so the addon copies into a JS-owned buffer.

## Monitor frames

**Shared textures.** For each subscribed view the engine keeps four textures created with `D3D11_RESOURCE_MISC_SHARED_NTHANDLE`. After the GPU finishes one (a fence tells a thread of the monitor), the engine duplicates its NT handle into the UI process and sends:

```json
{ "type": "monitor.frame", "view": "program", "slot": 1, "handle": "0x1a4", "width": 640, "height": 360, "format": "rgba", "stamp": 1234.5679 }
```

The UI opens it on its own Direct3D device, copies it, closes the handle and sends `monitor.release` with the `view` and the `slot`. The engine never rewrites an unreleased slot. A texture announced before it is finished shows what was in it before: the other device does not wait for the engine's.

**CPU ring (fallback).** A shared-memory region with a 64-byte header (magic `PRSF`, layout version, slot count, slot size in bytes) and four slots. Each slot starts with 32 bytes (sequence u64, odd while writing; width u32; height u32; stamp f64; frame number u64) followed by RGBA8 rows (bottom-up, premultiplied). Readers take the slot with the highest frame number and check its sequence before and after copying. Implemented in `engine/src/status/frame_ring*.h` and read by `native/engine-client` (`openFrames`, `readFrame`); one ring per engine for now, one per view once monitors subscribe.

## Test mode

With `--test-mode` the engine opens no windows, renders only when asked and answers each command after the GPU has finished:

| Type | Name | Body | Reply |
| --- | --- | --- | --- |
| 100 | `test.render` | `{ "id", "now", "voices"?, "beat"? }` | `{ "frame", "errors" }`: `voices` (as in `transport.frame`) replace the current ones; `errors` lists features the frame needed that the compositor does not have yet |
| 101 | `test.readPixels` | `{ "id", "x", "y", "width", "height", "transparent" }` | Pixels in the CPU ring, same convention as `LiveEngine.readPixels` |
| 102 | `test.renderComponent` | `{ "id", "component": "effect" \| "source" \| "isf" \| "screen" \| "shader", "definition", "params", "time", "input"?, "width", "height" }` | Pixels |
| 103 | `test.renderAudio` | `{ "id", "seconds", "sampleRate" }` | Interleaved float samples in the CPU ring |
| 104 | `test.deviceLoss` / 105 `test.deviceRestore` | `{ "id" }` | `{}`. While lost, frames are skipped, `test.render` reports `contextLost` and one `device-lost` error, and GPU requests fail; a restore recreates the device, the compositor and the Spout sender and reloads the project |
| 106 | `test.gpuError` | `{ "id" }` | `{ "error": 0 }` |
| 107 | `test.state` | `{ "id" }` | Compositor state tests read on `LiveEngine`: `{ "feedback", "generatorClocks", "layerCache", "media", "mediaLimit", "images", "canvasSources", "videos", "gifs", "sequences" }`; `videos` holds each movie's presented and wanted frames, decoded (prefetched) frames and paused state |
| 108 | `test.flushPrograms` | `{ "id" }` | Waits for background compiles: `{ "flushed" }` |
| 109 | `test.renderScreen` | `{ "screen", "options"?, "sources"?: { <id>: { "width", "height", "pixels", "bottomUp"?, "premultiplied"? } }, "remove"? }` | One Advanced Output screen through the mapper (`OutputMapper.render`); sources stay set until removed and `composition` defaults to the compositor output. Replies `{ drawn, width, height, pixels, errors, ringTextures, rings, stats }`; used by `tests/native-mapper-shim.js` |

The `effect` component runs one catalog shader effect the way `tests/fx-effects.webgl.test.mjs` does: `{ "effect": <id>, "params", "input", "previous"?, "time", "beat", "audio", "width", "height" }`, or `"compile": true` to only compile its passes; the reply carries `"failures"`. The `source` component draws one catalog shader source: `{ "source": <id>, "params", "time", "beat", "audio", "width", "height" }`.

`test.renderAudio` `{ "frames" }` (default 4800, at most 480000) renders the next frames of the mix offline, after `test.render` set the voices, and replies `{ sampleRate, frames, samples, master, layers, voices }`: `samples` is base64 float32 interleaved L R, `master` and each layer `{ peak: [l, r], rms: [l, r] }` over that block. It fails while the audio device is on. With `input` (base64 float32 interleaved L R) it instead runs that signal through an effect chain of its own: `steps` is a list of stored effect lists (or `{ effects, bpm }`) given to the chain in turn, the last one in force for the render; the reply is `{ samples, latency, active }`.

The `isf` component runs one frame of an ISF definition (as `reference/fx/isf.js` parses it) on the engine's ISF host: `{ "component": "isf", "definition", "instance"?, "params", "time", "progress", "input"?, "end"?, "audio"?: { "wave", "fft" }, "width", "height" }`. `instance` keeps buffers and `FRAMEINDEX` across requests; `input` and `end` are `{ "color": [r, g, b, a] }` or `{ "width", "height", "pixels" }`. The reply is `{ "pixels" | null, "errors" }`.

With `"monitor": true` the reply also carries `"monitor": { "slot", "handle", "width", "height", "format": "rgba", "ms" }`: the frame was copied into shared slot `slot` and `handle` (hex) is valid in the `--parent` process. When `share.config` has enabled Spout, the frame is also sent to Spout and the reply carries `"spout": { "sent", "ms" }`. Until the compositor exists these stand in for the program output.

The `shader` component runs one full-screen pass of a GLSL ES 3.00 program: `{ "component": "shader", "vertex"?, "fragment", "uniforms": { name: number | boolean | [numbers] }, "textures": { name: { "width", "height", "pixels" } }, "filter"?: "linear" | "nearest", "width", "height" }`. `vertex` defaults to the catalog vertex shader. Pixels travel inline as base64 RGBA8 (premultiplied, row 0 first, as `readPixels` returns them) and the reply is `{ "width", "height", "pixels", "ms" }`; with `"ring": true` they go into the CPU ring instead and the reply carries `"ring": { "slot", "frame" }`. `test.readPixels` reads a rectangle of the last rendered frame the same way (`x`, `y`, `width`, `height`, optional `ring`).

These match the JavaScript test surface on `LiveEngine` (`readPixels`, `gpuError`, `simulateDeviceLoss`, `restoreDevice`), so the WebGL suites can run against either engine.
