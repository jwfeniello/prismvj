// The native audio effects (engine/src/audio/effects.cpp) against the
// acceptance checks of tests/audio-fx.webgl.test.mjs, rendered offline with
// test.renderAudio, and their place in the mix: clip, layer, group and
// composition chains, tails after a clip stops, and the master limiter.
import test, { before, after } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { mkdtemp, rm } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { AUDIO_EFFECTS, DIVISIONS } from '../src/audio-fx.js';
import { decodesSound, tones, writeWav } from './audio-fixtures.mjs';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const skip = !binary && 'native engine not built';
const SR = 48000;
let host = null, usable = false, folder = null;

before(async () => {
  if (!binary) return;
  folder = await mkdtemp(path.join(os.tmpdir(), 'prism-engine-fx-'));
  host = new EngineHost({ binary, testMode: true });
  usable = (await host.start()).backend !== 'none';
});
after(async () => { await host?.stop(); if (folder) await rm(folder, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }); });

// The sources of the WebGL suite: the same seeded noise, sines and impulse.
function source({ kind = 'noise', freq = 440, amp = 0.3, seconds = 0.5 } = {}) {
  const length = Math.round(seconds * SR), out = new Float32Array(length * 2);
  let seed = 12345;
  const random = () => { seed = (seed * 1664525 + 1013904223) >>> 0; return seed / 4294967296; };
  if (kind === 'noise') { for (let c = 0; c < 2; c++) for (let i = 0; i < length; i++) out[i * 2 + c] = amp * (random() * 2 - 1); }
  else if (kind === 'impulse') out[0] = out[1] = 1;
  else for (let i = 0; i < length; i++) out[i * 2] = out[i * 2 + 1] = amp * Math.sin(2 * Math.PI * freq * i / SR);
  return out;
}
const channels = samples => [0, 1].map(c => samples.filter((_, i) => i % 2 === c));
const encode = samples => Buffer.from(samples.buffer, samples.byteOffset, samples.byteLength).toString('base64');
const decode = text => { const bytes = Buffer.from(text, 'base64'); return new Float32Array(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength)); };
async function chain(steps, options) {
  const reply = await host.request('test.renderAudio', { input: encode(source(options)), steps });
  return { ...reply, channels: channels(decode(reply.samples)) };
}
const fx = (type, params = {}, id = 'a', enabled = true) => ({ id, type, enabled, params });
const render = async (type, params, options, bpm = 120) => chain([{ effects: [fx(type, params)], bpm }], options);
const rms = (data, start = 0) => Math.sqrt(data.slice(start).reduce((sum, v) => sum + v * v, 0) / (data.length - start));
const peakIndex = (data, from = 0) => { let best = from; for (let i = from; i < data.length; i++) if (Math.abs(data[i]) > Math.abs(data[best])) best = i; return best; };
const peak = data => Math.abs(data[peakIndex(data)]);
const magnitude = (data, freq) => {
  let re = 0, im = 0;
  for (let i = 0; i < data.length; i++) { const phase = 2 * Math.PI * freq * i / SR; re += data[i] * Math.cos(phase); im -= data[i] * Math.sin(phase); }
  return 2 * Math.hypot(re, im) / data.length;
};
const division = label => DIVISIONS.findIndex(([name]) => name === label);

test('every catalog effect renders finite sound, and Dry/Wet 0 passes the dry signal', { skip, timeout: 120000 }, async t => {
  if (!usable) return t.skip('no GPU device');
  const dry = channels(source({ seconds: 0.25 }));
  for (const { id } of AUDIO_EFFECTS) {
    const { active, channels: [left, right] } = await render(id);
    assert.deepEqual(active, ['a'], id);
    assert.ok(left.every(Number.isFinite) && right.every(Number.isFinite), `${id} finite`);
    assert.ok(rms(left) > 0.01 && rms(right) > 0.01, `${id} is silent: ${rms(left)} ${rms(right)}`);
    assert.ok(Math.max(peak(left), peak(right)) < 4, `${id} blew up`);
    const through = await render(id, { dryWet: 0 }, { seconds: 0.25 });
    let diff = 0;
    for (let c = 0; c < 2; c++) for (let i = 0; i + through.latency < dry[c].length; i++) diff = Math.max(diff, Math.abs(through.channels[c][i + through.latency] - dry[c][i]));
    assert.ok(diff < 1e-4, `${id} dry mismatch ${diff}`);
    if (id === 'compressor' || id === 'limiter') assert.equal(through.latency, 288, `${id} look-ahead`);
  }
});

test('filters, delays, distortion, crusher, reverb and width behave as the Web Audio ones do', { skip, timeout: 120000 }, async t => {
  if (!usable) return t.skip('no GPU device');
  const ratio = async (type, params, freq) => {
    const options = { kind: 'sine', freq, amp: 0.5 };
    return rms((await render(type, params, options)).channels[0], 4800) / rms(channels(source(options))[0], 4800);
  };
  assert.ok(await ratio('lowpass', { frequency: 500 }, 8000) < 0.05);
  assert.ok(await ratio('lowpass', { frequency: 5000 }, 200) > 0.9);
  assert.ok(await ratio('highpass', { frequency: 2000 }, 60) < 0.05);
  assert.ok(await ratio('highpass', { frequency: 200 }, 6000) > 0.9);
  assert.ok(await ratio('bandpass', { frequency: 1000, q: 5 }, 1000) > 0.9);
  assert.ok(await ratio('bandpass', { frequency: 1000, q: 5 }, 8000) < 0.1);
  assert.ok(await ratio('notch', { frequency: 1000, q: 2 }, 1000) < 0.05);
  assert.ok(await ratio('eq', { low: -24 }, 60) < 0.15);
  assert.ok(await ratio('eq', { high: 12 }, 15000) > 3, 'high shelf lifts highs');

  const impulse = seconds => ({ kind: 'impulse', seconds });
  const [plain] = (await render('delay', { time: 100, feedback: 0.5, dryWet: 1 }, impulse(0.5))).channels;
  assert.equal(peakIndex(plain), 4800);
  assert.ok(Math.abs(plain[4800] - 1) < 1e-3 && Math.abs(plain[9600] - 0.5) < 1e-3, `${plain[4800]} ${plain[9600]}`);
  const synced = { time: 100, feedback: 0, sync: true, division: division('1/8'), dryWet: 1 };
  assert.equal(peakIndex((await render('delay', synced, impulse(0.5))).channels[0]), 12000, '1/8 at 120 BPM = 250 ms');
  const slower = await chain([{ effects: [fx('delay', synced)], bpm: 120 }, { effects: [fx('delay', { ...synced, division: division('1/4') })], bpm: 90 }], impulse(0.8));
  assert.ok(Math.abs(peakIndex(slower.channels[0]) - 32000) <= 48, `1/4 at 90 BPM, got ${peakIndex(slower.channels[0])}`);
  const [left, right] = (await render('pingpong', { time: 100, feedback: 0.5, dryWet: 1 }, impulse(0.5))).channels;
  assert.equal(peakIndex(left), 4800);
  assert.equal(peakIndex(right), 9600);
  assert.ok(Math.abs(right[9600] - 0.5) < 1e-3 && peak(right.slice(0, 9000)) < 1e-6);
  assert.equal(peakIndex(left, 12000), 14400);
  assert.ok(Math.abs(left[14400] - 0.25) < 1e-3);

  const [wet] = (await render('distortion', { drive: 1, tone: 1 }, { kind: 'sine', freq: 220, amp: 0.5 })).channels;
  assert.ok(magnitude(wet, 660) / magnitude(wet, 220) > 0.05, 'third harmonic');
  const [crushed] = (await render('bitcrusher', { bits: 2, downsample: 1 }, { kind: 'sine', freq: 100, amp: 0.9 })).channels;
  assert.ok(crushed.filter(v => [-1, -0.5, 0, 0.5, 1].some(level => Math.abs(v - level) < 1e-3)).length / crushed.length > 0.97);
  const [held] = (await render('bitcrusher', { bits: 16, downsample: 8 }, { kind: 'sine', freq: 100, amp: 0.9 })).channels;
  assert.ok(held.filter((v, i) => i && Math.abs(v - held[i - 1]) < 1e-6).length / held.length > 0.85 && rms(held) > 0.5);

  // The reverb starts with the pre-delay, decays, and the convolution matches
  // a direct one across its block boundaries (linearity: two impulses).
  const [tail, tailRight] = (await render('reverb', { dryWet: 1, preDelay: 0, size: 0.5 }, impulse(1))).channels;
  assert.ok(tail[0] !== 0 && rms(tail.slice(0, 4800)) > 4 * rms(tail.slice(14400, 19200)), 'decays from the first sample');
  assert.ok(peak(tail.slice(24000)) < 1e-6, 'ends with its size');
  assert.ok(tail.some((v, i) => Math.abs(v - tailRight[i]) > 1e-4), 'stereo');
  const late = source(impulse(1));
  late[700 * 2] = late[700 * 2 + 1] = -0.5;
  const both = channels(decode((await host.request('test.renderAudio', { input: encode(late), steps: [[fx('reverb', { dryWet: 1, preDelay: 0, size: 0.5 })]] })).samples))[0];
  let worst = 0;
  for (let i = 0; i < both.length; i++) worst = Math.max(worst, Math.abs(both[i] - (tail[i] - 0.5 * (i >= 700 ? tail[i - 700] : 0))));
  assert.ok(worst < 1e-5, `convolution error ${worst}`);
  const delayed = (await render('reverb', { dryWet: 1, preDelay: 100, size: 0.5 }, impulse(1))).channels[0];
  assert.ok(peak(delayed.slice(0, 4800)) < 1e-6 && Math.abs(delayed[4800]) > 0, 'pre-delay');

  const [narrowL, narrowR] = (await render('width', { width: 0 })).channels;
  assert.ok(narrowL.every((v, i) => Math.abs(v - narrowR[i]) < 1e-6), 'width 0 is mono');
  const inverted = (await render('gain', { gain: 0, invert: true })).channels[0], plainNoise = channels(source())[0];
  assert.ok(inverted.every((v, i) => Math.abs(v + plainNoise[i]) < 1e-6));
});

test('dynamics reduce what is above the threshold, modulation moves the level and the pan', { skip, timeout: 60000 }, async t => {
  if (!usable) return t.skip('no GPU device');
  // Settled peaks of Chrome's DynamicsCompressor for the same settings,
  // measured with an OfflineAudioContext: within half a decibel.
  const settled = async (type, params, amp, freq = 1000) => peak((await render(type, params, { kind: 'sine', freq, amp, seconds: 2 })).channels[0].slice(72000));
  const near = (actual, chrome, label) => assert.ok(Math.abs(20 * Math.log10(actual / chrome)) < 0.5, `${label}: ${actual}, Chrome ${chrome}`);
  near(await settled('compressor', { threshold: -24, ratio: 4, knee: 0, attack: 1, release: 1000 }, 0.5), 0.3683, 'hard knee');
  near(await settled('compressor', {}, 0.5), 0.4147, 'defaults');
  near(await settled('limiter', { gain: 24, threshold: -6, release: 100 }, 0.5), 0.8787, 'limiter');
  const steady = { kind: 'sine', freq: 2000, amp: 0.5, seconds: 1 };
  const [tremolo] = (await render('tremolo', { rate: 2, depth: 1 }, steady)).channels;
  const windows = Array.from({ length: 20 }, (_, i) => rms(tremolo.slice(i * 2400, (i + 1) * 2400)));
  assert.ok(Math.min(...windows) < 0.05 && Math.max(...windows) > 0.3, windows.map(v => v.toFixed(2)).join(' '));
  const [panL, panR] = (await render('autopan', { rate: 1, depth: 1 }, steady)).channels;
  assert.ok(rms(panR.slice(9600, 14400)) > 5 * rms(panL.slice(9600, 14400)), 'right first');
  assert.ok(rms(panL.slice(33600, 38400)) > 5 * rms(panR.slice(33600, 38400)), 'then left');
});

test('a chain runs in order, skips disabled effects and drops unknown ones', { skip, timeout: 60000 }, async t => {
  if (!usable) return t.skip('no GPU device');
  const half = -20 * Math.log10(2), reference = channels(source({ seconds: 0.1 }));
  const A = fx('gain', { gain: half }, 'A'), B = fx('gain', { gain: half }, 'B');
  const scaled = async steps => {
    const { active, channels: out } = await chain(steps, { seconds: 0.1 });
    const k = out[0][100] / reference[0][100];
    return { active, k, diff: Math.max(...out.flatMap((data, c) => Array.from(data, (v, i) => Math.abs(v - k * reference[c][i])))) };
  };
  for (const [steps, expected, active, label] of [[[[]], 1, [], 'empty'], [[[A], [A, B], [B, A], []], 1, [], 'emptied'], [[[A], [A, B], [B, A]], 0.25, ['B', 'A'], 'reordered'],
    [[[A, B], [{ ...B, enabled: false }, A]], 0.5, ['A'], 'one disabled'], [[[A, { ...B, type: 'nonsense' }, A]], 0.5, ['A'], 'unknown and repeated']]) {
    const result = await scaled(steps);
    assert.deepEqual(result.active, active, label);
    assert.ok(Math.abs(result.k - expected) < 1e-4 && result.diff < 1e-4, `${label}: k=${result.k} diff=${result.diff}`);
  }
});

test('clip, layer, group and composition chains sit in the mix, and tails outlive the clip', { skip, timeout: 60000 }, async t => {
  if (!usable) return t.skip('no GPU device');
  if (!await decodesSound(host)) return t.skip('engine built without FFmpeg');
  const file = await writeWav(path.join(folder, 'tone.wav'), 4, tones([500, 0.25]));
  const mute = [fx('gain', { gain: -60 })], project = ({ clip = {}, layer = {}, group = {}, ...rest } = {}) => ({ id: 'p', width: 32, height: 16, bpm: 120, masterOpacity: 1, masterVolume: 1, crossfader: 0.5,
    decks: [{ id: 'd' }], effects: [], audioEffects: [], groups: [{ id: 'g', name: 'g', opacity: 1, volume: 1, effects: [], ...group }],
    layers: [{ id: 'l', groupId: 'g', opacity: 1, volume: 1, blend: 'normal', effects: [], audioEffects: [], clips: { d: [{ id: 'c', kind: 'audio', path: file, duration: 4, opacity: 1, volume: 1, effects: [], ...clip }] }, ...layer }], ...rest });
  const voices = [{ layerId: 'l', clipId: 'c', voiceId: 'c', time: 0.5, rate: 1, direction: 1, playing: true, weight: 1 }];
  const play = async (proj, list = voices) => { await host.request('project.load', { project: proj }); return host.request('test.render', { now: 1, voices: list }); };
  const level = async (frames = 9600) => { const block = await host.request('test.renderAudio', { frames }); return { ...block, rms: rms(channels(decode(block.samples))[0]) }; };
  await play(project());
  await level(4800);
  const plain = (await level()).rms;
  // A quarter-scale tone, plus the limiter's make-up gain (0.57 dB), as in the browser.
  assert.ok(Math.abs(plain - 0.25 / Math.SQRT2 * 10 ** (0.57 / 20)) < 0.003, `${plain}`);
  for (const [where, proj] of [['clip', project({ clip: { audioEffects: mute } })], ['layer', project({ layer: { audioEffects: mute } })],
    ['group', project({ group: { audioEffects: mute } })], ['composition', project({ audioEffects: mute })]]) {
    assert.deepEqual((await play(proj)).errors, []);
    await level(9600);
    const { rms: quiet } = await level();
    assert.ok(quiet < plain * 0.01, `${where} chain: ${quiet}`);
  }
  // The layer meter reads after the layer's effects.
  await play(project({ layer: { audioEffects: [fx('gain', { gain: -20 })] } }));
  await level(9600);
  assert.ok(Math.abs((await level()).layers.l.peak[0] - 0.025) < 0.002);
  // Patches as the Qt UI sends them: insert, set a parameter, remove.
  await host.request('project.load', { project: project(), revision: 0 });
  const patch = async (base, ops) => { await host.request('project.patch', { base, revision: base + 1, ops }); await host.request('test.render', { now: 1, voices }); await level(9600); return (await level()).rms; };
  const inserted = await patch(0, [{ op: 'insert', path: 'audioEffects', value: fx('gain', { gain: -60 }, 'm') }, { op: 'insert', path: 'layers/l/audioEffects', value: fx('gain', {}, 'n') }]).catch(error => error);
  assert.ok(inserted < plain * 0.01, `patched in: ${inserted}`);
  assert.ok(Math.abs(await patch(1, [{ op: 'set', path: 'audioEffects/m/params/gain', value: 0 }]) - plain) < 0.003);
  assert.ok(Math.abs(await patch(2, [{ op: 'remove', path: 'audioEffects/m' }]) - plain) < 0.003);
  // An echo rings on after its clip stopped, then the mix falls silent and lets go.
  await play(project({ clip: { audioEffects: [fx('delay', { time: 500, feedback: 0, dryWet: 1 })] } }));
  await level(48000);
  await play(project({ clip: { audioEffects: [fx('delay', { time: 500, feedback: 0, dryWet: 1 })] } }), []);
  assert.ok((await level(19200)).rms > plain * 0.9, 'the echo still sounds');
  await level(48000);
  assert.ok((await level()).rms < 1e-5, 'and ends');
  for (let i = 0; i < 12; i++) await level(48000);
  assert.equal((await level()).voices, 0, 'the voice is released');
});
