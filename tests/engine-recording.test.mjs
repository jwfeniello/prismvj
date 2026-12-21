// record.start / record.stop in the native engine (engine/src/media/recorder.cpp):
// the program and its sound in H.264, ProRes and HAP files, checked with
// ffprobe and by decoding them; skipped frames, errors, and what is left
// when the engine is killed.
import test from 'node:test';
import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { createRequire } from 'node:module';
import { existsSync } from 'node:fs';
import { mkdtemp, readdir, rm } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { promisify } from 'node:util';
import { createClip } from '../reference/model.js';
import { decodesSound, tones, writeWav } from './audio-fixtures.mjs';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('./engine-host.cjs');
const { discoverExecutable } = require('../reference/node/media-converter.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const run = (file, args, options = {}) => promisify(execFile)(file, args, { windowsHide: true, maxBuffer: 64 * 1024 * 1024, ...options });
const W = 64, H = 32, RECORD_FINISHED = 16;

test('the program is recorded with its sound, in every format', { skip: !binary && 'native engine not built', timeout: 120000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  let stopped = false;
  t.after(async () => { if (!stopped) await host.stop(); });
  if (hello.backend === 'none') return t.skip('no GPU device');
  if (!await decodesSound(host)) return t.skip('engine built without FFmpeg');
  let ffmpeg, ffprobe;
  try { ffmpeg = await discoverExecutable('ffmpeg'); ffprobe = await discoverExecutable('ffprobe'); } catch { return t.skip('ffmpeg and ffprobe not found'); }
  const folder = await mkdtemp(path.join(os.tmpdir(), 'prism-engine-recording-'));
  t.after(() => rm(folder, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }));
  const finished = new Map();
  let arrived = () => {};
  host.on('message', message => { if (message.type === RECORD_FINISHED) { finished.set(path.basename(message.body.path), message.body); arrived(); } });
  const result = async name => { while (!finished.has(name)) await new Promise(resolve => { arrived = resolve; }); return finished.get(name); };

  const sound = createClip('audio', { id: 'tone', name: 'tone', path: await writeWav(path.join(folder, 'tone.wav'), 4, tones([440, 0.5])), duration: 4 });
  const solid = color => ({ id: `p-${color}`, width: W, height: H, bpm: 120, masterOpacity: 1, crossfader: 0.5, decks: [{ id: 'd' }], groups: [], effects: [], layers: [
    { id: 'v', name: 'v', opacity: 1, volume: 1, blend: 'normal', effects: [], clips: { d: [{ id: 'c', name: 'c', kind: 'source', source: 'solid', color, params: {}, opacity: 1, duration: 8, effects: [] }] } },
    { id: 'a', name: 'a', opacity: 1, volume: 1, blend: 'normal', effects: [], clips: { d: [sound] } }] });
  const render = now => host.request('test.render', { now, voices: [{ layerId: 'v', clipId: 'c', voiceId: 'c', time: now, weight: 1 }, { layerId: 'a', clipId: 'tone', voiceId: 'tone', time: now % 4, rate: 1, weight: 1 }] });
  await assert.rejects(host.request('record.start', { path: path.join(folder, 'x.mp4') }), /rendered frame/);
  await host.request('media.prepare', { clip: sound });
  await host.request('project.load', { project: solid('#ff0000') });
  await render(0);
  await assert.rejects(host.request('record.start', { path: 'x.mp4' }), /absolute/);
  await assert.rejects(host.request('record.start', { path: path.join(folder, 'x.mov') }), /\.mp4/);
  await assert.rejects(host.request('record.start', { path: path.join(folder, 'x.mp4'), format: 'vhs' }), /format/);
  await assert.rejects(host.request('record.stop', {}), /Nothing is being recorded/);

  const probe = async file => JSON.parse((await run(ffprobe, ['-v', 'error', '-count_frames', '-show_streams', '-of', 'json', file])).stdout).streams;
  const picture = async (file, index) => {
    const { stdout } = await run(ffmpeg, ['-hide_banner', '-loglevel', 'error', '-nostdin', '-i', file, '-vf', `select=eq(n\\,${index})`, '-frames:v', '1', '-f', 'rawvideo', '-pix_fmt', 'rgb24', 'pipe:1'], { encoding: 'buffer' });
    return [...stdout.subarray((16 * W + 32) * 3, (16 * W + 32) * 3 + 3)];
  };
  const near = (actual, expected, message) => assert.ok(actual.every((value, i) => Math.abs(value - expected[i]) <= 12), `${message}: ${actual}`);
  let time = 1;
  for (const [format, extension, codec, soundCodec] of [['h264', 'mp4', 'h264', 'aac'], ['prores', 'mov', 'prores', 'pcm_s16le'], ['hap', 'mov', 'hap', 'pcm_s16le']]) {
    const file = path.join(folder, `Aufnahme ü ${format}.${extension}`);
    await host.request('project.load', { project: solid('#ff0000') });
    const started = await host.request('record.start', { path: file, format, fps: 10 });
    assert.deepEqual([started.width, started.height, started.fps], [W, H, 10]);
    await assert.rejects(host.request('record.start', { path: path.join(folder, 'second.mp4') }), /already running/);
    // One second of red, then blue; the engine stalls for 0.3 s in between and
    // renders faster than the recording's rate at the end.
    for (let i = 0; i < 10; i++) await render(time + i * 0.1);
    await host.request('project.load', { project: solid('#0000ff') });
    for (const at of [1.3, 1.4, 1.45, 1.5, 1.6, 1.7, 1.8, 1.9]) await render(time + at);
    assert.equal((await host.request('test.state', {})).recording.path, file);
    assert.equal((await host.request('record.stop', {})).path, file);
    const done = await result(path.basename(file));
    assert.equal(done.error, null, done.error);
    assert.equal(done.path, file);
    assert.equal(done.dropped, 0);
    assert.equal(done.frames, 20, 'skipped frames repeat the one before');
    assert.ok(Math.abs(done.seconds - 2) < 1e-9);
    const streams = await probe(file), video = streams.find(stream => stream.codec_type === 'video'), audio = streams.find(stream => stream.codec_type === 'audio');
    assert.deepEqual([video.codec_name, video.width, video.height, video.nb_read_frames, video.r_frame_rate], [codec, W, H, '20', '10/1']);
    near(await picture(file, 2), [255, 0, 0], `${format} starts red`);
    near(await picture(file, 11), [255, 0, 0], `${format} holds the last picture`);
    near(await picture(file, 17), [0, 0, 255], `${format} ends blue`);
    assert.deepEqual([audio.codec_name, audio.sample_rate, audio.channels], [soundCodec, '48000', 2]);
    assert.ok(Math.abs(Number(audio.duration) - 1.9) < 0.08, `sound lasts ${audio.duration} s`);
    const level = (await run(ffmpeg, ['-hide_banner', '-nostdin', '-i', file, '-af', 'volumedetect', '-vn', '-f', 'null', '-'])).stderr.match(/max_volume: (-?[\d.]+) dB/);
    assert.ok(Number(level[1]) > -12 && Number(level[1]) < 0.5, `the tone is in it: ${level[1]} dB`);
    time += 3;
  }
  // Without sound, and with nothing left behind.
  const silent = path.join(folder, 'silent.mp4');
  await host.request('record.start', { path: silent, fps: 25, audio: false });
  for (let i = 0; i < 5; i++) await render(time + i * 0.04);
  await host.request('record.stop', {});
  assert.equal((await result('silent.mp4')).error, null);
  assert.deepEqual((await probe(silent)).map(stream => stream.codec_type), ['video']);
  // Stopped before any frame: an error, and no file.
  await host.request('record.start', { path: path.join(folder, 'empty.mp4') });
  await host.request('record.stop', {});
  assert.match((await result('empty.mp4')).error, /No frame/);
  assert.equal(existsSync(path.join(folder, 'empty.mp4')), false);
  assert.deepEqual((await readdir(folder)).filter(name => name.endsWith('.part')), []);
  // An engine that is killed leaves what it recorded, playable, in the hidden file.
  const last = path.join(folder, 'last.mp4'), part = path.join(folder, '.last.mp4.part');
  await host.request('record.start', { path: last, fps: 10 });
  for (let i = 0; i < 60; i++) await render(time + 1 + i * 0.1);
  for (const deadline = Date.now() + 10000; (await host.request('test.state', {})).recording.frames < 60;) { assert.ok(Date.now() < deadline); await render(time + 6.9); await new Promise(resolve => setTimeout(resolve, 20)); }  // pictures come back with later frames
  await host.stop();
  stopped = true;
  assert.equal(existsSync(last), false);
  const left = (await probe(part)).find(stream => stream.codec_type === 'video');
  assert.ok(Number(left.nb_read_frames) >= 20, `${left.nb_read_frames} of 60 frames`);
});
