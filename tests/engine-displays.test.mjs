// Output windows of the native engine (engine/src/output/display_windows.cpp):
// displays.query, a display screen presented into its window, fitted and the
// right way up, live changes from the project, Escape, and closing. In test
// mode the windows are never shown.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { encodePNG } from '../scripts/png.mjs';
import { createOutputConfig, createScreen, createSlice } from '../src/output/output-model.js';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const skip = process.platform !== 'win32' ? 'output windows are Windows only for now' : !binary && 'native engine not built';
const W = 64, H = 32;

test('a display screen goes to its window, follows the project and closes on Escape', { skip, timeout: 60000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  const events = [];
  const OUTPUT_CLOSED = 8;
  host.on('message', message => events.push(message));
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') return t.skip('no GPU device');

  const { displays } = await host.request('displays.query', {});
  for (const display of displays) {
    assert.ok(display.id && display.label && display.width > 0 && display.height > 0 && display.scale >= 1, JSON.stringify(display));
    assert.equal(typeof display.primary, 'boolean');
  }
  assert.equal(new Set(displays.map(display => display.id)).size, displays.length, 'ids are unique');
  if (displays.length) assert.equal(displays.filter(display => display.primary).length, 1);

  // An image red above blue, on a screen of 2:1 for a display that does not exist: an
  // ordinary window of the screen's size.
  const ctx = { compositionWidth: W, compositionHeight: H };
  const advancedOutput = createOutputConfig(ctx);
  advancedOutput.screens = [createScreen({ id: 'wall', name: 'Wall', device: { type: 'display', displayId: 'nowhere', width: 400, height: 200 } }, ctx)];
  const folder = await mkdtemp(path.join(os.tmpdir(), 'prism-engine-displays-'));
  t.after(() => rm(folder, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }));
  const still = path.join(folder, 'halves.png');
  await writeFile(still, encodePNG(8, 8, Buffer.from(Array.from({ length: 64 }, (_, i) => i < 32 ? [255, 0, 0, 255] : [0, 0, 255, 255]).flat())));
  const project = () => ({ id: 'p', width: W, height: H, bpm: 120, masterOpacity: 1, crossfader: 0.5, decks: [{ id: 'd' }], groups: [], effects: [], advancedOutput,
    layers: [{ id: 'l', name: 'l', opacity: 1, volume: 1, blend: 'normal', effects: [], clips: { d: [{ id: 'c', name: 'c', kind: 'image', path: still, opacity: 1, duration: 8, effects: [], fit: 'stretch' }] } }] });
  const voices = [{ layerId: 'l', clipId: 'c', voiceId: 'c', time: 0, weight: 1 }];
  const frame = async () => { const { errors } = await host.request('test.render', { now: 1, voices }); assert.deepEqual(errors, []); };
  const screens = async () => (await host.request('test.state', {})).screens;
  const until = async (check, what) => {
    for (const deadline = Date.now() + 10000; Date.now() < deadline;) { await frame(); const now = await screens(); if (check(now)) return now; await new Promise(resolve => setTimeout(resolve, 20)); }
    assert.fail(`${what}: ${JSON.stringify(await screens())}`);
  };
  await host.request('project.load', { project: project() });
  await frame();
  assert.deepEqual(await screens(), {}, 'nothing opens by itself');
  await host.request('output.open', { screens: ['wall'] });
  const { wall } = await until(now => now.wall?.sent > 1, 'the window opens');
  assert.equal(wall.kind, 'display');
  assert.deepEqual(wall.window, { width: 400, height: 200, fullscreen: false, visible: false });
  const shown = async extra => { const reply = await host.request('test.readPixels', { screen: 'wall', ...extra }); const pixels = Buffer.from(reply.pixels, 'base64'); return { ...reply, at: (x, y) => [...pixels.subarray((y * reply.width + x) * 4, (y * reply.width + x) * 4 + 4)] }; };
  let picture = await shown();
  assert.deepEqual([picture.width, picture.height], [400, 200]);
  assert.deepEqual(picture.at(200, 30), [255, 0, 0, 255], 'red on top');
  assert.deepEqual(picture.at(200, 170), [0, 0, 255, 255], 'blue below');

  // A project change moves the window to the new size.
  advancedOutput.screens[0].device.width = 300;
  advancedOutput.screens[0].device.height = 300;
  advancedOutput.screens[0].slices = [createSlice({ id: 's' }, { ...ctx, screenWidth: 300, screenHeight: 300 })];
  await host.request('project.load', { project: project() });
  const square = await until(now => now.wall?.window?.width === 300 && now.wall.window.height === 300, 'the window follows');
  await frame();
  picture = await shown();
  assert.deepEqual([picture.width, picture.height], [300, 300]);
  assert.ok(square.wall.frames > wall.frames, 'the same output goes on');
  // Over a second display, where there is one: full screen, with black bars
  // beside a square screen.
  const second = displays.find(display => !display.primary);
  if (second) {
    advancedOutput.screens[0].device.displayId = second.id;
    await host.request('project.load', { project: project() });
    const covering = (await until(now => now.wall?.window?.fullscreen, 'it covers the display')).wall.window;
    assert.deepEqual([covering.width, covering.height, covering.visible], [second.width, second.height, false]);
    await frame();
    picture = await shown();
    assert.deepEqual(picture.at(Math.floor(second.width / 2), Math.floor(second.height / 4)), [255, 0, 0, 255]);
    if (second.width > second.height * 1.1) assert.deepEqual(picture.at(2, Math.floor(second.height / 2)), [0, 0, 0, 255], 'a bar');
  } else t.diagnostic('one display: full screen not covered here');

  // Escape: the output closes, the UI hears of it, and rendering does not
  // bring it back until it is opened again.
  await shown({ escape: true });
  await until(now => !now.wall, 'Escape closes it');
  for (let i = 0; i < 5; i++) await frame();
  assert.deepEqual(await screens(), {});
  assert.deepEqual(events.filter(message => message.type === OUTPUT_CLOSED).map(message => message.body), [{ screenId: 'wall', reason: 'user' }]);
  await host.request('output.open', { screens: 'all' });
  await until(now => now.wall?.sent > 0, 'it opens again');
  await host.request('output.close', { screens: 'all' });
  await frame();
  assert.deepEqual(await screens(), {});
  await assert.rejects(host.request('test.readPixels', { screen: 'wall' }), /no window/);
});

test('virtual screens feed other screens, and any screen can be previewed', { skip, timeout: 60000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') return t.skip('no GPU device');
  const folder = await mkdtemp(path.join(os.tmpdir(), 'prism-engine-displays-'));
  t.after(() => rm(folder, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }));
  const still = path.join(folder, 'halves.png');
  await writeFile(still, encodePNG(8, 8, Buffer.from(Array.from({ length: 64 }, (_, i) => i < 32 ? [255, 0, 0, 255] : [0, 0, 255, 255]).flat())));
  const ctx = { compositionWidth: W, compositionHeight: H };
  const advancedOutput = createOutputConfig(ctx);
  // "inner" shows the top half of the composition (red) on the left, nothing on
  // the right; "outer" shows inner; "loop" shows itself beside the composition.
  const at = (screenWidth, screenHeight) => ({ ...ctx, screenWidth, screenHeight });
  const slice = (size, source, input, corners) => { const made = createSlice({ id: `s-${source}`.replace(/[^a-z-]/g, '') }, at(...size)); made.input.source = source; made.input.rect = input; made.output.corners = corners.map(([x, y]) => ({ x, y })); return made; };
  const full = { x: 0, y: 0, width: W, height: H };
  const quad = (x, y, w, h) => [[x, y], [x + w, y], [x + w, y + h], [x, y + h]];
  const screen = (id, device, slices) => { const made = createScreen({ id, name: id, device: { width: 200, height: 100, ...device } }, ctx); made.slices = slices; return made; };
  advancedOutput.screens = [
    screen('inner', { type: 'virtual' }, [slice([200, 100], 'composition', { ...full, height: H / 2 }, quad(0, 0, 100, 100))]),
    screen('outer', { type: 'display', displayId: 'nowhere' }, [slice([200, 100], 'screen:inner', full, quad(0, 0, 200, 100))]),
    screen('loop', { type: 'virtual' }, [slice([200, 100], 'screen:loop', full, quad(100, 0, 100, 100)), slice([200, 100], 'composition', full, quad(0, 0, 100, 100))])];
  const project = { id: 'p', width: W, height: H, bpm: 120, masterOpacity: 1, crossfader: 0.5, decks: [{ id: 'd' }], groups: [], effects: [], advancedOutput,
    layers: [{ id: 'l', name: 'l', opacity: 1, volume: 1, blend: 'normal', effects: [], clips: { d: [{ id: 'c', name: 'c', kind: 'image', path: still, opacity: 1, duration: 8, effects: [], fit: 'stretch' }] } }] };
  await host.request('project.load', { project });
  await assert.rejects(host.request('output.preview', { screen: 'inner' }), /rendered/);
  const render = async () => { const { errors } = await host.request('test.render', { now: 1, voices: [{ layerId: 'l', clipId: 'c', voiceId: 'c', time: 0, weight: 1 }] }); assert.deepEqual(errors, []); };
  await render();
  const preview = async (id, size = {}) => { const reply = await host.request('output.preview', { screen: id, ...size }); const pixels = Buffer.from(reply.pixels, 'base64'); assert.equal(pixels.length, reply.width * reply.height * 4); return { ...reply, at: (x, y) => [...pixels.subarray((y * reply.width + x) * 4, (y * reply.width + x) * 4 + 4)] }; };
  const red = [255, 0, 0, 255], blue = [0, 0, 255, 255], black = [0, 0, 0, 255];
  let picture = await preview('inner');
  assert.deepEqual([picture.width, picture.height], [200, 100]);
  assert.deepEqual([picture.at(50, 20), picture.at(50, 80), picture.at(150, 50)], [red, red, black]);
  // Scaled to fit, the composition's way up.
  picture = await preview('loop', { width: 100, height: 100 });
  assert.deepEqual([picture.width, picture.height], [100, 50]);
  assert.deepEqual([picture.at(25, 10), picture.at(25, 40)], [red, blue]);
  // A screen inside itself shows its picture before this one.
  await render();
  picture = await preview('loop');
  assert.deepEqual([picture.at(125, 20), picture.at(125, 80)], [red, blue], JSON.stringify([picture.at(125, 20), picture.at(125, 80), picture.at(25, 20), picture.at(25, 80)]));
  // On an open output too.
  picture = await preview('outer');
  assert.deepEqual([picture.at(50, 50), picture.at(150, 50)], [red, black]);
  await host.request('output.open', { screens: ['outer'] });
  for (const deadline = Date.now() + 10000; !((await host.request('test.state', {})).screens.outer?.sent > 1);) { assert.ok(Date.now() < deadline, 'the window opens'); await render(); await new Promise(resolve => setTimeout(resolve, 20)); }
  const shown = await host.request('test.readPixels', { screen: 'outer' }), pixels = Buffer.from(shown.pixels, 'base64');
  assert.deepEqual([...pixels.subarray((50 * shown.width + 50) * 4, (50 * shown.width + 50) * 4 + 4)], red);
  assert.deepEqual([...pixels.subarray((50 * shown.width + 150) * 4, (50 * shown.width + 150) * 4 + 4)], black);
  await assert.rejects(host.request('output.preview', { screen: 'gone' }), /no screen/);
});
