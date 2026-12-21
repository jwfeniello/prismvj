// The Pro DJ Link client's C++ port (engine/src/logic/prolink_client.cpp)
// against reference/node/prolink.cjs: the same announce, status, beat and position
// packets and clock go to both, and their events (state snapshots, beats,
// warnings, our announcements) must match. Track lookups go over TCP to one
// fake database server from both sides.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);
const js = require('../reference/node/prolink.cjs');
const built = [process.env.PRISM_SPEC_PATH, fileURLToPath(new URL('./native/prism_spec.node', import.meta.url))].filter(Boolean).find(existsSync);
const skip = !built && 'spec binding not built (node scripts/build-native.mjs spec)';
const binding = built ? await import('../native/spec/binding.mjs') : null;
import { announcePacket, statusPacket, beatPacket, positionPacket, fakeDatabase, TRACKS } from './prolink-fixtures.mjs';

function random(seed) { return () => { seed = (seed * 1664525 + 1013904223) >>> 0; return seed / 2 ** 32; }; }
// The binding blocks its thread, and the fake server lives in this one: run the C++ lookup in a worker.
const { Worker } = await import('node:worker_threads');
function nativeQuery(options) {
  return new Promise((resolve, reject) => {
    const worker = new Worker(`
      const { parentPort, workerData } = require('node:worker_threads');
      import(workerData.binding).then(({ call }) => {
        try { parentPort.postMessage({ value: call('queryTrack', workerData.options) }); } catch (error) { parentPort.postMessage({ error: error.message }); }
      });`, { eval: true, workerData: { options, binding: new URL('../native/spec/binding.mjs', import.meta.url).href } });
    worker.once('message', message => { worker.terminate(); message.error !== undefined ? reject(new Error(message.error)) : resolve(message.value); });
    worker.once('error', reject);
  });
}
const outcome = async run => { try { return { value: await run() }; } catch (error) { return { error: error.message.replace(/^connect ECONNREFUSED .*$/, 'refused') }; } };

test('queryTrack: the C++ lookup reads the same track fields and fails the same way', { skip, timeout: 30000 }, async () => {
  const server = await fakeDatabase(TRACKS);
  try {
    for (const [trackId, ourNumber, slot] of [[1234, 3, 3], [42, 5, 2], [99, 3, 3]]) {
      const options = { host: '127.0.0.1', dbPort: server.port, ourNumber, slot, trackType: 1, trackId, timeout: 2000 };
      assert.deepEqual(await outcome(() => nativeQuery(options)), await outcome(() => js.queryTrack(options)), `track ${trackId}`);
    }
  } finally { server.close(); }
  const closed = { host: '127.0.0.1', dbPort: 1, ourNumber: 3, slot: 3, trackType: 1, trackId: 1, timeout: 500 };
  assert.deepEqual(await outcome(() => nativeQuery(closed)), await outcome(() => js.queryTrack(closed)));
});

test('ProLink: random player traffic gives the same snapshots, beats, warnings and announcements', { skip, timeout: 60000 }, async () => {
  for (const options of [{ number: 0 }, { number: 16 }, { number: 2.5 }, { number: '3' }, { number: 7 }]) {
    const a = await outcome(() => { new js.ProLink(options); return true; }), b = await outcome(() => { const id = binding.call('prolinkState', 0, 'create', options); binding.call('prolinkState', id, 'release', 0); return id > 0; });
    assert.deepEqual(b, a, JSON.stringify(options));
  }
  const server = await fakeDatabase(TRACKS);
  const next = random(401);
  const pick = list => list[Math.floor(next() * list.length)];
  const interfaces = { lo: [{ address: '127.0.0.1', netmask: '255.0.0.0', family: 'IPv4', mac: '00:00:00:00:00:00', internal: true }],
    eth: [{ address: '127.0.0.9', netmask: '255.255.255.0', family: 'IPv4', mac: 'aa:bb:cc:dd:ee:09', internal: false }] };
  const entries = Object.entries(interfaces);
  let totals = { state: 0, beat: 0, warning: 0, announce: 0, lookups: 0, tracks: 0 };
  try {
    for (let round = 0; round < 6; round++) {
      let clock = 1_000_000 + round;
      const number = pick([5, 3, 7]);
      const prolink = new js.ProLink({ number, ports: { db: server.port }, interfaces: () => interfaces, now: () => clock, lookups: round !== 2 });
      const log = [];
      prolink.on('state', body => log.push({ kind: 'state', body }));
      prolink.on('beat', body => log.push({ kind: 'beat', body }));
      prolink.on('warning', message => log.push({ kind: 'warning', body: { message } }));
      prolink.running = true;
      prolink.announceSocket = { send: (packet, port, address) => log.push({ kind: 'announce', body: { address }, packet: [...packet] }) };
      const id = binding.call('prolinkState', 0, 'create', { number, ports: { db: server.port }, lookups: round !== 2 });
      binding.call('prolinkState', id, 'running', 0, true);
      binding.call('prolinkState', id, 'sending', 0, true);
      const devices = [2, 3, number === 3 ? 4 : 3, 9].slice(0, 2 + Math.floor(next() * 3));
      const players = new Map(devices.map(device => [device, { trackId: 0, beat: 1 }]));
      const native = async (method, bytes, ...args) => {
        const events = bytes ? binding.callWith(new Uint8Array(bytes), 'prolinkState', id, method, clock, ...args) : binding.call('prolinkState', id, method, clock, ...args);
        const out = [];
        for (const event of events) {
          if (event.kind !== 'lookup') { out.push(event); continue; }
          totals.lookups++;
          const { key, ...request } = event.body;
          const result = await outcome(() => nativeQuery({ ...request, timeout: 2000 }));
          out.push({ deferred: binding.call('prolinkState', id, 'lookupDone', clock, key, result.value ?? null, result.error ?? '') });
        }
        return out;
      };
      for (let step = 0; step < 90; step++) {
        clock += pick([0, 16, 100, 400, 1500, 1500, 3000, 6000]);
        const device = pick(devices), state = players.get(device);
        const op = pick(['announce', 'announce', 'status', 'status', 'status', 'beat', 'beat', 'position', 'tick', 'tick', 'echo', 'garbage']);
        let bytes = null, method = op, extra = [];
        if (op === 'announce') { bytes = announcePacket({ number: pick([device, device, device, number]), name: `CDJ ${device}`, ip: '127.0.0.1', type: pick([1, 1, 3, 4]) }); extra = ['127.0.0.1', entries]; }
        else if (op === 'echo') { method = 'announce'; bytes = announcePacket({ number, name: 'PrismVJ', ip: '127.0.0.9' }); extra = ['127.0.0.9', entries]; }
        else if (op === 'status') {
          if (next() < 0.25) state.trackId = pick([0, 1234, 42, 99, 1234]);
          state.beat += pick([0, 1, 1, 2, 16]);
          bytes = statusPacket({ device, trackDevice: pick([device, device, 9]), slot: pick([3, 2]), type: pick([1, 1, 1, 2]), trackId: state.trackId, playState: pick([0x03, 0x03, 0x05, 0x04, 0x06, 0x00]),
            flags: pick([0x40 | 0x20 | 0x08, 0x40, 0x10, 0]), bpm: pick([12800, 12000, 0xffff, 0]), pitch: pick([0, 2.5, -8, 0.37]), beat: pick([state.beat, state.beat, 0xffffffff]), beatInBar: 1 + (state.beat - 1) % 4, name: pick(['CDJ-3000', '']) });
        } else if (op === 'beat') bytes = beatPacket({ device: pick([device, number]), bpm: pick([12800, 0, 13000]), pitch: pick([0, 1.5, -3]), beatInBar: 1 + Math.floor(next() * 4) });
        else if (op === 'position') { method = 'beat'; bytes = positionPacket({ device, length: pick([300, 0]), ms: Math.floor(next() * 300000), pitch: pick([0, 4]) }); }
        else if (op === 'garbage') { method = pick(['announce', 'status', 'beat']); bytes = Buffer.from(Array.from({ length: pick([4, 60, 0xd4]) }, () => Math.floor(next() * 256))); if (method === 'announce') extra = ['127.0.0.1', entries]; }
        else extra = [0, entries];
        // JavaScript side.
        log.length = 0;
        const remote = { address: extra[0] || '127.0.0.1', port: 50000 };
        try {
          if (method === 'announce') prolink._announce(bytes, remote);
          else if (method === 'status') prolink._status(bytes);
          else if (method === 'beat') prolink._beat(bytes);
          else prolink._tick();
        } catch { /* malformed: the socket handler swallows it too */ }
        const immediate = log.splice(0);
        // Lookups started by this packet finish before the clock moves on.
        const deadline = Date.now() + 5000;
        while (prolink.pending.size && Date.now() < deadline) await new Promise(resolve => setTimeout(resolve, 2));
        const completed = log.splice(0);
        // C++ side.
        const events = await native(method === 'announce' ? 'announce' : method, bytes, ...(method === 'tick' ? [0, entries] : extra));
        const nativeImmediate = events.filter(event => !event.deferred), nativeCompleted = events.filter(event => event.deferred).flatMap(event => event.deferred);
        const where = `round ${round} step ${step} ${op}`;
        assert.deepEqual(nativeImmediate, immediate, where);
        assert.deepEqual(nativeCompleted, completed, where + ' (lookups)');
        for (const event of [...immediate, ...completed]) totals[event.kind]++;
        if (completed.some(event => event.kind === 'state' && event.body.players.some(player => player.track))) totals.tracks++;
      }
      assert.deepEqual(binding.call('prolinkState', id, 'snapshot', clock), prolink.snapshot(), `round ${round} final snapshot`);
      binding.call('prolinkState', id, 'release', 0);
    }
  } finally { server.close(); }
  assert.ok(totals.state > 120 && totals.beat > 20 && totals.warning > 3 && totals.announce > 20 && totals.lookups > 5 && totals.tracks > 0, JSON.stringify(totals));
});
