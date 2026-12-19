// Pro DJ Link in the native engine (docs/cpp-port-plan.md, milestone 2B):
// prolink.start joins as a virtual CDJ; fake players send real packets over
// UDP and a fake database answers the track lookup. Snapshots and beats reach
// the UI as prolink.state / prolink.beat events.
import test from 'node:test';
import assert from 'node:assert/strict';
import dgram from 'node:dgram';
import { createRequire } from 'node:module';
import { setTimeout as delay } from 'node:timers/promises';
import { announcePacket, statusPacket, beatPacket, positionPacket, fakeDatabase, TRACKS } from './prolink-fixtures.mjs';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary, EVENTS } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const skip = !binary && 'native engine not built';

async function until(check, what, ms = 5000) {
  const end = Date.now() + ms;
  while (!check()) { if (Date.now() > end) assert.fail(`timed out waiting for ${what}`); await delay(10); }
  return check();
}

test('prolink.start follows players, beats, the playhead and track names', { skip, timeout: 30000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  await host.start();
  t.after(() => host.stop());
  const server = await fakeDatabase(TRACKS);
  t.after(() => server.close());
  const states = [], beats = [], errors = [];
  host.on('message', message => {
    if (message.type === EVENTS['prolink.state']) states.push(message.body);
    else if (message.type === EVENTS['prolink.beat']) beats.push(message.body);
    else if (message.type === EVENTS.error) errors.push(message.body);
  });
  const base = 43000 + Math.floor(Math.random() * 2000);
  const ports = { announce: base, beat: base + 1, status: base + 2, db: server.port };
  const sender = dgram.createSocket('udp4');
  await new Promise(resolve => sender.bind(0, '127.0.0.1', resolve));
  t.after(() => sender.close());
  const send = (data, port) => new Promise(resolve => sender.send(data, port, '127.0.0.1', resolve));

  await assert.rejects(host.request('prolink.start', { number: 16 }), /device number must be 1-15/);
  const interfaces = [['test', [{ family: 'IPv4', address: '127.0.0.1', netmask: '255.255.255.0', mac: '02:00:00:00:00:01', internal: false }]]];
  const first = await host.request('prolink.start', { number: 5, ports, bindAddress: '127.0.0.1', interfaces });
  assert.deepEqual([first.running, first.joined, first.players], [true, false, []]);
  assert.equal((await host.request('prolink.state', {})).running, true);

  await send(announcePacket({ number: 2, name: 'CDJ-3000', ip: '127.0.0.1' }), ports.announce);
  await until(() => states.some(state => state.joined && state.devices.some(device => device.number === 2)), 'joined with the player');
  assert.equal(states.findLast(state => state.joined).address, '127.0.0.1');
  await send(statusPacket({ device: 2, trackDevice: 2, slot: 3, type: 1, trackId: 1234, playState: 0x03, flags: 0x40 | 0x20 | 0x08, bpm: 12800, pitch: 0, beat: 33, beatInBar: 1 }), ports.status);
  const playing = await until(() => states.findLast(state => state.players[0]?.track?.title)?.players[0], 'track lookup');
  assert.deepEqual([playing.track.title, playing.track.artist, playing.track.bpm, playing.slot, playing.playing, playing.master, playing.bpm], ['Strobe', 'deadmau5', 128, 'usb', true, true, 128]);
  // Beat 33 at 128 BPM is 15 s in, plus however long the lookup took.
  const live = (await host.request('prolink.state', {})).players[0];
  assert.ok(live.position >= 15 && live.position < 20, `position ${live.position}`);

  await send(positionPacket({ device: 2, length: 300, ms: 61500, pitch: 2 }), ports.beat);
  await delay(100);
  const precise = (await host.request('prolink.state', {})).players[0];
  assert.equal(precise.precise, true);
  assert.ok(precise.position >= 61.5 && precise.position < 62.5, `precise position ${precise.position}`);
  await send(beatPacket({ device: 2, bpm: 12800, pitch: 2, beatInBar: 3 }), ports.beat);
  await until(() => beats.length, 'beat event');
  assert.deepEqual([beats[0].player, beats[0].beatInBar, beats[0].master], [2, 3, true]);
  assert.ok(Math.abs(beats[0].bpm - 130.56) < 0.01);

  // A track the database does not know: a warning reaches the UI as an error event.
  await send(statusPacket({ device: 2, trackDevice: 2, slot: 3, type: 1, trackId: 99, playState: 0x05, flags: 0x08, bpm: 12800, pitch: 0, beat: 1, beatInBar: 1 }), ports.status);
  await until(() => errors.some(error => /Track details from CDJ-3000: Track not found/.test(error.message)), 'lookup warning');
  const paused = (await host.request('prolink.state', {})).players[0];
  assert.deepEqual([paused.trackId, paused.playing, paused.position, paused.lookupError], [99, false, 0, 'Track not found on the player.']);
  assert.deepEqual(await host.request('prolink.stop', {}), { running: false });
  assert.equal((await host.request('prolink.state', {})).running, false);
});
