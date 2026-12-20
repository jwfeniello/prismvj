// Starts the native engine (engine/, docs/engine-protocol.md) and speaks the
// control protocol to it over its pipe, as the Electron preload will.
// Skipped until the engine is built: set PRISM_ENGINE_PATH, or build it into
// engine/build (cmake -S engine -B engine/build -G Ninja && cmake --build engine/build).
import test from 'node:test';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { existsSync } from 'node:fs';
import { connect } from 'node:net';
import { randomUUID } from 'node:crypto';
import { fileURLToPath } from 'node:url';

const exe = process.platform === 'win32' ? 'prism-engine.exe' : 'prism-engine';
const binary = process.env.PRISM_ENGINE_PATH || fileURLToPath(new URL(`../engine/build/${exe}`, import.meta.url));
const options = { skip: !existsSync(binary) && `native engine not built (${binary})`, timeout: 20000 };

const encode = (type, body) => {
  const json = Buffer.from(JSON.stringify(body));
  const header = Buffer.alloc(8);
  header.writeUInt32LE(json.length, 0);
  header.writeUInt16LE(type, 4);
  return Buffer.concat([header, json]);
};

async function startEngine(args = []) {
  const child = spawn(binary, ['--pipe', `prismvj-test-${randomUUID()}`, '--parent', String(process.pid), ...args], { stdio: ['ignore', 'pipe', 'pipe'] });
  const address = await new Promise((resolve, reject) => {
    let text = '';
    child.stdout.on('data', chunk => { text += chunk; const match = /^listening (.+)\r?\n/.exec(text); if (match) resolve(match[1]); });
    child.once('exit', code => reject(new Error(`engine exited with ${code}`)));
  });
  return { child, address };
}

// A client that collects decoded messages and lets the test await them.
function client(address) {
  const socket = connect(address);
  let buffer = Buffer.alloc(0);
  const queue = [], waiting = [];
  socket.on('data', chunk => {
    buffer = Buffer.concat([buffer, chunk]);
    while (buffer.length >= 8 && buffer.length >= 8 + buffer.readUInt32LE(0)) {
      const length = buffer.readUInt32LE(0), message = { type: buffer.readUInt16LE(4), body: JSON.parse(buffer.subarray(8, 8 + length)) };
      buffer = buffer.subarray(8 + length);
      if (waiting.length) waiting.shift()(message); else queue.push(message);
    }
  });
  const closed = new Promise(resolve => socket.once('close', resolve));
  return {
    send: (type, body) => socket.write(encode(type, body)),
    next: () => queue.length ? Promise.resolve(queue.shift()) : new Promise(resolve => waiting.push(resolve)),
    closed,
    end: () => socket.end(),
    ready: new Promise((resolve, reject) => { socket.once('connect', resolve); socket.once('error', reject); }),
  };
}

test('the engine answers the handshake, test requests and unimplemented commands', options, async t => {
  const { child, address } = await startEngine(['--test-mode']);
  // On a timeout the test body never reaches finally; this still stops the engine.
  t.after(() => child.kill());
  try {
    const pipe = client(address);
    await pipe.ready;
    pipe.send(1, { protocol: 0, client: 'electron-editor', app: '0.2.0' });
    const hello = await pipe.next();
    assert.equal(hello.type, 1);
    assert.equal(hello.body.protocol, 0);
    assert.equal(hello.body.testMode, true);
    assert.match(hello.body.engine, /^\d+\.\d+\.\d+$/);

    pipe.send(106, { id: 7 });
    assert.deepEqual(await pipe.next(), { type: 2, body: { id: 7, ok: true, result: { error: 0 } } });

    // A project without layers is refused (or, without a GPU, project.load is unavailable).
    pipe.send(2, { id: 8, project: {} });
    const load = await pipe.next();
    assert.equal(load.type, 2);
    assert.equal(load.body.ok, false);

    // An unimplemented fire-and-forget stream (view.preview) reports itself
    // once, then the next request still answers.
    for (let i = 0; i < 5; i++) pipe.send(7, { project: null });
    const notice = await pipe.next();
    assert.equal(notice.type, 5);
    assert.equal(notice.body.key, 'unimplemented:7');
    pipe.send(106, { id: 9 });
    assert.equal((await pipe.next()).body.id, 9);

    // A request this engine has never heard of is refused, not left waiting.
    pipe.send(99, { id: 10 });
    const unknown = await pipe.next();
    assert.deepEqual([unknown.type, unknown.body.id, unknown.body.ok], [2, 10, false]);
    pipe.end();
    await pipe.closed;

    // The engine keeps running for the next client, like after an Electron reload.
    const second = client(address);
    await second.ready;
    second.send(1, { protocol: 0 });
    assert.equal((await second.next()).type, 1);
    second.end();
  } finally { child.kill(); }
});

test('the engine refuses a client that speaks another protocol version', options, async t => {
  const { child, address } = await startEngine();
  t.after(() => child.kill());
  try {
    const pipe = client(address);
    await pipe.ready;
    pipe.send(1, { protocol: 99 });
    const refusal = await pipe.next();
    assert.equal(refusal.type, 5);
    assert.equal(refusal.body.key, 'protocol');
    await pipe.closed;
  } finally { child.kill(); }
});
