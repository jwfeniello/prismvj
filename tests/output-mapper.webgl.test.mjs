import test, { before, after } from 'node:test';
import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import { sourceFile } from './src-server.mjs';
import { readFile } from 'node:fs/promises';
import { existsSync } from 'node:fs';
import { chromium } from '@playwright/test';
import { NATIVE, nativeBinary, startNativeBridge } from './native-bridge.mjs';

let browser;
let server;
let baseURL;
const chrome = process.env.CHROME_PATH || 'C:/Program Files/Google/Chrome/Application/chrome.exe';
const browserAvailable = existsSync(chrome);
// PRISM_TEST_ENGINE=native: /output/mapper.js is tests/native-mapper-shim.js,
// which renders through the engine's mapper (test.renderScreen).
const NOT_NATIVE = {
  'context loss is survived and rendering recovers after restore': 'WebGL context loss; the engine path is covered by engine-compositor.test.mjs',
};
const available = title => ({ skip: !browserAvailable || (NATIVE && (!nativeBinary() ? 'native engine not built' : NOT_NATIVE[title])) });
let bridge = null;
const FILES = ['output-model.js', 'geometry.js', 'mapper.js'];

before(async () => {
  if (!browserAvailable) return;
  const files = new Map();
  for (const name of FILES) {
    const url = new URL(`../reference/output/${name}`, import.meta.url);
    if (existsSync(url)) files.set(`/output/${name}`, await readFile(url));
  }
  if (NATIVE) {
    files.set('/output/mapper.js', await readFile(new URL('./native-mapper-shim.js', import.meta.url)));
    bridge = await startNativeBridge();
  }
  server = createServer(async (request, response) => {
    if (bridge && await bridge.handle(request, response)) return;
    const source = sourceFile(request.url);
    if (source && !files.has(request.url)) { response.setHeader('Content-Type', source.type); response.end(source.body); return; }
    const file = files.get(request.url);
    response.setHeader('Content-Type', request.url.endsWith('.js') ? 'text/javascript' : request.url.endsWith('.css') ? 'text/css' : 'text/html');
    response.end(file || '<!doctype html><body style="margin:0;background:#000"><canvas id="out" width="160" height="90"></canvas></body>');
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  baseURL = `http://127.0.0.1:${server.address().port}`;
  browser = await chromium.launch({ executablePath: chrome, headless: true, args: ['--enable-webgl', '--use-angle=swiftshader', '--enable-unsafe-swiftshader'] });
});
after(async () => {
  await browser?.close();
  if (server) await new Promise(resolve => server.close(resolve));
  await bridge?.stop();
});

async function setup() {
  const page = await browser.newPage();
  page.on('pageerror', error => console.error('page error:', error.message));
  await page.goto(baseURL);
  await page.evaluate(async () => {
    const model = await import('/output/output-model.js');
    const geometry = await import('/output/geometry.js');
    const { OutputMapper } = await import('/output/mapper.js');
    Object.assign(window, model, geometry);
    window.errors = [];
    const make = paint => { const c = document.createElement('canvas'); c.width = 160; c.height = 90; paint(c.getContext('2d')); return c; };
    // Gradient: red follows x, green follows y; unique colour per pixel column/row.
    window.src = make(ctx => {
      const image = ctx.createImageData(160, 90);
      for (let y = 0; y < 90; y++) for (let x = 0; x < 160; x++) image.data.set([Math.round(x * 255 / 159), Math.round(y * 255 / 89), 128, 255], (y * 160 + x) * 4);
      ctx.putImageData(image, 0, 0);
    });
    window.srcData = src.getContext('2d').getImageData(0, 0, 160, 90).data;
    window.srcPixel = (x, y) => [...srcData.slice((y * 160 + x) * 4, (y * 160 + x) * 4 + 4)];
    window.white = make(ctx => { ctx.fillStyle = '#fff'; ctx.fillRect(0, 0, 160, 90); });
    window.mapper = new OutputMapper(document.querySelector('#out'), { onError: error => errors.push(error) });
    mapper.setSource('composition', src);
    mapper.setSource('layer:white', white);
    window.ctx = { compositionWidth: 160, compositionHeight: 90 };
    window.screenWith = (slices, extra = {}) => createScreen({ slices, ...extra }, ctx);
    window.renderAndRead = (screen, options = {}) => {
      const result = mapper.render(screen, { time: 0, ...options });
      const gl = mapper.gl, data = new Uint8Array(160 * 90 * 4);
      gl.readPixels(0, 0, 160, 90, gl.RGBA, gl.UNSIGNED_BYTE, data);
      // Flip to top-down rows.
      const out = new Uint8Array(data.length);
      for (let y = 0; y < 90; y++) out.set(data.subarray((89 - y) * 640, (90 - y) * 640), y * 640);
      window.last = out;
      return result;
    };
    window.at = (x, y) => [...last.slice((y * 160 + x) * 4, (y * 160 + x) * 4 + 4)];
  });
  return page;
}

const near = (actual, expected, tolerance, label = '') => {
  for (let i = 0; i < 3; i++) assert.ok(Math.abs(actual[i] - expected[i]) <= tolerance, `${label} expected ${expected} got ${actual}`);
};

test('default screen reproduces the composition pixels exactly', available("default screen reproduces the composition pixels exactly"), async () => {
  const page = await setup();
  const result = await page.evaluate(() => {
    const config = createOutputConfig(ctx);
    const { drawn } = renderAndRead(config.screens[0]);
    let maxDiff = 0;
    for (let i = 0; i < last.length; i++) if (i % 4 !== 3) maxDiff = Math.max(maxDiff, Math.abs(last[i] - srcData[i]));
    return { drawn, maxDiff, errors };
  });
  assert.equal(result.drawn, 1);
  assert.equal(result.maxDiff, 0);
  assert.deepEqual(result.errors, []);
  await page.close();
});

test('cropping the left half maps it to the full output and flipH mirrors it', available("cropping the left half maps it to the full output and flipH mirrors it"), async () => {
  const page = await setup();
  const result = await page.evaluate(() => {
    const crop = screenWith([{ input: { rect: { x: 0, y: 0, width: 80, height: 90 } }, output: { corners: rectCorners({ x: 0, y: 0, width: 160, height: 90 }) } }]);
    renderAndRead(crop);
    const cropped = [at(0, 10), at(80, 45), at(159, 80)];
    const flipped = screenWith([{ input: { flipH: true } }]);
    renderAndRead(flipped);
    const mirror = [at(10, 45), at(150, 20)];
    const flippedV = screenWith([{ input: { flipV: true } }]);
    renderAndRead(flippedV);
    return { cropped, mirror, flipV: at(30, 5), expected: [srcPixel(0, 10), srcPixel(40, 45), srcPixel(79, 80), srcPixel(149, 45), srcPixel(9, 20), srcPixel(30, 84)] };
  });
  near(result.cropped[0], result.expected[0], 2, 'left edge');
  near(result.cropped[1], result.expected[1], 2, 'centre maps to x=40');
  near(result.cropped[2], result.expected[2], 2, 'right edge maps to x=79');
  near(result.mirror[0], result.expected[3], 0, 'flipH');
  near(result.mirror[1], result.expected[4], 0, 'flipH');
  near(result.flipV, result.expected[5], 0, 'flipV');
  await page.close();
});

test('corner pin moves content with exact perspective', available("corner pin moves content with exact perspective"), async () => {
  const page = await setup();
  const result = await page.evaluate(() => {
    const right = screenWith([{ output: { corners: rectCorners({ x: 80, y: 0, width: 80, height: 90 }) } }]);
    renderAndRead(right);
    const moved = { black: at(40, 45), content: at(120, 45), expect: srcPixel(80, 45) };
    const corners = [{ x: 20, y: 10 }, { x: 150, y: 0 }, { x: 130, y: 85 }, { x: 5, y: 70 }];
    const slice = createSlice({ output: { corners } }, ctx);
    renderAndRead(screenWith([slice]));
    const inv = invertHomography(quadHomography(corners));
    const samples = [[60, 30], [100, 50], [40, 55], [120, 20]].map(([x, y]) => {
      const uv = applyHomography(inv, x + 0.5, y + 0.5);
      const sx = Math.min(159, Math.max(0, Math.floor(uv.x * 160))), sy = Math.min(89, Math.max(0, Math.floor(uv.y * 90)));
      return { got: at(x, y), expect: srcPixel(sx, sy) };
    });
    return { moved, samples, outside: at(2, 2) };
  });
  assert.deepEqual(result.moved.black.slice(0, 3), [0, 0, 0]);
  near(result.moved.content, result.moved.expect, 2, 'shifted content');
  for (const sample of result.samples) near(sample.got, sample.expect, 4, 'perspective sample');
  assert.deepEqual(result.outside.slice(0, 3), [0, 0, 0]);
  await page.close();
});

test('soft edge darkens the blend region monotonically', available("soft edge darkens the blend region monotonically"), async () => {
  const page = await setup();
  const row = await page.evaluate(() => {
    renderAndRead(screenWith([{ input: { source: 'layer:white' }, softEdge: { left: 0.5, power: 2, gamma: 1.8 } }]));
    return Array.from({ length: 160 }, (_, x) => at(x, 45)[0]);
  });
  assert.ok(row[0] < 20, `left edge is dark (${row[0]})`);
  assert.ok(row[100] === 255 && row[159] === 255, 'outside the blend region stays full');
  for (let x = 1; x < 80; x++) assert.ok(row[x] >= row[x - 1], `monotonic at ${x}: ${row[x - 1]} -> ${row[x]}`);
  assert.ok(row[40] > 30 && row[40] < 230, `mid ramp (${row[40]})`);
  await page.close();
});

test('slice input masks and screen output masks hide pixels', available("slice input masks and screen output masks hide pixels"), async () => {
  const page = await setup();
  const result = await page.evaluate(() => {
    const triangle = [{ x: 80, y: 5 }, { x: 150, y: 85 }, { x: 10, y: 85 }];
    renderAndRead(screenWith([{ mask: { enabled: true, points: triangle } }]));
    const masked = { inside: at(80, 60), outside: at(5, 5), outsideRight: at(155, 10), expect: srcPixel(80, 60) };
    renderAndRead(screenWith([{ mask: { enabled: true, invert: true, points: triangle } }]));
    const inverted = { inside: at(80, 60), outside: at(5, 5), expect: srcPixel(5, 5) };
    renderAndRead(screenWith([{}], { masks: [createMask({ rect: { x: 0, y: 0, width: 80, height: 90 } }, ctx)] }));
    const screenMask = { kept: at(40, 45), cut: at(120, 45), expect: srcPixel(40, 45) };
    renderAndRead(screenWith([{}], { masks: [createMask({ rect: { x: 0, y: 0, width: 80, height: 90 }, invert: true }, ctx)] }));
    const hole = { cut: at(40, 45), kept: at(120, 45), expect: srcPixel(120, 45) };
    const poly = createPolygonSlice({ input: { points: triangle } }, ctx);
    renderAndRead(screenWith([poly]));
    const polygon = { inside: at(80, 60), outside: at(5, 5), expect: srcPixel(80, 60) };
    return { masked, inverted, screenMask, hole, polygon };
  });
  near(result.masked.inside, result.masked.expect, 1, 'mask inside');
  assert.deepEqual(result.masked.outside.slice(0, 3), [0, 0, 0]);
  assert.deepEqual(result.masked.outsideRight.slice(0, 3), [0, 0, 0]);
  assert.deepEqual(result.inverted.inside.slice(0, 3), [0, 0, 0]);
  near(result.inverted.outside, result.inverted.expect, 1, 'inverted outside');
  near(result.screenMask.kept, result.screenMask.expect, 1, 'screen mask keeps inside');
  assert.deepEqual(result.screenMask.cut.slice(0, 3), [0, 0, 0]);
  assert.deepEqual(result.hole.cut.slice(0, 3), [0, 0, 0]);
  near(result.hole.kept, result.hole.expect, 1, 'hole keeps outside');
  near(result.polygon.inside, result.polygon.expect, 1, 'polygon inside');
  assert.deepEqual(result.polygon.outside.slice(0, 3), [0, 0, 0]);
  await page.close();
});

test('disabled, bypassed and non-solo slices are not drawn; colour correction applies', available("disabled, bypassed and non-solo slices are not drawn; colour correction applies"), async () => {
  const page = await setup();
  const result = await page.evaluate(() => {
    const blank = screen => { const r = renderAndRead(screen); return { drawn: r.drawn, max: Math.max(...last.filter((_, i) => i % 4 !== 3)) }; };
    const disabled = blank(screenWith([{ enabled: false }]));
    const bypassed = blank(screenWith([{ bypass: true }]));
    const screenOff = blank(screenWith([{}], { enabled: false }));
    renderAndRead(screenWith([{ input: { source: 'layer:white' }, output: { corners: rectCorners({ x: 0, y: 0, width: 80, height: 90 }) } },
      { solo: true, input: { source: 'layer:white' }, output: { corners: rectCorners({ x: 80, y: 0, width: 80, height: 90 }) } }]));
    const solo = { left: at(40, 45), right: at(120, 45) };
    renderAndRead(screenWith([{ input: { source: 'layer:white' }, red: -1, brightness: 0 }], { opacity: 0.5 }));
    const colour = at(40, 45);
    renderAndRead(screenWith([{ input: { source: 'layer:missing' } }]));
    const missing = at(40, 45);
    return { disabled, bypassed, screenOff, solo, colour, missing, errors };
  });
  assert.deepEqual(result.disabled, { drawn: 0, max: 0 });
  assert.deepEqual(result.bypassed, { drawn: 0, max: 0 });
  assert.deepEqual(result.screenOff, { drawn: 0, max: 0 });
  assert.deepEqual(result.solo.left.slice(0, 3), [0, 0, 0]);
  assert.deepEqual(result.solo.right.slice(0, 3), [255, 255, 255]);
  near(result.colour, [0, 128, 128], 2, 'red removed, half opacity');
  assert.deepEqual(result.missing.slice(0, 3), [0, 0, 0]);
  assert.deepEqual(result.errors, []);
  await page.close();
});

test('identity warp grids match the plain slice and moved warp points bend the output', available("identity warp grids match the plain slice and moved warp points bend the output"), async () => {
  const page = await setup();
  const result = await page.evaluate(() => {
    const diff = () => { let m = 0; for (let i = 0; i < last.length; i++) if (i % 4 !== 3) m = Math.max(m, Math.abs(last[i] - srcData[i])); return m; };
    renderAndRead(screenWith([{ output: { warp: { mode: 'grid', cols: 4, rows: 3 } } }]));
    const grid = diff();
    renderAndRead(screenWith([{ output: { warp: { mode: 'bezier', cols: 3, rows: 3 } } }]));
    const bezier = diff();
    const points = identityWarpPoints(3, 3); points[4] = { x: 0.7, y: 0.5 };
    renderAndRead(screenWith([{ output: { warp: { mode: 'bezier', cols: 3, rows: 3, points } } }]));
    return { grid, bezier, moved: diff() };
  });
  assert.ok(result.grid <= 2, `grid identity diff ${result.grid}`);
  assert.ok(result.bezier <= 2, `bezier identity diff ${result.bezier}`);
  assert.ok(result.moved > 20, 'moved warp point changes the image');
  await page.close();
});

test('test card, identify and info overlays render', available("test card, identify and info overlays render"), async () => {
  const page = await setup();
  const result = await page.evaluate(() => {
    const screen = createOutputConfig(ctx).screens[0];
    renderAndRead(screen, { testCard: true });
    const bar = at(53, 35), firstBar = at(38, 35);
    renderAndRead(screen, { identify: true, label: '1', identifyColor: '#ff0000' });
    const identify = at(2, 88);
    renderAndRead(screen, { showFPS: true, showInfo: true });
    return { bar, firstBar, identify, plain: srcPixel(2, 88), errors };
  });
  near(result.bar, [192, 192, 0], 12, 'yellow colour bar');
  near(result.firstBar, [192, 192, 192], 12, 'grey colour bar');
  assert.ok(result.identify[0] > result.plain[0] + 60, 'identify tints the screen');
  assert.deepEqual(result.errors, []);
  await page.close();
});

test('context loss is survived and rendering recovers after restore', available("context loss is survived and rendering recovers after restore"), async () => {
  const page = await setup();
  const result = await page.evaluate(async () => {
    const screen = createOutputConfig(ctx).screens[0];
    renderAndRead(screen);
    const ext = mapper.gl.getExtension('WEBGL_lose_context');
    const restored = new Promise(resolve => mapper.canvas.addEventListener('webglcontextrestored', resolve, { once: true }));
    ext.loseContext();
    await new Promise(resolve => setTimeout(resolve, 20));
    const whileLost = mapper.render(screen, { testCard: true, showFPS: true });
    ext.restoreContext();
    await restored;
    renderAndRead(screen);
    const after = at(100, 30);
    mapper.dispose();
    mapper.dispose();
    return { whileLost, after, expect: srcPixel(100, 30), errors };
  });
  assert.deepEqual(result.whileLost, { drawn: 0 });
  assert.deepEqual(result.after, result.expect);
  assert.equal(result.errors.length, 1, 'one context-loss notice');
  await page.close();
});

test('raw bottom-up RGBA pixel sources render exactly like the canvas source and reuse their texture', available("raw bottom-up RGBA pixel sources render exactly like the canvas source and reuse their texture"), async () => {
  const page = await setup();
  const result = await page.evaluate(() => {
    // readPixels order: the first row in memory is the bottom row of the image.
    const bottomUp = (data, w, h) => { const out = new Uint8Array(w * h * 4); for (let y = 0; y < h; y++) out.set(data.subarray((h - 1 - y) * w * 4, (h - y) * w * 4), y * w * 4); return out; };
    const raw = { width: 160, height: 90, data: bottomUp(srcData, 160, 90) };
    mapper.setSource('layer:raw', raw);
    const compare = slice => {
      renderAndRead(screenWith([{ ...slice, input: { ...slice.input, source: 'composition' } }]));
      const expected = last.slice();
      renderAndRead(screenWith([{ ...slice, input: { ...slice.input, source: 'layer:raw' } }]));
      let max = 0;
      for (let i = 0; i < expected.length; i++) max = Math.max(max, Math.abs(expected[i] - last[i]));
      return max;
    };
    const diffs = [
      compare({}),
      compare({ input: { rect: { x: 10, y: 5, width: 60, height: 40 }, flipV: true } }),
      compare({ input: { rect: { x: 40, y: 20, width: 80, height: 50 }, rotation: 30 } }),
      compare({ output: { corners: [{ x: 20, y: 10 }, { x: 150, y: 0 }, { x: 130, y: 85 }, { x: 5, y: 70 }] } }),
    ];
    const top = (renderAndRead(screenWith([{ input: { source: 'layer:raw' } }])), at(3, 2));
    const entry = mapper.sources.get('layer:raw'), texture = entry.texture, allocations = mapper.stats.allocations;
    const uploads = mapper.stats.uploads;
    renderAndRead(screenWith([{ input: { source: 'layer:raw' } }]));
    const idleUploads = mapper.stats.uploads - uploads;
    raw.data.fill(255);
    mapper.setSource('layer:raw', raw);
    renderAndRead(screenWith([{ input: { source: 'layer:raw' } }]));
    const refilled = at(40, 45);
    mapper.setSource('layer:raw', { width: 160, height: 90, data: new Uint8ClampedArray(160 * 90 * 4).fill(64) });
    renderAndRead(screenWith([{ input: { source: 'layer:raw' } }]));
    const replaced = at(10, 10);
    const reused = mapper.sources.get('layer:raw').texture === texture && mapper.stats.allocations === allocations;
    const fill = (rgba, premultiplied) => { const data = new Uint8Array(160 * 90 * 4); for (let i = 0; i < data.length; i += 4) data.set(rgba, i); return { width: 160, height: 90, data, premultiplied }; };
    mapper.setSource('layer:straight', fill([255, 0, 0, 128], false));
    renderAndRead(screenWith([{ input: { source: 'layer:straight' } }]));
    const straight = at(80, 45);
    mapper.setSource('layer:premul', fill([128, 0, 0, 128]));
    renderAndRead(screenWith([{ input: { source: 'layer:premul' } }]));
    const premul = at(80, 45);
    mapper.setSource('layer:bad', { width: 10, height: 10, data: new Uint8Array(12) });
    renderAndRead(screenWith([{ input: { source: 'layer:bad' } }]));
    return { diffs, top, expectTop: srcPixel(3, 2), idleUploads, refilled, replaced, reused, straight, premul, errors };
  });
  assert.deepEqual(result.diffs, [0, 0, 0, 0], 'raw pixels line up exactly with the canvas source');
  near(result.top, result.expectTop, 0, 'top-left of the raw source is the top-left of the image');
  assert.equal(result.idleUploads, 0, 'raw sources upload only after setSource');
  near(result.refilled, [255, 255, 255], 0, 'refilled buffer');
  near(result.replaced, [64, 64, 64], 0, 'replaced buffer');
  assert.equal(result.reused, true, 'same-size updates reuse the texture without reallocating');
  near(result.straight, [128, 0, 0], 1, 'straight alpha is premultiplied in the shader');
  near(result.premul, [128, 0, 0], 1, 'premultiplied by default');
  assert.equal(result.errors.length, 1, 'invalid pixel data is reported once');
  assert.match(result.errors[0], /invalid pixel data/);
  await page.close();
});

test('screen delay shows the frame from delay ms ago and keeps zero delay copy-free', available("screen delay shows the frame from delay ms ago and keeps zero delay copy-free"), async () => {
  const page = await setup();
  const result = await page.evaluate(() => {
    const solid = (colour, w = 160, h = 90) => { const c = document.createElement('canvas'); c.width = w; c.height = h; const g = c.getContext('2d'); g.fillStyle = colour; g.fillRect(0, 0, w, h); return c; };
    const red = solid('#ff0000'), green = solid('#00ff00');
    const zeroScreen = screenWith([{ input: { source: 'layer:live' } }]);
    const delayed = screenWith([{ input: { source: 'layer:live' } }], { delay: 50 });
    // Zero delay: no ring, no copies, the newest frame shows immediately.
    mapper.setSource('layer:live', red);
    renderAndRead(zeroScreen, { time: 0 });
    mapper.setSource('layer:live', green);
    renderAndRead(zeroScreen, { time: 1 / 60 });
    const zero = { pixel: at(80, 45).slice(0, 3), ring: mapper.ringTextures, copies: mapper.stats.copies };
    const frames = [];
    for (let k = 0; k <= 40; k++) {
      mapper.setSource('layer:live', k < 30 ? red : green);
      renderAndRead(delayed, { time: 1 + k / 60 });
      frames.push(at(80, 45).slice(0, 3));
    }
    const ring = mapper.ringTextures;
    mapper.setSource('layer:live', solid('#0000ff', 80, 45));
    renderAndRead(delayed, { time: 1 + 41 / 60 });
    const resized = { ring: mapper.ringTextures, width: mapper.sources.get('layer:live').ring.width };
    const copies = mapper.stats.copies;
    mapper.setSource('layer:live', red);
    renderAndRead(zeroScreen, { time: 2 });
    renderAndRead(zeroScreen, { time: 2 + 1 / 60 });
    return { zero, frames, ring, resized, afterZero: { ring: mapper.ringTextures, copies: mapper.stats.copies - copies, pixel: at(80, 45).slice(0, 3) }, errors };
  });
  assert.deepEqual(result.zero, { pixel: [0, 255, 0], ring: 0, copies: 0 });
  // 50 ms at 60 fps = 3 frames: the switch at frame 30 appears at frame 33.
  for (let k = 0; k < 33; k++) assert.deepEqual(result.frames[k], [255, 0, 0], `frame ${k} still shows the older source`);
  for (let k = 33; k <= 40; k++) assert.deepEqual(result.frames[k], [0, 255, 0], `frame ${k} shows the delayed switch`);
  assert.ok(result.ring >= 4 && result.ring <= 8, `ring holds ${result.ring} frames`);
  assert.deepEqual(result.resized, { ring: 1, width: 80 }, 'a source size change restarts the ring');
  assert.deepEqual(result.afterZero, { ring: 0, copies: 0, pixel: [255, 0, 0] }, 'delay 0 frees the ring and copies nothing');
  assert.deepEqual(result.errors, []);
  await page.close();
});
