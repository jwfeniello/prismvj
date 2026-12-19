// Native media (docs/cpp-port-plan.md, milestone 1D): FFmpeg movies when the
// engine has it, and what plays without it: numbered image sequences read in place, and GIF features the browser
// fixture in engine.webgl.test.mjs does not reach (restore-previous disposal,
// interlacing, local palettes). HAP and DXV are covered by
// gpu-video.webgl.test.mjs in native mode.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { mkdtemp, mkdir, writeFile, rm } from 'node:fs/promises';
import { rmSync } from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { execFile } from 'node:child_process';
import { promisify } from 'node:util';
import { encodePNG } from '../scripts/png.mjs';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('../electron/engine-host.cjs');
const { discoverExecutable } = require('../electron/media-converter.cjs');
const ffmpeg = await discoverExecutable('ffmpeg').catch(() => null);
const binary = resolveEngineBinary({ resourcesPath: null });
const skip = !binary && 'native engine not built';
const W = 32, H = 16, DECK = 'deck-1';
const folder = await mkdtemp(path.join(os.tmpdir(), 'prism-engine-media-'));
process.on('exit', () => rmSync(folder, { recursive: true, force: true }));

async function start(t) {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') { t.skip('engine built without a GPU device'); return null; }
  return host;
}

const project = clip => ({ id: 'media', width: W, height: H, speed: 1, bpm: 120, masterOpacity: 1, masterVolume: 0, crossfader: 0.5,
  decks: [{ id: DECK, name: 'Deck' }], selectedDeckId: DECK, groups: [], effects: [],
  layers: [{ id: 'l1', name: 'l1', opacity: 1, volume: 0, blend: 'normal', group: 'none', effects: [], clips: { [DECK]: [clip] } }] });
const mediaClip = extra => ({ id: 'm', name: 'm', opacity: 1, volume: 0, useAudio: false, speed: 1, direction: 1, scale: 1, effects: [], fit: 'stretch', ...extra });

async function show(host, clip, voice) {
  await host.request('project.load', { project: project(clip) });
  const rendered = await host.request('test.render', { now: 1, voices: [{ layerId: 'l1', clipId: clip.id, voiceId: clip.id, weight: 1, ...voice }] });
  const pixels = Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64');
  // Memory row 0 is the bottom of the output.
  const at = (x, y) => [...pixels.subarray(((H - 1 - y) * W + x) * 4, ((H - 1 - y) * W + x) * 4 + 3)];
  return { at, errors: rendered.errors };
}

const solidPng = ([r, g, b, a = 255], width = 8, height = 4) => encodePNG(width, height, Buffer.from(Array.from({ length: width * height }, () => [r, g, b, a]).flat()));
const COLORS = [[255, 0, 0], [0, 255, 0], [0, 0, 255], [255, 255, 0], [0, 255, 255]];

test('image sequences play numbered stills in place at their frame rate', { skip, timeout: 60000 }, async t => {
  const host = await start(t);
  if (!host) return;
  const padded = path.join(folder, 'padded');
  await mkdir(padded);
  // Frames 7..11; an unrelated still and a gap after 11 are not part of the run.
  for (let i = 0; i < COLORS.length; i++) await writeFile(path.join(padded, `shot.${String(7 + i).padStart(4, '0')}.png`), solidPng(COLORS[i]));
  await writeFile(path.join(padded, 'shot.0013.png'), solidPng([255, 255, 255]));
  await writeFile(path.join(padded, 'notes.0001.txt'), 'not a frame');
  const first = path.join(padded, 'shot.0007.png');
  const info = await host.request('media.prepare', { clip: { id: 'm', kind: 'video', path: first, sequenceFps: 10 } });
  assert.deepEqual(info, { nativeWidth: 8, nativeHeight: 4, hasAlpha: false, frames: 5, duration: 0.5, frameRate: 10 });
  const clip = mediaClip({ kind: 'video', path: first, sequenceFps: 10, duration: 0.5 });
  for (const [time, index] of [[0, 0], [0.099, 0], [0.1, 1], [0.25, 2], [0.45, 4], [5, 4], [-1, 0]]) {
    const { at, errors } = await show(host, clip, { time, position: 0 });
    assert.deepEqual(errors, []);
    assert.deepEqual(at(16, 8), COLORS[index], `time ${time} shows frame ${index}`);
  }
  // Without a time the clip position picks the frame.
  assert.deepEqual((await show(host, clip, { position: 0.5 })).at(3, 3), COLORS[2]);
  const state = (await host.request('test.state', {})).sequences.m;
  assert.equal(state.frames, 5); assert.equal(state.start, 7); assert.equal(state.presented, 2);

  // Opening from a frame in the middle finds the whole run; unpadded names
  // run past their width (img_9, img_10, img_11).
  const unpadded = path.join(folder, 'unpadded');
  await mkdir(unpadded);
  for (let i = 0; i < 3; i++) await writeFile(path.join(unpadded, `img_${9 + i}.png`), solidPng([...COLORS[i], 128]));
  const middle = mediaClip({ id: 'u', kind: 'video', path: path.join(unpadded, 'img_10.png'), sequenceFps: 30 });
  const reply = await host.request('media.prepare', { clip: { id: 'u', kind: 'video', path: middle.path, sequenceFps: 30 } });
  assert.equal(reply.frames, 3); assert.equal(reply.hasAlpha, true);
  assert.deepEqual((await show(host, middle, { time: 0.07 })).at(16, 8).map(v => Math.round(v / 8)), COLORS[2].map(v => Math.round(v * 128 / 255 / 8)), 'frame 3 of 3, half transparent over black');

  // A frame deleted after opening keeps the last good one and reports the file once.
  await rm(path.join(padded, 'shot.0010.png'));
  const shown = await show(host, clip, { time: 0.35 });
  assert.equal(shown.errors.length, 1); assert.match(shown.errors[0], /shot\.0010\.png/);
  assert.deepEqual(shown.at(16, 8), COLORS[2], 'the frame shown before (index 2) stays');

  // A lone numbered still is not a sequence.
  const lone = path.join(folder, 'lone_0001.png');
  await writeFile(lone, solidPng([1, 2, 3]));
  await assert.rejects(host.request('media.prepare', { clip: { id: 'l', kind: 'video', path: lone, sequenceFps: 25 } }), /No numbered image sequence/);
  await host.request('media.remove', { clipId: 'm' });
  assert.equal((await host.request('test.state', {})).sequences.m, undefined);
});

// A GIF writer for test frames: LZW with a clear code before every pixel, so
// codes never grow past minimum size + 1.
function gif(width, height, frames, globalPalette) {
  const bytes = [...Buffer.from('GIF89a'), width & 255, width >> 8, height & 255, height >> 8, 0xf1, 0, 0, ...globalPalette];
  for (const frame of frames) {
    const packed = (frame.disposal << 2) | (frame.transparent != null ? 1 : 0);
    bytes.push(0x21, 0xf9, 4, packed, frame.delay ?? 10, 0, frame.transparent ?? 0, 0);
    const local = frame.palette ? 0x80 | 1 : 0;
    bytes.push(0x2c, frame.left & 255, frame.left >> 8, frame.top & 255, frame.top >> 8, frame.width & 255, frame.width >> 8, frame.height & 255, frame.height >> 8, local | (frame.interlaced ? 64 : 0));
    if (frame.palette) bytes.push(...frame.palette);
    // Rows in file order: interlaced files store passes 0/8, 4/8, 2/4, 1/2.
    const order = frame.interlaced ? [[0, 8], [4, 8], [2, 4], [1, 2]].flatMap(([from, step]) => { const rows = []; for (let y = from; y < frame.height; y += step) rows.push(y); return rows; }) : [...Array(frame.height).keys()];
    const indices = order.flatMap(y => frame.pixels.slice(y * frame.width, (y + 1) * frame.width));
    bytes.push(2);
    const codes = indices.flatMap(value => [4, value]).concat(5), data = [];
    let bits = 0, count = 0;
    for (const code of codes) { bits |= code << count; count += 3; while (count >= 8) { data.push(bits & 255); bits >>>= 8; count -= 8; } }
    if (count) data.push(bits & 255);
    for (let i = 0; i < data.length; i += 255) bytes.push(Math.min(255, data.length - i), ...data.slice(i, i + 255));
    bytes.push(0);
  }
  bytes.push(0x3b);
  return Buffer.from(bytes);
}

test('GIFs composite restore-previous disposal, interlaced rows and local palettes', { skip, timeout: 60000 }, async t => {
  const host = await start(t);
  if (!host) return;
  // Palette: 0 black, 1 red, 2 green, 3 blue.
  const palette = [0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255];
  const file = path.join(folder, 'features.gif');
  await writeFile(file, gif(4, 4, [
    // 0: red background.
    { left: 0, top: 0, width: 4, height: 4, disposal: 1, pixels: Array(16).fill(1) },
    // 1: a green top-left 2x2 patch that is undone (restore previous) afterwards.
    { left: 0, top: 0, width: 2, height: 2, disposal: 3, pixels: Array(4).fill(2), delay: 20 },
    // 2: interlaced rows (row y is blue when y is odd, green when even) on
    // the right half, drawn with a local palette that swaps green and blue,
    // leaving the top-left red again.
    { left: 2, top: 0, width: 2, height: 4, disposal: 1, interlaced: true, palette: [0, 0, 0, 255, 0, 0, 0, 0, 255, 0, 255, 0],
      pixels: [0, 1, 2, 3].flatMap(y => Array(2).fill(y % 2 ? 2 : 3)) },
  ], palette));
  const info = await host.request('media.prepare', { clip: { id: 'g', kind: 'image', path: file } });
  assert.ok(Math.abs(info.duration - 0.4) < 1e-9, 'delays 100 + 200 + 100 ms');
  assert.deepEqual({ ...info, duration: 0.4 }, { nativeWidth: 4, nativeHeight: 4, hasAlpha: false, frames: 3, duration: 0.4 });
  const clip = mediaClip({ id: 'g', kind: 'image', path: file, duration: 0.4 });
  // Output pixel centres for GIF pixels: x 0..3 -> 4, 12, 20, 28; y 0..3 -> 2, 6, 10, 14.
  // Sampling is linear, so a sample mixes a little of the neighbouring GIF pixel: keep the dominant colour.
  const gifPixel = (at, x, y) => at(4 + x * 8, 2 + y * 4).map(value => value > 127 ? 255 : 0);
  const red = [255, 0, 0], green = [0, 255, 0], blue = [0, 0, 255];
  let { at, errors } = await show(host, clip, { time: 0.05 });
  assert.deepEqual(errors, []);
  assert.deepEqual(gifPixel(at, 0, 0), red);
  ({ at } = await show(host, clip, { time: 0.15 }));
  assert.deepEqual([gifPixel(at, 0, 0), gifPixel(at, 1, 1), gifPixel(at, 2, 0)], [green, green, red]);
  ({ at } = await show(host, clip, { time: 0.35 }));
  assert.deepEqual([gifPixel(at, 0, 0), gifPixel(at, 1, 1)], [red, red], 'restore previous undoes frame 1');
  assert.deepEqual([0, 1, 2, 3].map(y => gifPixel(at, 3, y)), [green, blue, green, blue], 'interlaced rows land in order with the local palette');
  // Seeking back restarts composition from the first frame.
  ({ at } = await show(host, clip, { time: 0.15 }));
  assert.deepEqual(gifPixel(at, 0, 0), green);
  const state = (await host.request('test.state', {})).gifs.g;
  assert.equal(state.currentIndex, 1);
  await host.request('media.remove', { clipId: 'g' });
  assert.equal((await host.request('test.state', {})).gifs.g, undefined);
});

// FFmpeg decoding (built with PRISM_FFMPEG_DIR): an H.264 movie whose first
// second is red over blue and whose second second is green, read forwards and
// after seeking back, with the top row at the top.
test('H.264 movies decode through FFmpeg, in order and after seeking', { skip: skip || (!ffmpeg && 'ffmpeg not found'), timeout: 60000 }, async t => {
  const movie = path.join(folder, 'h264.mp4');
  await promisify(execFile)(ffmpeg, ['-hide_banner', '-loglevel', 'error', '-nostdin', '-y', '-filter_complex',
    `color=red:s=${W}x${H / 2}:r=30:d=1[a];color=blue:s=${W}x${H / 2}:r=30:d=1[b];[a][b]vstack[top];color=green:s=${W}x${H}:r=30:d=1[g];[top][g]concat=n=2:v=1[out]`,
    '-map', '[out]', '-c:v', 'libx264', '-pix_fmt', 'yuv420p', movie]);
  const host = await start(t);
  if (!host) return;
  let info;
  try { info = await host.request('media.prepare', { clip: { id: 'f', kind: 'video', path: movie } }); }
  catch (error) { if (/built without/.test(error.message)) return t.skip('engine built without FFmpeg'); throw error; }
  assert.equal(info.codec, 'ffmpeg:h264');
  assert.deepEqual([info.nativeWidth, info.nativeHeight, info.frames, info.frameRate], [W, H, 60, 30]);
  const clip = mediaClip({ id: 'f', kind: 'video', path: movie, duration: 2 });
  const near = (actual, expected) => actual.every((value, i) => Math.abs(value - expected[i]) <= 24);
  const frameAt = async time => show(host, clip, { time, position: time / 2 });
  let frame = await frameAt(0.5);
  assert.deepEqual(frame.errors, []);
  assert.ok(near(frame.at(W / 2, 2), [255, 0, 0]), `top ${frame.at(W / 2, 2)}`);
  assert.ok(near(frame.at(W / 2, H - 3), [0, 0, 255]), `bottom ${frame.at(W / 2, H - 3)}`);
  frame = await frameAt(1.5);
  assert.ok(near(frame.at(W / 2, H / 2), [0, 128, 0]), `green ${frame.at(W / 2, H / 2)}`);
  frame = await frameAt(0.2);  // back again: a seek
  assert.ok(near(frame.at(W / 2, 2), [255, 0, 0]), `after seeking ${frame.at(W / 2, 2)}`);
  await assert.rejects(host.request('media.prepare', { clip: { id: 'n', kind: 'video', path: path.join(folder, 'missing.mp4') } }));
});

test('live rendering prefetches HAP frames on a worker and shows the nearest decoded frame meanwhile', { skip: skip || (!ffmpeg && 'ffmpeg not found'), timeout: 60000 }, async t => {
  const movie = path.join(folder, 'live.mov');
  await promisify(execFile)(ffmpeg, ['-hide_banner', '-loglevel', 'error', '-nostdin', '-y', '-f', 'lavfi', '-i', 'testsrc2=s=64x32:r=10:d=3', '-c:v', 'hap', movie]);
  // --async-compile: live behaviour (no waiting on programs or frames).
  const host = new EngineHost({ binary, testMode: true, extraArgs: ['--async-compile'] });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') return t.skip('engine built without a GPU device');
  const clip = mediaClip({ id: 'v', kind: 'video', path: movie, duration: 3 });
  await host.request('project.load', { project: project(clip) });
  const voice = time => ({ layerId: 'l1', clipId: 'v', voiceId: 'v', weight: 1, time, rate: 1, direction: 1, playing: true });
  const state = async () => (await host.request('test.state', {})).videos.v;
  const flush = () => host.request('test.flushPrograms', {});
  await flush();
  const until = async (check, what) => {
    for (const deadline = Date.now() + 10000; Date.now() < deadline;) { if (check(await state())) return; await new Promise(resolve => setTimeout(resolve, 20)); }
    assert.fail(`timed out waiting for ${what}: ${JSON.stringify(await state())}`);
  };
  await host.request('test.render', { now: 0, voices: [voice(0.05)] });
  assert.deepEqual((await state()).wanted, [0, 1, 2, 3, 4, 5, 6], 'the frame and six ahead');
  await until(video => [0, 1, 2, 3, 4, 5, 6].every(index => video.decoded.includes(index)), 'the prefetch');
  // Backwards near the start wraps to the end of the loop.
  await host.request('test.render', { now: 0.1, voices: [{ ...voice(0.15), direction: -1 }] });
  assert.deepEqual((await state()).wanted, [1, 0, 29, 28, 27, 26, 25]);
  await until(video => video.decoded.includes(25), 'the wrapped prefetch');
  assert.ok((await state()).decoded.length <= 12, 'at most 12 frames stay decoded');
  // A jump far ahead shows the nearest decoded frame first, then the frame itself.
  await host.request('test.render', { now: 0.2, voices: [{ ...voice(2.05), playing: false, rate: 0 }] });
  const jumped = await state();
  assert.deepEqual(jumped.wanted, [20]);
  if (!jumped.decoded.includes(20)) assert.notEqual(jumped.presented, 20, 'no waiting for the decode');
  await until(video => video.decoded.includes(20), 'frame 20');
  await host.request('test.render', { now: 0.3, voices: [{ ...voice(2.05), playing: false, rate: 0 }] });
  assert.equal((await state()).presented, 20);
  assert.equal((await state()).paused, true);
});

test('media above the limit is freed least recently used first, never what the last frame drew', { skip, timeout: 60000 }, async t => {
  const host = new EngineHost({ binary, testMode: true, extraArgs: ['--max-media', '3'] });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') return t.skip('engine built without a GPU device');
  const stills = [];
  for (let i = 0; i < 5; i++) { const file = path.join(folder, `still-${i}.png`); await writeFile(file, solidPng(COLORS[i])); stills.push(file); }
  const state = () => host.request('test.state', {});
  assert.equal((await state()).mediaLimit, 3);
  for (let i = 0; i < 3; i++) await host.request('media.prepare', { clip: { id: `c${i}`, kind: 'image', path: stills[i] } });
  // c0 is on screen; c1 is the least recently used idle entry.
  const shown = await show(host, mediaClip({ id: 'c0', kind: 'image', path: stills[0] }), {});
  assert.deepEqual(shown.at(16, 8), COLORS[0]);
  await host.request('media.prepare', { clip: { id: 'c3', kind: 'image', path: stills[3] } });
  assert.deepEqual((await state()).images, ['c0', 'c2', 'c3'], 'c1 was freed: idle and least recently used');
  await host.request('media.prepare', { clip: { id: 'c4', kind: 'image', path: stills[4] } });
  assert.deepEqual((await state()).images, ['c0', 'c3', 'c4'], 'then c2; c0 stays while on screen');
  // c0 (drawn last frame) survived; drawing it again needs no decode and c3/c4 are there.
  const again = await show(host, mediaClip({ id: 'c0', kind: 'image', path: stills[0] }), {});
  assert.deepEqual(again.errors, []);
  assert.deepEqual(again.at(16, 8), COLORS[0]);
  // A freed clip decodes again on use.
  const back = await show(host, mediaClip({ id: 'c1', kind: 'image', path: stills[1] }), {});
  assert.deepEqual(back.at(16, 8), COLORS[1]);
  assert.deepEqual((await state()).images, ['c0', 'c1', 'c4'], 'c3 made room: c0 was drawn more recently');
});
