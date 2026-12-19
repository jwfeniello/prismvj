// The Electron-side host for the native engine (electron/engine-host.cjs):
// message framing always runs; spawn, handshake and crash restart run when the
// engine is built (PRISM_ENGINE_PATH or engine/build).
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { mkdtemp, mkdir, writeFile, rm } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';

const require = createRequire(import.meta.url);
const { EngineHost, MessageReader, encodeMessage, resolveEngineBinary, COMMANDS } = require('../electron/engine-host.cjs');

const binary = resolveEngineBinary({ resourcesPath: null });
const live = { skip: !binary && 'native engine not built', timeout: 30000 };
// The status block needs the client addon (native/engine-client) for this platform.
const withStatus = { ...live, skip: live.skip || (EngineHost.now() === null && 'engine client addon not built for this platform') };

test('messages survive arbitrary chunking and bad headers are refused', () => {
  const bytes = Buffer.concat([encodeMessage(1, { protocol: 0 }), encodeMessage(2, { id: 3, ok: true, result: { text: 'é' } })]);
  for (const size of [1, 3, 8, 9, bytes.length]) {
    const reader = new MessageReader();
    const out = [];
    for (let offset = 0; offset < bytes.length; offset += size) out.push(...reader.push(bytes.subarray(offset, offset + size)));
    assert.deepEqual(out, [{ type: 1, body: { protocol: 0 } }, { type: 2, body: { id: 3, ok: true, result: { text: 'é' } } }]);
  }
  const reserved = encodeMessage(1, {});
  reserved.writeUInt16LE(1, 6);
  assert.throws(() => new MessageReader().push(reserved), /reserved/);
  const huge = Buffer.alloc(8);
  huge.writeUInt32LE(17 * 1024 * 1024, 0);
  assert.throws(() => new MessageReader().push(huge), /16 MiB/);
});

test('the engine binary is found from the override, the packaged copy and the developer build', async () => {
  const root = await mkdtemp(path.join(os.tmpdir(), 'prism-engine-resolve-'));
  try {
    const exe = process.platform === 'win32' ? 'prism-engine.exe' : 'prism-engine';
    assert.equal(resolveEngineBinary({ env: {}, resourcesPath: path.join(root, 'res'), appRoot: root }), null);
    await mkdir(path.join(root, 'engine', 'build', 'Release'), { recursive: true });
    await writeFile(path.join(root, 'engine', 'build', 'Release', exe), '');
    assert.equal(resolveEngineBinary({ env: {}, resourcesPath: null, appRoot: root }), path.join(root, 'engine', 'build', 'Release', exe));
    await mkdir(path.join(root, 'res', 'engine'), { recursive: true });
    await writeFile(path.join(root, 'res', 'engine', exe), '');
    assert.equal(resolveEngineBinary({ env: {}, resourcesPath: path.join(root, 'res'), appRoot: root }), path.join(root, 'res', 'engine', exe));
    await writeFile(path.join(root, 'custom.exe'), '');
    assert.equal(resolveEngineBinary({ env: { PRISM_ENGINE_PATH: path.join(root, 'custom.exe') }, resourcesPath: path.join(root, 'res'), appRoot: root }), path.join(root, 'custom.exe'));
    assert.equal(resolveEngineBinary({ env: { PRISM_ENGINE_PATH: path.join(root, 'missing.exe') }, resourcesPath: path.join(root, 'res'), appRoot: root }), null);
  } finally { await rm(root, { recursive: true, force: true }); }
});

test('a missing binary fails start without leaving the host running', async () => {
  const host = new EngineHost({ binary: path.join(os.tmpdir(), 'no-such-prism-engine.exe') });
  await assert.rejects(host.start(), /could not be started|exited/);
  assert.equal(host.state, 'stopped');
});

test('the host starts the engine, answers requests and restarts it after a crash', live, async () => {
  const host = new EngineHost({ binary, testMode: true, app: 'test' });
  try {
    const hello = await host.start();
    assert.equal(hello.protocol, 0);
    assert.equal(hello.testMode, true);
    assert.deepEqual(await host.request('test.gpuError'), { error: 0 });
    await assert.rejects(host.request('project.load', { project: {} }), /no layers array|No GPU device|Not implemented/);

    const notice = new Promise(resolve => host.once('engine-error', resolve));
    host.send('view.preview', { path: 'x.mp4' });
    assert.equal((await notice).key, `unimplemented:${COMMANDS['view.preview']}`);

    const firstPid = host.child.pid;
    const restarted = new Promise(resolve => host.once('restarted', resolve));
    const exit = new Promise(resolve => host.once('exit', resolve));
    process.kill(firstPid);
    assert.equal((await exit).expected, false);
    assert.equal((await restarted).protocol, 0);
    assert.notEqual(host.child.pid, firstPid);
    assert.deepEqual(await host.request('test.gpuError'), { error: 0 });
  } finally { await host.stop(); }
  assert.equal(host.state, 'stopped');
  assert.equal(host.child, null);
});

test('the status block carries test-mode frames on the shared clock', withStatus, async () => {
  const host = new EngineHost({ binary, testMode: true });
  try {
    await host.start();
    const before = EngineHost.now();
    assert.equal(typeof before, 'number', 'the engine client addon loads');
    const initial = host.status();
    assert.equal(initial.frame, 0);
    assert.equal(initial.tail, '{}');
    assert.equal((await host.request('test.render', { now: before })).frame, 1);
    assert.equal((await host.request('test.render', { now: before + 0.25 })).frame, 2);
    const status = host.status();
    assert.equal(status.frame, 2);
    assert.equal(status.time, before + 0.25);
    assert.equal(Math.round(status.fps), 4);
    assert.equal(status.sequence % 2, 0);
    assert.ok(Buffer.isBuffer(status.block) && status.block.subarray(0, 4).toString() === 'PRSM');
  } finally { await host.stop(); }
});

test('outside test mode the engine runs its own frame loop near 60 Hz', withStatus, async () => {
  const host = new EngineHost({ binary });
  try {
    await host.start();
    await assert.rejects(host.request('test.render'), /test-mode/);
    const first = host.status();
    await new Promise(resolve => setTimeout(resolve, 500));
    const second = host.status();
    const frames = second.frame - first.frame;
    assert.ok(frames >= 15 && frames <= 40, `${frames} frames in 0.5 s`);
    const now = EngineHost.now();
    assert.ok(now - second.time >= 0 && now - second.time < 0.25, 'engine stamps are on the shared clock');
  } finally { await host.stop(); }
});

test('the host gives up after repeated crashes inside the restart window', live, async () => {
  const host = new EngineHost({ binary, restartLimit: 1 });
  try {
    await host.start();
    const restarted = new Promise(resolve => host.once('restarted', resolve));
    process.kill(host.child.pid);
    await restarted;
    const gaveUp = new Promise(resolve => host.once('gave-up', resolve));
    process.kill(host.child.pid);
    assert.equal((await gaveUp).restarts, 1);
    assert.equal(host.state, 'crashed');
    await assert.rejects(host.request('test.gpuError'), /not running/);
  } finally { await host.stop(); }
});
