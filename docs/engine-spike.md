# Milestone 1A spike: findings

The plan ([cpp-port-plan.md](cpp-port-plan.md), milestone 1A) asks for a spike before committing to Diligent: render the blend catalog, one multi-pass ISF shader and one HAP clip, send the result to Spout as a texture and show it in an Electron monitor through `sharedTexture`, and measure each step. This file records what has been done and measured, on the reference machine (Ryzen 9 5900XT, RTX 2060 SUPER, Windows 10).

## Done: the blend catalog

| Step | Result |
| --- | --- |
| Shader path | GLSL ES 3.00 from `engine/catalog/fx-catalog.json` → glslang (Vulkan rules relaxed, loose uniforms gathered into one block) → SPIR-V → SPIRV-Cross HLSL SM 5.0 → Diligent (D3D11, FXC). The catalog's blend program, its vertex shader included, translates without edits. |
| Parity | All 380 blend and transition cases (`render --engine native`) match the WebGL engine on the same GPU (ANGLE D3D11) with the default limits: mean error ≤ 0.5 and no channel off by more than 3. No tolerance entries were needed. |
| WARP | On the software adapter, 356 of 380 match; the 24 others are the hash-noise modes (static, tile, parts, metamix), which also differ between SwiftShader and the RTX. |
| Speed (RTX) | First program: about 0.9–1.3 s to translate and compile (glslang, SPIRV-Cross and FXC together; the run-time compile pool and disk cache in 1C exist for this). After that, one 160×90 pass with upload and readback: about 4 ms; a full request round trip over the pipe with base64 pixels: about 7 ms. |
| Speed (WARP) | 9 ms per pass, 14 ms round trip. |

Conventions that keep pixels identical to WebGL, now built into the translator: vertex shaders flip `gl_Position.y`, so memory row 0 of a render target is `uv.y == 0`, the row WebGL's `readPixels` returns first; `gl_FragCoord` is left alone, which then also matches; textures are uploaded row 0 first. The WebGL goldens are read from the opaque output canvas, which stores alpha as 1, so the native comparison does the same until the native output stage exists.

## Done: Spout output

The engine sends frames to Spout as textures on its own Direct3D 11 device (`src/output/spout_sender.cpp`, the SpoutDX sources vendored in `native/video`). Diligent's native device goes straight to `spoutDX::OpenDirectX11`; a flip pass turns the WebGL row order into the top-row-first order receivers expect.

| Measure | Result |
| --- | --- |
| Correctness | `tests/engine-spout.test.mjs`: the existing Spout receiver in `prism_video.node` gets the rendered frame back with no channel off by more than 1. A receiver's first frame after it connects is empty (its setup frame); every frame after that matches. |
| Cost | Flip plus `SendTexture`: median 0.27 ms per 64×32 frame on the RTX. No CPU copy. |

## Done: an Electron monitor through `sharedTexture`

The engine keeps a ring of three D3D11 textures created with shared NT handles and no keyed mutex (`src/output/shared_monitor.cpp`). For each frame it flips, copies into a free slot, flushes, and duplicates the slot's handle into Electron main (`--parent`). Main imports it with `sharedTexture.importSharedTexture` and sends it to the window with `sendSharedTexture`; the window gets a `VideoFrame`. `allReferencesReleased` sends `monitor.release`, so the engine never rewrites a slot the UI still holds.

| Measure | Result |
| --- | --- |
| Correctness | `tests/engine-monitor.test.mjs`: 30 frames through all three slots, each read back from the `VideoFrame` in the window's preload, identical to the engine's own readback (within 1). Every import was released. |
| Engine side | Copy into the shared slot and duplicate the handle: median 0.17 ms. |
| Electron side | Import in main, send to the window, `VideoFrame.copyTo` in the renderer: about 2 ms per frame in total. (The engine request itself took 29 ms inside this Electron fixture against 7 ms from plain Node; not explained yet, and to be profiled before 1G.) Drawing the `VideoFrame` to a canvas instead of reading it back should cost less; that is measured in 1G with real monitors. |

Open point: main closes nothing after `importSharedTexture`. Whether Electron takes ownership of the duplicated NT handle or main must close it is not documented; the spike leaks one handle per frame on the main side until that is checked (a handle-count test belongs in 1G).

## Findings about Diligent

- **ATL.** The Direct3D 11 backend uses ATL's `CComPtr` and `CComQIPtr`. Visual Studio Build Tools often lack the ATL component; `engine/cmake/atl-shim` replaces those two classes when `<atlbase.h>` is missing. GitHub's Windows runners have ATL.
- **Path length.** Diligent's object paths exceed `MAX_PATH` under deep build folders. Keep the build folder short; CI builds in the runner temp folder.
- **Adapter selection.** Diligent chooses hardware adapters by id and falls back to WARP on its own when there is no GPU. To force WARP the engine creates the D3D11 device itself and attaches Diligent to it (`AttachToD3D11Device`). The same entry point is what Spout interop and shared textures will need, since they work on the native device.
- **Logging.** Diligent writes to stdout by default; the engine routes its messages to stderr so the `listening` line stays the first output.
- **Combined samplers.** SPIRV-Cross names the sampler of `sampler2D t` `_t_sampler`; Diligent expects `t_sampler`. The translator renames it.

None of these block Diligent. So far it costs about 40 lines of workaround in total.

## Still to do in the spike

1. One multi-pass ISF shader (needs the ISF pass runner, part of 1C; the translator already handles single passes).
2. One HAP clip (needs the HAP/DXV decoder port, part of 1D).

The ISF and HAP steps need the ISF runtime and the HAP decoder, which are milestone 1C and 1D work. Every step that is about the GPU layer itself (shader translation, parity, interop with Spout and Electron on the native device) is done and measured, and none of it argues against Diligent: the plan stays on Diligent.
