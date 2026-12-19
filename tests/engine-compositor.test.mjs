// The native compositor (engine/src/core/compositor.cpp, milestone 1B) driven
// through project.load and test.render. Pixel parity with the WebGL engine is
// checked by scripts/golden-images.mjs (composition/* cases); this test holds
// the relationships between cases that must hold on any GPU.
import test from 'node:test';
import { readPNG } from '../scripts/png.mjs';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { mkdtemp } from 'node:fs/promises';
import { readFileSync, rmSync } from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { compositionCases, withImages } from '../scripts/composition-cases.mjs';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const W = 64, H = 36;
const imageFolder = await mkdtemp(path.join(os.tmpdir(), 'prism-compositor-images-'));
process.on('exit', () => rmSync(imageFolder, { recursive: true, force: true }));
const cases = new Map((await withImages(compositionCases(W, H), imageFolder)).map(item => [item.id, item]));

async function start(t) {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') { t.skip('engine built without a GPU device'); return null; }
  return host;
}

async function render(host, id, { transparent = false, mutate } = {}) {
  const item = structuredClone(cases.get(id));
  mutate?.(item);
  await host.request('project.load', { project: item.project });
  const rendered = await host.request('test.render', { now: 1.25, voices: item.voices });
  const read = await host.request('test.readPixels', { transparent });
  return { pixels: Buffer.from(read.pixels, 'base64'), errors: rendered.errors };
}

const mean = pixels => { let total = 0; for (let i = 0; i < pixels.length; i++) if (i % 4 !== 3) total += pixels[i]; return total / (pixels.length * 0.75); };

test('compositor cases render without unimplemented features and keep their relationships', { skip: !binary && 'native engine not built', timeout: 60000 }, async t => {
  const host = await start(t);
  if (!host) return;
  await assert.rejects(host.request('test.render', { now: 0, voices: [] }).then(() => host.request('test.readPixels', {})), /Nothing has been rendered/);
  const results = {};
  for (const id of cases.keys()) {
    results[id] = await render(host, id);
    assert.deepEqual(results[id].errors, [], `${id} reported ${results[id].errors}`);
    assert.equal(results[id].pixels.length, W * H * 4);
    for (let i = 3; i < results[id].pixels.length; i += 4) assert.equal(results[id].pixels[i], 255, `${id}: the output is opaque`);
  }
  assert.equal(mean(results.blackout.pixels), 0, 'blackout is black');
  assert.ok(results['solo-layer'].pixels.equals(results['transparent-source'].pixels), 'a soloed layer shows alone');
  assert.ok(results['solo-group'].pixels.equals(results['single-source'].pixels), 'a soloed group shows alone');
  assert.ok(!results['bypass-layer'].pixels.equals(results['layer-normal'].pixels), 'bypass removes the layer');
  const half = mean(results['master-opacity'].pixels) / mean(results['layer-normal'].pixels);
  assert.ok(Math.abs(half - 0.5) < 0.01, `master opacity 0.5 halves the output (${half.toFixed(3)})`);
  // The same frame twice is the same picture.
  assert.ok((await render(host, 'group')).pixels.equals(results.group.pixels));
  // Before master opacity, the composition keeps its alpha.
  const transparent = await render(host, 'transparent-source', { transparent: true });
  assert.ok([...transparent.pixels].some((value, index) => index % 4 === 3 && value === 0), 'the grid background stays transparent');
});

test('the generator clock advances with rate and direction between frames', { skip: !binary && 'native engine not built', timeout: 30000 }, async t => {
  const host = await start(t);
  if (!host) return;
  const item = cases.get('generator-clock');
  await host.request('project.load', { project: item.project });
  const frame = async now => { await host.request('test.render', { now, voices: item.voices }); return Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64'); };
  const first = await frame(10);
  const later = await frame(10.5);
  assert.ok(!first.equals(later), 'the rings move');
  // A voice with no rate uses its own time: identical frames.
  await host.request('project.load', { project: cases.get('single-source').project });
  const fixed = async now => { await host.request('test.render', { now, voices: cases.get('single-source').voices }); return Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64'); };
  assert.ok((await fixed(10)).equals(await fixed(11)));
});

test('features the compositor does not have yet (unknown media kinds, unreadable media) are reported once, not silently dropped', { skip: !binary && 'native engine not built', timeout: 30000 }, async t => {
  const host = await start(t);
  if (!host) return;
  const { errors } = await render(host, 'layer-normal', { mutate: item => {
    item.project.layers[1].x = 40;
    item.project.layers[0].clips['deck-1'][0] = { ...item.project.layers[0].clips['deck-1'][0], kind: 'hologram', url: 'file:///x.holo' };
  } });
  assert.deepEqual(errors.sort(), ['unimplemented:media']);
  // A video with only a session URL has no file for the engine to read.
  const { errors: unbacked } = await render(host, 'layer-normal', { mutate: item => {
    item.project.layers[0].clips['deck-1'][0] = { ...item.project.layers[0].clips['deck-1'][0], kind: 'video', url: 'blob:video' };
  } });
  assert.deepEqual(unbacked, ['media:no-path']);
  assert.deepEqual((await render(host, 'layer-normal', { mutate: item => { item.project.layers[1].effects = [{ id: 'e2', type: 'blur', enabled: true }]; } })).errors, [], 'each kind is reported once per engine');
  // A mask that only has a session URL (no file path) cannot be read by the engine.
  const { errors: masked } = await render(host, 'layer-normal', { mutate: item => { item.project.layers[1].mask = { id: 'm1', enabled: true, url: 'blob:mask' }; } });
  assert.deepEqual(masked, ['media:no-path:mask:layer']);
  const { errors: missing } = await render(host, 'layer-normal', { mutate: item => { item.project.layers[1].mask = { id: 'm9', path: path.join(imageFolder, 'missing.png') }; } });
  assert.equal(missing.length, 1);
  assert.match(missing[0], /^media:.*missing\.png: Cannot open or decode/);
  await assert.rejects(host.request('project.load', { project: { layers: 'none' } }), /no layers array/);
});

test('transport.frame params override project values for that frame only', { skip: !binary && 'native engine not built', timeout: 30000 }, async t => {
  const host = await start(t);
  if (!host) return;
  const frame = async (id, params) => {
    const item = cases.get(id);
    await host.request('project.load', { project: item.project });
    const rendered = await host.request('test.render', { now: 1.25, voices: item.voices, params });
    return { pixels: Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64'), errors: rendered.errors };
  };
  const expected = (await frame('layer-opacity')).pixels;
  const animated = await frame('layer-normal', { 'layers/l2/opacity': 0.45 });
  assert.deepEqual(animated.errors, []);
  assert.ok(animated.pixels.equals(expected), 'an animated layer opacity equals the stored value');
  // Without params the next frame shows the loaded project again.
  await host.request('test.render', { now: 1.25, voices: cases.get('layer-normal').voices });
  assert.ok(!Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64').equals(expected));
  // An effect parameter (hue-rotate's hue), addressed by ids.
  const base = cases.get('clip-effect-chain');
  const shifted = await frame('clip-effect-chain', { 'layers/l1/clips/deck-1/bars/effects/e1/params/hue': 0.8 });
  assert.ok(!shifted.pixels.equals((await frame('clip-effect-chain')).pixels), 'the hue changes the picture');
  const stored = structuredClone(base.project);
  stored.layers[0].clips['deck-1'][0].effects[0].params.hue = 0.8;
  await host.request('project.load', { project: stored });
  await host.request('test.render', { now: 1.25, voices: base.voices });
  assert.ok(Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64').equals(shifted.pixels));
  assert.deepEqual((await frame('layer-normal', { 'layers/nope/opacity': 1 })).errors, ['param-path:layers/nope/opacity']);
});

test('a lost device is rebuilt on restore and the project draws the same frame again', { skip: !binary && 'native engine not built', timeout: 30000 }, async t => {
  const host = await start(t);
  if (!host) return;
  const item = cases.get('group');
  await host.request('project.load', { project: item.project });
  await host.request('test.render', { now: 1.25, voices: item.voices });
  const before = (await host.request('test.readPixels', {})).pixels;
  await host.request('test.deviceLoss', {});
  const during = await host.request('test.render', { now: 1.5, voices: item.voices });
  assert.equal(during.contextLost, true);
  assert.deepEqual(during.errors, ['device-lost'], 'the loss is reported once');
  await assert.rejects(host.request('test.readPixels', {}), /lost/);
  await assert.rejects(host.request('project.load', { project: item.project }), /lost/);
  await host.request('test.deviceRestore', {});
  const after = await host.request('test.render', { now: 1.25, voices: item.voices });
  assert.equal(after.contextLost, false);
  assert.deepEqual(after.errors, []);
  assert.equal((await host.request('test.readPixels', {})).pixels, before, 'the project survives the restore');
  assert.deepEqual(await host.request('test.gpuError', {}), { error: 0 });
});

test('a project resize reallocates the targets and matches a project stored at that size', { skip: !binary && 'native engine not built', timeout: 30000 }, async t => {
  const host = await start(t);
  if (!host) return;
  const item = cases.get('layer-transform');
  await host.request('project.load', { project: item.project });
  await host.request('test.render', { now: 1.25, voices: item.voices });
  assert.equal((await host.request('test.readPixels', {})).width, W);
  // Resized for one frame through animated values, then stored at that size.
  await host.request('test.render', { now: 1.25, voices: item.voices, params: { width: 40, height: 30 } });
  const resized = await host.request('test.readPixels', {});
  assert.deepEqual([resized.width, resized.height], [40, 30]);
  await host.request('project.load', { project: { ...item.project, width: 40, height: 30 } });
  await host.request('test.render', { now: 1.25, voices: item.voices });
  assert.equal((await host.request('test.readPixels', {})).pixels, resized.pixels);
});

test('with background compiling a frame never waits: sources appear and effects apply once their programs are ready', { skip: !binary && 'native engine not built', timeout: 60000 }, async t => {
  const { mkdtemp: makeTemp } = await import('node:fs/promises');
  const item = cases.get('clip-effect-chain');
  const sync = await start(t);
  if (!sync) return;
  await sync.request('project.load', { project: item.project });
  await sync.request('test.render', { now: 1.25, voices: item.voices });
  const expected = (await sync.request('test.readPixels', {})).pixels;
  // A fresh cache, so every program really compiles.
  const cache = await makeTemp(path.join(os.tmpdir(), 'prism-async-cache-'));
  t.after(() => rmSync(cache, { recursive: true, force: true }));
  const host = new EngineHost({ binary, testMode: true, shaderCache: cache, extraArgs: ['--async-compile'] });
  await host.start();
  t.after(() => host.stop());
  await host.request('project.load', { project: item.project });
  const started = performance.now();
  const first = await host.request('test.render', { now: 1.25, voices: item.voices });
  const firstMs = performance.now() - started;
  assert.deepEqual(first.errors, []);
  const blank = Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64');
  assert.ok(blank.every((value, index) => index % 4 === 3 || value === 0), 'the source draws nothing until its program is ready');
  assert.deepEqual(await host.request('test.flushPrograms', {}), { flushed: true });
  // The source is ready now; its effects were only queued by this frame.
  await host.request('test.render', { now: 1.25, voices: item.voices });
  await host.request('test.flushPrograms', {});
  await host.request('test.render', { now: 1.25, voices: item.voices });
  assert.equal((await host.request('test.readPixels', {})).pixels, expected, 'once compiled, the frame matches a synchronous engine');
  t.diagnostic(`first frame with nothing compiled: ${firstMs.toFixed(1)} ms`);
});

// A PNG reader for 8-bit RGBA files (any filter), enough to check snapshots.

test('snapshot writes the finished frame as a PNG, opaque or un-premultiplied', { skip: !binary && 'native engine not built', timeout: 30000 }, async t => {
  const host = await start(t);
  if (!host) return;
  const folder = await mkdtemp(path.join(os.tmpdir(), 'prism-snapshot-'));
  t.after(() => rmSync(folder, { recursive: true, force: true }));
  await assert.rejects(host.request('snapshot', { path: path.join(folder, 'early.png') }), /Wait for a rendered frame/);
  const { pixels } = await render(host, 'transparent-source');
  const file = path.join(folder, 'nested', 'output.png');
  assert.deepEqual(await host.request('snapshot', { path: file }), { path: file, width: W, height: H });
  const opaque = readPNG(file);
  assert.equal(opaque.width, W); assert.equal(opaque.height, H);
  // readPixels rows are bottom-up; the PNG is top-down.
  for (let y = 0; y < H; y++) assert.ok(opaque.pixels.subarray(y * W * 4, (y + 1) * W * 4).equals(pixels.subarray((H - 1 - y) * W * 4, (H - y) * W * 4)), `row ${y}`);
  const finished = Buffer.from((await host.request('test.readPixels', { transparent: true })).pixels, 'base64');
  await host.request('snapshot', { path: path.join(folder, 'alpha.png'), transparent: true });
  const alpha = readPNG(path.join(folder, 'alpha.png'));
  let checked = 0;
  for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
    const source = ((H - 1 - y) * W + x) * 4, target = (y * W + x) * 4, a = finished[source + 3];
    assert.equal(alpha.pixels[target + 3], a);
    if (a > 0) for (let c = 0; c < 3; c++) { assert.equal(alpha.pixels[target + c], Math.min(255, Math.round(finished[source + c] * 255 / a))); checked++; }
  }
  assert.ok(checked > 0 && alpha.pixels.some((value, i) => i % 4 === 3 && value === 0), 'both transparent and coloured pixels');
  await assert.rejects(host.request('snapshot', { path: 'relative.png' }), /absolute \.png path/);
  await assert.rejects(host.request('snapshot', { path: path.join(folder, 'x.jpg') }), /absolute \.png path/);
  await assert.rejects(host.request('snapshot', { path: file, kind: 'clip' }), /clipId/);
});
