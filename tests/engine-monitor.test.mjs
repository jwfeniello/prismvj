// Monitor frames from the native engine into an Electron window through
// Electron's experimental sharedTexture API (milestone 1A spike): the engine
// renders, copies the frame into a shared NT-handle texture and duplicates the
// handle into Electron main; main imports it and sends it to a hidden window,
// whose preload reads the VideoFrame back. Windows only; needs the engine with
// its GPU layer.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { spawn } from 'node:child_process';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import electronBinary from 'electron';

const require = createRequire(import.meta.url);
const { resolveEngineBinary } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const root = path.resolve(fileURLToPath(new URL('..', import.meta.url)));
const skip = process.platform !== 'win32' ? 'shared NT handles are Windows only' : !binary ? 'native engine not built' : false;

const W = 64, H = 32, FRAMES = 30;

const main = `
const { app, BrowserWindow, ipcMain, sharedTexture } = require('electron');
const fs = require('node:fs');
const path = require('node:path');
const { EngineHost } = require(${JSON.stringify(path.join(root, 'electron', 'engine-host.cjs'))});
const out = process.env.PRISM_MONITOR_OUT;
const W = ${W}, H = ${H}, FRAMES = ${FRAMES};
const fragment = '#version 300 es\\nprecision highp float;\\nin vec2 uv; out vec4 frag;\\nuniform float uFrame;\\n' +
  'void main() { frag = vec4(floor(uv.x * 64.0) / 63.0, floor(uv.y * 32.0) / 31.0, uFrame / 255.0, 1.0); }';
app.whenReady().then(async () => {
  const host = new EngineHost({ binary: process.env.PRISM_ENGINE_PATH, testMode: true });
  const result = { frames: [] };
  try {
    const hello = await host.start();
    result.backend = hello.backend; result.adapter = hello.adapter;
    if (hello.backend === 'none') throw new Error('no GPU device');
    const window = new BrowserWindow({ show: false, width: 200, height: 120, webPreferences: { preload: path.join(__dirname, 'preload.cjs'), sandbox: false } });
    const ready = new Promise(resolve => ipcMain.once('ready', resolve));
    await window.loadURL('data:text/html,<p>monitor</p>');
    await ready;
    let released = 0;
    for (let i = 0; i < FRAMES; i++) {
      const started = performance.now();
      const rendered = await host.request('test.renderComponent', { component: 'shader', width: W, height: H, fragment, uniforms: { uFrame: i * 8 }, monitor: true });
      const engineDone = performance.now();
      const handle = Buffer.alloc(8);
      handle.writeBigUInt64LE(BigInt(rendered.monitor.handle));
      const slot = rendered.monitor.slot;
      const imported = sharedTexture.importSharedTexture({
        textureInfo: { pixelFormat: 'rgba', codedSize: { width: W, height: H }, visibleRect: { x: 0, y: 0, width: W, height: H }, handle: { ntHandle: handle } },
        allReferencesReleased: () => { released++; host.request('monitor.release', { slot }).catch(() => {}); },
      });
      const received = new Promise(resolve => ipcMain.once('pixels', (_event, data) => resolve(data)));
      await sharedTexture.sendSharedTexture({ frame: window.webContents.mainFrame, importedSharedTexture: imported });
      imported.release();
      const data = await received;
      const shown = performance.now();
      result.frames.push({ slot, engineMs: engineDone - started, totalMs: shown - started, publishMs: rendered.monitor.ms, format: data.format,
        expected: rendered.pixels, received: Buffer.from(data.pixels).toString('base64'), error: data.error });
    }
    await new Promise(resolve => setTimeout(resolve, 200));
    result.released = released;
  } catch (error) { result.error = String(error && error.stack || error); }
  fs.writeFileSync(out, JSON.stringify(result));
  await host.stop();
  app.quit();
});
`;

const preload = `
const { ipcRenderer, sharedTexture } = require('electron');
sharedTexture.setSharedTextureReceiver(async ({ importedSharedTexture }) => {
  const frame = importedSharedTexture.getVideoFrame();
  try {
    const pixels = new Uint8Array(frame.codedWidth * frame.codedHeight * 4);
    await frame.copyTo(pixels, { format: 'RGBA' });
    ipcRenderer.send('pixels', { format: frame.format, pixels });
  } catch (error) {
    ipcRenderer.send('pixels', { format: frame.format, pixels: new Uint8Array(0), error: String(error) });
  } finally {
    frame.close();
    importedSharedTexture.release();
  }
});
ipcRenderer.send('ready');
`;

test('engine frames reach an Electron window through shared textures', { skip, timeout: 90000 }, async t => {
  const folder = await mkdtemp(path.join(os.tmpdir(), 'prism-monitor-'));
  t.after(() => rm(folder, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 }));
  await writeFile(path.join(folder, 'package.json'), JSON.stringify({ name: 'prism-monitor-fixture', main: 'main.cjs' }));
  await writeFile(path.join(folder, 'main.cjs'), main);
  await writeFile(path.join(folder, 'preload.cjs'), preload);
  const out = path.join(folder, 'result.json');
  const env = { ...process.env, PRISM_MONITOR_OUT: out, PRISM_ENGINE_PATH: binary };
  delete env.ELECTRON_RUN_AS_NODE;
  const code = await new Promise((resolve, reject) => {
    const child = spawn(electronBinary, [folder], { env, windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'] });
    let stderr = '';
    child.stderr.on('data', chunk => { stderr = (stderr + chunk).slice(-8000); });
    const timer = setTimeout(() => { child.kill(); reject(new Error(`fixture timed out: ${stderr}`)); }, 80000);
    child.on('exit', value => { clearTimeout(timer); resolve(value); });
  });
  const result = JSON.parse(await readFile(out, 'utf8'));
  assert.equal(code, 0);
  if (result.error === 'Error: no GPU device') { t.skip('no GPU device'); return; }
  assert.equal(result.error, undefined, result.error);
  assert.equal(result.frames.length, FRAMES);
  for (const frame of result.frames) {
    assert.equal(frame.error, undefined, frame.error);
    const expected = Buffer.from(frame.expected, 'base64'), received = Buffer.from(frame.received, 'base64');
    assert.equal(received.length, W * H * 4);
    // The engine reads back bottom row first; the VideoFrame is top row first.
    let worst = 0;
    for (let y = 0; y < H; y++) {
      for (let x = 0; x < W * 4; x++) worst = Math.max(worst, Math.abs(expected[(H - 1 - y) * W * 4 + x] - received[y * W * 4 + x]));
    }
    assert.ok(worst <= 1, `frame from slot ${frame.slot} differs by ${worst}`);
  }
  assert.ok(result.released >= FRAMES - 3, `only ${result.released} of ${FRAMES} imports were released`);
  const median = values => [...values].sort((a, b) => a - b)[Math.floor(values.length / 2)];
  t.diagnostic(`${result.adapter}: engine render + publish ${median(result.frames.map(f => f.engineMs)).toFixed(2)} ms (publish ${median(result.frames.map(f => f.publishMs)).toFixed(3)} ms), engine to pixels in the window ${median(result.frames.map(f => f.totalMs)).toFixed(2)} ms (medians of ${FRAMES})`);
});
