// Live inputs of the native engine: camera, screen, Spout and NDI clips
// (engine/src/media/live_input.cpp), NDI senders (src/output/ndi.cpp, with a
// stand-in runtime), and the analysed audio inputs (src/audio/audio_input.cpp):
// External Audio Analysis and SMPTE timecode. No camera, screen, microphone or
// network is used: the "test" device and test.audioInput take their place.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { existsSync } from 'node:fs';
import { mkdtemp, rm } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { readPNG } from '../scripts/png.mjs';
import { createOutputConfig, createScreen } from '../reference/output/output-model.js';
import { generateLTC } from '../reference/smpte.js';
import { tones } from './audio-fixtures.mjs';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('./engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const skip = process.platform !== 'win32' ? 'live inputs are Windows only for now' : !binary && 'native engine not built';
const fakeNdi = binary && path.join(path.dirname(binary), 'prism_fake_ndi.dll');
const W = 64, H = 32;

const start = async (t, env = {}) => {
  const before = Object.fromEntries(Object.keys(env).map(key => [key, process.env[key]]));
  Object.assign(process.env, env);
  const host = new EngineHost({ binary, testMode: true });
  try { host.hello = await host.start(); }
  finally { for (const [key, value] of Object.entries(before)) if (value === undefined) delete process.env[key]; else process.env[key] = value; }
  t.after(() => host.stop());
  return host;
};
const clip = (source, params, extra = {}) => ({ id: 'c', name: source, kind: 'source', source, params, opacity: 1, duration: 8, effects: [], fit: 'stretch', ...extra });
const project = (item, extra = {}) => ({ id: 'p', width: W, height: H, bpm: 120, masterOpacity: 1, crossfader: 0.5, decks: [{ id: 'd' }], groups: [], effects: [],
  layers: [{ id: 'l', name: 'l', opacity: 1, volume: 1, blend: 'normal', effects: [], clips: { d: [item] } }], ...extra });
const render = async host => (await host.request('test.render', { now: performance.now() / 1000, voices: [{ layerId: 'l', clipId: 'c', voiceId: 'c', time: 0, weight: 1 }] })).errors;
const picture = async host => {
  const pixels = Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64');
  return (x, y) => [...pixels.subarray(((H - 1 - y) * W + x) * 4, ((H - 1 - y) * W + x) * 4 + 3)].map(value => Math.round(value / 255));
};
const red = [1, 0, 0], green = [0, 1, 0], magenta = [1, 0, 1];

test('camera and screen clips draw what arrives, the right way up and mirrored on request', { skip, timeout: 60000 }, async t => {
  const host = await start(t);
  if (host.hello.backend === 'none') return t.skip('no GPU device');
  const show = async item => { await host.request('project.load', { project: project(item) }); assert.deepEqual(await render(host), []); return picture(host); };
  let at = await show(clip('capture', { device: 'test', width: 64, height: 32, mirror: false }));
  assert.deepEqual([at(4, 4), at(40, 4), at(40, 28)], [red, green, magenta]);
  at = await show(clip('capture', { device: 'test', width: 64, height: 32, mirror: true }));
  assert.deepEqual([at(60, 4), at(20, 4), at(4, 28)], [red, green, magenta]);
  at = await show(clip('screen', { device: 'test', cursor: true }, { red: false }));
  assert.deepEqual([at(4, 4), at(40, 28)], [[0, 0, 0], [0, 0, 1]], 'channel switches apply');
  // clip.preview: the same clip, small, with the top row first.
  const small = await host.request('clip.preview', { clipId: 'c', time: 0, width: 32, height: 32 });
  assert.deepEqual([small.width, small.height, Buffer.from(small.pixels, 'base64').length], [32, 16, 32 * 16 * 4]);
  assert.deepEqual([...Buffer.from(small.pixels, 'base64').subarray((14 * 32 + 28) * 4, (14 * 32 + 28) * 4 + 3)].map(value => Math.round(value / 255)), [0, 0, 1], 'bottom right, without red');
  await assert.rejects(host.request('clip.preview', { clipId: 'gone' }), /no picture/);
  await assert.rejects(host.request('clip.preview', {}), /clipId/);
  // A clip's own picture: its effects, not its layer; and the program goes on.
  const folder = await mkdtemp(path.join(os.tmpdir(), 'prism-engine-live-'));
  t.after(() => rm(folder, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }));
  const faded = project(clip('capture', { device: 'test', width: 64, height: 32 }));
  faded.layers[0].opacity = 0.25;
  await host.request('project.load', { project: faded });
  await render(host);
  const before = (await host.request('test.readPixels', {})).pixels, file = path.join(folder, 'clip.png');
  assert.deepEqual(await host.request('snapshot', { path: file, kind: 'clip', clipId: 'c', time: 0 }), { path: file, width: W, height: H });
  const still = readPNG(file), dot = (x, y) => [...still.pixels.subarray((y * W + x) * 4, (y * W + x) * 4 + 4)];
  assert.deepEqual([dot(4, 4), dot(40, 4), dot(40, 28)], [[255, 0, 0, 255], [0, 255, 0, 255], [255, 0, 255, 255]]);
  assert.equal((await host.request('test.readPixels', {})).pixels, before);
  await assert.rejects(host.request('snapshot', { path: file, kind: 'clip', clipId: 'gone' }), /no picture/);
  await assert.rejects(host.request('snapshot', { path: file, kind: 'clip' }), /clipId/);
  // A missing device is an error, not a crash, and the rest goes on.
  await host.request('project.load', { project: project(clip('screen', { device: 'nowhere' })) });
  assert.ok((await render(host)).some(error => /^live:That display/.test(error)));
  const sources = await host.request('live.sources', {});
  for (const key of ['cameras', 'displays', 'spout', 'ndi', 'audioInputs']) assert.ok(Array.isArray(sources[key]), key);
});

test('the composition and Advanced Output screens go out over NDI, and NDI sources come in', { skip: skip || (!existsSync(fakeNdi) && 'the stand-in NDI runtime is not built'), timeout: 60000 }, async t => {
  const host = await start(t, { PRISM_NDI_LIBRARY: fakeNdi });
  if (host.hello.backend === 'none') return t.skip('no GPU device');
  const advancedOutput = createOutputConfig({ compositionWidth: W, compositionHeight: H });
  advancedOutput.screens = [createScreen({ id: 'wall', name: 'Wall', device: { type: 'ndi', name: 'Wall NDI', width: 80, height: 40 } }, { compositionWidth: W, compositionHeight: H })];
  const camera = project(clip('capture', { device: 'test', width: 64, height: 32 }), { advancedOutput });
  await host.request('project.load', { project: camera });
  assert.deepEqual(await render(host), []);
  assert.equal((await host.request('share.config', { ndi: { enabled: true, name: 'Prism main' } })).ndi, 'Prism main');
  await host.request('output.open', { screens: 'all' });
  for (let i = 0; i < 3; i++) assert.deepEqual(await render(host), []);
  await new Promise(resolve => setTimeout(resolve, 200));
  const sources = await host.request('live.sources', {});
  assert.deepEqual([sources.ndi, sources.ndiError], [['Prism main', 'Wall NDI'], null]);
  assert.ok((await host.request('test.state', {})).screens.wall.sent >= 3);
  // Both come back in as clips, the same way up.
  for (const source of ['Prism main', 'Wall NDI']) {
    await host.request('project.load', { project: project(clip('ndi', { source })) });
    assert.deepEqual(await render(host), [], source);
    const at = await picture(host);
    assert.deepEqual([at(4, 4), at(40, 4), at(40, 28)], [red, green, magenta], source);
    await host.request('project.load', { project: camera });
    await render(host);
  }
  // Waiting for one that is not there.
  await host.request('project.load', { project: project(clip('ndi', { source: 'Elsewhere' })) });
  assert.ok((await render(host)).some(error => /Waiting for the NDI source Elsewhere/.test(error)));
  assert.equal((await host.request('share.config', { ndi: { enabled: false } })).ndi, null);
});

test('without the NDI runtime there is a reason, and nothing else stops', { skip, timeout: 60000 }, async t => {
  const host = await start(t, { PRISM_NDI_LIBRARY: 'C:\\nowhere\\none.dll', NDI_RUNTIME_DIR_V6: '', NDI_RUNTIME_DIR_V5: '' });
  if (host.hello.backend === 'none') return t.skip('no GPU device');
  if (!(await host.request('live.sources', {})).ndiError) return t.skip('NDI is on the DLL search path here');
  await assert.rejects(host.request('share.config', { ndi: { enabled: true, name: 'x' } }), /NDI runtime is not installed/);
  await host.request('project.load', { project: project(clip('ndi', { source: 'x' })) });
  assert.ok((await render(host)).some(error => /NDI runtime is not installed/.test(error)));
});

test('Spout senders of another program come in as clips', { skip: skip || (process.env.PRISM_ENGINE_ADAPTER === 'software' && 'Spout needs the hardware GPU'), timeout: 60000 }, async t => {
  const sender = await start(t), receiver = await start(t);
  if (sender.hello.backend === 'none' || /Basic Render|WARP/i.test(sender.hello.adapter)) return t.skip('Spout needs a hardware GPU');
  const name = `PrismVJ test ${process.pid}`;
  await sender.request('project.load', { project: project(clip('capture', { device: 'test', width: 64, height: 32 })) });
  await render(sender);
  await sender.request('share.config', { spout: { enabled: true, name } });
  const sending = setInterval(() => render(sender).catch(() => {}), 30);
  t.after(() => clearInterval(sending));
  await receiver.request('project.load', { project: project(clip('spout', { sender: name })) });
  let at;
  for (const deadline = Date.now() + 10000; Date.now() < deadline;) {
    await render(receiver);
    at = await picture(receiver);
    if (at(40, 4)[1]) break;
    await new Promise(resolve => setTimeout(resolve, 50));
  }
  assert.deepEqual([at(4, 4), at(40, 4), at(40, 28)], [red, green, magenta]);
  assert.ok((await receiver.request('live.sources', {})).spout.includes(name));
});

test('an external audio input drives Audio Analysis; timecode is read from a channel of another', { skip, timeout: 60000 }, async t => {
  const host = await start(t);
  if (host.hello.backend === 'none') return t.skip('no GPU device');
  const base64 = samples => Buffer.from(samples.buffer, samples.byteOffset, samples.byteLength).toString('base64');
  await host.request('project.load', { project: project(clip('capture', { device: 'test', width: 64, height: 32 })) });
  await host.request('spectrum.subscribe', { sources: [{ source: 'external', id: '' }] });
  const bands = async () => { await render(host); return (await host.request('test.state', {})).audio.spectra['external|']; };
  assert.ok((await bands()).every(value => value === 0), 'silent without an input');
  const tone = tones([1000, 0.5]);
  await host.request('test.audioInput', { target: 'external', samples: base64(Float32Array.from({ length: 4096 }, (_, i) => tone(i))) });
  let heard;
  for (let i = 0; i < 6; i++) heard = await bands();
  const loudest = heard.indexOf(Math.max(...heard)), expected = Math.floor(Math.log(1000 / 20) / Math.log(1000) * 64);
  assert.ok(heard[loudest] > 0.8 && Math.abs(loudest - expected) <= 1, `band ${loudest} (${heard[loudest]}), expected ${expected}`);
  assert.ok(heard[5] < 0.2 && heard[60] < 0.2);

  // LTC at 25 fps from 01:02:03:00 on the second of two channels.
  const feed = samples => host.request('test.audioInput', { target: 'timecode', channels: 2, samples: base64(Float32Array.from({ length: samples.length * 2 }, (_, i) => i % 2 ? samples[(i - 1) / 2] : Math.sin(i) * 0.1)) });
  assert.equal((await feed(new Float32Array(480))).timecode, null, 'off until it is configured');
  await host.request('audio.config', { timecodeInput: { device: 'test', channel: 1, fps: 'auto' } });
  const ltc = generateLTC({ start: { hours: 1, minutes: 2, seconds: 3, frames: 0, fps: 25 }, frames: 50, fps: 25, sampleRate: 48000 });
  assert.equal((await feed(new Float32Array(960))).timecode.locked, false);
  let state;
  for (let at = 0; at < ltc.length; at += 960) state = (await feed(ltc.subarray(at, at + 960))).timecode;
  assert.equal(state.locked, true);
  assert.equal(state.fps, 25);
  assert.ok(Math.abs(state.seconds - (3723 + ltc.length / 48000)) < 0.05, `${state.seconds}`);
  assert.match(state.label, /^01:02:0[45]:/);
  // The signal stops: it holds the last time.
  for (let i = 0; i < 40; i++) state = (await feed(new Float32Array(960))).timecode;
  assert.equal(state.locked, false);
  assert.ok(Math.abs(state.seconds - 3725) < 0.4, `held ${state.seconds}`);
  await host.request('audio.config', { timecodeInput: null });
  assert.equal((await feed(new Float32Array(960))).timecode, null);
  // A device that does not exist is refused with a reason; the output is left alone.
  await assert.rejects(host.request('audio.config', { externalInput: 'no such device' }), /not connected|not available/);
  assert.equal((await host.request('audio.config', { externalInput: null })).active, false);
});
