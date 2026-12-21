// Audio in the native engine (docs/cpp-port-plan.md, milestone 1E): clip
// soundtracks decoded by FFmpeg and mixed like the Web Audio graph of
// reference/engine.js (volume, layer pan, solo/bypass, master volume, limiter),
// following the transport time, rendered offline with test.renderAudio.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { mkdtemp, rm } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { execFile } from 'node:child_process';
import { promisify } from 'node:util';
import { createClip } from '../reference/model.js';
import { decodesSound } from './audio-fixtures.mjs';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('./engine-host.cjs');
const { discoverExecutable } = require('../reference/node/media-converter.cjs');
const ffmpeg = await discoverExecutable('ffmpeg').catch(() => null);
const binary = resolveEngineBinary({ resourcesPath: null });
const skip = !binary ? 'native engine not built' : !ffmpeg && 'ffmpeg not found';
const DECK = 'd';

// Mono-to-stereo level and frequency of interleaved float samples.
function analyse(base64, channel) {
  const all = new Float32Array(Buffer.from(base64, 'base64').buffer.slice(0));
  const values = all.filter((_, i) => i % 2 === channel);
  let energy = 0, crossings = 0, peak = 0;
  for (let i = 0; i < values.length; i++) {
    energy += values[i] ** 2;
    peak = Math.max(peak, Math.abs(values[i]));
    if (i && (values[i - 1] < 0) !== (values[i] < 0)) crossings++;
  }
  return { rms: Math.sqrt(energy / values.length), peak, hz: crossings / 2 / (values.length / 48000) };
}

test('clip audio follows the transport and the mix of volume, pan, bypass and master', { skip, timeout: 120000 }, async t => {
  const folder = await mkdtemp(path.join(os.tmpdir(), 'prism-engine-audio-'));
  let host = null;
  // The engine first: it holds the media open until it exits.
  t.after(async () => { await host?.stop(); await rm(folder, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }); });
  // 440 Hz for two seconds, then 880 Hz; amplitude 0.25 on both channels.
  const wav = path.join(folder, 'tones.wav');
  await promisify(execFile)(ffmpeg, ['-hide_banner', '-loglevel', 'error', '-y', '-filter_complex',
    'sine=f=440:r=48000:d=2,volume=2[a];sine=f=880:r=48000:d=2,volume=2[b];[a][b]concat=n=2:v=0:a=1,pan=stereo|c0=c0|c1=c0[out]', '-map', '[out]', '-c:a', 'pcm_s16le', wav]);
  const movie = path.join(folder, 'movie.mp4');
  await promisify(execFile)(ffmpeg, ['-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc2=s=64x36:r=10:d=3', '-f', 'lavfi', '-i', 'sine=f=660:r=48000:d=3',
    '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-ac', '2', '-shortest', movie]);
  host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  if (hello.backend === 'none') return t.skip('no GPU device');
  if (!await decodesSound(host)) return t.skip('engine built without FFmpeg');
  const project = (clip, layer = {}, extra = {}) => ({ id: 'p', width: 32, height: 16, bpm: 120, masterOpacity: 1, masterVolume: 1, crossfader: 0.5, decks: [{ id: DECK }], groups: [], effects: [],
    layers: [{ id: 'l', opacity: 1, volume: 1, blend: 'normal', effects: [], clips: { [DECK]: [{ name: 'c', opacity: 1, volume: 1, effects: [], duration: 4, ...clip }] }, ...layer }], ...extra });
  const play = async (proj, time, voice = {}) => {
    await host.request('project.load', { project: proj });
    await host.request('test.render', { now: 1, voices: [{ layerId: 'l', clipId: proj.layers[0].clips[DECK][0].id, voiceId: 'v', time, rate: 1, direction: 1, playing: true, weight: 1, ...voice }] });
  };
  const listen = async frames => host.request('test.renderAudio', { frames });
  const tones = { id: 'a', kind: 'audio', path: wav };
  // A tone at the playhead, at its level.
  await play(project(tones), 0.5);
  await listen(2400);  // the gain glides in (12 ms)
  let block = await listen(9600);
  let left = analyse(block.samples, 0), right = analyse(block.samples, 1);
  assert.ok(Math.abs(left.hz - 440) < 10 && Math.abs(right.hz - 440) < 10, `${left.hz} Hz`);
  assert.ok(Math.abs(left.rms - 0.25 / Math.SQRT2) < 0.02, `rms ${left.rms}`);
  assert.equal(block.voices, 1);
  assert.ok(Math.abs(block.master.peak[0] - left.peak) < 1e-6 && block.layers.l);
  // The transport moves the voice: past two seconds it plays the second tone.
  await play(project(tones), 2.5);
  await listen(9600);
  left = analyse((await listen(9600)).samples, 0);
  assert.ok(Math.abs(left.hz - 880) < 15, `after the jump ${left.hz} Hz`);
  // Clip volume and layer volume multiply.
  await play(project({ ...tones, volume: 0.5 }, { volume: 0.5 }), 0.5);
  await listen(4800);
  left = analyse((await listen(9600)).samples, 0);
  assert.ok(Math.abs(left.rms - 0.25 / 4 / Math.SQRT2) < 0.01, `quarter ${left.rms}`);
  // Layer pan hard left: the right channel goes into the left (equal power).
  await play(project(tones, { pan: -1 }), 0.5);
  await listen(4800);
  block = await listen(9600);
  left = analyse(block.samples, 0);
  right = analyse(block.samples, 1);
  assert.ok(right.rms < 0.005 && Math.abs(left.rms - 0.5 / Math.SQRT2) < 0.03, `pan ${left.rms} ${right.rms}`);
  // A bypassed layer is silent; so is useAudio false and a paused voice.
  for (const [proj, voice, what] of [[project(tones, { bypass: true }), {}, 'bypass'], [project({ ...tones, useAudio: false }), {}, 'useAudio'], [project(tones), { playing: false }, 'paused']]) {
    await play(proj, 0.5, voice);
    await listen(9600);
    assert.ok(analyse((await listen(4800)).samples, 0).rms < 0.002, what);
  }
  // Master volume 8 drives the limiter: the peak stays near -1 dB.
  await play(project(tones, {}, { masterVolume: 4 }), 0.5);
  await listen(4800);
  block = await listen(9600);
  // Chrome's DynamicsCompressor settles at 0.966 here (limit plus make-up gain).
  assert.ok(Math.abs(block.master.peak[0] - 0.966) < 0.03, `limited ${block.master.peak[0]}`);
  // A movie's own soundtrack (AAC in MP4).
  await play(project({ id: 'm', kind: 'video', path: movie, duration: 3 }), 1);
  await listen(4800);
  left = analyse((await listen(9600)).samples, 0);
  assert.ok(Math.abs(left.hz - 660) < 15 && left.rms > 0.05, `soundtrack ${left.hz} Hz ${left.rms}`);
  // media.prepare tells a sound's length, and refuses what is not one.
  const info = await host.request('media.prepare', { clip: { id: 'a', kind: 'audio', path: wav } });
  assert.ok(Math.abs(info.duration - 4) < 0.01 && info.hasAudio, JSON.stringify(info));
  await assert.rejects(host.request('media.prepare', { clip: { id: 'x', kind: 'audio', path: path.join(folder, 'missing.wav') } }), /FFmpeg cannot open/);
  // Clips as projects store them, every field present (sequenceFps null).
  for (const [kind, file] of [['audio', wav], ['video', movie]]) {
    const stored = createClip(kind, { name: 'stored', path: file });
    assert.equal(stored.sequenceFps, null);
    await play(project(stored), 1);
    await listen(4800);
    assert.ok(analyse((await listen(9600)).samples, 0).rms > 0.05, `a stored ${kind} clip sounds`);
  }
  // A missing file is reported once, not thrown.
  await host.request('project.load', { project: project({ id: 'x', kind: 'audio', path: path.join(folder, 'missing.wav') }) });
  const rendered = await host.request('test.render', { now: 1, voices: [{ layerId: 'l', clipId: 'x', voiceId: 'x', time: 0, rate: 1, playing: true, weight: 1 }] });
  assert.ok(rendered.errors.some(error => /^audio:/.test(error)), JSON.stringify(rendered.errors));
});

test('audio.config plays the mix on the default output and stops it', { skip: !binary && 'native engine not built', timeout: 60000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') return t.skip('no GPU device');
  let reply;
  try { reply = await host.request('audio.config', { outputDevice: 'default', bufferFrames: 960 }); }
  catch (error) { return t.skip(`no audio output here: ${error.message}`); }
  assert.equal(reply.active, true);
  assert.equal(reply.sampleRate, 48000);
  assert.ok(reply.latency > 0 && reply.latency < 1, `latency ${reply.latency}`);
  await new Promise(resolve => setTimeout(resolve, 300));
  const state = await host.request('test.state', {});
  assert.equal(state.audio.output, true);
  assert.ok(state.audio.written > 4800, `${state.audio.written} frames written`);
  await assert.rejects(host.request('test.renderAudio', { frames: 100 }), /audio device off/);
  assert.equal((await host.request('audio.config', { outputDevice: null })).active, false);
  // Any connected output can be chosen by its id; one that is gone says so.
  const { audioOutputs } = await host.request('live.sources', {});
  const same = audioOutputs.find(item => item.name === reply.device);
  assert.ok(same, `${reply.device} is listed`);
  assert.equal((await host.request('audio.config', { outputDevice: same.id })).device, reply.device);
  await assert.rejects(host.request('audio.config', { outputDevice: '{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}' }), /not connected/);
  assert.equal((await host.request('audio.config', { outputDevice: null })).active, false);
  assert.equal((await host.request('test.state', {})).audio.output, false);
});

test('a waveform shows where a file is loud', { skip, timeout: 60000 }, async t => {
  const folder = await mkdtemp(path.join(os.tmpdir(), 'prism-engine-wave-'));
  let host = null;
  t.after(async () => { await host?.stop(); await rm(folder, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }); });
  // A second of silence, then a second of sound; and a movie without sound.
  const wav = path.join(folder, 'half.wav'), silent = path.join(folder, 'silent.mp4');
  await promisify(execFile)(ffmpeg, ['-hide_banner', '-loglevel', 'error', '-y', '-filter_complex', 'anullsrc=r=48000:cl=stereo:d=1[a];sine=f=440:r=48000:d=1,pan=stereo|c0=c0|c1=c0[b];[a][b]concat=n=2:v=0:a=1[out]', '-map', '[out]', wav]);
  await promisify(execFile)(ffmpeg, ['-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', 'color=red:s=32x32:d=0.2:r=10', '-c:v', 'libx264', '-pix_fmt', 'yuv420p', silent]);
  host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  if (hello.backend === 'none' || !await decodesSound(host)) return t.skip('this engine does not decode sound');
  const ask = async file => { for (;;) { const reply = await host.request('audio.waveform', { path: file }); if (!reply.pending) return [...Buffer.from(reply.peaks, 'base64')]; await new Promise(resolve => setTimeout(resolve, 20)); } };
  const peaks = await ask(wav);
  assert.equal(peaks.length, 256);
  assert.ok(peaks.slice(0, 126).every(value => value === 0), 'silence first');
  assert.ok(peaks.slice(130, 255).every(value => value > 240), 'then sound');
  await assert.rejects(ask(silent), /audio|sound/i);
  await assert.rejects(ask(path.join(folder, 'gone.wav')));
});
