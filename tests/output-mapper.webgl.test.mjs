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
  'advanced output editor: add slice, drag handles, numeric math, undo, presets and close': 'the editor UI (it moves to Qt in stage 3)',
  'advanced output editor: group rotation, bezier tangents, nudge scope, polygon match and overlay redraws': 'the editor UI (it moves to Qt in stage 3)',
  'advanced output editor: multi-select scale/rotate, selection fields, match pair and list drag reordering': 'the editor UI (it moves to Qt in stage 3)',
};
const available = title => ({ skip: !browserAvailable || (NATIVE && (!nativeBinary() ? 'native engine not built' : NOT_NATIVE[title])) });
let bridge = null;
const FILES = ['output-model.js', 'geometry.js', 'mapper.js', 'editor.js', 'output-editor.css'];

before(async () => {
  if (!browserAvailable) return;
  const files = new Map();
  for (const name of FILES) {
    const url = new URL(`../src/output/${name}`, import.meta.url);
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

test('advanced output editor: add slice, drag handles, numeric math, undo, presets and close', available("advanced output editor: add slice, drag handles, numeric math, undo, presets and close"), async () => {
  const page = await setup();
  await page.setViewportSize({ width: 1280, height: 800 });
  const result = await page.evaluate(async () => {
    const { openAdvancedOutput } = await import('/output/editor.js');
    const pageErrors = [];
    window.addEventListener('error', event => pageErrors.push(event.message));
    const host = document.createElement('div');
    host.style.cssText = 'position:fixed;inset:0;z-index:5';
    document.body.append(host);
    const changes = [];
    let closedByUser = 0, options = null;
    const api = openAdvancedOutput({ host, config: createOutputConfig(ctx), compositionCanvas: src, compositionSize: { width: 160, height: 90 },
      displays: [{ id: 'd1', label: 'Projector', width: 1920, height: 1080 }], layers: [{ id: 'l1', name: 'Layer 1' }], groups: [{ id: 'g1', name: 'Group A' }],
      onChange: config => changes.push(config), onClose: () => closedByUser++, onOutputOptions: value => { options = value; } });
    const root = host.querySelector('#ao-root');
    for (let i = 0; i < 100 && getComputedStyle(root).display !== 'grid'; i++) await new Promise(resolve => setTimeout(resolve, 20));
    const overlay = host.querySelector('#ao-stage-overlay');
    const pointer = (type, x, y, extra = {}) => {
      const p = api.contentToClient(x, y);
      overlay.dispatchEvent(new PointerEvent(type, { clientX: p.x, clientY: p.y, button: 0, buttons: type === 'pointerup' ? 0 : 1, pointerId: 1, bubbles: true, ...extra }));
    };
    const dragContent = (from, to) => { pointer('pointerdown', ...from); pointer('pointermove', (from[0] + to[0]) / 2, (from[1] + to[1]) / 2); pointer('pointermove', ...to); pointer('pointerup', ...to); };
    const last = () => changes[changes.length - 1];
    const sliceOf = config => config.screens[0].slices.find(s => s.id === api.selection[0]);

    host.querySelector('[data-action="add-slice"]').click();
    const added = { count: last().screens[0].slices.length, selected: api.selection.length, isFirst: last().screens[0].slices[0].id === api.selection[0] };

    dragContent([80, 45], [100, 45]);
    const moved = { ...sliceOf(last()).input.rect };

    dragContent([180, 90], [150, 80]);
    const scaled = { ...sliceOf(last()).input.rect };

    const width = host.querySelector('[data-path="input.rect.width"]');
    width.value = '/2'; width.dispatchEvent(new Event('change', { bubbles: true }));
    const halved = sliceOf(last()).input.rect.width;

    api.setTab('output');
    host.querySelector('[data-mode="points"]').click();
    dragContent([0, 0], [10, 5]);
    const corner = { ...sliceOf(last()).output.corners[0] };
    window.dispatchEvent(new KeyboardEvent('keydown', { key: 'z', ctrlKey: true, bubbles: true }));
    const undone = { ...sliceOf(last()).output.corners[0] };
    window.dispatchEvent(new KeyboardEvent('keydown', { key: 'y', ctrlKey: true, bubbles: true }));
    const redone = { ...sliceOf(last()).output.corners[0] };
    host.querySelector('[data-mode="transform"]').click();
    window.dispatchEvent(new KeyboardEvent('keydown', { key: 'ArrowRight', shiftKey: true, bubbles: true }));
    const nudged = { ...sliceOf(last()).output.corners[0] };

    host.querySelector('[data-option="testCard"]').click();
    host.querySelector('#ao-preset-name').value = 'Venue';
    host.querySelector('[data-action="save-preset"]').click();
    const presets = JSON.parse(localStorage.getItem('prism-output-presets') || '{}');
    await new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve)));

    api.close();
    const cleaned = { children: host.children.length, stylesheet: !!document.getElementById('ao-stylesheet'), closedByUser };
    const api2 = openAdvancedOutput({ host, config: last(), compositionCanvas: src, compositionSize: { width: 160, height: 90 }, onClose: () => closedByUser++ });
    const reopenedSlices = api2.getConfig().screens[0].slices.length;
    host.querySelector('[data-action="close"]').click();
    return { added, moved, scaled, halved, corner, undone, redone, nudged, options, presetSaved: !!presets.Venue && presets.Venue.screens[0].slices.length === 2,
      cleaned, reopenedSlices, closedAfterButton: closedByUser, hostEmpty: host.children.length === 0, pageErrors, mapperErrors: errors };
  });
  assert.deepEqual(result.added, { count: 2, selected: 1, isFirst: true });
  assert.ok(Math.abs(result.moved.x - 20) < 0.6 && Math.abs(result.moved.y) < 0.6, `moved rect ${JSON.stringify(result.moved)}`);
  assert.ok(Math.abs(result.scaled.x - 20) < 0.6 && Math.abs(result.scaled.width - 130) < 0.6 && Math.abs(result.scaled.height - 80) < 0.6, `scaled rect ${JSON.stringify(result.scaled)}`);
  assert.ok(Math.abs(result.halved - result.scaled.width / 2) < 0.01, 'numeric "/2" halves the width');
  assert.ok(Math.abs(result.corner.x - 10) < 0.6 && Math.abs(result.corner.y - 5) < 0.6, `dragged corner ${JSON.stringify(result.corner)}`);
  assert.deepEqual(result.undone, { x: 0, y: 0 });
  assert.deepEqual(result.redone, result.corner);
  assert.ok(Math.abs(result.nudged.x - result.corner.x - 10) < 1e-6, 'shift+arrow nudges 10px');
  assert.equal(result.options.testCard, true);
  assert.equal(result.presetSaved, true);
  assert.deepEqual(result.cleaned, { children: 0, stylesheet: false, closedByUser: 0 });
  assert.equal(result.reopenedSlices, 2);
  assert.equal(result.closedAfterButton, 1);
  assert.equal(result.hostEmpty, true);
  assert.deepEqual(result.pageErrors, []);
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

test('advanced output editor: group rotation, bezier tangents, nudge scope, polygon match and overlay redraws', available("advanced output editor: group rotation, bezier tangents, nudge scope, polygon match and overlay redraws"), async () => {
  const page = await setup();
  await page.setViewportSize({ width: 1280, height: 800 });
  const result = await page.evaluate(async () => {
    const { openAdvancedOutput } = await import('/output/editor.js');
    const pageErrors = [];
    window.addEventListener('error', event => pageErrors.push(event.message));
    const host = document.createElement('div');
    host.style.cssText = 'position:fixed;inset:0;z-index:5';
    document.body.append(host);
    const first = createScreen({ id: 'scr1', slices: [
      { id: 'a', name: 'A', input: { rect: { x: 10, y: 10, width: 40, height: 20 } }, output: { warp: { mode: 'bezier', cols: 3, rows: 3 } } },
      { id: 'b', name: 'B', input: { rect: { x: 60, y: 30, width: 40, height: 40 } } },
      { id: 'p', name: 'P', type: 'polygon', input: { points: [{ x: 20, y: 50 }, { x: 60, y: 50 }, { x: 40, y: 80 }] }, output: { points: [{ x: 100, y: 10 }, { x: 150, y: 10 }, { x: 120, y: 40 }] } },
    ] }, ctx);
    const second = createScreen({ id: 'scr2', slices: [{ id: 'c', name: 'C', input: { rect: { x: 0, y: 0, width: 50, height: 50 } } }] }, ctx);
    const api = openAdvancedOutput({ host, config: { version: 1, screens: [first, second] }, compositionCanvas: src, compositionSize: { width: 160, height: 90 }, storage: null });
    const root = host.querySelector('#ao-root');
    for (let i = 0; i < 100 && getComputedStyle(root).display !== 'grid'; i++) await new Promise(resolve => setTimeout(resolve, 20));
    const frames = n => new Promise(resolve => { const step = () => n-- > 0 ? requestAnimationFrame(step) : resolve(); step(); });
    const overlay = host.querySelector('#ao-stage-overlay');
    const pointer = (type, x, y, extra = {}) => {
      const p = api.contentToClient(x, y);
      overlay.dispatchEvent(new PointerEvent(type, { clientX: p.x, clientY: p.y, button: 0, buttons: type === 'pointerup' ? 0 : 1, pointerId: 1, bubbles: true, ...extra }));
    };
    const dragContent = (from, to) => { pointer('pointerdown', ...from); pointer('pointermove', (from[0] + to[0]) / 2, (from[1] + to[1]) / 2); pointer('pointermove', ...to); pointer('pointerup', ...to); };
    const slice = id => api.getConfig().screens.flatMap(s => s.slices).find(s => s.id === id);
    const field = path => host.querySelector(`[data-path="${path}"]`);
    const setField = (path, value) => { const input = field(path); input.value = value; input.dispatchEvent(new Event('change', { bubbles: true })); };
    const key = name => window.dispatchEvent(new KeyboardEvent('keydown', { key: name, bubbles: true }));

    // 1. Group rotation: the Rotate box shows the angle, 0 turns it back, + is relative, size stays.
    api.select(['a', 'b']);
    const original = ['a', 'b'].map(id => slice(id).input);
    const widthBefore = field('selection.width').value;
    setField('selection.rotation', '30');
    const shown30 = field('selection.rotation').value, width30 = field('selection.width').value, rotations30 = ['a', 'b'].map(id => slice(id).input.rotation);
    setField('selection.rotation', '+15');
    const shown45 = field('selection.rotation').value, rotations45 = ['a', 'b'].map(id => slice(id).input.rotation);
    setField('selection.rotation', '0');
    const shown0 = field('selection.rotation').value, back = ['a', 'b'].map(id => slice(id).input);

    // 2. Arrow keys move only the selection on the current screen.
    api.select(['a']); api.select(['c']);
    const cBefore = slice('c').input.rect.x, aBefore = slice('a').input.rect.x;
    host.querySelector('[data-item="a"]').dispatchEvent(new MouseEvent('click', { bubbles: true, ctrlKey: true }));
    const selection = api.selection;
    api.select(['a', 'c']);
    const screenNow = api.getConfig().screens.find(s => s.slices.some(x => x.id === 'c')).id;
    key('ArrowRight');
    const nudged = { a: slice('a').input.rect.x - aBefore, c: slice('c').input.rect.x - cBefore };

    // 3. Match output to input keeps a polygon's output corners in sync.
    api.select(['p', 'b']);
    api.setTab('output');
    host.querySelector('[data-action="match-output-to-input"]').click();
    const polygon = slice('p');

    // 4. Bezier warp: tangent handles on the active point; either end sets the axis tangent.
    api.select(['a']);
    host.querySelector('[data-mode="points"]').click();
    const a = slice('a'), H = quadHomography(a.output.corners);
    const at = (x, y) => applyHomography(H, x, y);
    const centre = a.output.warp.points[4], centreStage = at(centre.x, centre.y);
    pointer('pointerdown', centreStage.x, centreStage.y); pointer('pointerup', centreStage.x, centreStage.y);
    const tangents = warpTangents(a.output.warp);
    const plus = at(centre.x + tangents.hu[4].x, centre.y + tangents.hu[4].y);
    dragContent([plus.x, plus.y], [plus.x + 6, plus.y + 4]);
    const afterPlus = slice('a').output.warp.points[4];
    const minus = at(centre.x - afterPlus.hu.x, centre.y - afterPlus.hu.y);
    dragContent([minus.x, minus.y], [minus.x - 3, minus.y]);
    const afterMinus = slice('a').output.warp.points[4];
    const target = applyHomography(invertHomography(H), minus.x - 3, minus.y), expectedMinus = { x: -(target.x - afterPlus.x), y: -(target.y - afterPlus.y) };
    const warpRender = slice('a').output.warp;

    // 5. The output overlay redraws when only the selection changes.
    await frames(3);
    const before = overlay.toDataURL();
    api.select(['b']);
    await frames(3);
    const after = overlay.toDataURL();
    api.close();
    return { original, widthBefore, shown30, width30, rotations30, shown45, rotations45, shown0, back, selection, screenNow, nudged, polygon, afterPlus, afterMinus, expectedMinus, warpRender, overlayChanged: before !== after, pageErrors };
  });
  const near = (actual, expected, label, tolerance = 0.01) => assert.ok(Math.abs(actual - expected) <= tolerance, `${label}: ${actual} vs ${expected}`);
  assert.equal(result.shown30, '30', 'the Rotate box shows the group angle');
  assert.equal(result.width30, result.widthBefore, 'the group frame turns with the selection instead of growing');
  for (const rotation of result.rotations30) near(rotation, 30, 'each slice turns 30 degrees');
  assert.equal(result.shown45, '45', '+15 adds to the current angle');
  for (const rotation of result.rotations45) near(rotation, 45, 'each slice turns to 45 degrees');
  assert.equal(result.shown0, '0', 'typing 0 shows 0');
  result.back.forEach((input, index) => {
    near(input.rotation, 0, 'typing 0 turns the group back');
    for (const k of ['x', 'y', 'width', 'height']) near(input.rect[k], result.original[index].rect[k], `slice ${index} ${k} returns`, 0.05);
  });
  assert.equal(result.screenNow, 'scr2');
  assert.deepEqual(result.nudged, { a: 0, c: 1 }, 'the arrow key moves only the slice on the current screen');
  const xs = result.polygon.output.points.map(p => p.x), ys = result.polygon.output.points.map(p => p.y);
  const expectedCorners = [[Math.min(...xs), Math.min(...ys)], [Math.max(...xs), Math.min(...ys)], [Math.max(...xs), Math.max(...ys)], [Math.min(...xs), Math.max(...ys)]];
  assert.deepEqual(result.polygon.output.corners.map(p => [p.x, p.y]), expectedCorners, 'polygon output corners follow its matched points');
  assert.ok(result.afterPlus.hu, 'dragging the + tangent handle stores an explicit tangent');
  assert.equal(result.afterPlus.hv, undefined, 'the other axis keeps its automatic tangent');
  near(result.afterMinus.hu.x, result.expectedMinus.x, 'dragging the - end sets the same tangent, mirrored', 0.02);
  near(result.afterMinus.hu.y, result.expectedMinus.y, 'dragging the - end sets the same tangent, mirrored', 0.02);
  assert.ok(result.afterMinus.hu.x > result.afterPlus.hu.x, 'pulling the - end outward lengthens the tangent');
  assert.ok(result.overlayChanged, 'selecting another slice redraws the output overlay');
  assert.deepEqual(result.pageErrors, []);
});

test('advanced output editor: multi-select scale/rotate, selection fields, match pair and list drag reordering', available("advanced output editor: multi-select scale/rotate, selection fields, match pair and list drag reordering"), async () => {
  const page = await setup();
  await page.setViewportSize({ width: 1280, height: 800 });
  const result = await page.evaluate(async () => {
    const { openAdvancedOutput } = await import('/output/editor.js');
    const pageErrors = [];
    window.addEventListener('error', event => pageErrors.push(event.message));
    const host = document.createElement('div');
    host.style.cssText = 'position:fixed;inset:0;z-index:5';
    document.body.append(host);
    const screen = createScreen({ id: 'scr1', slices: [{ id: 'a', name: 'A', input: { rect: { x: 10, y: 10, width: 40, height: 20 } } }, { id: 'b', name: 'B', input: { rect: { x: 60, y: 30, width: 40, height: 40 } } }] }, ctx);
    const api = openAdvancedOutput({ host, config: { version: 1, screens: [screen] }, compositionCanvas: src, compositionSize: { width: 160, height: 90 }, storage: null });
    const root = host.querySelector('#ao-root');
    for (let i = 0; i < 100 && getComputedStyle(root).display !== 'grid'; i++) await new Promise(resolve => setTimeout(resolve, 20));
    const overlay = host.querySelector('#ao-stage-overlay');
    const pointer = (type, x, y, extra = {}) => {
      const p = api.contentToClient(x, y);
      overlay.dispatchEvent(new PointerEvent(type, { clientX: p.x, clientY: p.y, button: 0, buttons: type === 'pointerup' ? 0 : 1, pointerId: 1, bubbles: true, ...extra }));
    };
    const dragContent = (from, to, extra) => { pointer('pointerdown', ...from, extra); pointer('pointermove', (from[0] + to[0]) / 2, (from[1] + to[1]) / 2, extra); pointer('pointermove', ...to, extra); pointer('pointerup', ...to, extra); };
    const undo = () => window.dispatchEvent(new KeyboardEvent('keydown', { key: 'z', ctrlKey: true, bubbles: true }));
    const slice = id => api.getConfig().screens.flatMap(s => s.slices).find(s => s.id === id);
    const inputs = () => ['a', 'b'].map(id => ({ ...slice(id).input.rect, rotation: slice(id).input.rotation }));
    const corners = () => ['a', 'b'].map(id => slice(id).output.corners);
    const setField = (path, value) => { const input = host.querySelector(`[data-path="${path}"]`); input.value = value; input.dispatchEvent(new Event('change', { bubbles: true })); };
    const scale = api.contentToClient(1, 0).x - api.contentToClient(0, 0).x;
    const original = inputs();

    api.select(['a', 'b']);
    dragContent([100, 70], [145, 70]);
    const scaled = inputs();
    undo();
    const afterScaleUndo = inputs();
    dragContent([55, 10 - 26 / scale], [105, 40], { shiftKey: true });
    const rotated = inputs();
    undo();
    const afterRotateUndo = inputs();
    setField('selection.rotation', '90');
    const numericRotated = inputs();
    undo();

    api.setTab('output');
    const originalCorners = corners();
    dragContent([100, 70], [145, 70]);
    const scaledCorners = corners();
    host.querySelector('[data-action="match-input-to-output"]').click();
    const matched = inputs();
    undo(); undo();
    const cornersAfterUndo = corners(), inputsAfterUndo = inputs();
    setField('selection.width', '180');
    const widened = corners();
    undo();
    host.querySelector('[data-action="match-output-to-input"]').click();
    const matchedOutput = corners();
    undo();

    api.setTab('input');
    const order = () => api.getConfig().screens.map(s => s.slices.map(x => x.id));
    const row = id => host.querySelector(`[data-item="${id}"]`), screenRow = id => host.querySelector(`[data-screen="${id}"]`);
    const dnd = (from, to, after = false) => {
      const dataTransfer = new DataTransfer(), r = to.getBoundingClientRect(), clientY = after ? r.bottom - 2 : r.top + 2;
      from.dispatchEvent(new DragEvent('dragstart', { bubbles: true, dataTransfer }));
      to.dispatchEvent(new DragEvent('dragover', { bubbles: true, cancelable: true, clientY, dataTransfer }));
      to.dispatchEvent(new DragEvent('drop', { bubbles: true, cancelable: true, clientY, dataTransfer }));
      from.dispatchEvent(new DragEvent('dragend', { bubbles: true, dataTransfer }));
    };
    dnd(row('a'), row('b'), true);
    const dragged = order();
    undo();
    const draggedUndo = order();
    host.querySelector('[data-action="add-screen"]').click();
    const screens0 = api.getConfig().screens.map(s => s.id);
    dnd(screenRow(screens0[1]), screenRow(screens0[0]));
    const screens1 = api.getConfig().screens.map(s => s.id);
    dnd(row('b'), screenRow(screens0[1]));
    const movedAcross = order();
    dnd(row('a'), screenRow(screens0[1]));
    const lastKept = order();
    api.close();
    return { scale, original, scaled, afterScaleUndo, rotated, afterRotateUndo, numericRotated, originalCorners, scaledCorners, matched, cornersAfterUndo, inputsAfterUndo,
      widened, matchedOutput, dragged, draggedUndo, screens0, screens1, movedAcross, lastKept, pageErrors };
  });
  const close = (actual, expected, label) => {
    const flat = value => JSON.stringify(value, (key, v) => typeof v === 'number' ? Math.round(v * 100) / 100 + 0 : v);
    assert.equal(flat(actual), flat(expected), label);
  };
  const quad = (x, y, w, h) => [{ x, y }, { x: x + w, y }, { x: x + w, y: y + h }, { x, y: y + h }];
  close(result.scaled, [{ x: 10, y: 10, width: 60, height: 20, rotation: 0 }, { x: 85, y: 30, width: 60, height: 40, rotation: 0 }], 'selection scales around its bounding box');
  close(result.afterScaleUndo, result.original, 'one undo restores the scale gesture');
  close(result.rotated, [{ x: 55, y: 5, width: 40, height: 20, rotation: 90 }, { x: 25, y: 45, width: 40, height: 40, rotation: 90 }], 'shift-rotation snaps to 90 degrees around the selection centre');
  close(result.afterRotateUndo, result.original, 'one undo restores the rotate gesture');
  close(result.numericRotated, result.rotated, 'numeric rotation matches the rotate handle');
  close(result.scaledCorners, [quad(10, 10, 60, 20), quad(85, 30, 60, 40)], 'output tab scales output corners');
  close(result.matched, [{ x: 10, y: 10, width: 60, height: 20, rotation: 0 }, { x: 85, y: 30, width: 60, height: 40, rotation: 0 }], 'match input to output');
  close(result.cornersAfterUndo, result.originalCorners, 'undo restores the output corners');
  close(result.inputsAfterUndo, result.original, 'undo restores the inputs');
  close(result.widened, [quad(10, 10, 80, 20), quad(110, 30, 80, 40)], 'selection width field scales from the left edge');
  close(result.matchedOutput, result.originalCorners, 'match output to input');
  assert.deepEqual(result.dragged, [['b', 'a']]);
  assert.deepEqual(result.draggedUndo, [['a', 'b']]);
  assert.deepEqual(result.screens1, [result.screens0[1], result.screens0[0]], 'screens reorder by dragging');
  assert.equal(result.movedAcross[0][0], 'b', 'a slice dropped on a screen moves to its top');
  assert.deepEqual(result.movedAcross[1], ['a']);
  assert.deepEqual(result.lastKept, result.movedAcross, 'the last slice of a screen stays');
  assert.deepEqual(result.pageErrors, []);
  await page.close();
});