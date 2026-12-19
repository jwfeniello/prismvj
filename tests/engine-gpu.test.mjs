// The native engine's GPU layer (engine/src/gpu): the catalog blend shader run
// through glslang, SPIRV-Cross and Diligent (Direct3D 11), checked against the
// blend formulas on synthetic inputs. Runs when the engine is built with a GPU
// (hardware or WARP); the full catalog comparison against the WebGL engine is
// scripts/golden-images.mjs render --engine native.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFile } from 'node:fs/promises';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const catalog = JSON.parse(await readFile(new URL('../engine/catalog/fx-catalog.json', import.meta.url), 'utf8'));

const W = 8, H = 4;
// Premultiplied RGBA8 rows, row 0 first (uv.y == 0), like LiveEngine.readPixels.
const image = pixel => { const data = Buffer.alloc(W * H * 4); for (let i = 0; i < W * H; i++) data.set(pixel(i % W, Math.floor(i / W)), i * 4); return data; };
const texture = data => ({ width: W, height: H, pixels: data.toString('base64') });
// Columns differ so a mirrored or flipped upload would show.
const base = image((x, y) => [x * 30, 255 - y * 60, 40, 255]);
const top = image((x, y) => [200 - x * 20, y * 50, 100 + x * 10, 255]);

async function start(t) {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') { t.skip('engine built without a GPU device'); return null; }
  return { host, hello };
}

async function blend(host, mode, opacity, transition = false) {
  const index = catalog.blends.modes.find(item => item.id === mode).index;
  const result = await host.request('test.renderComponent', {
    component: 'shader', width: W, height: H, vertex: catalog.vertexShader, fragment: catalog.blends.fragment,
    uniforms: { uBlend: index, uOpacity: opacity, uTime: 0, uResolution: [W, H], uTransition: transition },
    textures: { uBase: texture(base), uTop: texture(top) }, filter: 'nearest',
  });
  assert.equal(result.width, W);
  return Buffer.from(result.pixels, 'base64');
}

function expectClose(actual, expected, label) {
  for (let i = 0; i < expected.length; i++) {
    assert.ok(Math.abs(actual[i] - expected[i]) <= 1, `${label}: byte ${i} (pixel ${i >> 2}) is ${actual[i]}, expected ${expected[i]}`);
  }
}

const formula = (fn) => image((x, y) => {
  const at = (data) => [...data.subarray((y * W + x) * 4, (y * W + x) * 4 + 4)].map(v => v / 255);
  return fn(at(base), at(top)).map(v => Math.round(Math.min(1, Math.max(0, v)) * 255));
});

test('the engine reports a Direct3D 11 device', { skip: !binary && 'native engine not built', timeout: 30000 }, async t => {
  const started = await start(t);
  if (!started) return;
  assert.equal(started.hello.backend, 'd3d11');
  assert.ok(started.hello.adapter.length > 0);
});

test('catalog blends match their formulas, rows and columns in WebGL order', { skip: !binary && 'native engine not built', timeout: 60000 }, async t => {
  const started = await start(t);
  if (!started) return;
  const { host } = started;
  expectClose(await blend(host, 'normal', 0), base, 'opacity 0 is the base');
  expectClose(await blend(host, 'normal', 1), top, 'alpha at full opacity over an opaque base is the top');
  expectClose(await blend(host, 'normal', 0.5), formula((b, t) => b.map((v, i) => t[i] * 0.5 + v * (1 - t[3] * 0.5))), 'alpha at 0.5');
  // Add and difference are midpoint modes: the pure blend shows at 0.5 and the top at 1.
  expectClose(await blend(host, 'add', 1), top, 'add at full opacity is the incoming layer');
  expectClose(await blend(host, 'add', 0.5), formula((b, t) => [Math.min(b[0] + t[0], 1), Math.min(b[1] + t[1], 1), Math.min(b[2] + t[2], 1), 1]), 'add');
  expectClose(await blend(host, 'multiply', 1), formula((b, t) => [b[0] * t[0], b[1] * t[1], b[2] * t[2], 1]), 'multiply');
  expectClose(await blend(host, 'difference', 0.5), formula((b, t) => [Math.abs(b[0] - t[0]), Math.abs(b[1] - t[1]), Math.abs(b[2] - t[2]), 1]), 'difference');
  expectClose(await blend(host, 'normal', 0.25, true), formula((b, t) => b.map((v, i) => v * 0.75 + t[i] * 0.25)), 'transition mix');
});

test('shader errors come back as failed replies and the engine keeps working', { skip: !binary && 'native engine not built', timeout: 30000 }, async t => {
  const started = await start(t);
  if (!started) return;
  const { host } = started;
  await assert.rejects(host.request('test.renderComponent', { component: 'shader', width: 4, height: 4, fragment: '#version 300 es\nvoid main() { nope(); }' }), /GLSL compile failed/);
  await assert.rejects(host.request('test.renderComponent', { component: 'shader', width: 0, height: 4, fragment: '' }), /integer from 1 to 8192/);
  await assert.rejects(host.request('test.renderComponent', { component: 'screen', width: 4, height: 4 }), /not implemented/);
  await assert.rejects(host.request('test.renderComponent', {
    component: 'shader', width: W, height: H, fragment: catalog.blends.fragment, textures: { uBase: { width: W, height: H, pixels: 'AAAA' } },
  }), /width \* height \* 4/);
  // Loose uniforms of every scalar and vector type land where the shader reads them.
  const fragment = `#version 300 es
precision highp float;
in vec2 uv; out vec4 frag;
uniform float uA; uniform vec2 uB; uniform int uC; uniform bool uD; uniform vec3 uE;
void main() { frag = vec4(uA, uB.y, float(uC) / 255.0, uD ? uE.z : 0.0); }`;
  const result = await host.request('test.renderComponent', { component: 'shader', width: 2, height: 2, fragment, uniforms: { uA: 0.6, uB: [0, 0.25], uC: 51, uD: true, uE: [0, 0, 1] } });
  assert.deepEqual([...Buffer.from(result.pixels, 'base64').subarray(0, 4)], [153, 64, 51, 255]);
});

test('pixels can travel through the CPU frame ring, and test.readPixels reads rectangles', { skip: !binary && 'native engine not built', timeout: 30000 }, async t => {
  const started = await start(t);
  if (!started) return;
  const { host } = started;
  if (EngineHost.now() === null) { t.skip('engine client addon not built for this platform'); return; }
  await assert.rejects(host.request('test.readPixels', {}), /Nothing has been rendered/);
  const inline = await host.request('test.renderComponent', { component: 'shader', width: W, height: H, fragment: catalog.blends.fragment,
    uniforms: { uBlend: 0, uOpacity: 0 }, textures: { uBase: texture(base), uTop: texture(top) }, filter: 'nearest' });
  const ringed = await host.request('test.renderComponent', { component: 'shader', width: W, height: H, fragment: catalog.blends.fragment,
    uniforms: { uBlend: 0, uOpacity: 0 }, textures: { uBase: texture(base), uTop: texture(top) }, filter: 'nearest', ring: true });
  assert.equal(ringed.pixels, undefined);
  const frame = host.readFrame();
  assert.equal(frame.frame, ringed.ring.frame);
  assert.equal(frame.slot, ringed.ring.slot);
  assert.deepEqual([frame.width, frame.height], [W, H]);
  assert.ok(frame.pixels.equals(Buffer.from(inline.pixels, 'base64')), 'ring pixels equal the inline reply');
  // A rectangle, rows from y upward, like LiveEngine.readPixels.
  const rect = await host.request('test.readPixels', { x: 2, y: 1, width: 3, height: 2, ring: true });
  const part = host.readFrame();
  assert.equal(part.frame, rect.ring.frame);
  for (let row = 0; row < 2; row++) {
    for (let column = 0; column < 3; column++) {
      const at = ((1 + row) * W + 2 + column) * 4;
      assert.deepEqual([...part.pixels.subarray((row * 3 + column) * 4, (row * 3 + column) * 4 + 4)], [...base.subarray(at, at + 4)]);
    }
  }
  await assert.rejects(host.request('test.readPixels', { x: W, width: 1, height: 1 }), /outside the frame/);
});

test('compiled shaders are cached on disk and reused by the next engine', { skip: !binary && 'native engine not built', timeout: 60000 }, async t => {
  const { mkdtemp, readdir, writeFile, rm } = await import('node:fs/promises');
  const os = await import('node:os');
  const path = await import('node:path');
  const cache = await mkdtemp(path.join(os.tmpdir(), 'prism-shader-cache-'));
  t.after(() => rm(cache, { recursive: true, force: true }));
  const fragment = `#version 300 es
precision highp float;
in vec2 uv; out vec4 frag;
uniform float uA; uniform sampler2D uImage;
void main() { frag = vec4(texture(uImage, uv).rg, uA, 1.0); }`;
  const draw = async () => {
    const host = new EngineHost({ binary, testMode: true, shaderCache: cache });
    try {
      const hello = await host.start();
      if (hello.backend === 'none') return null;
      return (await host.request('test.renderComponent', { component: 'shader', width: W, height: H, fragment, uniforms: { uA: 0.6 }, textures: { uImage: texture(base) }, filter: 'nearest' })).pixels;
    } finally { await host.stop(); }
  };
  const first = await draw();
  if (first === null) { t.skip('no GPU device'); return; }
  const entries = (await readdir(cache)).filter(name => name.endsWith('.json'));
  // One entry per distinct stage: this program's fragment shader plus the
  // shared vertex shader and the engine's own helper passes.
  assert.ok(entries.length >= 2, `${entries.length} entries`);
  assert.equal(await draw(), first, 'a cached program draws the same pixels');
  assert.deepEqual((await readdir(cache)).filter(name => name.endsWith('.json')).sort(), entries.sort(), 'a warm start compiles nothing new');
  // A damaged entry is a miss and gets rewritten.
  await writeFile(path.join(cache, entries[0]), '{ not json');
  assert.equal(await draw(), first);
});
