// Spout from the native engine (milestone 1A spike): the engine sends a GPU
// frame as a texture on its own D3D11 device, and the existing Spout receiver
// in electron/native/prism_video.node reads it back. Windows only; needs the
// engine built with its GPU layer.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { randomUUID } from 'node:crypto';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
let video = null;
try { video = require('../electron/native/prism_video.node'); } catch { /* not on this platform */ }
const skip = process.platform !== 'win32' ? 'Spout is Windows only' : !binary ? 'native engine not built' : !video ? 'prism_video addon missing' : false;

const W = 64, H = 32;
// A picture whose rows and columns all differ, so a flip or a channel swap shows.
const fragment = `#version 300 es
precision highp float;
in vec2 uv; out vec4 frag;
void main() { frag = vec4(floor(uv.x * 64.0) / 63.0, floor(uv.y * 32.0) / 31.0, 0.25, 1.0); }`;

test('the engine sends frames to Spout as textures and a receiver gets the same pixels', { skip, timeout: 60000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') { t.skip('no GPU device'); return; }
  const name = `PrismVJ test ${randomUUID().slice(0, 8)}`;
  assert.deepEqual(await host.request('share.config', { spout: { enabled: true, name } }), { spout: name, ndi: null });
  const receiver = video.createSpoutReceiver(name);
  t.after(() => receiver.close());

  const pixels = Buffer.alloc(W * H * 4);
  let frame = null, rendered = null, sendMs = [];
  const started = performance.now();
  // A receiver connects after it sees the sender, so keep sending until a frame arrives.
  // The first frame after it connects is its empty setup frame, so the second is compared.
  let received = 0;
  while (received < 2 && performance.now() - started < 20000) {
    rendered = await host.request('test.renderComponent', { component: 'shader', width: W, height: H, fragment });
    assert.equal(rendered.spout.sent, true);
    sendMs.push(rendered.spout.ms);
    await new Promise(resolve => setTimeout(resolve, 16));
    // flipY: bottom row first, the WebGL order the engine reads back in.
    const read = receiver.read(pixels, true);
    if (read?.copied) { received++; frame = read; }
  }
  assert.ok(received >= 2, `no Spout frame arrived: ${JSON.stringify(receiver.info())}`);
  assert.equal(frame.width, W);
  assert.equal(frame.height, H);
  const expected = Buffer.from(rendered.pixels, 'base64');
  let worst = 0;
  for (let i = 0; i < expected.length; i++) worst = Math.max(worst, Math.abs(expected[i] - pixels[i]));
  assert.ok(worst <= 1, `Spout pixels differ from the rendered frame by up to ${worst}`);
  sendMs.sort((a, b) => a - b);
  t.diagnostic(`Spout send (flip + SendTexture): median ${sendMs[Math.floor(sendMs.length / 2)].toFixed(3)} ms over ${sendMs.length} frames`);

  assert.deepEqual(await host.request('share.config', { spout: { enabled: false } }), { spout: null, ndi: null });
  const after = await host.request('test.renderComponent', { component: 'shader', width: W, height: H, fragment });
  assert.equal(after.spout, undefined);
});

test('an open Advanced Output screen with a Spout device sends its mapped picture', { skip, timeout: 60000 }, async t => {
  const { compositionCases } = await import('../scripts/composition-cases.mjs');
  const { createScreen } = await import('../src/output/output-model.js');
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') { t.skip('no GPU device'); return; }
  const item = compositionCases(W, H).find(entry => entry.id === 'layer-normal');
  const name = `PrismVJ screen ${randomUUID().slice(0, 8)}`;
  // The left half of the composition, stretched over a 48 x 24 Spout screen, slightly brighter.
  const screen = createScreen({ id: 'stage', name: 'Stage', device: { type: 'spout', name, width: 48, height: 24 },
    slices: [{ id: 'left', input: { rect: { x: 0, y: 0, width: W / 2, height: H } }, brightness: 0.1 }] }, { compositionWidth: W, compositionHeight: H });
  const project = { ...item.project, advancedOutput: { version: 1, screens: [screen] } };
  await host.request('project.load', { project });
  assert.deepEqual(await host.request('output.open', { screens: ['stage'] }), { all: false, screens: ['stage'] });
  const receiver = video.createSpoutReceiver(name);
  t.after(() => receiver.close());
  const pixels = Buffer.alloc(48 * 24 * 4);
  let received = 0, frame = null;
  const started = performance.now();
  while (received < 2 && performance.now() - started < 20000) {
    const rendered = await host.request('test.render', { now: 1.25, voices: item.voices });
    assert.deepEqual(rendered.errors, []);
    await new Promise(resolve => setTimeout(resolve, 16));
    const read = receiver.read(pixels, true);
    if (read?.copied) { received++; frame = read; }
  }
  assert.ok(received >= 2, `no Spout frame arrived: ${JSON.stringify(receiver.info())}`);
  assert.deepEqual([frame.width, frame.height], [48, 24]);
  const expected = Buffer.from((await host.request('test.renderScreen', { screen, options: { time: 1.25 } })).pixels, 'base64');
  let worst = 0;
  for (let i = 0; i < expected.length; i++) worst = Math.max(worst, Math.abs(expected[i] - pixels[i]));
  assert.ok(worst <= 1, `the Spout screen differs from the mapped screen by up to ${worst}`);
  const state = (await host.request('test.state', {})).screens.stage;
  assert.equal(state.name, name); assert.equal(state.drawn, 1); assert.ok(state.sent >= 2);
  await host.request('output.close', { screens: 'all' });
  await host.request('test.render', { now: 1.3, voices: item.voices });
  assert.deepEqual((await host.request('test.state', {})).screens, {});
});
