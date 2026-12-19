// Runs the test suites that have a native-engine backend against the C++ engine
// (PRISM_TEST_ENGINE=native; docs/cpp-port-plan.md, section 5). Needs the
// engine built (PRISM_ENGINE_PATH or engine/build). Like the browser runs, which
// pin SwiftShader, the suites render on a software rasterizer (WARP) by default:
// hash-noise shaders (sin of large arguments) differ between GPUs. Set
// PRISM_ENGINE_ADAPTER=hardware to run them on the GPU.
import { spawnSync } from 'node:child_process';
import { createRequire } from 'node:module';
import os from 'node:os';
import path from 'node:path';

// 1B (compositing) and 1C (effects, sources, ISF). The compositing suites still
// run their page in Chrome; tests/native-engine-shim.js stands in for LiveEngine there.
const SUITES = ['tests/engine.webgl.test.mjs', 'tests/blends.webgl.test.mjs', 'tests/engine-features.webgl.test.mjs',
  'tests/isf.webgl.test.mjs', 'tests/fx-effects.webgl.test.mjs', 'tests/fx-sources.webgl.test.mjs',
  // 1D: HAP and DXV (needs ffmpeg on PATH for its fixtures, as in npm test).
  'tests/gpu-video.webgl.test.mjs',
  // 1F: Advanced Output screens through the native mapper.
  'tests/output-mapper.webgl.test.mjs'];

const { resolveEngineBinary } = createRequire(import.meta.url)('../electron/engine-host.cjs');
if (!resolveEngineBinary({ resourcesPath: null })) {
  console.error('The native engine is not built: set PRISM_ENGINE_PATH or build engine/ into engine/build.');
  process.exit(1);
}
// Compiled shaders persist between runs (a cold run compiles every catalog
// pass, about two minutes; a warm one a fraction of a second).
const shaderCache = process.env.PRISM_ENGINE_SHADER_CACHE || path.join(os.tmpdir(), 'prismvj-shader-cache');
const result = spawnSync(process.execPath, ['--test', ...SUITES], { stdio: 'inherit', env: { ...process.env, PRISM_TEST_ENGINE: 'native', PRISM_ENGINE_SHADER_CACHE: shaderCache, PRISM_ENGINE_ADAPTER: process.env.PRISM_ENGINE_ADAPTER || 'software' } });
process.exit(result.status ?? 1);
