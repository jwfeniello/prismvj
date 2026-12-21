# reference

The JavaScript PrismVJ was first written in. Until version 0.2.0 it ran as an
Electron app; the C++ engine (`engine/`) and the Qt app (`ui/`) replaced it
(docs/cpp-port-plan.md). Nothing here ships or runs in the app.

It stays for two jobs:

- **Test oracle.** The logic suites run against these modules by default and
  against the C++ ports with `PRISM_IMPL=native` (`tests/impl.mjs`);
  `tests/spec-parity.test.mjs` and `tests/prolink-parity.test.mjs` compare the
  two on generated inputs; the pixel suites (`*.webgl.test.mjs`) render with
  the WebGL engine here in Chrome, or through the native engine with
  `PRISM_TEST_ENGINE=native`.
- **Effect catalog.** `scripts/export-catalog.mjs` writes
  `engine/catalog/fx-catalog.json` from the effect, source, blend and shader
  definitions in `fx/`, `blends.js`, `compositor-shaders.js` and
  `gpu-video/gl.js`; `tests/catalog-export.test.mjs` checks the two agree.

`node/` holds the Node-side services of the old main process that the C++
was ported from: DMX networking, Pro DJ Link, OSC, the HAP converter queue,
the media converter (its ffmpeg lookup is used by the tests), image sequences
and the ISF folder scan.
