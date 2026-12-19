// DMX output from the native engine (docs/cpp-port-plan.md, milestone 1F):
// dmx.output samples fixtures from each finished frame and sends Art-Net or
// sACN. Packets are caught on localhost and compared with the JavaScript
// sampler (src/dmx.js) run on the same frame.
import test from 'node:test';
import assert from 'node:assert/strict';
import dgram from 'node:dgram';
import { createRequire } from 'node:module';
import { setTimeout as delay } from 'node:timers/promises';
import { sampleFixtures, normalizeDmxConfig } from '../src/dmx.js';
import { compositionCases } from '../scripts/composition-cases.mjs';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('../electron/engine-host.cjs');
const { decodeArtNet, decodeE131, E131_TERMINATED, encodeArtDmx, encodeArtPoll, encodeE131 } = require('../electron/dmx-network.cjs');
const { EVENTS } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const skip = !binary && 'native engine not built';
const W = 64, H = 36;
const cases = new Map(compositionCases(W, H).map(item => [item.id, item]));

async function start(t) {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') { t.skip('engine built without a GPU device'); return null; }
  return host;
}

async function listen(t) {
  const socket = dgram.createSocket('udp4'), packets = [];
  socket.on('message', message => packets.push(message));
  await new Promise(resolve => socket.bind(0, '127.0.0.1', resolve));
  t.after(() => socket.close());
  return { port: socket.address().port, packets };
}

async function until(check, what, ms = 3000) {
  const end = Date.now() + ms;
  while (!check()) { if (Date.now() > end) assert.fail(`timed out waiting for ${what}`); await delay(5); }
}

const dmx = (protocol, port, extra = {}) => ({
  protocol, host: '127.0.0.1', port, rate: 100,
  lumiverses: [{ id: 'L1', universe: 3 }, { id: 'L2', universe: 9, brightness: 0.5 }],
  fixtures: [
    { id: 'strip', lumiverseId: 'L1', rect: { x: 0, y: 0, width: W, height: H }, columns: 8, rows: 4, channels: 'rgb' },
    { id: 'wash', lumiverseId: 'L2', rect: { x: 10, y: 6, width: 30, height: 20 }, rotation: 20, columns: 3, rows: 2, channels: 'rgbw', startChannel: 11 },
  ],
  ...extra,
});

async function frame(host, id) {
  const item = cases.get(id);
  await host.request('project.load', { project: item.project });
  const rendered = await host.request('test.render', { now: 1.25, voices: item.voices });
  assert.deepEqual(rendered.errors, []);
  return Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64');
}

test('Art-Net packets carry the fixtures sampled from the engine output, like the JavaScript sampler', { skip, timeout: 30000 }, async t => {
  const host = await start(t);
  if (!host) return;
  const { port, packets } = await listen(t);
  const config = dmx('artnet', port);
  const reply = await host.request('dmx.output', { config });
  assert.equal(reply.active, true);
  for (const id of ['layer-normal', 'layer-multiply', 'clip-rotate']) {
    packets.length = 0;
    const pixels = await frame(host, id);
    const expected = sampleFixtures(new Uint8Array(pixels), W, H, normalizeDmxConfig(config));
    await until(() => new Set(packets.map(packet => decodeArtNet(packet)?.universe)).size >= 2, `${id} packets`);
    for (const universe of [3, 9]) {
      const packet = packets.map(decodeArtNet).filter(item => item?.universe === universe).at(-1);
      assert.ok(packet, `${id}: universe ${universe} was sent`);
      assert.deepEqual([...packet.data], [...expected.get(universe)], `${id}: universe ${universe}`);
    }
  }
  const sequences = packets.map(decodeArtNet).filter(item => item?.universe === 3).map(item => item.sequence);
  assert.ok(sequences.every(value => value >= 1 && value <= 255), 'Art-Net sequences run 1..255');
  // An unchanged frame sends nothing new until the keep-alive (1 s for Art-Net).
  packets.length = 0;
  await host.request('test.render', { now: 1.3, voices: cases.get('clip-rotate').voices });
  await delay(300);
  assert.equal(packets.length, 0, 'no repeat for an unchanged frame');
  await until(() => packets.length >= 2, 'keep-alive', 3000);
  const state = (await host.request('test.state', {})).dmx;
  assert.equal(state.active, true);
  assert.ok(state.keepAlive >= 2 && state.sent >= 6 && state.errors === 0, JSON.stringify(state));
  assert.deepEqual(await host.request('dmx.output', { enabled: false }), { active: false });
  assert.equal((await host.request('test.state', {})).dmx.active, false);
});

test('sACN output goes to the target, announces termination on stop and rejects bad settings', { skip, timeout: 30000 }, async t => {
  const host = await start(t);
  if (!host) return;
  const { port, packets } = await listen(t);
  await host.request('dmx.output', { config: dmx('sacn', port) });
  const pixels = await frame(host, 'layer-normal');
  const expected = sampleFixtures(new Uint8Array(pixels), W, H, normalizeDmxConfig(dmx('sacn', port)));
  await until(() => packets.map(decodeE131).some(item => item?.universe === 9), 'sACN packets');
  const decoded = packets.map(decodeE131).filter(Boolean);
  assert.deepEqual([...decoded.find(item => item.universe === 3).data], [...expected.get(3)]);
  assert.equal(decoded[0].sourceName, 'PrismVJ');
  assert.equal(decoded[0].cid.length, 16);
  packets.length = 0;
  await host.request('dmx.output', { enabled: false });
  await until(() => packets.length >= 6, 'termination packets');
  const terminated = packets.map(decodeE131).filter(item => item && item.options & E131_TERMINATED);
  assert.equal(terminated.filter(item => item.universe === 3).length, 3);
  assert.equal(terminated.filter(item => item.universe === 9).length, 3);
  await assert.rejects(host.request('dmx.output', { config: dmx('artnet', port, { host: '224.0.0.1' }), host: '224.0.0.1' }), /Invalid DMX target host/);
  await assert.rejects(host.request('dmx.output', { config: dmx('artnet', port), rate: 5000 }), /rate/);
});

// DMX input (milestone 2C): frames reach the UI as dmx.input events while the
// engine is otherwise idle, which needs the event writer of the control pipe.
test('dmx.input receives Art-Net and sACN and pushes changed frames as events', { skip, timeout: 30000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  await host.start();
  t.after(() => host.stop());
  const events = [];
  host.on('message', message => { if (message.type === EVENTS['dmx.input'] || message.type === EVENTS['dmx.poll']) events.push(message); });
  const source = dgram.createSocket('udp4'), replies = [];
  source.on('message', message => replies.push(message));
  await new Promise(resolve => source.bind(0, '127.0.0.1', resolve));
  t.after(() => source.close());
  const send = (packet, port) => new Promise((resolve, reject) => source.send(packet, port, '127.0.0.1', error => error ? reject(error) : resolve()));

  await assert.rejects(host.request('dmx.input', { protocol: 'sacn', universes: [0] }), /universes must be up to 64 values in 1..63999/);
  const started = await host.request('dmx.input', { protocol: 'artnet', port: 0, bindAddress: '127.0.0.1', universes: [3], pollReply: { ip: '127.0.0.1', shortName: 'Engine' } });
  assert.equal(started.active, true);
  assert.ok(started.port > 0);
  await send(encodeArtDmx({ universe: 3, sequence: 1, data: Uint8Array.from([10, 20, 30, 40]) }), started.port);
  await send(encodeArtDmx({ universe: 3, sequence: 2, data: Uint8Array.from([10, 20, 30, 40]) }), started.port);  // unchanged: no event
  await send(encodeArtDmx({ universe: 4, sequence: 1, data: Uint8Array.from([1, 2]) }), started.port);  // not listened to
  await send(encodeArtDmx({ universe: 3, sequence: 3, data: Uint8Array.from([99]) }), started.port);
  await until(() => events.filter(event => event.type === EVENTS['dmx.input']).length >= 2, 'two dmx.input events');
  await send(encodeArtPoll(), started.port);
  await until(() => replies.length >= 1 && events.some(event => event.type === EVENTS['dmx.poll']), 'ArtPollReply and dmx.poll');
  const frames = events.filter(event => event.type === EVENTS['dmx.input']).map(event => event.body);
  assert.equal(frames.length, 2);
  assert.deepEqual(frames.map(({ universe, length, source, sequence, priority, protocol }) => ({ universe, length, source, sequence, priority, protocol })),
    [{ universe: 3, length: 4, source: '127.0.0.1', sequence: 1, priority: 100, protocol: 'artnet' }, { universe: 3, length: 2, source: '127.0.0.1', sequence: 3, priority: 100, protocol: 'artnet' }]);
  assert.deepEqual([...Buffer.from(frames[0].data, 'base64')], [10, 20, 30, 40]);
  assert.deepEqual([...Buffer.from(frames[1].data, 'base64')], [99, 0]);  // ArtDmx pads to an even length
  const reply = decodeArtNet(replies[0]);
  assert.deepEqual([reply.shortName, reply.ip, reply.ports], ['Engine', '127.0.0.1', [{ direction: 'output', universe: 3 }]]);
  const state = await host.request('test.state', {});
  assert.deepEqual([state.dmxInput.emitted, state.dmxInput.ignored, state.dmxInput.rejected], [2, 1, 0]);  // unchanged frames are not counted

  // Restarting as sACN: the priority winner owns the universe.
  events.length = 0;
  const sacn = await host.request('dmx.input', { protocol: 'sacn', port: 0, bindAddress: '127.0.0.1', universes: [1] });
  const cid = id => Uint8Array.from({ length: 16 }, () => id);
  await send(encodeE131({ universe: 1, sequence: 1, priority: 100, cid: cid(1), data: Uint8Array.from([5]) }), sacn.port);
  await send(encodeE131({ universe: 1, sequence: 1, priority: 50, cid: cid(2), data: Uint8Array.from([6]) }), sacn.port);  // lower priority: ignored
  await send(encodeE131({ universe: 1, sequence: 2, priority: 100, cid: cid(1), data: Uint8Array.from([7]) }), sacn.port);
  await until(() => events.length >= 2, 'two sACN frames');
  await delay(50);
  assert.deepEqual(events.map(event => [...Buffer.from(event.body.data, 'base64')]), [[5], [7]]);
  assert.deepEqual(await host.request('dmx.input', { enabled: false }), { active: false });
});
