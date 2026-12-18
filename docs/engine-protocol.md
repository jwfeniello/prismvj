# Engine protocol (draft, version 0)

This is the protocol between the Electron UI and the native engine process (`prism-engine`) for stage 1 of the [C++ port plan](cpp-port-plan.md). Nothing implements it yet. Version 0 means it may change without notice; version 1 is frozen when milestone 1A ships.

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
prism-engine --pipe <name> --supervisor <name> --status <shm-name> --frames <shm-name> --parent <pid> [--test-mode]
```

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
| 3 | `project.patch` | `{ "base": <revision>, "revision": <n>, "ops": [op...] }` | At most one per UI frame. The engine rejects a patch whose `base` is not its current revision and asks for `project.load`. |
| 4 | `fx.define` | `{ "definitions": [entry...] }` | Entries in the shape of `engine/catalog/fx-catalog.json`. The built-in catalog ships with the engine; this carries imported ISF shaders (already translated by `src/fx/isf.js`). |
| 5 | `fx.remove` | `{ "ids": [...] }` | |
| 6 | `transport.frame` | see below | Every UI frame |
| 7 | `view.preview` | `{ "project": <project> \| null, "frame": <transport.frame body> }` | Preview monitor; `null` stops it |
| 8 | `media.prepare` | `{ "clipId", "voiceId"? }` | Replaces `engine.prepare` |
| 9 | `media.remove` | `{ "clipId" }` | |
| 10 | `mask.prepare` / 11 `mask.remove` | `{ "ownerId" }` / `{ "maskId" }` | |
| 12 | `output.open` | `{ "screens": [screenId...] }` | Screens come from `project.advancedOutput` |
| 13 | `output.close` | `{ "screens": [...] \| "all" }` | |
| 14 | `output.options` | `{ "testCard", "identify", "showFPS", "showInfo" }` | |
| 15 | `share.config` | `{ "spout": { "enabled", "name" }, "ndi": { "enabled", "name" } }` | Composition senders |
| 16 | `monitor.subscribe` | `{ "view", "width", "height", "maxRate" }` | `view`: `program`, `preview`, `layer:<id>`, `group:<id>`, `screen:<id>` |
| 17 | `monitor.unsubscribe` | `{ "view" }` | |
| 18 | `snapshot` | `{ "id", "kind": "output" \| "clip", "clipId"?, "transparent" }` | Reply carries the PNG path |
| 19 | `record.start` | `{ "id", "path", "format" }` | |
| 20 | `record.stop` | `{ "id" }` | Reply carries the file path |
| 21 | `audio.config` | `{ "outputDevice", "externalInput", "bufferFrames" }` | |
| 22 | `dmx.output` | `{ "config": <project.dmx>, "protocol", "host", "port", "rate" }` | |
| 23 | `displays.query` | `{ "id" }` | Reply: `[{ "id", "label", "x", "y", "width", "height", "refreshRate", "scale" }]` |
| 24 | `spectrum.subscribe` | `{ "sources": [{ "source", "id" }...] }` | Which spectra the status block carries |
| 100+ | `test.*` | see Test mode | Only with `--test-mode` |

### Patch operations

```json
{ "op": "set",    "path": "layers/<layerId>/opacity", "value": 0.5 }
{ "op": "insert", "path": "layers", "index": 2, "value": { ...layer } }
{ "op": "remove", "path": "layers/<layerId>" }
{ "op": "move",   "path": "layers/<layerId>", "index": 0 }
```

Paths name arrays of identified objects (decks, layers, groups, clips by deck and slot, effects, screens, slices) by id, not by index, so a patch applies to the same object even if another one moved. Properties use the names in `src/model.js`.

### `transport.frame`

```json
{ "stamp": 1234.5678, "beat": 48.25, "bpm": 128, "paused": false,
  "voices": [
    { "layerId": "l1", "clipId": "c7", "voiceId": "c7", "sourceLayerId": "l1",
      "time": 3.204, "position": 0.4005, "rate": 1, "direction": 1, "weight": 1,
      "transitionProgress": null, "transitionIncoming": false, "transitionMode": null }
  ],
  "params": { "layers/l1/effects/e3/params/amount": 0.73 } }
```

`voices` is exactly what `Transport.tick()` returns today, with object references replaced by ids. `params` holds this frame's values of animated parameters only. The engine extrapolates each voice's time from `stamp` to its own render time with `rate` and `direction`, applies the clip's in/out and loop mode, and keeps going for up to 2 s without a new frame before holding.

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
| 48 | u32 ×4 | Missed presents, voice count, meter count, spectrum count |
| 64 | u32 | Offset of the JSON tail |
| 68 | u32 | Length of the JSON tail |
| … | | Binary arrays: voices (clipId hash, media time, ready flags), meters (peak/RMS L/R), spectra (64 × f32 each) |
| tail | UTF-8 | JSON with ids for the hashed entries and anything rare (decoder statistics, readback versions) |

Readers copy the block, then check that the sequence was even and unchanged before and after the copy; otherwise they retry. Electron does not allow external `ArrayBuffer`s, so the addon copies into a JS-owned buffer.

## Monitor frames

**Shared textures.** For each subscribed view the engine keeps three textures created with `D3D11_RESOURCE_MISC_SHARED_NTHANDLE`. After the GPU finishes one, the engine duplicates its NT handle into the Electron main process and sends on the supervisor pipe:

```json
{ "type": "monitor.frame", "view": "program", "slot": 1, "handle": "0x1a4", "width": 640, "height": 360, "format": "rgba", "stamp": 1234.5679 }
```

Main imports it with `sharedTexture.importSharedTexture` and forwards it to the editor with `sendSharedTexture`. When `allReferencesReleased` fires, main sends `{ "type": "monitor.release", "view", "slot" }` and closes its handle. The engine never rewrites an unreleased slot.

**CPU ring (fallback).** A shared-memory region per view with a header (magic, version, slot count, slot size) and four slots, each with its own seqlock, width, height, stamp and RGBA8 rows (bottom-up, premultiplied).

## Test mode

With `--test-mode` the engine opens no windows, renders only when asked and answers each command after the GPU has finished:

| Type | Name | Body | Reply |
| --- | --- | --- | --- |
| 100 | `test.render` | `{ "id", "now", "frame" }` | `{}` |
| 101 | `test.readPixels` | `{ "id", "x", "y", "width", "height", "transparent" }` | Pixels in the CPU ring, same convention as `LiveEngine.readPixels` |
| 102 | `test.renderComponent` | `{ "id", "component": "effect" \| "source" \| "isf" \| "screen", "definition", "params", "time", "input"?, "width", "height" }` | Pixels |
| 103 | `test.renderAudio` | `{ "id", "seconds", "sampleRate" }` | Interleaved float samples in the CPU ring |
| 104 | `test.deviceLoss` / 105 `test.deviceRestore` | `{ "id" }` | `{}` |
| 106 | `test.gpuError` | `{ "id" }` | `{ "error": 0 }` |

These match the JavaScript test surface on `LiveEngine` (`readPixels`, `gpuError`, `simulateDeviceLoss`, `restoreDevice`), so the WebGL suites can run against either engine.
