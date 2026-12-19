// Audio analysis in the native engine (engine/src/audio/analysis.cpp): the
// bands match Chrome's AnalyserNode, spectra come from the composition,
// groups, layers and clips, shaders and ISF audio inputs react, and the
// status block carries meters and the subscribed spectra.
import test, { before, after } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { mkdtemp, rm } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { decodesSound, floats, tones, writeWav } from './audio-fixtures.mjs';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const skip = !binary && 'native engine not built';
let host = null, usable = false, folder = null;
const unusable = 'no GPU device, or an engine without FFmpeg';
before(async () => {
  if (!binary) return;
  folder = await mkdtemp(path.join(os.tmpdir(), 'prism-engine-analysis-'));
  host = new EngineHost({ binary, testMode: true });
  usable = (await host.start()).backend !== 'none' && await decodesSound(host);
});
after(async () => { await host?.stop(); if (folder) await rm(folder, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }); });

const layer = (id, clip, extra = {}) => ({ id, opacity: 1, volume: 1, blend: 'normal', effects: [], audioEffects: [], clips: { d: [{ name: 'c', opacity: 1, volume: 1, duration: 4, effects: [], ...clip }] }, ...extra });
const project = (layers, extra = {}) => ({ id: 'p', width: 64, height: 32, bpm: 120, masterOpacity: 1, masterVolume: 1, crossfader: 0.5, decks: [{ id: 'd' }], groups: [], effects: [], audioEffects: [], layers, ...extra });
const voice = (layerId, clipId, extra = {}) => ({ layerId, clipId, voiceId: clipId, time: 0.5, rate: 1, direction: 1, playing: true, weight: 1, ...extra });
const frame = voices => host.request('test.render', { now: 1, voices });
const listen = frames => host.request('test.renderAudio', { frames });
const audioState = async () => (await host.request('test.state', {})).audio;
const subscribe = sources => host.request('spectrum.subscribe', { sources });

// Band bytes of an OfflineAudioContext's AnalyserNode (fftSize 2048, smoothing
// 0.5, -90..-15 dB) after its first read of these tones, from LiveEngine's
// 64 log ranges; measured with Chrome.
const CHROME = { low: { 7: 103, 10: 103, 11: 173, 14: 197, 16: 197, 17: 190, 18: 190, 19: 148, 20: 27 }, mix: { 35: 125, 36: 169, 52: 123 } };

test('bands match the Web Audio analyser, from every tap', { skip, timeout: 60000 }, async t => {
  if (!usable) return t.skip(unusable);
  const low = await writeWav(path.join(folder, 'low.wav'), 4, tones([100, 0.25])), mix = await writeWav(path.join(folder, 'mix.wav'), 4, tones([1000, 0.1], [6000, 0.02]));
  const scene = project([layer('a', { id: 'low', kind: 'audio', path: low }, { groupId: 'g' }), layer('b', { id: 'mix', kind: 'audio', path: mix })], { groups: [{ id: 'g', name: 'g', opacity: 1, volume: 1, effects: [], audioEffects: [] }] });
  const voices = [voice('a', 'low'), voice('b', 'mix')];
  await host.request('project.load', { project: scene });
  assert.deepEqual(await subscribe([{ source: 'layer', id: 'a' }, { source: 'group', id: 'g' }, { source: 'clip', id: 'low' }, { source: 'layer', id: 'b' }, { source: 'clip', id: 'mix' }, { source: 'layer', id: 'gone' }, { source: 'layer', id: 'a' }]), { count: 6 });
  await frame(voices);
  await listen(9600);
  await frame(voices);
  const { spectra, levels } = await audioState();
  for (const [source, expected] of [['layer|a', CHROME.low], ['group|g', CHROME.low], ['clip|low', CHROME.low], ['layer|b', CHROME.mix], ['clip|mix', CHROME.mix]]) {
    const bytes = spectra[source].map(v => Math.round(v * 255));
    assert.equal(bytes.length, 64);
    for (const [band, value] of Object.entries(expected)) assert.ok(Math.abs(bytes[band] - value) <= 3, `${source} band ${band}: ${bytes[band]}, Chrome ${value}`);
    for (const band of [25, 30, 45, 60]) assert.ok(bytes[band] <= 3, `${source} band ${band} is ${bytes[band]}`);
  }
  assert.ok(spectra['layer|gone'].every(v => v === 0), 'an unknown source is silent');
  assert.ok(levels[0] > levels[1] && levels[1] > levels[2] && levels[2] > 0 && levels[3] > 0, levels.join(' '));
  // Stopped: the spectrum falls away.
  await frame([]);
  await listen(9600);
  for (let i = 0; i < 12; i++) await frame([]);
  assert.ok((await audioState()).levels.every(v => v < 0.01));
  assert.deepEqual(await subscribe([]), { count: 0 });
});

test('shaders and ISF audio inputs react to the composition', { skip, timeout: 60000 }, async t => {
  if (!usable) return t.skip(unusable);
  const { parseISF } = await import('../src/fx/isf.js');
  const { definition } = parseISF('/*{ "INPUTS": [{ "NAME": "fft", "TYPE": "audioFFT" }, { "NAME": "wave", "TYPE": "audio" }] }*/\nvoid main() { float wobble = 0.0; for (int i = 0; i < 16; i++) wobble = max(wobble, abs(IMG_NORM_PIXEL(wave, vec2(float(i) / 16.0, 0.5)).r - 0.5)); gl_FragColor = vec4(IMG_NORM_PIXEL(fft, vec2(0.0085, 0.5)).r, wobble * 4.0, 0.0, 1.0); }', { fileName: 'Ears.fs' });
  await host.request('fx.define', { definitions: [{ id: definition.id, name: 'Ears', category: 'ISF', kind: 'isf', params: [], isf: { ...definition.isf, assets: null } }] });
  const file = await writeWav(path.join(folder, 'loud.wav'), 4, tones([100, 0.5]));
  const look = async (source, voices) => {
    await host.request('project.load', { project: project([layer('v', { id: 'shader', kind: 'source', source, params: {}, color: '#ffffff' }), layer('s', { id: 'sound', kind: 'audio', path: file })]) });
    for (let i = 0; i < 8; i++) { assert.deepEqual((await frame(voices)).errors, []); await listen(2400); }
    await frame(voices);
    const pixels = Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64');
    return [0, 1, 2].map(c => { let sum = 0; for (let i = c; i < pixels.length; i += 4) sum += pixels[i]; return sum / (pixels.length / 4); });
  };
  const picture = voice('v', 'shader'), sound = voice('s', 'sound');
  const quiet = await look(definition.id, [picture]), loud = await look(definition.id, [picture, sound]);
  assert.ok(quiet[0] < 3 && quiet[1] < 8, `silent ISF ${quiet}`);
  assert.ok(loud[0] > 100 && loud[1] > 100, `ISF hears the spectrum and the wave: ${loud}`);
  const still = await look('audio-pulse', [picture]), pulsing = await look('audio-pulse', [picture, sound]);
  const sum = list => list.reduce((a, b) => a + b, 0);
  assert.ok(Math.abs(sum(pulsing) - sum(still)) > 5, `uAudio moves the Pulse source: ${still} -> ${pulsing}`);
});

test('a clip playing backwards sounds backwards', { skip, timeout: 60000 }, async t => {
  if (!usable) return t.skip(unusable);
  // 400 Hz in the first second, 1600 Hz after it: played back from 1.1 s, high then low.
  const file = await writeWav(path.join(folder, 'steps.wav'), 2, i => 0.25 * Math.sin(2 * Math.PI * (i < 48000 ? 400 : 1600) * i / 48000));
  await host.request('project.load', { project: project([layer('l', { id: 'c', kind: 'audio', path: file })]) });
  await frame([voice('l', 'c', { time: 1.1, direction: -1 })]);
  const samples = floats((await listen(12000)).samples).filter((_, i) => i % 2 === 0);
  const hz = data => { let crossings = 0; for (let i = 1; i < data.length; i++) if ((data[i - 1] < 0) !== (data[i] < 0)) crossings++; return crossings / 2 / (data.length / 48000); };
  assert.ok(Math.abs(hz(samples.slice(1200, 4000)) - 1600) < 60, `${hz(samples.slice(1200, 4000))} Hz first`);
  assert.ok(Math.abs(hz(samples.slice(6000, 12000)) - 400) < 30, `${hz(samples.slice(6000, 12000))} Hz after`);
});
