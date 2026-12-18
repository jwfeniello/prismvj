# Native engine

Home of the C++ engine described in [docs/cpp-port-plan.md](../docs/cpp-port-plan.md), speaking the protocol in [docs/engine-protocol.md](../docs/engine-protocol.md).

## Status

Milestone 1A has started. `prism-engine` serves the control pipe (a Windows named pipe that only the current user can open, or a Unix socket in a private directory). It handles the framing, the `hello` handshake with its version check, and `test.gpuError` in test mode. Every other documented command gets a "not implemented" reply, or one notice per message type for fire-and-forget messages. It keeps running across client reconnects and exits with `--parent`'s process. There is no rendering yet: Diligent, D3D11 and vcpkg come next in 1A.

## Building

Needs CMake 3.24+ and a C++20 compiler (Visual Studio 2022 Build Tools on Windows, GCC 13 or Clang 17 on Linux). There are no third-party dependencies yet.

```
cmake -S engine -B engine/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build engine/build
ctest --test-dir engine/build --output-on-failure
```

On Windows, run these from a "x64 Native Tools" prompt (or after `vcvars64.bat`). `engine/build` is ignored by git. With the engine built there, `npm test` also runs `tests/engine-process.test.mjs`, which starts the binary and speaks the protocol over its pipe. To use a build somewhere else, set `PRISM_ENGINE_PATH` to the executable. CI builds the engine on Windows and runs both test suites.

```
prism-engine --pipe <name> [--test-mode] [--parent <pid>]
```

The first line on stdout is `listening <address>`.

## `catalog/fx-catalog.json`

The built-in effects, sources, blend modes, the HAP/DXV conversion shader and the audio effects, exported from `src/` by `scripts/export-catalog.mjs`. Every shader is the complete GLSL ES 3.00 program the WebGL engine compiles, so the native build only cross-compiles it (glslang, SPIRV-Cross). The JavaScript modules remain the source; never edit this file by hand.

After changing anything under `src/fx/`, `src/blends.js` or `src/gpu-video/gl.js`, run:

```
node scripts/export-catalog.mjs
```

`tests/catalog-export.test.mjs` (part of `npm test`) fails while the file is out of date.

## Golden images

`scripts/golden-images.mjs` renders every catalog effect and source, every blend at opacities 0–1 and every transition at progress 0–1 (533 cases at 160×90), and compares two runs:

```
node scripts/golden-images.mjs render --out E:\resolume-data\temp\golden\js
node scripts/golden-images.mjs render --gpu hardware --out E:\resolume-data\temp\golden\js-gpu
node scripts/golden-images.mjs compare E:\resolume-data\temp\golden\js E:\resolume-data\temp\golden\js-gpu --tolerances engine/catalog/golden-tolerances.json
```

Two SwiftShader runs are identical. SwiftShader against an RTX 2060 SUPER (ANGLE, D3D11) differs in 69 cases, mostly hash-noise and threshold shaders. `catalog/golden-tolerances.json` records their measured error plus 50% headroom (`--write-tolerances`). The native engine is held to the same limits once `render --engine native` exists.

## The engine interface

`src/engine-client.js` lists every engine method and property the UI uses, and `createEngine()` is the only way the UI creates an engine. `tests/engine-client.test.mjs` fails if UI code calls anything else, so the native engine client has a fixed target.
