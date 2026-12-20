'use strict';

// Starts the native engine (engine/, docs/engine-protocol.md), speaks the
// control protocol to it and restarts it after a crash. Used by main.cjs when
// PRISM_ENGINE=native; the JavaScript engine stays the default until stage 1
// is finished.

const { spawn } = require('node:child_process');
const { EventEmitter } = require('node:events');
const { existsSync } = require('node:fs');
const net = require('node:net');
const path = require('node:path');
const { randomUUID } = require('node:crypto');

const PROTOCOL_VERSION = 0;
const HEADER = 8;
const MAX_BODY = 16 * 1024 * 1024;
// docs/engine-protocol.md, "Commands".
const COMMANDS = Object.freeze({ hello: 1, 'project.load': 2, 'project.patch': 3, 'fx.define': 4, 'fx.remove': 5, 'transport.frame': 6,
  'view.preview': 7, 'media.prepare': 8, 'media.remove': 9, 'mask.prepare': 10, 'mask.remove': 11, 'output.open': 12, 'output.close': 13,
  'output.options': 14, 'share.config': 15, 'monitor.subscribe': 16, 'monitor.unsubscribe': 17, snapshot: 18, 'record.start': 19,
  'record.stop': 20, 'clip.preview': 33, 'audio.waveform': 34, 'audio.config': 21, 'dmx.output': 22, 'displays.query': 23, 'spectrum.subscribe': 24, 'monitor.release': 25, 'dmx.input': 26, 'prolink.start': 27, 'prolink.stop': 28, 'prolink.state': 29, 'osc.input': 30, 'output.preview': 31, 'live.sources': 32,
  'test.render': 100, 'test.readPixels': 101, 'test.renderComponent': 102, 'test.renderAudio': 103, 'test.deviceLoss': 104, 'test.deviceRestore': 105, 'test.gpuError': 106, 'test.state': 107, 'test.flushPrograms': 108, 'test.renderScreen': 109, 'test.audioInput': 110 });
const EVENTS = Object.freeze({ hello: 1, reply: 2, 'media.ready': 3, 'media.error': 4, error: 5, 'project.resync': 9, 'dmx.input': 10, 'dmx.poll': 11, 'prolink.state': 12, 'prolink.beat': 13, 'monitor.frame': 14, 'osc.message': 15, 'record.finished': 16 });
const EXECUTABLE = process.platform === 'win32' ? 'prism-engine.exe' : 'prism-engine';

// Shared clock and status block reader (native/engine-client). Optional: the
// control pipe works without it.
let clientAddon;
function engineClient() {
  if (clientAddon === undefined) {
    try { clientAddon = require('./native/prism_engine_client.node'); } catch { clientAddon = null; }
  }
  return clientAddon;
}

function commandType(type) {
  const value = typeof type === 'string' ? COMMANDS[type] : type;
  if (!Number.isInteger(value) || value < 1 || value > 0xffff) throw new Error(`Unknown engine command: ${type}`);
  return value;
}

function encodeMessage(type, body) {
  const json = Buffer.from(JSON.stringify(body));
  if (json.length > MAX_BODY) throw new Error(`Engine message of ${json.length} bytes is over the 16 MiB limit.`);
  const header = Buffer.alloc(HEADER);
  header.writeUInt32LE(json.length, 0);
  header.writeUInt16LE(type, 4);
  return Buffer.concat([header, json]);
}

// Incremental decoder: push chunks as they arrive, get whole messages back.
class MessageReader {
  constructor() { this.buffer = Buffer.alloc(0); }
  push(chunk) {
    this.buffer = this.buffer.length ? Buffer.concat([this.buffer, chunk]) : chunk;
    const messages = [];
    while (this.buffer.length >= HEADER) {
      const length = this.buffer.readUInt32LE(0);
      if (length > MAX_BODY) throw new Error(`Engine sent a ${length}-byte message, over the 16 MiB limit.`);
      if (this.buffer.readUInt16LE(6) !== 0) throw new Error('Engine message header has nonzero reserved bytes.');
      if (this.buffer.length < HEADER + length) break;
      const type = this.buffer.readUInt16LE(4);
      const body = JSON.parse(this.buffer.subarray(HEADER, HEADER + length).toString('utf8'));
      this.buffer = this.buffer.subarray(HEADER + length);
      messages.push({ type, body });
    }
    return messages;
  }
}

// Where the engine binary lives: PRISM_ENGINE_PATH, then the packaged copy
// next to app.asar, then a developer build in engine/build.
function resolveEngineBinary({ env = process.env, resourcesPath = process.resourcesPath, appRoot = path.join(__dirname, '..') } = {}) {
  // An explicit override that points nowhere is an error, not a reason to
  // quietly pick some other build.
  if (env.PRISM_ENGINE_PATH) return existsSync(env.PRISM_ENGINE_PATH) ? path.resolve(env.PRISM_ENGINE_PATH) : null;
  const candidates = [];
  if (resourcesPath) candidates.push(path.join(resourcesPath, 'engine', EXECUTABLE));
  candidates.push(path.join(appRoot, 'engine', 'build', EXECUTABLE), path.join(appRoot, 'engine', 'build', 'Release', EXECUTABLE));
  return candidates.find(candidate => existsSync(candidate)) || null;
}

class EngineHost extends EventEmitter {
  // adapter: "hardware" (default) or "software" (WARP; same pixels everywhere).
  // shaderCache: a directory for compiled shaders (PRISM_ENGINE_SHADER_CACHE by default).
  constructor({ binary, testMode = false, client = 'electron-main', app = '', adapter = process.env.PRISM_ENGINE_ADAPTER || '', shaderCache = process.env.PRISM_ENGINE_SHADER_CACHE || '', extraArgs = [], restartLimit = 3, restartWindowMs = 60000, startTimeoutMs = 15000, spawnImpl = spawn } = {}) {
    super();
    if (!binary) throw new Error('EngineHost needs the engine binary path.');
    Object.assign(this, { binary, testMode, client, app, adapter, shaderCache, extraArgs, restartLimit, restartWindowMs, startTimeoutMs, spawnImpl });
    this.child = null;
    this.socket = null;
    this.info = null;
    this.state = 'stopped';
    this.nextId = 1;
    this.pending = new Map();
    this.restarts = [];
    this.stopping = false;
  }

  // Resolves with the engine's hello once it is connected.
  async start() {
    if (this.state === 'running') return this.info;
    if (this.starting) return this.starting;
    this.stopping = false;
    this.starting = this.#launch().finally(() => { this.starting = null; });
    return this.starting;
  }

  async #launch() {
    this.state = 'starting';
    // Names are random per launch (docs/engine-protocol.md, "Channels").
    this.statusName = `prismvj-status-${process.pid}-${randomUUID()}`;
    this.statusHandle = null;
    this.framesName = `prismvj-frames-${process.pid}-${randomUUID()}`;
    this.framesHandle = null;
    const args = ['--pipe', `prismvj-${process.pid}-${randomUUID()}`, '--status', this.statusName, '--frames', this.framesName, '--parent', String(process.pid)];
    if (this.testMode) args.push('--test-mode');
    if (this.adapter) args.push('--adapter', this.adapter);
    if (this.shaderCache) args.push('--shader-cache', this.shaderCache);
    for (const arg of this.extraArgs) args.push(arg);
    // windowsHide keeps hidden and automated launches free of console windows.
    const child = this.spawnImpl(this.binary, args, { stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true });
    this.child = child;
    let stderr = '';
    child.stderr?.on('data', chunk => { stderr = (stderr + chunk).slice(-4000); this.emit('log', String(chunk)); });
    try {
      const address = await this.#waitForAddress(child, () => stderr);
      this.info = await this.#connect(address);
    } catch (error) {
      this.#kill(child);
      this.state = 'stopped';
      throw error;
    }
    child.once('exit', (code, signal) => this.#onExit(child, code, signal, stderr));
    this.state = 'running';
    this.emit('ready', this.info);
    return this.info;
  }

  #waitForAddress(child, stderr) {
    return new Promise((resolve, reject) => {
      let text = '';
      const timer = setTimeout(() => finish(new Error(`The engine did not start within ${this.startTimeoutMs} ms.`)), this.startTimeoutMs);
      const finish = (error, address) => {
        clearTimeout(timer);
        child.stdout?.off('data', onData);
        child.off('exit', onExit);
        child.off('error', onError);
        if (error) reject(error); else resolve(address);
      };
      const onData = chunk => {
        text += chunk;
        // Normally the first line; matched anywhere in case a library writes first.
        const match = /(?:^|\n)listening (.+?)\r?\n/.exec(text);
        if (match) finish(null, match[1]);
      };
      const onExit = code => finish(new Error(`The engine exited during startup (code ${code}). ${stderr().trim()}`.trim()));
      const onError = error => finish(new Error(`The engine could not be started: ${error.message}`));
      child.stdout?.on('data', onData);
      child.once('exit', onExit);
      child.once('error', onError);
    });
  }

  #connect(address) {
    return new Promise((resolve, reject) => {
      const socket = net.connect(address);
      const reader = new MessageReader();
      let greeted = false;
      const timer = setTimeout(() => fail(new Error('The engine did not answer the handshake.')), this.startTimeoutMs);
      const fail = error => { clearTimeout(timer); socket.destroy(); reject(error); };
      // Not 'error': an EventEmitter without an 'error' listener throws.
      socket.on('error', error => { if (!greeted) fail(error); else this.emit('connection-error', error); });
      socket.on('data', chunk => {
        let messages;
        try { messages = reader.push(chunk); } catch (error) { socket.destroy(error); return; }
        for (const message of messages) {
          if (!greeted) {
            if (message.type === EVENTS.hello) {
              greeted = true;
              clearTimeout(timer);
              this.socket = socket;
              socket.on('close', () => this.#onSocketClose(socket));
              resolve(message.body);
            } else fail(new Error(message.body?.message || `Engine handshake failed (message ${message.type}).`));
            continue;
          }
          this.#dispatch(message);
        }
      });
      socket.once('connect', () => socket.write(encodeMessage(COMMANDS.hello, { protocol: PROTOCOL_VERSION, client: this.client, app: this.app })));
    });
  }

  #dispatch(message) {
    if (message.type === EVENTS.reply && this.pending.has(message.body?.id)) {
      const { resolve, reject } = this.pending.get(message.body.id);
      this.pending.delete(message.body.id);
      if (message.body.ok) resolve(message.body.result);
      else reject(new Error(typeof message.body.error === 'string' ? message.body.error : JSON.stringify(message.body.error)));
      return;
    }
    this.emit('message', message);
    if (message.type === EVENTS.error) this.emit('engine-error', message.body);
  }

  // The latest complete status block frame, or null (no addon, engine not
  // running, or the writer was mid-frame on every retry).
  status() {
    const addon = engineClient();
    if (!addon || this.state !== 'running') return null;
    if (!this.statusHandle) this.statusHandle = addon.openStatus(this.statusName);
    return addon.readStatus(this.statusHandle);
  }

  // The newest frame in the CPU frame ring ({ width, height, frame, stamp,
  // slot, pixels }), or null. Requests with "ring": true put pixels there.
  readFrame() {
    const addon = engineClient();
    if (!addon || this.state !== 'running') return null;
    if (!this.framesHandle) this.framesHandle = addon.openFrames(this.framesName);
    return addon.readFrame(this.framesHandle);
  }

  // Seconds on the clock the engine stamps frames with.
  static now() {
    const addon = engineClient();
    return addon ? addon.now() : null;
  }

  // Fire-and-forget message (transport frames, patches).
  send(type, body = {}) {
    if (!this.socket || this.state !== 'running') return false;
    return this.socket.write(encodeMessage(commandType(type), body));
  }

  // Request with an id; resolves with the reply's result.
  request(type, body = {}) {
    if (!this.socket || this.state !== 'running') return Promise.reject(new Error('The engine is not running.'));
    const id = this.nextId++;
    let bytes;
    try { bytes = encodeMessage(commandType(type), { ...body, id }); } catch (error) { return Promise.reject(error); }
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.socket.write(bytes);
    });
  }

  #failPending(reason) {
    for (const { reject } of this.pending.values()) reject(new Error(reason));
    this.pending.clear();
  }

  #onSocketClose(socket) {
    if (this.socket === socket) this.socket = null;
    this.#failPending('The engine connection closed.');
  }

  #onExit(child, code, signal, stderr) {
    if (this.child !== child) return;
    this.child = null;
    this.socket?.destroy();
    this.socket = null;
    this.#failPending('The engine exited.');
    if (this.stopping) { this.state = 'stopped'; this.emit('exit', { code, signal, expected: true }); return; }
    this.state = 'crashed';
    this.emit('exit', { code, signal, expected: false, stderr });
    const now = Date.now();
    this.restarts = this.restarts.filter(time => now - time < this.restartWindowMs);
    if (this.restarts.length >= this.restartLimit) {
      this.emit('gave-up', { restarts: this.restarts.length });
      return;
    }
    this.restarts.push(now);
    // A fresh engine knows nothing: the owner reloads the project on 'restarted'.
    this.start().then(info => this.emit('restarted', info), error => this.emit('gave-up', { error }));
  }

  #kill(child) {
    try { child.kill(); } catch { /* already gone */ }
  }

  async stop() {
    this.stopping = true;
    const child = this.child;
    if (!child) { this.state = 'stopped'; return; }
    const exited = new Promise(resolve => child.once('exit', resolve));
    this.socket?.end();
    // The engine exits on its own when the parent goes; here it is told directly.
    this.#kill(child);
    const timeout = new Promise(resolve => setTimeout(resolve, 3000, 'timeout'));
    if (await Promise.race([exited, timeout]) === 'timeout') {
      try { child.kill('SIGKILL'); } catch { /* gone */ }
      // A killed process still reports its exit; wait for it so callers see no child.
      await Promise.race([exited, new Promise(resolve => setTimeout(resolve, 2000))]);
    }
    if (this.child === child) this.child = null;
    this.state = 'stopped';
  }
}

module.exports = { EngineHost, MessageReader, encodeMessage, resolveEngineBinary, PROTOCOL_VERSION, COMMANDS, EVENTS };
