// The C++ ports behind the spec binding (native/spec) against the JavaScript
// originals on the same inputs: generated slices, warps, polygons and output
// configurations must give the same results (numbers to 1e-9, ids aside).
import test from 'node:test';
import assert from 'node:assert/strict';
import { existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import * as jsGeometry from '../reference/output/geometry.js';
import * as jsModel from '../reference/output/output-model.js';

const built = [process.env.PRISM_SPEC_PATH, fileURLToPath(new URL('./native/prism_spec.node', import.meta.url)),
  fileURLToPath(new URL('../native/spec/build/Release/prism_spec.node', import.meta.url))].some(file => file && existsSync(file));
const skip = !built && 'spec binding not built (node scripts/build-native.mjs spec)';
const native = built ? { geometry: await import('../native/spec/geometry.mjs'), model: await import('../native/spec/output-model.mjs') } : null;

// A seeded generator keeps failures reproducible.
function random(seed) { return () => { seed = (seed * 1664525 + 1013904223) >>> 0; return seed / 2 ** 32; }; }

// Plain data with ids removed and numbers rounded, for comparison.
function canonical(value, ids = true) {
  if (ArrayBuffer.isView(value)) return [...value].map(v => canonical(v, ids));
  if (Array.isArray(value)) return value.map(v => canonical(v, ids));
  if (typeof value === 'number') return Number.isFinite(value) ? Math.round(value * 1e9) / 1e9 + 0 : String(value);
  if (value && typeof value === 'object') {
    const out = {};
    for (const key of Object.keys(value).sort()) if (!(ids && key === 'id') && key !== 'signature') out[key] = canonical(value[key], ids);
    return out;
  }
  return value;
}
// Single floats hold about seven digits: `a` with the ones that differ from `b`
// only in the last bit (another system's sine or cosine) taken from `b`.
function settled(a, b) {
  if (a instanceof Float32Array && b instanceof Float32Array && a.length === b.length) return a.map((v, i) => Math.abs(v - b[i]) <= Math.abs(b[i]) * 2 ** -23 ? b[i] : v);
  if (!a || !b || typeof a !== 'object' || typeof b !== 'object' || Array.isArray(a) || ArrayBuffer.isView(a)) return a;
  return Object.fromEntries(Object.keys(a).map(key => [key, settled(a[key], b[key])]));
}
const same = (a, b, message) => assert.deepEqual(canonical(settled(a, b)), canonical(b), message);

test('geometry: homographies, warps, polygons and meshes match the JavaScript module', { skip }, () => {
  const next = random(7);
  const n = (scale = 1) => (next() - 0.5) * 2 * scale;
  for (let round = 0; round < 40; round++) {
    const corners = [{ x: n(50), y: n(50) }, { x: 400 + n(50), y: n(50) }, { x: 400 + n(50), y: 300 + n(50) }, { x: n(50), y: 300 + n(50) }];
    const H = jsGeometry.quadHomography(corners);
    same(native.geometry.quadHomography(corners), H, `homography ${round}`);
    if (H) {
      same(native.geometry.invertHomography(H), jsGeometry.invertHomography(H));
      same(native.geometry.applyHomography(H, 0.3, 0.7), jsGeometry.applyHomography(H, 0.3, 0.7));
    }
    const cols = 2 + Math.floor(next() * 4), rows = 2 + Math.floor(next() * 4);
    const points = jsModel.identityWarpPoints(cols, rows).map(p => ({ x: p.x + n(0.05), y: p.y + n(0.05), ...(next() < 0.3 ? { hu: { x: n(0.1), y: n(0.1) } } : {}) }));
    for (const mode of ['grid', 'bezier', 'none']) {
      const warp = { mode, cols, rows, points };
      const js = jsGeometry.createWarpEvaluator(warp), cpp = native.geometry.createWarpEvaluator(warp);
      for (let k = 0; k < 5; k++) { const u = next(), v = next(); same(cpp(u, v), js(u, v), `${mode} warp ${round}`); }
      const slice = jsModel.createSlice({ input: { rect: { x: n(100) + 100, y: n(100) + 100, width: 200 + n(100), height: 150 + n(50) }, rotation: n(180), flipH: next() < 0.5 }, output: { corners, warp } }, { compositionWidth: 640, compositionHeight: 480 });
      const subdivisions = 1 + Math.floor(next() * 6);
      same(native.geometry.buildSliceMesh(slice, { subdivisions }), jsGeometry.buildSliceMesh(slice, { subdivisions }), `mesh ${mode} ${round}`);
      same(native.geometry.sliceOutputOutline(slice), jsGeometry.sliceOutputOutline(slice), `outline ${mode} ${round}`);
      const mesh = jsGeometry.buildSliceMesh(slice, { subdivisions });
      same(native.geometry.meshScreenPositions(mesh), jsGeometry.meshScreenPositions(mesh));
    }
    // Random polygons: star-ish shapes, sometimes self-intersecting.
    const count = 3 + Math.floor(next() * 9);
    const polygon = Array.from({ length: count }, (_, i) => { const angle = (i / count) * Math.PI * 2 + (next() < 0.15 ? n(2) : 0), radius = 20 + next() * 80; return { x: radius * Math.cos(angle), y: radius * Math.sin(angle) }; });
    same(native.geometry.triangulate(polygon), jsGeometry.triangulate(polygon), `triangulate ${round}`);
    same(native.geometry.isSimplePolygon(polygon), jsGeometry.isSimplePolygon(polygon));
    same(native.geometry.polygonArea(polygon), jsGeometry.polygonArea(polygon));
    const probe = { x: n(100), y: n(100) };
    same(native.geometry.pointInPolygon(probe, polygon), jsGeometry.pointInPolygon(probe, polygon));
    const poly = jsModel.createPolygonSlice({ input: { points: polygon } }, { compositionWidth: 640, compositionHeight: 480, screenWidth: 1280, screenHeight: 720 });
    same(native.geometry.buildSliceMesh(poly), jsGeometry.buildSliceMesh(poly), `polygon mesh ${round}`);
    const bezier = jsModel.shapePoints('ellipse', { x: n(10), y: n(10), width: 10 + next() * 50, height: 10 + next() * 50 });
    const segments = 4 + Math.floor(next() * 12);
    same(native.geometry.flattenPath(bezier, 'bezier', segments), jsGeometry.flattenPath(bezier, 'bezier', segments), 'bezier flatten');
    const rect = { x: n(20), y: n(20), width: 40, height: 30 }, targets = { xs: [0, 50, 100], ys: [0, 25, 75], threshold: 6 };
    same(native.geometry.snapRect(rect, targets), jsGeometry.snapRect(rect, targets));
  }
});

test('output model: normalized configurations match the JavaScript module', { skip }, () => {
  const next = random(11);
  const pick = list => list[Math.floor(next() * list.length)];
  const value = () => pick([undefined, null, 'x', -5, 0, 0.25, 0.5, 1, 3, 99999, true, false, {}, []]);
  const ctx = { compositionWidth: 1280, compositionHeight: 720 };
  for (let round = 0; round < 60; round++) {
    // Valid configurations with random field values (keeping ids, so the result is deterministic).
    const screen = (s) => ({ id: `s${s}`, name: pick(['Main', undefined, 7, 'n'.repeat(140)]), enabled: value(), delay: value(), opacity: value(), brightness: value(),
      device: pick([{ type: 'display', displayId: `d${Math.floor(next() * 2)}`, width: value(), height: 600 }, { type: 'spout', name: value() }, { type: 'ndi' }, value()]),
      slices: Array.from({ length: Math.floor(next() * 3) }, (_, i) => pick([
        { id: `s${s}-${i}`, name: value(), input: { rect: { x: value(), y: 10, width: value(), height: 300 }, rotation: value(), source: pick(['composition', 'layer:a', 'bad source']) },
          output: { corners: pick([undefined, [{ x: 1, y: 2 }, { x: 300, y: 4 }, { x: 290, y: 250 }, value()]]), warp: { mode: pick(['linear', 'bezier', 'grid', 'perspective', 'none', 'weird']), cols: value(), rows: 3 } },
          softEdge: { left: value(), gamma: value() }, mask: { enabled: value(), mode: pick(['bezier', 'linear']), points: [{ x: 0, y: 0, out: { x: 1, y: 1 } }, { x: 10, y: 0 }, { x: 5, y: value() }] }, blendMode: pick(['add', 'multiply']) },
        { id: `s${s}-${i}`, type: 'polygon', input: { points: [{ x: 0, y: 0 }, { x: 100, y: value() }, { x: 50, y: 80 }] }, output: { points: pick([undefined, [{ x: 1, y: 1 }], [{ x: 0, y: 0 }, { x: 9, y: 9 }, { x: 4, y: value() }]]) } },
      ])),
      masks: Array.from({ length: Math.floor(next() * 2) }, (_, i) => ({ id: `m${s}-${i}`, mode: pick(['bezier', 'linear']), points: jsModel.shapePoints(pick(['rect', 'ellipse', 'triangle'])) })),
    });
    const config = { version: 1, preset: pick([undefined, 'Stage', '']), screens: Array.from({ length: Math.floor(next() * 3) + 1 }, (_, s) => screen(s)) };
    const options = pick([ctx, {}, { compositionWidth: 3, compositionHeight: 99999 }]);
    let js, cpp;
    try { js = jsModel.normalizeOutputConfig(JSON.parse(JSON.stringify(config)), options); } catch (error) { js = { error: error.constructor.name, message: error.message }; }
    try { cpp = native.model.normalizeOutputConfig(JSON.parse(JSON.stringify(config)), options); } catch (error) { cpp = { error: error.constructor.name, message: error.message }; }
    assert.deepEqual(canonical(cpp, false), canonical(js, false), `config ${round}: ${JSON.stringify(config).slice(0, 400)}`);
  }
  // Generated ids differ, the rest does not.
  same(native.model.createOutputConfig(ctx), jsModel.createOutputConfig(ctx));
  same(native.model.createMask({ shape: 'ellipse', rect: { x: 0, y: 0, width: 100, height: 50 } }, ctx), jsModel.createMask({ shape: 'ellipse', rect: { x: 0, y: 0, width: 100, height: 50 } }, ctx));
  same(native.model.createScreen({ device: { width: 640, height: 360 } }, ctx), jsModel.createScreen({ device: { width: 640, height: 360 } }, ctx));
  const slice = jsModel.createSlice({ name: 'Left' }, ctx);
  same(native.model.duplicateSlice(slice, ctx), jsModel.duplicateSlice(slice, ctx));
  assert.match(native.model.uid('slice'), /^slice-[0-9a-f-]{36}$/);
});

test('dmx: normalized patches and sampled universes match the JavaScript module byte for byte', { skip }, async () => {
  const js = await import('../reference/dmx.js'), cpp = await import('../native/spec/dmx.mjs');
  const next = random(23);
  const pick = list => list[Math.floor(next() * list.length)];
  for (let round = 0; round < 40; round++) {
    const protocol = pick(['artnet', 'sacn', 'other']);
    const lumiverses = Array.from({ length: 1 + Math.floor(next() * 3) }, (_, i) => ({ id: `L${i}`, universe: pick([0, 1, 2, 5, 40000, 'x']), brightness: pick([1, 0.5, 2, undefined]), enabled: pick([true, true, false]), host: pick(['10.0.0.5', '0.0.0.0', 'bad', undefined]) }));
    const fixtures = Array.from({ length: 1 + Math.floor(next() * 5) }, (_, i) => ({
      id: pick([`F${i}`, `F${i}`, 'F0', 'bad id']), lumiverseId: pick(lumiverses).id, startChannel: pick([1, 100, 500, 0, 600]),
      rect: { x: next() * 40 - 5, y: next() * 30 - 5, width: 1 + next() * 40, height: 1 + next() * 30 }, rotation: pick([0, 0, 30, -90, 400]),
      columns: 1 + Math.floor(next() * 12), rows: 1 + Math.floor(next() * 6), order: pick(['row-major', 'column-major', 'snake', 'column-snake', 'nope']),
      flipH: next() < 0.3, flipV: next() < 0.3, channels: pick(['rgb', 'grb', 'rgbw', 'rgba', 'w', 'dimmer-rgb', 'rgb-dimmer', 'dimmer-rgbw', 'bogus']),
      brightness: pick([1, 0.7, undefined]), gamma: pick([1, 2.2, 0.5]), whiteMode: pick(['extract', 'add', 'off']), blackLevel: pick([0, 0.1]), name: pick(['  Bar\u0001 ', undefined, 'x'.repeat(80)]),
    }));
    const config = { protocol, host: pick(['192.168.1.2', undefined]), lumiverses, fixtures, rate: pick([44, 500, undefined]), input: { enabled: true, universe: 3, bindAddress: pick(['0.0.0.0', '127.0.0.1', 'x']) } };
    same(cpp.normalizeDmxConfig(config), js.normalizeDmxConfig(config), `normalize ${round}`);
    same([...cpp.dmxUniverseRoutes(config)], [...js.dmxUniverseRoutes(config)], `routes ${round}`);
    same(cpp.findChannelOverlaps(config), js.findChannelOverlaps(config), `overlaps ${round}`);
    same(cpp.fixtureSampleRect(config, { width: 40, height: 30 }), js.fixtureSampleRect(config, { width: 40, height: 30 }), `sample rect ${round}`);
    const width = 20 + Math.floor(next() * 30), height = 10 + Math.floor(next() * 25), pixels = new Uint8Array(width * height * 4);
    for (let i = 0; i < pixels.length; i++) pixels[i] = Math.floor(next() * 256);
    const options = pick([{}, { flipY: false }, { region: { x: -3, y: 2, width: width * 1.5, height: height / 2 } }]);
    const a = js.createDmxSampler().sample(pixels, width, height, config, options), b = cpp.createDmxSampler().sample(pixels, width, height, config, options);
    assert.deepEqual([...b.keys()], [...a.keys()], `universes ${round}`);
    for (const [universe, channels] of a) assert.deepEqual([...b.get(universe)], [...channels], `universe ${universe} in round ${round}`);
  }
});

test('dmx-network codec: Art-Net and sACN packets match byte for byte and decode the same', { skip }, async () => {
  const { createRequire } = await import('node:module');
  const js = createRequire(import.meta.url)('../reference/node/dmx-network.cjs'), cpp = await import('../native/spec/dmx-packets.mjs');
  const next = random(31);
  const pick = list => list[Math.floor(next() * list.length)];
  const bytes = length => Uint8Array.from({ length }, () => Math.floor(next() * 256));
  const outcome = run => { try { return { value: canonical(run()) }; } catch (error) { return { error: error.constructor.name, message: error.message }; } };
  const both = (name, ...args) => assert.deepEqual(outcome(() => cpp[name](...args)), outcome(() => js[name](...args)), `${name}(${JSON.stringify(args).slice(0, 200)})`);
  for (let round = 0; round < 80; round++) {
    const data = pick([bytes(Math.floor(next() * 513)), bytes(1), bytes(0), bytes(600), [1, 2, 3], undefined]);
    both('encodeArtDmx', { universe: pick([0, 1, 300, 0x7fff, 0x8000, -1, 2.5]), sequence: pick([0, 255, 256]), physical: pick([0, 3]), data });
    both('encodeArtPoll', pick([{}, { flags: 6, diagPriority: 0x40 }, { flags: 300 }]));
    both('encodeArtPollReply', { ip: pick(['10.1.2.3', '0.0.0.0', '256.1.1.1', '01.2.3.4']), shortName: pick(['Prism', 'é name', 'x'.repeat(40), '😀']), longName: pick(['Long', undefined]),
      ports: pick([[], [{ direction: 'output', universe: 17 }, { direction: 'input', universe: 18 }], [{ direction: 'output', universe: 1 }, { direction: 'output', universe: 40 }], [{ direction: 'sideways', universe: 1 }]]),
      mac: pick([Uint8Array.of(1, 2, 3, 4, 5, 6), undefined, Uint8Array.of(1)]), bindIndex: pick([0, 2]), oem: pick([0xffff, 0x10000]) });
    const cid = pick([Uint8Array.from({ length: 16 }, (_, i) => i), bytes(15), undefined]);
    both('encodeE131', { universe: pick([1, 7, 63999, 0, 64000, undefined]), sequence: pick([0, 9]), priority: pick([100, 201]), sourceName: pick(['Prism', 'ñandú'.repeat(20), '😀'.repeat(40)]), cid, data, options: pick([0, 0x40]) });
    both('e131MulticastAddress', pick([1, 300, 63999, 0]));
    both('portAddress', pick([0, 1, 127, 128]), pick([0, 15, 16]), pick([0, 15]));
    // Decoding valid packets, truncated ones and random corruption.
    const valid = [js.encodeArtDmx({ universe: 5, sequence: 3, data: bytes(24) }), js.encodeArtPoll(), js.encodeArtPollReply({ ip: '10.0.0.9', ports: [{ direction: 'output', universe: 33 }], shortName: 'Node', nodeReport: '#0001 ok' }),
      js.encodeE131({ universe: 9, cid: Uint8Array.from({ length: 16 }, (_, i) => i), data: bytes(100), sourceName: 'Desk ✓' })];
    for (const packet of valid) {
      const mutated = Uint8Array.from(packet);
      if (next() < 0.7) mutated[Math.floor(next() * mutated.length)] ^= 1 << Math.floor(next() * 8);
      const cut = next() < 0.3 ? mutated.subarray(0, Math.floor(next() * mutated.length)) : mutated;
      both('decodeArtNet', cut);
      both('decodeE131', cut);
    }
  }
});

test('smpte: timecode maths, LTC audio sample for sample and the LTC decoder match the JavaScript modules', { skip }, async () => {
  const js = await import('../reference/smpte.js'), cpp = await import('../native/spec/smpte.mjs');
  const jsDecoder = (await import('../reference/ltc-worklet.js')).PrismLTCDecoder, cppDecoder = (await import('../native/spec/ltc-worklet.mjs')).PrismLTCDecoder;
  const next = random(41);
  const pick = list => list[Math.floor(next() * list.length)];
  const fpsList = [23.976, 24, 25, 29.97, 30, 59.94, 60, 0, -5, 'x', 120.5, NaN];
  for (let round = 0; round < 200; round++) {
    const fps = pick(fpsList), drop = pick([true, false, 1, 0]);
    const count = Math.floor((next() - 0.2) * 3e6);
    same(cpp.framesToTimecode(count, fps, drop), js.framesToTimecode(count, fps, drop), `framesToTimecode(${count}, ${fps}, ${drop})`);
    const tc = { hours: Math.floor(next() * 30) - 2, minutes: next() * 70, seconds: pick([0, 59, 61, '5', null]), frames: Math.floor(next() * 64), fps, dropFrame: drop };
    for (const name of ['timecodeToFrames', 'timecodeToSeconds']) same(cpp[name](tc), js[name](tc), `${name}(${JSON.stringify(tc)})`);
    same(cpp.formatTimecode(tc), js.formatTimecode(tc));
    const seconds = next() * 90000 - 100;
    same(cpp.secondsToTimecode(seconds, fps, drop), js.secondsToTimecode(seconds, fps, drop));
    same(cpp.formatTimecode(seconds, fps, drop), js.formatTimecode(seconds, fps, drop));
    const text = pick(['01:02:03:04', '01:02:03;04', '00:01:00;00', '23:59:59.29', ' 1:2:3 ', '24:00:00:00', '1:2', '00:10:00;01', 'x', '']);
    same(cpp.parseTimecode(text, fps, drop), js.parseTimecode(text, fps, drop), `parseTimecode(${text}, ${fps}, ${drop})`);
    same(cpp.frameRate(fps, drop), js.frameRate(fps, drop));
    same([...cpp.ltcBits(tc, { userBits: 0xdeadbeef })], [...js.ltcBits(tc, { userBits: 0xdeadbeef })]);
    const window = { timecodeSeconds: next() * 20, clipOffsetSeconds: next() * 5, clipDuration: pick([4, 0, -1, NaN]), inPoint: next() * 0.5, outPoint: 0.5 + next() * 0.6, mode: pick(['hold', 'loop', 'stop']) };
    same(cpp.clipTimeFromTimecode(window), js.clipTimeFromTimecode(window));
  }
  for (const [fps, dropFrame, start] of [[25, false, '00:59:58:10'], [29.97, true, '00:09:58;20'], [23.976, false, 12.5]]) {
    const options = { start, frames: 30, fps, dropFrame, sampleRate: pick([44100, 48000]), amplitude: 0.4, userBits: 0x1234 };
    const a = js.generateLTC(options), b = cpp.generateLTC(options);
    assert.equal(b.length, a.length);
    assert.ok(a.every((value, i) => value === b[i]), `${fps} LTC is identical sample for sample`);
    // Noisy, offset audio through both decoders, in odd block sizes.
    const audio = Float32Array.from(a, value => value * 0.7 + 0.1 + (next() - 0.5) * 0.04);
    const decode = Decoder => { const frames = [], decoder = new Decoder(options.sampleRate, { onFrame: f => frames.push({ ...f }) }); for (let i = 0; i < audio.length; i += 113) decoder.process(audio.subarray(i, i + 113), i); return { frames, errors: decoder.errors }; };
    const ja = decode(jsDecoder), cb = decode(cppDecoder);
    assert.ok(ja.frames.length > 20, `${fps}: ${ja.frames.length} frames decoded`);
    same(cb, ja, `${fps}: decoded frames`);
  }
});

test('track triggers: normalization, matching, player choice and clip positions match the JavaScript module', { skip }, async () => {
  const js = await import('../reference/track-triggers.js'), cpp = await import('../native/spec/track-triggers.mjs');
  const next = random(53);
  const pick = list => list[Math.floor(next() * list.length)];
  const titles = ['Strobe', '  strobe ', 'STROBE', 'Ça va', 'ÇA  VA', 'Ünïcode  Track', 'ünïcode track', '', 'x'.repeat(250)];
  for (let round = 0; round < 150; round++) {
    const triggers = Array.from({ length: 1 + Math.floor(next() * 4) }, (_, i) => ({ id: pick([`t${i}`, 't0', 'bad id', 7]), clipId: pick(['c1', 'c 2', '']), title: pick([...titles, undefined]),
      artist: pick(['Deadmau5', 'deadmau5 ', undefined, '']), trackId: pick([0, 5, 12, 3.5, -1, '5']), offset: pick([0, 1.5, '2', 'x', 5000]), sync: pick([true, false, 0]), stopWithTrack: pick([undefined, false]) }));
    same(cpp.normalizeTrackTriggers(triggers), js.normalizeTrackTriggers(triggers), `normalize ${round}`);
    const trigger = js.normalizeTrackTriggers(triggers)[0] || { title: 'strobe', artist: '', trackId: 5, offset: 0 };
    const players = Array.from({ length: 1 + Math.floor(next() * 4) }, (_, i) => ({ number: Math.floor(next() * 4) + 1, trackId: pick([0, 5, 12]), playing: next() < 0.5, onAir: next() < 0.5,
      master: next() < 0.3, position: next() * 300, pitch: pick([0, 6, -8, 'x']), track: { title: pick(titles), artist: pick(['Deadmau5', 'DEADMAU5', 'Other']) } }));
    for (const player of players) same(cpp.triggerMatches(trigger, player), js.triggerMatches(trigger, player));
    for (const requireOnAir of [false, true]) {
      const a = js.playerFor(trigger, players, { requireOnAir }), b = cpp.playerFor(trigger, players, { requireOnAir });
      assert.equal(b?.player, a?.player, `player choice ${round}`); assert.equal(b?.live, a?.live);
    }
    const clip = { duration: pick([4, 0, 'x', 120]), inPoint: pick([0, 0.25, undefined]), outPoint: pick([1, 0.75, undefined]) };
    const elapsed = next() * 2;
    same(cpp.clipPosition(trigger, players[0], clip, elapsed), js.clipPosition(trigger, players[0], clip, elapsed), `clip position ${round}`);
    same(cpp.trackLabel(trigger), js.trackLabel(trigger));
  }
});

test('model: validated and serialized projects match the JavaScript module', { skip }, async () => {
  const js = await import('../reference/model.js'), cpp = await import('../native/spec/model.mjs');
  const next = random(67);
  const pick = list => list[Math.floor(next() * list.length)];
  const value = () => pick([undefined, null, 'x', -5, 0, 0.5, 1, 3, 99999, true, false, {}, [], 'screen', 'Add', 'isf:wipe', '#00ff00', '#00FF00aa']);
  const mutate = (object, depth = 0) => {
    for (const key of Object.keys(object)) {
      if (next() < 0.12) object[key] = value();
      else if (object[key] && typeof object[key] === 'object' && depth < 5 && next() < 0.6) mutate(object[key], depth + 1);
    }
    if (next() < 0.2) object[pick(['opacity', 'blend', 'effects', 'audioEffects', 'animations', 'dashboard', 'mask', 'cues', 'kind', 'speed', 'params', 'renderOrder', 'transitionMode'])] = value();
  };
  const effect = () => ({ id: `e${Math.floor(next() * 1e6)}`, type: pick(['blur', 'hue-rotate', 'isf:custom', 'nope', 'gain', 'delay']), enabled: value(), opacity: value(), blend: value(),
    params: { amount: value(), mode: value(), color: value(), extra_key: value() }, animations: { amount: { mode: pick(['bpm', 'timeline', 'fft', 'bad']), min: value(), max: value(), points: [[0, 1], [0.5, value()], [1, 0]], stepped: value(), fft: { source: value(), hi: value() } } } });
  for (let round = 0; round < 40; round++) {
    const project = JSON.parse(JSON.stringify(js.createProject()));
    for (const layer of project.layers) {
      layer.effects = Array.from({ length: Math.floor(next() * 3) }, effect);
      for (const deck of Object.keys(layer.clips)) for (const clip of layer.clips[deck]) if (clip) {
        clip.effects = Array.from({ length: Math.floor(next() * 2) }, effect);
        clip.audioEffects = Array.from({ length: Math.floor(next() * 2) }, effect);
        clip.animations = { opacity: { mode: 'bpm', beats: value() }, 'source.speed': { mode: 'timeline', min: value() } };
        clip.dashboard = [{ key: pick(['opacity', 'speed', 'nope']), value: value() }];
      }
    }
    project.groups = [{ id: 'g1', name: value(), opacity: value(), mask: { id: 'mg', path: 'x.png', url: 'blob:x' } }];
    project.layers[0].groupId = pick(['g1', 'g2']);
    project.shortcuts = [{ source: pick(['midi', 'osc', 'bad']), target: 'layer/l/opacity', input: { channel: value(), number: value() }, mode: value() }];
    project.mappings = [{ id: 'm', channel: value(), enabled: value(), junk: { deep: 1 } }];
    project.output = { displayId: value(), fullscreen: value(), width: value(), extra: 1 };
    mutate(project);
    project.version = 1;
    let a, b;
    try { a = js.validateProject(JSON.parse(JSON.stringify(project))); } catch (error) { a = { error: error.constructor.name, message: error.message.replace(/-[0-9a-f-]{36}/, '-<uid>') }; }
    try { b = cpp.validateProject(JSON.parse(JSON.stringify(project))); } catch (error) { b = { error: error.constructor.name, message: error.message.replace(/-[0-9a-f-]{36}/, '-<uid>') }; }
    assert.deepEqual(canonical(b), canonical(a), `validate ${round}`);
    if (!a.error) same(cpp.serializeProject(JSON.parse(JSON.stringify(project))), js.serializeProject(JSON.parse(JSON.stringify(project))), `serialize ${round}`);
  }
  for (const [group, position, curve] of [['A', 0.2, 'linear'], ['B', 0.7, 'smooth'], ['A', 0.6, 'cut'], ['none', 0.5, 'overlap'], ['B', 'x', undefined]]) same(cpp.crossfadeGain(group, position, curve), js.crossfadeGain(group, position, curve));
  // Fresh projects have random ids: compare the clip rows in deck order.
  const rows = project => ({ ...project, selectedDeckId: project.decks.findIndex(deck => deck.id === project.selectedDeckId),
    layers: project.layers.map(layer => ({ ...layer, activeClipId: layer.clips[project.decks[0].id].findIndex(clip => clip?.id === layer.activeClipId), clips: project.decks.map(deck => layer.clips[deck.id]) })) });
  same(rows(cpp.createProject()), rows(js.createProject()), 'createProject');
});

test('transport: random operation sequences produce the same frames, states and project changes', { skip }, async () => {
  const js = await import('../reference/model.js'), cpp = await import('../native/spec/model.mjs');
  const next = random(79);
  const pick = list => list[Math.floor(next() * list.length)];
  const frameView = frames => frames.map(({ layer, clip, ...rest }) => ({ layer: layer.id, clip: clip.id, ...rest }));
  for (let round = 0; round < 25; round++) {
    const base = js.createProject();
    base.layers[1].transition = pick([0, 0.5, 2]);
    base.layers[2].autoPilot = pick(['off', 'next', 'random', 'previous']);
    base.layers[0].transitionMode = pick(['normal', 'random', 'add']);
    base.quantize = pick([0, 0, 1, 4]);
    for (const layer of base.layers) for (const deck of base.decks) for (const clip of layer.clips[deck.id]) if (clip) {
      clip.loop = pick(['loop', 'once', 'once-clear', 'pingpong', 'random', 'loop']);
      clip.direction = pick([1, 1, -1, 0]);
      clip.trigger = pick(['restart', 'continue', 'relative', 'piano', 'restart']);
      clip.beatSync = next() < 0.3; clip.beatLoop = pick([0, 0, 1, 0.5]);
      clip.speed = pick([1, 0.5, 2]); clip.inPoint = pick([0, 0.1]); clip.outPoint = pick([1, 0.8]);
      if (next() < 0.2) { clip.randomInterval = 0.5; clip.randomDistance = pick([null, 1]); }
      clip.autoPilot = pick(['inherit', 'inherit', 'off', 'next']);
      clip.clipTarget = pick(['inherit', 'own', 'selected', 'free']);
    }
    const a = JSON.parse(JSON.stringify(js.validateProject(base))), b = JSON.parse(JSON.stringify(a));
    const ta = new js.Transport(a), tb = new cpp.Transport(b);
    let time = 1 + next() * 10;
    const log = [];
    for (let step = 0; step < 60; step++) {
      time += pick([1 / 60, 1 / 30, 0.25, 1.3, 0]);
      const layer = pick(a.layers), deck = pick(a.decks), column = Math.floor(next() * 5);
      const clip = layer.clips[deck.id][column];
      const op = pick(['tick', 'tick', 'tick', 'trigger', 'trigger', 'stop', 'release', 'seek', 'cue', 'setCue', 'direction', 'syncBeat', 'resync', 'rate', 'state', 'paused']);
      // Every random argument is drawn once, so both transports get the same call.
      const args = { inputId: pick(['a', 'b', undefined]), releaseOptions: next() < 0.5 ? {} : { inputId: 'a' }, position: next(), cueIndex: Math.floor(next() * 7), setIndex: Math.floor(next() * 6),
        mode: pick(['forward', 'backward', 'pause', 'random']), pin: next() < 0.3, beat: next() * 100, rate: pick([null, 0, 0.5, 2]) };
      const run = (t, project) => {
        const l = project.layers.find(item => item.id === layer.id);
        switch (op) {
          case 'tick': return frameView(t.tick(time));
          case 'trigger': return clip ? t.triggerRouted(l.id, clip.id, time, { selectedLayerId: project.layers[0].id, inputId: args.inputId }) : null;
          case 'stop': return t.stop(l.id);
          case 'release': return clip ? t.release(l.id, clip.id, args.releaseOptions) : null;
          case 'seek': return t.seek(l.id, args.position);
          case 'cue': return t.cue(l.id, args.cueIndex);
          case 'setCue': return t.setCue(l.id, args.setIndex);
          case 'direction': return t.setGlobalDirection(args.mode, { pin: args.pin });
          case 'syncBeat': return t.syncBeat(args.beat, 4, time);
          case 'resync': return t.resync(time);
          case 'rate': return t.setExternalRate(l.id, args.rate);
          case 'state': { const s = t.getState(l.id); return s && { ...s, clip: s.clip?.id ?? null }; }
          case 'paused': project.paused = !project.paused; return null;
          default: return null;
        }
      };
      const ra = run(ta, a), rb = run(tb, b);
      log.push(op);
      assert.deepEqual(canonical(rb, false), canonical(ra, false), `round ${round} step ${step} (${log.slice(-6).join(', ')})`);
      assert.equal(tb.beat, ta.beat);
    }
    assert.deepEqual(canonical(b, false), canonical(a, false), `round ${round}: project after the sequence`);
  }
});

test('composition: random editing sequences leave the same projects, results and errors', { skip }, async () => {
  const jsModel = await import('../reference/model.js');
  const js = { ...await import('../reference/composition.js'), ...await import('../reference/persistent-clips.js') };
  const cpp = { ...await import('../native/spec/composition.mjs'), ...await import('../native/spec/persistent-clips.mjs') };
  const next = random(97);
  const pick = list => list[Math.floor(next() * list.length)];
  // Fresh ids differ between implementations: compare structure with ids replaced by their order of appearance.
  // Fresh ids differ between implementations: rows go in deck order, references become positions, other ids are blanked.
  const ID = /^(clip|layer|deck|group|mask|audio|effect)-/;
  const blank = v => typeof v === 'string' && ID.test(v) ? '#' : Array.isArray(v) ? v.map(blank) : v && typeof v === 'object' ? Object.fromEntries(Object.keys(v).sort().map(k => [k, blank(v[k])])) : v;
  const shape = value => {
    const v = JSON.parse(JSON.stringify(value ?? null));
    if (v && Array.isArray(v.layers) && Array.isArray(v.decks)) {
      const where = id => { for (const [d, deck] of v.decks.entries()) for (const layer of v.layers) { const c = (layer.clips?.[deck.id] || []).findIndex(x => x?.id === id); if (c >= 0) return `${v.layers.indexOf(layer)}/${d}/${c}`; } return id ?? null; };
      for (const layer of v.layers) {
        layer.activeClipId = where(layer.activeClipId);
        layer.groupId = layer.groupId == null ? layer.groupId : (v.groups || []).findIndex(g => g.id === layer.groupId);
        layer.clips = v.decks.map(deck => layer.clips?.[deck.id]);
      }
      v.selectedDeckId = v.decks.findIndex(deck => deck.id === v.selectedDeckId);
    }
    return blank(v);
  };;
  const outcome = run => { try { return { value: run() }; } catch (error) { return { error: error.constructor.name, message: error.message }; } };
  for (let round = 0; round < 20; round++) {
    const base = jsModel.validateProject(jsModel.createProject());
    for (const layer of base.layers) for (const deck of base.decks) for (const clip of layer.clips[deck.id]) if (clip && next() < 0.2) clip.persistent = true;
    const a = jsModel.validateProject(JSON.parse(JSON.stringify(base))), b = JSON.parse(JSON.stringify(a));
    const groupA = { version: 1, mode: 'copy', clip: null }, clipboards = [null, null];
    for (let step = 0; step < 40; step++) {
      // Positions, not ids: fresh ids differ between the two projects.
      const layerIndex = Math.floor(next() * a.layers.length), deckIndex = Math.floor(next() * a.decks.length), column = Math.floor(next() * 9);
      const otherIndex = Math.floor(next() * a.layers.length), otherDeckIndex = Math.floor(next() * a.decks.length), otherColumn = Math.floor(next() * 9);
      const op = pick(['insertColumn', 'removeColumn', 'setColumnCount', 'addDeck', 'removeDeck', 'renameDeck', 'moveDeck', 'addLayer', 'removeLayer', 'moveLayer', 'moveClip', 'moveClip', 'copyPaste', 'cutPaste',
        'createGroupForLayer', 'setLayerGroup', 'ungroup', 'duplicateLayer', 'clearLayerClips', 'setPersistent', 'visibleSlot', 'getSlot', 'columnCount']);
      const extra = { swap: next() < 0.6, name: pick(['  Named ', '', undefined, 'x'.repeat(300)]), count: pick([4, 8, 12, 0, 70]), index: Math.floor(next() * 4), enabled: next() < 0.5 };
      const run = (impl, project, slot) => {
        const l = project.layers[layerIndex], o = project.layers[otherIndex], deck = project.decks[deckIndex], otherDeck = project.decks[otherDeckIndex];
        const from = { layerId: l.id, deckId: deck.id, column }, to = { layerId: o.id, deckId: otherDeck.id, column: otherColumn };
        switch (op) {
          case 'insertColumn': return impl.insertColumn(project, Math.min(column, impl.columnCount(project)));
          case 'removeColumn': return shape(impl.removeColumn(project, column).map(item => ({ ...item, clip: item.clip.id })));
          case 'setColumnCount': return impl.setColumnCount(project, extra.count);
          case 'addDeck': return impl.addDeck(project, extra.name).name;
          case 'removeDeck': return impl.removeDeck(project, deck.id).name;
          case 'renameDeck': return impl.renameDeck(project, deck.id, extra.name).name;
          case 'moveDeck': return impl.moveDeck(project, deck.id, extra.index).name;
          case 'addLayer': return impl.addLayer(project, extra.name, extra.index).name;
          case 'removeLayer': return impl.removeLayer(project, l.id).name;
          case 'moveLayer': return impl.moveLayer(project, l.id, extra.index).name;
          case 'moveClip': return shape(impl.moveClip(project, from, to, { swap: extra.swap })?.id);
          case 'copyPaste': { const c = impl.copyClip(project, from); return shape(impl.pasteClip(project, to, c)?.id); }
          case 'cutPaste': { clipboards[slot] = impl.cutClip(project, from); return shape([impl.pasteClip(project, to, clipboards[slot])?.id, clipboards[slot].mode]); }
          case 'createGroupForLayer': return shape(impl.createGroupForLayer(project, l.id, extra.name).name);
          case 'setLayerGroup': return shape(impl.setLayerGroup(project, l.id, project.groups?.[0]?.id ?? null).id);
          case 'ungroup': return impl.ungroup(project, project.groups?.[0]?.id);
          case 'duplicateLayer': return shape(impl.duplicateLayer(project, l.id).name);
          case 'clearLayerClips': return shape(impl.clearLayerClips(project, l.id).id);
          case 'setPersistent': { const clip = l.clips[deck.id]?.find(Boolean); return clip ? shape(impl.setPersistent(project, clip.id, extra.enabled)?.id) : null; }
          case 'visibleSlot': { const v = impl.visibleSlot(project, l, deck.id, column); return shape({ clip: v.clip?.id, covered: v.covered?.id, from: v.persistentFrom }); }
          case 'getSlot': { const s = impl.getSlot(project, from); return shape({ ...s, layer: s.layer.id, clip: s.clip?.id }); }
          case 'columnCount': return impl.columnCount(project);
          default: return null;
        }
      };
      const ra = outcome(() => run(js, a, 0)), rb = outcome(() => run(cpp, b, 1));
      assert.deepEqual(rb, ra, `round ${round} step ${step} ${op}`);
      assert.deepEqual(shape(b), shape(a), `round ${round} step ${step} ${op}: project`);
    }
    void groupA;
  }
});

test('animation: animators and applyAnimations give the same values frame by frame', { skip }, async () => {
  const js = { ...await import('../reference/animation.js'), ...await import('../reference/automation.js'), model: await import('../reference/model.js') };
  const cpp = { ...await import('../native/spec/animation.mjs'), ...await import('../native/spec/automation.mjs'), model: await import('../native/spec/model.mjs') };
  const next = random(113);
  const pick = list => list[Math.floor(next() * list.length)];
  const raw = () => ({ mode: pick(['timeline', 'bpm', 'clip', 'fft', 'dashboard']), valueType: pick(['float', 'int', 'bool', 'choice']), count: pick([2, 5]), min: pick([0, -1, 10]), max: pick([1, 100]),
    duration: pick([0.5, 2, 4]), beats: pick([1, 4]), speed: pick([1, 0.5, 2, 0]), direction: pick([1, -1, 0]), loop: pick(['loop', 'pingpong', 'once', 'random']),
    shape: pick(['ramp', 'sine', 'triangle', 'square', 'random', 'envelope']), inPoint: pick([0, 0.2]), outPoint: pick([1, 0.8]), phase: pick([0, 0.3]), points: [[0, 0], [0.4, pick([0.9, 0.1])], [1, 1]],
    stepped: next() < 0.3, dial: Math.floor(next() * 8), invert: next() < 0.2, fft: { source: pick(['composition', 'layer', 'clip']), lo: 0, hi: pick([0.3, 1]), gain: pick([1, 4]), fall: pick([0, 0.5, 1]), response: pick(['up', 'down', 'speed+', 'speed-']) } });
  const spectrum = Array.from({ length: 64 }, () => next());
  for (let round = 0; round < 30; round++) {
    const animation = js.normalizeAnimation(raw(), { type: 'float', min: 0, max: 1 });
    same(cpp.normalizeAnimation(animation), js.normalizeAnimation(animation));
    const ja = new js.Animator(), ca = new cpp.Animator();
    let beat = next() * 8;
    for (let step = 0; step < 40; step++) {
      const context = { dt: pick([1 / 60, 0.1, 0.5]), beat: beat += pick([0, 0.25, 1]), clipPosition: next(), dial: () => next() < 0.5 ? 0.7 : 0.2, spectrum: () => spectrum };
      const dialValue = context.dial();
      const fixed = { ...context, dial: () => dialValue };
      same(ca.evaluate(animation, fixed), ja.evaluate(animation, fixed), `round ${round} step ${step}`);
      same(ca.phase(animation), ja.phase(animation)); same(ca.level(animation), ja.level(animation));
    }
    const travel = next() * 5;
    same(cpp.foldPhase(animation, travel), js.foldPhase(animation, travel));
    same(cpp.outputValue(animation, travel / 5), js.outputValue(animation, travel / 5));
    same(cpp.shapeValue(animation, travel / 5, 3), js.shapeValue(animation, travel / 5, 3));
  }
  // applyAnimations over a project with animations on every kind of owner.
  const base = js.model.createProject();
  base.animations = { masterOpacity: { mode: 'timeline', duration: 2 }, crossfader: { mode: 'fft', fft: { source: 'composition', response: 'up' } } };
  base.layers[0].animations = { opacity: { mode: 'bpm', beats: 2 }, x: { mode: 'dashboard', dial: 1 } };
  base.layers[0].dashboard = [{ key: 'opacity', value: 0.3 }, { key: 'volume', value: 0.6 }];
  const deck = base.decks[0].id, clip = base.layers[0].clips[deck][0];
  clip.animations = { 'source.speed': { mode: 'clip', min: 0, max: 4 }, scale: { mode: 'fft', fft: { source: 'clip', response: 'speed+' } } };
  const a = js.model.validateProject(base), b = JSON.parse(JSON.stringify(a));
  const ta = new js.model.Transport(a), tb = new cpp.model.Transport(b);
  ta.trigger(a.layers[0].id, clip.id, 1); tb.trigger(b.layers[0].id, clip.id, 1);
  const animatorA = new js.Animator(), animatorB = new cpp.Animator();
  const spectra = (source, id) => source === 'clip' && id ? spectrum.map(v => v * 0.5) : spectrum;
  for (let step = 0; step < 30; step++) {
    const time = 1 + step / 20;
    const fa = ta.tick(time), fb = tb.tick(time);
    const options = { dt: 1 / 20, beat: ta.beat, spectrum: spectra };
    assert.equal(cpp.applyAnimations(b, fb, animatorB, options), js.applyAnimations(a, fa, animatorA, options));
    assert.deepEqual(canonical(b, false), canonical(a, false), `applyAnimations step ${step}`);
  }
});

test('controls: random OSC messages change projects and call back the same way', { skip }, async () => {
  const js = { ...(await import('../reference/model.js')), ...(await import('../reference/controls.js')) };
  const cpp = { ...(await import('../native/spec/model.mjs')), ...(await import('../native/spec/controls.mjs')) };
  const next = random(131);
  const pick = list => list[Math.floor(next() * list.length)];
  const PROPERTIES = ['name', 'bypassed', 'solo', 'group', 'select', 'clear', 'moveup', 'movedown', 'preview', 'connect', 'disconnectall',
    'video/opacity/values', 'video/opacity/textvalue', 'video/scale/values', 'video/rotatez/textvalue', 'video/positionx/values', 'video/positiony/textvalue',
    'video/anchorx/values', 'video/width/textvalue', 'video/height/values', 'video/fadeout/values', 'audio/volume/values', 'audio/volume/textvalue',
    'audio/pan/values', 'video/effect1/bypassed', 'video/effect2/bypassed', 'video/position/values', 'video/position/textvalue', 'video/position/direction',
    'video/position/speed', 'video/position/playmode', 'video/position/playmodeaway', 'video/nothing/values', 'audio/effect1/bypassed'];
  const ARGS = [[1], [0], [2], [3], [0.25], [0.9], [-3], [1.5], ['42'], [' 7.5 '], ['abc'], ['1e3'], ['Name ✓'], [true], [], [0.1, 0.5, 0.8], [0.6, 0.2, 0.9], [NaN], [{ type: 'f', value: 0.4 }]];
  const view = state => state && { ...state, clip: state.clip?.id ?? null };
  let handled = 0, callbacks = 0;
  for (let round = 0; round < 12; round++) {
    const base = js.createProject();
    for (const layer of base.layers) for (const deck of base.decks) for (const clip of layer.clips[deck.id]) if (clip) {
      clip.loop = pick(['loop', 'once', 'pingpong', 'random']); clip.duration = pick([4, 10]);
      clip.effects = [{ id: 'fx-a', type: 'invert', enabled: true, amount: 0.5 }, { id: 'fx-b', type: 'grayscale', enabled: true, amount: 0.5 }];
    }
    base.effects = [{ id: 'fx-a', type: 'invert', enabled: true, amount: 0.5 }];
    const a = JSON.parse(JSON.stringify(js.validateProject(base))), b = JSON.parse(JSON.stringify(a));
    const side = (lib, project) => {
      const transport = new lib.Transport(project), calls = [];
      transport.tick(0);
      const context = {
        project, transport,
        triggerClip: (layer, clip) => { calls.push(['clip', layer.id, clip.id]); transport.trigger(layer.id, clip.id, 1); },
        triggerColumn: index => { calls.push(['column', index]); for (const layer of project.layers) { const clip = layer.clips[project.selectedDeckId][index]; if (clip) transport.trigger(layer.id, clip.id, 1); } },
        selectLayer: id => calls.push(['layer', id]), selectClip: id => calls.push(['preview', id]),
      };
      if (next() < 0.5) context.stopLayer = id => { calls.push(['stop', id]); transport.stop(id); };
      return { lib, project, transport, calls, context };
    };
    const sa = side(js, a), sb = side(cpp, b);
    sb.context.stopLayer = sa.context.stopLayer && (id => { sb.calls.push(['stop', id]); sb.transport.stop(id); });
    for (let step = 0; step < 50; step++) {
      const scope = pick(['/composition', '/layer1', '/layer2', '/layer4', '/layer1/clip1', '/layer2/clip3', '/layer3/clip9', '/track2', '/track1']);
      const address = pick([scope + '/' + pick(PROPERTIES), scope + '/' + pick(PROPERTIES), scope + '/' + pick(PROPERTIES), '/bad', scope + '/connect']);
      const property = address.slice(address.lastIndexOf('/') + 1);
      const fitting = {
        values: () => address.includes('/position/') && next() < 0.3 ? pick(ARGS.filter(item => item.length === 3)) : [next()],
        textvalue: () => [String(Math.round((next() * 400 - 100) * 10) / 10)], name: () => [pick(['A', 'Name ✓', 'x'.repeat(300)])],
        direction: () => [Math.floor(next() * 4)], playmode: () => [Math.floor(next() * 3)], group: () => [Math.floor(next() * 3)], speed: () => [next()],
        bypassed: () => [Math.floor(next() * 2)], solo: () => [Math.floor(next() * 2)], connect: () => [next() < 0.7 ? 1 : 0], playmodeaway: () => [Math.floor(next() * 2)],
      }[property];
      const args = fitting && next() < 0.8 ? fitting() : next() < 0.5 ? [1] : pick(ARGS);
      const form = pick(['args', 'args', 'args', 'value', 'path']);
      const message = form === 'args' ? { address, args } : form === 'value' ? { address, value: args[0] } : { path: address, args };
      if (next() < 0.15) sa.transport.tick(1 + step), sb.transport.tick(1 + step);
      const ra = sa.lib.applyOSC(sa.context, structuredClone(message)), rb = sb.lib.applyOSC(sb.context, structuredClone(message));
      const where = `round ${round} step ${step} ${JSON.stringify(message)}`;
      assert.equal(rb, ra, where);
      if (ra) handled++;
      assert.deepEqual(sb.calls, sa.calls, where);
      for (const layer of a.layers) assert.deepEqual(canonical(view(sb.transport.getState(layer.id)), false), canonical(view(sa.transport.getState(layer.id)), false), where);
      assert.deepEqual(canonical(b, false), canonical(a, false), where);
    }
    callbacks += sa.calls.length;
  }
  // The sequences must exercise the address tree, not only rejections.
  assert.ok(handled > 120 && callbacks > 20, `handled ${handled}, callbacks ${callbacks}`);
});

test('osc codec: packets, bundles and damaged bytes parse the same; arguments encode byte for byte', { skip }, async () => {
  const { createRequire } = await import('node:module');
  const js = createRequire(import.meta.url)('../reference/node/osc.cjs'), cpp = await import('../native/spec/osc.mjs');
  const next = random(173);
  const pick = list => list[Math.floor(next() * list.length)];
  const outcome = run => { try { return { value: run() }; } catch (error) { return { error: error.constructor.name, message: error.message }; } };
  const encodeBoth = (address, args, where) => {
    const a = outcome(() => js.encodeOSC(address, args)), b = outcome(() => cpp.encodeOSC(address, args));
    assert.deepEqual(b.error ? b : { value: [...b.value] }, a.error ? a : { value: [...a.value] }, where);
    return a.value;
  };
  const counts = { parsed: 0, messages: 0, failed: 0 };
  const parseBoth = (buffer, where) => {
    const expected = outcome(() => js.parseOSC(buffer));
    assert.deepEqual(outcome(() => cpp.parseOSC(buffer)), expected, where);
    if (expected.error) counts.failed++; else { counts.parsed++; counts.messages += expected.value.length; }
  };
  const ARGS = [0, 1, -1, 7, 2 ** 31 - 1, -(2 ** 31), 2 ** 31, -(2 ** 31) - 1, -0, 0.5, -1.25, 1e-40, 3.4e38, 3.5e38, 1e300, Math.PI, NaN, Infinity, true, false,
    '', 'abc', 'Name ✓', '🎛️ knob', 'x'.repeat(1023) + '😀', 'y'.repeat(2000), null, undefined, {}, [1], { type: 'f', value: 1 }];
  const ADDRESSES = ['/layer1/video/opacity/values', '/composition/tempocontroller/tempo', '/a', '/', '/x'.repeat(130), 'layer1', '/sp ace', '/ünïcode', '/a#b', 5, null];
  const packets = [];
  for (let i = 0; i < 300; i++) {
    const args = Array.from({ length: Math.floor(next() * (next() < 0.1 ? 20 : 5)) }, () => pick(ARGS));
    const address = next() < 0.85 ? pick(ADDRESSES.slice(0, 3)) : pick(ADDRESSES);
    const packet = encodeBoth(address, next() < 0.05 ? 'nope' : args, `encode ${i} ${String(address).slice(0, 40)} ${JSON.stringify(args).slice(0, 120)}`);
    if (packet) packets.push(packet);
  }
  const valid = packets.slice();
  // Hand-made packets: other tags, invalid UTF-8 in strings, NaN floats.
  const raw = (...parts) => Buffer.concat(parts.map(part => typeof part === 'string' ? Buffer.from(part, 'latin1') : Buffer.from(part)));
  packets.push(raw('/a\0\0', ',s\0\0', [0x41, 0xC3, 0x28, 0xE2, 0x82, 0, 0, 0]), raw('/a\0\0', ',s\0\0', [0xF0, 0x9F, 0x98, 0x80, 0xED, 0xA0, 0x80, 0xFF, 0]),
    raw('/a\0\0', ',f\0\0', [0x7F, 0xC0, 0, 0]), raw('/a\0\0', ',b\0\0', [0, 0, 0, 0]), raw('/a\0\0', ',TFN', [0, 0, 0, 0]), raw('/a\0\0', 'xx\0\0'),
    raw('/a\0\0', ',i\0\0', [1, 2, 3]), raw('/a\0\0', ',\0\0\0', [9, 9, 9, 9]), raw('/a\0\0\0\0\0\0', ',\0\0\0'), raw('/a\0\0', ',\0\0\0'.slice(0, 3)));
  const bundle = (time, elements) => raw('#bundle\0', [0, 0, 0, 0, 0, 0, 0, time], ...elements.flatMap(element => [[element.length >>> 24, element.length >>> 16 & 255, element.length >>> 8 & 255, element.length & 255], element]));
  for (let i = 0; i < 120; i++) {
    const elements = Array.from({ length: Math.floor(next() * 6) }, () => pick(next() < 0.9 ? valid : packets));
    let packet = bundle(pick([0, 1, 1, 1, 2]), elements);
    for (let depth = Math.floor(next() * (next() < 0.8 ? 4 : 7)); depth > 0; depth--) packet = bundle(1, [packet]);
    packets.push(packet);
  }
  packets.push(bundle(1, Array.from({ length: 65 }, () => packets[0])), bundle(1, [packets[0], Buffer.alloc(0)]));
  for (const [index, packet] of packets.entries()) {
    parseBoth(packet, `packet ${index}`);
    for (let k = 0; k < 4; k++) {
      const damaged = Buffer.from(packet);
      const kind = pick(['flip', 'truncate', 'extend', 'zero']);
      const at = Math.floor(next() * damaged.length);
      let buffer = damaged;
      if (kind === 'flip') damaged[at] ^= 1 << Math.floor(next() * 8);
      else if (kind === 'zero') damaged[at] = 0;
      else if (kind === 'truncate') buffer = damaged.subarray(0, at);
      else buffer = Buffer.concat([damaged, Buffer.from([0, 0, 0, Math.floor(next() * 256)])]);
      parseBoth(buffer, `packet ${index} ${kind} at ${at}`);
    }
  }
  parseBoth(Buffer.alloc(70000), 'oversized');
  parseBoth(new Uint8Array(16), 'not a Buffer');
  // Both valid and damaged packets must be well represented.
  assert.ok(counts.parsed > 250 && counts.messages > 350 && counts.failed > 400, JSON.stringify(counts));
});

test('controllers: APC protocol and manager match over random MIDI streams, port changes and refused sends', { skip }, async () => {
  const js = { ...(await import('../reference/controllers/apc.js')), ...(await import('../reference/controllers/manager.js')) };
  const cpp = { ...(await import('../native/spec/apc.mjs')), ...(await import('../native/spec/controller-manager.mjs')) };
  const model = await import('../reference/model.js');
  const next = random(211);
  const pick = list => list[Math.floor(next() * list.length)];
  const byte = () => Math.floor(next() * 256);
  // Protocol functions on random input.
  assert.deepEqual(Object.keys(cpp.NOTE), Object.keys(js.NOTE));
  assert.deepEqual([cpp.MODELS, cpp.NOTE, cpp.CC, cpp.LED, cpp.IDENTITY_REQUEST, cpp.COLUMNS, cpp.ROWS, cpp.STRIPS], [js.MODELS, js.NOTE, js.CC, js.LED, js.IDENTITY_REQUEST, js.COLUMNS, js.ROWS, js.STRIPS]);
  for (const name of ['Akai APC40', 'APC40', 'APC 40 mkII', 'apc40 MK2', '2- APC20', 'APC 20', 'Launchpad', '', null, undefined, 40])
    assert.equal(cpp.matchModel(name), cpp.MODELS[js.matchModel(name)?.id] ?? null, String(name));
  for (let i = 0; i < 3000; i++) {
    const m = pick([js.MODELS.apc40, js.MODELS.apc20]);
    const status = pick([0x90, 0x80, 0xb0, 0xa0, 0xf0]) | Math.floor(next() * (next() < 0.5 ? 2 : 16));
    const data = pick([[status, byte() & 0x7f, byte() & 0x7f], [status, byte() & 0x7f], [status], [], [status, 0x35 + Math.floor(next() * 5), 127], [0xb0 | Math.floor(next() * 9), pick([7, 14, 15, 47, 0x30, 0x10, 0x17, 0x40]), byte() & 0x7f]]);
    assert.deepEqual(cpp.decode(data, m), js.decode(data, m), JSON.stringify(data));
    const reply = [0xf0, 0x7e, 0, 0x06, 0x02, 0x47, pick([0x73, 0x7b, 0x11]), 0, 0x19, 0, 1, 0, 1, byte() & 0x7f, 0, 0xf7].slice(0, pick([16, 16, 13, 14]));
    assert.equal(cpp.identityDeviceId(m, reply), js.identityDeviceId(m, reply));
    const intro = [pick([0x40, 0x41, 0x42, undefined]), pick([0x7f, 5, 300, -1, undefined])];
    assert.deepEqual(cpp.introduction(m, ...intro), js.introduction(m, ...intro));
  }
  for (const m of Object.values(js.MODELS)) assert.deepEqual(cpp.ringSetup(m), js.ringSetup(m));
  // Managers side by side over identical simulated ports.
  const totals = { actions: 0, sent: 0, refused: 0 };
  for (let round = 0; round < 10; round++) {
    const project = model.createProject();
    for (let n = Math.floor(next() * 10); n > 0; n--) project.layers.push(model.createLayer('L'));
    project.columns = pick([4, 8, 12, 16]);
    for (const layer of project.layers) {
      layer.crossfader = pick(['none', 'a', 'b', undefined]); layer.bypass = next() < 0.3; layer.solo = next() < 0.2;
      layer.dashboard = Array.from({ length: 8 }, () => ({ value: pick([0, 0.25, 1, 0.5, '0.3', null]) }));
      const row = layer.clips[project.selectedDeckId] ||= [];
      while (row.length < project.columns) row.push(null);
      for (let c = 0; c < row.length; c++) if (!row[c] && next() < 0.5) row[c] = model.createClip({ name: 'c' + c });
    }
    project.dashboard = Array.from({ length: 8 }, () => ({ value: next() }));
    const transport = new model.Transport(project);
    transport.tick(0);
    let time = 0;
    for (const layer of project.layers) { const clip = layer.clips[project.selectedDeckId].find(Boolean); if (clip && next() < 0.5) transport.trigger(layer.id, clip.id, time); }
    const names = pick([['Akai APC40'], ['Akai APC20'], ['Akai APC40', 'Akai APC20'], ['Akai APC40', 'APC40 #2', 'Other']]);
    const sysex = next() < 0.7, enabled = { apc40: next() < 0.95, apc20: next() < 0.95 };
    const selection = { layerId: project.layers[0].id, clipId: null };
    const side = lib => {
      const sent = [], calls = [];
      const port = (name, type) => ({ id: type + '-' + name, name, state: 'connected', type, send: message => { if (message[0] === 0xf0 && !sysex) throw new Error('SysEx not allowed'); sent.push([name, ...message]); } });
      const access = { inputs: new Map(names.map(name => [name, port(name, 'input')])), outputs: new Map(names.map(name => [name, port(name, 'output')])), addEventListener() {}, removeEventListener() {} };
      let changes = 0;
      const manager = new lib.ControllerManager({
        getProject: () => project, clipsOf: layer => layer.clips[project.selectedDeckId] || [], layerState: id => transport.getState(id),
        selection: () => selection, findClip: id => project.layers.flatMap(layer => layer.clips[project.selectedDeckId]).find(clip => clip?.id === id) || null,
        recording: () => false, isEnabled: id => enabled[id], onDevicesChange: () => changes++,
        actions: new Proxy({}, { get: (_, name) => (...args) => calls.push([name, ...args.map(arg => typeof arg === 'string' ? arg.replace(/:[0-9.e+-]+$/, ':t') : arg)]) }),
      });
      manager.attach(access);
      return { manager, sent, calls, access, changes: () => changes };
    };
    const a = side(js), b = side(cpp);
    const where = step => `round ${round} step ${step}`;
    const compare = step => {
      assert.deepEqual(b.sent, a.sent, where(step) + ' sent');
      assert.deepEqual(b.calls, a.calls, where(step) + ' actions');
      assert.deepEqual(b.manager.status(), a.manager.status(), where(step) + ' status');
      assert.equal(b.changes(), a.changes(), where(step) + ' device changes');
      for (const [key, device] of a.manager.devices) {
        const other = b.manager.devices.get(key);
        for (const field of ['rowOffset', 'columnOffset', 'shift', 'deviceLayer', 'ready', 'hostMode', 'deviceId']) assert.deepEqual(other[field], device[field], where(step) + ' ' + field);
        assert.deepEqual(b.manager.view(other), a.manager.view(device), where(step) + ' view');
      }
    };
    compare('attach');
    const N = js.NOTE;
    for (let step = 0; step < 150; step++) {
      const name = pick(names);
      const channel = next() < 0.9 ? Math.floor(next() * 8) : 8, press = next() < 0.6;
      const op = pick(['note', 'note', 'note', 'note', 'note', 'note', 'cc', 'cc', 'cc', 'sysex', 'sync', 'sync', 'tick', 'select', 'toggle', 'scan', 'blank', 'scroll']);
      const note = pick([N.pad, N.pad + 2, N.pad + 4, N.clipStop, N.trackSelect, N.activator, N.solo, N.arm, N.scene, N.scene + 1, N.scene + 3, N.scene + 4, N.shift, 0x51,
        N.up, N.down, N.left, N.right, N.play, N.stop, N.record, N.tap, N.nudgeUp, N.nudgeDown, N.metronome, N.clipTrack, N.deviceLeft, N.deviceRight, N.overdub, N.pan, N.sendA, N.sendB, N.sendC, N.master, 0x20]);
      const globalChannel = next() < 0.9 ? 0 : channel, looseCc = next() < 0.2;
      const control = pick([0x07, 0x0e, 0x0f, 0x2f, 0x30, 0x33, 0x10, 0x14, 0x40]), value = byte() & 0x7f;
      const noteChannel = note >= 0x50 ? globalChannel : channel, ccChannel = control === 0x07 || looseCc ? channel : 0;
      const model = pick(['apc40', 'apc20']), on = next() < 0.6, rows = Math.floor(next() * 7) - 3, columns = Math.floor(next() * 7) - 3;
      const identity = [0xf0, 0x7e, 0, 0x06, 0x02, 0x47, pick([0x73, 0x7b]), 0, 0x19, 0, 1, 0, 1, byte() & 0x7f, 0, 0xf7];
      for (const s of [a, b]) {
        const device = s.manager.devices.get(name);
        switch (op) {
          case 'note': s.result = s.manager.handle([(press ? 0x90 : 0x80) | noteChannel, note, press ? 127 : 0], name); break;
          case 'cc': s.result = s.manager.handle([0xb0 | ccChannel, control, value], name); break;
          case 'sysex': s.result = s.manager.handle(identity, name); break;
          case 'sync': s.manager.sync(); break;
          case 'tick': break;
          case 'select': break;
          case 'toggle': enabled[model] = on; s.manager.setEnabled(model, on); break;
          case 'scan': if (s.access.inputs.size > 1) { const [first] = s.access.inputs.keys(); s.access.inputs.get(first).state = s.access.inputs.get(first).state === 'connected' ? 'disconnected' : 'connected'; } s.manager.scan(); break;
          case 'blank': s.manager.blank(device); break;
          case 'scroll': if (device) s.manager.scroll(device, rows, columns); break;
        }
      }
      if (op === 'tick') { time += 0.5; transport.tick(time); }
      if (op === 'select') { const layer = pick(project.layers); selection.layerId = layer.id; selection.clipId = (layer.clips[project.selectedDeckId].find(Boolean) || {}).id ?? null; }
      if (op === 'toggle') enabled[model] = on;
      assert.equal(b.result, a.result, where(step) + ' handled');
      compare(step);
    }
    totals.actions += a.calls.length; totals.sent += a.sent.length;
    if (!sysex && a.manager.status().some(device => !device.hostMode)) totals.refused++;
  }
  assert.ok(totals.actions > 100 && totals.sent > 5000 && totals.refused > 0, JSON.stringify(totals));
});

test('dmx input: Art-Net and sACN merging, budgets and ArtPoll replies match DmxReceiver over loopback', { skip }, async () => {
  const { createRequire } = await import('node:module');
  const dgram = await import('node:dgram');
  const js = createRequire(import.meta.url)('../reference/node/dmx-network.cjs');
  const { call, callWith } = await import('../native/spec/binding.mjs');
  const next = random(307);
  const pick = list => list[Math.floor(next() * list.length)];
  const outcome = run => { try { return { value: run() }; } catch (error) { return { error: error.constructor.name, message: error.message }; } };
  // Option validation.
  for (const options of [{}, { protocol: 'sacn' }, { protocol: 'dmx' }, { protocol: null }, { port: 80 }, { port: 70000 }, { port: 0 }, { port: 1.5 }, { port: null },
    { bindAddress: 'localhost' }, { bindAddress: '10.0.0.1' }, { bindAddress: '256.1.1.1' }, { universes: [0, 0x7fff] }, { protocol: 'sacn', universes: [0] },
    { universes: Array.from({ length: 65 }, (_, i) => i) }, { universes: 'x' }, { universes: null }, { maxPacketsPerSecond: 0 }, { maxPacketsPerSecond: 2e6 },
    { maxPacketsPerSecond: 5 }, { pollReply: { ip: 'nope' } }, { pollReply: { ip: '10.1.2.3' } }, { pollReply: true }, { pollReply: 5 }]) {
    const a = outcome(() => { new js.DmxReceiver(options); return true; }), b = outcome(() => { call('dmxInputRelease', call('dmxInputCreate', options)); return true; });
    assert.deepEqual(b, a, JSON.stringify(options));
  }
  const descriptor = Object.getOwnPropertyDescriptor(performance, 'now');
  let clock = 1000;
  performance.now = () => clock;
  const open = address => new Promise(resolve => {
    const socket = dgram.createSocket('udp4');
    socket.once('error', () => resolve(null));
    socket.bind(0, address, () => resolve(socket));
  });
  const until = async (condition, ms = 1500) => { const end = Date.now() + ms; while (!condition() && Date.now() < end) await new Promise(r => setTimeout(r, 1)); return condition(); };
  let emitted = 0, replies = 0;
  try {
    const configs = [
      { protocol: 'artnet' }, { protocol: 'artnet', universes: [1, 2, 0x10, 0x11, 0x12, 0x13, 0x14, 0x30], pollReply: { ip: '127.0.0.1', shortName: 'Prism', longName: 'Prism input' } },
      { protocol: 'artnet', maxPacketsPerSecond: 7, pollReply: { ip: '10.0.0.9', oem: 0x1234 } }, { protocol: 'sacn' }, { protocol: 'sacn', universes: [1, 3], maxPacketsPerSecond: 9 },
    ];
    for (const [round, config] of configs.entries()) {
      const options = { ...config, port: 0, bindAddress: '127.0.0.1' };
      const receiver = new js.DmxReceiver(options);
      await receiver.start();
      const id = call('dmxInputCreate', options);
      const events = [], polls = [];
      receiver.on('dmx', event => events.push({ ...event, data: Array.from(event.data) }));
      receiver.on('poll', event => polls.push(event));
      receiver.on('error', () => {});
      const sources = (await Promise.all([open('127.0.0.1'), open('127.0.0.2')])).filter(Boolean);
      const received = new Map(sources.map(socket => [socket, []]));
      for (const socket of sources) socket.on('message', message => received.get(socket).push(Array.from(message)));
      const cids = [Uint8Array.from({ length: 16 }, (_, i) => i), Uint8Array.from({ length: 16 }, (_, i) => 200 - i)];
      const sequences = new Map();
      try {
        for (let step = 0; step < 120; step++) {
          clock += pick([0, 0, 1, 5, 40, 300, 1000, 2600]);
          const socket = pick(sources), cidIndex = Math.floor(next() * 2);
          const universe = pick(config.protocol === 'sacn' ? [1, 2, 3] : [1, 2, 0x10, 0x30, 7]);
          const seqKey = `${sources.indexOf(socket)}|${cidIndex}|${universe}`;
          let sequence = sequences.get(seqKey) ?? Math.floor(next() * 256);
          sequence = (sequence + pick([1, 1, 1, 0, -1, -5, 30, 200])) & 255;
          sequences.set(seqKey, sequence);
          const data = Uint8Array.from({ length: pick([2, 24, 512, 511]) }, () => next() < 0.7 ? 0 : Math.floor(next() * 256));
          if (next() < 0.3 && events.length) data.set(events.at(-1).data.slice(0, data.length));
          const kind = pick(['dmx', 'dmx', 'dmx', 'dmx', 'garbage', config.protocol === 'artnet' ? 'poll' : 'terminate', config.protocol === 'artnet' ? 'other' : 'preview']);
          let packet;
          if (kind === 'garbage') packet = Buffer.from(Uint8Array.from({ length: pick([0, 12, 130, 700]) }, () => Math.floor(next() * 256)));
          else if (config.protocol === 'artnet') {
            if (kind === 'poll') packet = js.encodeArtPoll();
            else if (kind === 'other') packet = js.encodeArtPollReply({ ip: '1.2.3.4' });
            else packet = js.encodeArtDmx({ universe, sequence: next() < 0.2 ? 0 : sequence, data });
          } else {
            packet = js.encodeE131({ universe, sequence, priority: pick([100, 100, 50, 150]), cid: cids[cidIndex], data,
              options: kind === 'terminate' ? js.E131_TERMINATED : kind === 'preview' ? js.E131_PREVIEW : 0, startCode: next() < 0.05 ? 0xdd : 0 });
          }
          const before = receiver.stats.received + receiver.stats.rejected, eventsBefore = events.length;
          const address = socket.address();
          await new Promise((resolve, reject) => socket.send(packet, receiver.address().port, '127.0.0.1', error => error ? reject(error) : resolve()));
          assert.ok(await until(() => receiver.stats.received + receiver.stats.rejected > before), `round ${round} step ${step}: packet not delivered`);
          const native = callWith(new Uint8Array(packet.buffer, packet.byteOffset, packet.length), 'dmxInputReceive', id, address.address, address.port, clock);
          const where = `round ${round} step ${step} ${kind}`;
          assert.deepEqual(native.stats, receiver.stats, where + ' stats');
          assert.deepEqual(native.dmx ? [native.dmx] : [], events.slice(eventsBefore), where + ' dmx');
          if (native.poll) {
            assert.deepEqual(polls.at(-1), { source: address.address, port: address.port }, where + ' poll');
            assert.ok(await until(() => received.get(socket).length >= native.replies.length, 500), where + ' replies arrive');
            assert.deepEqual(received.get(socket).splice(0), native.replies, where + ' replies');
            replies += native.replies.length;
          }
        }
        emitted += receiver.stats.emitted;
      } finally {
        for (const socket of sources) socket.close();
        await receiver.stop();
        call('dmxInputRelease', id);
      }
    }
  } finally {
    if (descriptor) Object.defineProperty(performance, 'now', descriptor); else delete performance.now;
  }
  assert.ok(emitted > 100 && replies > 3, JSON.stringify({ emitted, replies }));
});

test('shortcuts: random key presses drive the same parameters and actions as ShortcutManager', { skip }, async () => {
  const js = await import('../reference/model.js');
  const { ShortcutManager, describeInput } = await import('../reference/ui/shortcuts.js');
  await import('../native/spec/model.mjs');  // loads the catalog into the binding
  const { call } = await import('../native/spec/binding.mjs');
  const next = random(509);
  const pick = list => list[Math.floor(next() * list.length)];
  let pressedCount = 0, writes = 0;
  for (let round = 0; round < 8; round++) {
    const project = js.validateProject(js.createProject());
    const layer = pick(project.layers), clip = project.layers[0].clips[project.selectedDeckId].find(Boolean);
    project.layers[1].effects = [{ id: 'fx1', type: 'colorize', enabled: true, opacity: 1, blend: 'normal', params: { hue: 0.2, saturation: 0.5, lightness: 0 }, animations: {} }];
    const targets = ['composition/blackout', 'composition/crossfader', 'composition/masterOpacity', 'composition/speed', 'composition/bpm', `layer/${layer.id}/opacity`,
      `layer/${layer.id}/bypass`, `layer/${layer.id}/scale`, 'effect/fx1/hue', 'effect/fx1/enabled', 'effect/fx1/opacity', `clip/${clip.id}/speed`, `clip/${clip.id}/source.speed`,
      'action/column/2', `action/clip/${clip.id}`, `action/layer/${layer.id}/clear`, 'layer/missing/opacity', 'composition/nothing'];
    const codes = ['Space', 'KeyA', 'KeyB', 'Digit1', 'ArrowUp'];
    project.shortcuts = Array.from({ length: 10 }, (_, i) => ({ id: 's' + i, source: 'key', target: pick(targets), targetMode: pick(['fixed', 'fixed', 'selected']),
      mode: pick(['toggle', 'momentary', 'trigger', 'set', 'relative', 'value']), input: { code: pick(codes), shift: next() < 0.3, ctrl: next() < 0.1, alt: false },
      min: pick([0, 0.25]), max: pick([1, 0.75]), invert: next() < 0.3, value: pick([1, 0.5]), enabled: next() < 0.9 }));
    const a = structuredClone(project), b = structuredClone(project);
    const actions = [];
    const selection = { layerId: pick(project.layers).id, clipId: clip.id };
    const manager = new ShortcutManager({ getProject: () => a, changed() {}, toast() {}, runAction: (path, pressed) => actions.push([path, pressed]),
      retarget: path => { const parts = path.split('/'), action = parts[0] === 'action', scope = action ? parts[1] : parts[0], at = action ? 2 : 1;
        const id = scope === 'layer' ? selection.layerId : scope === 'clip' ? selection.clipId : null; if (!id) return null; parts[at] = id; return parts.join('/'); } });
    const engine = call('shortcutCreate');
    let projectB = b;
    for (let step = 0; step < 60; step++) {
      const key = { code: pick(codes), shiftKey: next() < 0.3, ctrlKey: next() < 0.1, altKey: false, repeat: next() < 0.1, down: next() < 0.55 };
      const before = actions.length;
      const handled = manager.handleKey({ ...key, preventDefault() {} }, key.down);
      const native = call('shortcutKey', engine, projectB, key, selection);
      projectB = native.project;
      const where = `round ${round} step ${step} ${JSON.stringify(key)}`;
      assert.equal(native.handled, handled, where);
      assert.deepEqual(native.actions.map(([path, pressed]) => [path, pressed]), actions.slice(before), where);
      assert.deepEqual(projectB.layers, a.layers, where + ' layers');
      for (const k of ['blackout', 'crossfader', 'masterOpacity', 'speed', 'bpm']) assert.deepEqual(projectB[k], a[k], where + ' ' + k);
      if (key.down && handled) pressedCount++;
      writes += native.writes.length;
    }
    for (const shortcut of project.shortcuts) assert.equal(call('describeKey', shortcut.input), describeInput(shortcut));
  }
  assert.ok(pressedCount > 40 && writes > 40, JSON.stringify({ pressedCount, writes }));
});

test('shortcuts: random OSC and DMX input drives the same parameters and actions as ShortcutManager', { skip }, async () => {
  const js = await import('../reference/model.js');
  const { ShortcutManager } = await import('../reference/ui/shortcuts.js');
  await import('../native/spec/model.mjs');
  const { call } = await import('../native/spec/binding.mjs');
  const next = random(613);
  const pick = list => list[Math.floor(next() * list.length)];
  let writes = 0;
  for (let round = 0; round < 6; round++) {
    const project = js.validateProject(js.createProject());
    const layer = pick(project.layers);
    const targets = ['composition/blackout', 'composition/crossfader', 'composition/masterOpacity', `layer/${layer.id}/opacity`, `layer/${layer.id}/solo`, 'action/column/1', 'composition/bpm'];
    const addresses = ['/fader/1', '/fader/2', '/button'];
    project.shortcuts = Array.from({ length: 10 }, (_, i) => {
      const osc = next() < 0.5;
      return { id: 's' + i, source: osc ? 'osc' : 'dmx', target: pick(targets), targetMode: 'fixed', mode: pick(['toggle', 'momentary', 'trigger', 'set', 'relative', 'value']),
        input: osc ? { address: pick(addresses) } : { universe: pick([0, 1]), dmxChannel: 1 + Math.floor(next() * 4) },
        min: pick([0, 0.25]), max: pick([1, 0.75]), invert: next() < 0.3, value: pick([1, 0.5]), enabled: next() < 0.9 };
    });
    const a = structuredClone(project), actions = [];
    let b = structuredClone(project);
    const manager = new ShortcutManager({ getProject: () => a, changed() {}, toast() {}, runAction: (path, pressed) => actions.push([path, pressed]) });
    const engine = call('shortcutCreate');
    const dmx = [new Uint8Array(4), new Uint8Array(4)];
    for (let step = 0; step < 80; step++) {
      const before = actions.length;
      let native, handled;
      if (next() < 0.5) {
        const address = pick(addresses), args = pick([[next()], [0], [1], [], ['text'], [2], [-1]]);
        handled = manager.handleOSC(address, args);
        native = call('shortcutOsc', engine, b, address, args);
      } else {
        const universe = Math.floor(next() * 2);
        if (next() < 0.7) dmx[universe][Math.floor(next() * 4)] = pick([0, 0, 255, 127, 128, Math.floor(next() * 256)]);
        handled = manager.handleDmx(universe, dmx[universe]);
        native = call('shortcutDmx', engine, b, universe, [...dmx[universe]]);
      }
      b = native.project;
      const where = `round ${round} step ${step}`;
      assert.equal(native.handled, handled, where);
      assert.deepEqual(native.actions, actions.slice(before), where);
      assert.deepEqual(b.layers, a.layers, where + ' layers');
      for (const k of ['blackout', 'crossfader', 'masterOpacity', 'bpm']) assert.deepEqual(b[k], a[k], where + ' ' + k);
      if (JSON.stringify(b.layers) !== JSON.stringify(project.layers) || b.blackout !== project.blackout) writes++;
    }
  }
  assert.ok(writes > 30, `${writes} steps changed something`);
});

test('pro dj link: packet parsing, announce, interface choice and database messages match the JavaScript module', { skip }, async () => {
  const { createRequire } = await import('node:module');
  const { EventEmitter } = await import('node:events');
  const js = createRequire(import.meta.url)('../reference/node/prolink.cjs'), cpp = await import('../native/spec/prolink.mjs');
  const next = random(131);
  const pick = list => list[Math.floor(next() * list.length)];
  const buffer = length => { const b = Buffer.from(Array.from({ length }, () => Math.floor(next() * 256))); if (next() < 0.9) js.HEADER.copy(b, 0); return b; };
  for (let round = 0; round < 300; round++) {
    const b = buffer(pick([0x10, 0x36, 0x3c, 0x60, 0xcc, 0xd4, 0x200]));
    b[0x0a] = pick([0x06, 0x28, 0x0b, 0x0a, 0x99]);
    if (next() < 0.5) b.write(pick(['CDJ-3000', ' XDJ \0junk', 'rekordbox\u00a0']), 0x0b, 'latin1');
    for (const name of ['parseAnnounce', 'parseBeat', 'parseStatus']) same(cpp[name](b), js[name](b), `${name} ${round}`);
  }
  for (const options of [{ number: 5, name: 'PrismVJ', mac: [1, 2, 3, 4, 5, 6], ip: '192.168.1.20' }, { number: 7, name: 'Ünïcode name that is long', mac: [300, -1], ip: '10.0.x.1' }, { number: 3, name: '😀😀', mac: [], ip: '1.2.3.4' }])
    assert.deepEqual([...cpp.makeAnnounce(options)], [...js.makeAnnounce(options)], `announce ${options.name}`);
  const interfaces = { Ethernet: [{ family: 'IPv4', internal: false, address: '192.168.1.20', netmask: '255.255.255.0', mac: 'aa:bb:cc:00:11:22' }, { family: 'IPv6', internal: false, address: 'fe80::1', netmask: 'ffff::', mac: 'aa:bb:cc:00:11:22' }],
    'Wi-Fi': [{ family: 4, internal: false, address: '10.0.0.5', netmask: '255.0.0.0', mac: '01:02:zz:04:05:06' }], Loopback: [{ family: 'IPv4', internal: true, address: '127.0.0.1', netmask: '255.0.0.0', mac: '00:00:00:00:00:00' }] };
  for (const address of ['192.168.1.99', '10.9.9.9', '172.16.0.1', undefined, '']) same(cpp.interfaceFor(address, interfaces), js.interfaceFor(address, interfaces), `interface for ${address}`);
  same(cpp.interfaceFor('1.2.3.4', {}), js.interfaceFor('1.2.3.4', {}));
  for (const [transaction, type, args] of [[0xfffffffe, 0, [5]], [1, 0x2002, [0x05010301, 1234]], [2, 0x3000, [1, 0, 12, 0, 12, 0x0c]], [3, 0x0100, []]])
    assert.deepEqual([...cpp.message(transaction, type, args)], [...js.message(transaction, type, args)]);
  // Database answers, decoded by both: the JavaScript Reader through a fake socket.
  const field = { u8: v => Buffer.from([0x0f, v]), u16: v => { const b = Buffer.alloc(3); b[0] = 0x10; b.writeUInt16BE(v, 1); return b; }, u32: v => { const b = Buffer.alloc(5); b[0] = 0x11; b.writeUInt32BE(v >>> 0, 1); return b; },
    binary: data => { const b = Buffer.alloc(5); b[0] = 0x14; b.writeUInt32BE(data.length, 1); return Buffer.concat([b, data]); },
    string: text => { const units = Buffer.from(text + '\0', 'utf16le').swap16(); const b = Buffer.alloc(5); b[0] = 0x26; b.writeUInt32BE(units.length / 2, 1); return Buffer.concat([b, units]); } };
  const item = (kind, main, label) => Buffer.concat([field.u32(0x872349ae), field.u32(7), field.u16(0x4101), field.u8(12), field.binary(Buffer.from([6, 6, 6, 2, 6, 2, 6, 6, 6, 6, 6, 6])),
    field.u32(1), field.u32(main), field.u32(label.length * 2 + 2), field.string(label), field.u32(2), field.string(''), field.u32(kind), field.u32(0), field.u32(0), field.u32(0), field.u32(0), field.u32(0)]);
  for (const [kind, main, label] of [[0x04, 0, 'Strobe'], [0x07, 0, 'Deadmau5 🎧'], [0x0b, 600, ''], [0x0d, 12800, ''], [0x0f, 0, 'Am']]) {
    const bytes = item(kind, main, label);
    const socket = new EventEmitter(); socket.destroy = () => {};
    const reader = new js.Reader(socket, 500);
    const pending = reader.message();
    socket.emit('data', bytes);
    const expected = await pending;
    const decoded = cpp.decodeMessage(bytes);
    assert.equal(decoded.consumed, bytes.length);
    same(decoded.message, expected, `item ${kind}`);
    assert.equal(cpp.decodeMessage(bytes.subarray(0, bytes.length - 3)), null, 'an incomplete message waits for more data');
  }
  const bad = Buffer.concat([field.u32(0x12345678)]);
  assert.throws(() => cpp.decodeMessage(bad), /Unexpected data from player/);
  same(cpp.trackFromItems(12, [{ type: 0x4101, args: [1, 0, 0, 'Strobe', 0, 0, 0x04] }, { type: 0x4101, args: [1, 12800, 0, '', 0, 0, 0x0d] }, { type: 0x4101, args: [1, 600, 0, '', 0, 0, 0x0b] }, { type: 0x4201, args: [] }]),
    { id: 12, title: 'Strobe', bpm: 128, duration: 600 });
});

test('hap converter: settings, filter chains, output sizes and FFmpeg arguments match reference/node/hap-converter.cjs', { skip }, async () => {
  const { createRequire } = await import('node:module');
  const js = createRequire(import.meta.url)('../reference/node/hap-converter.cjs'), cpp = await import('../native/spec/hap-converter.mjs');
  const next = random(173);
  const pick = list => list[Math.floor(next() * list.length)];
  const maybe = (value, odds = 0.7) => next() < odds ? value : undefined;
  for (let round = 0; round < 400; round++) {
    const raw = {
      format: maybe(pick(['auto', 'auto_q', 'hap', 'hap_alpha', 'hap_q', 'evil', 3])),
      size: maybe(pick([{ mode: 'source' }, { mode: 'custom', width: pick([1281, 1920, 99999, -5, '640', 'x', null]), height: pick([719, 1080, 3, '480', undefined]) }, 'custom'])),
      scaling: maybe(pick(['fit', 'fill', 'stretch', 'zoom'])),
      fps: maybe(pick([0, 23.976, 24, 25, 29.97, 30, 50, 59.94, 60, 13, '30', null])),
      trim: maybe({ start: pick([0, 1.5, -1, 99999, '2', undefined]), end: pick([0, 5, 3.25, undefined, 'x']) }),
      audio: maybe({ enabled: pick([true, false, undefined, 0]), sampleRate: pick([0, 44100, 48000, 96000, 12345, '48000', undefined]), bitDepth: pick([16, 24, '24', 32, undefined]) }),
      output: maybe({ mode: pick(['beside', 'subfolder', 'folder', 'x']), folder: pick(['C:/out', '', 7, undefined]), label: pick(['a/b:c', '  HAP  ', 'x'.repeat(80), undefined, 5]) }),
      fileName: maybe(pick(['x<y>.mov', 'clip', '', ' spaced ', 9])),
      chunks: maybe(pick([0, 4, 8, 999, -2, '16', undefined])),
    };
    const settings = js.normalizeSettings(raw);
    same(cpp.normalizeSettings(raw), settings, `settings ${round} ${JSON.stringify(raw)}`);
    const item = { source: { kind: 'file', path: pick(['C:/media/clip.mp4', 'D:/a b/c.mov']) }, width: pick([1920, 1918, 1278, 640, 33]), height: pick([1080, 1078, 721, 480, 17]), hasAudio: next() < 0.5 };
    const alpha = next() < 0.5;
    assert.equal(cpp.filterChain(item, settings, alpha), js.filterChain(item, settings, alpha), `filter ${round}`);
    same(cpp.outputSize(item, settings), js.outputSize(item, settings), `size ${round}`);
    for (const detected of ['none', 'channel', 'used']) assert.equal(cpp.resolveFormat(settings.format, detected), js.resolveFormat(settings.format, detected));
    const format = js.resolveFormat(settings.format, pick(['none', 'used']));
    assert.deepEqual(cpp.encodeArgs(item, settings, format, 'C:/out/x.mov'), js.encodeArgs(item, settings, format, 'C:/out/x.mov'), `args ${round}`);
  }
  // ffprobe output as the converter's item (the probe in createHapConverter).
  assert.equal(cpp.parseRate('30000/1001'), 29.97);
  assert.equal(cpp.parseRate('25'), 25);
  assert.equal(cpp.parseRate('0/0'), 0);
  assert.equal(cpp.parseRate('x'), 0);
  const item = cpp.probeItem({ streams: [{ codec_type: 'video', disposition: { attached_pic: 1 }, codec_name: 'mjpeg', width: 10, height: 10 },
    { codec_type: 'video', codec_name: 'prores', pix_fmt: 'yuva444p10le', width: 1920, height: 1080, avg_frame_rate: '0/0', r_frame_rate: '25/1' },
    { codec_type: 'audio', codec_name: 'pcm_s16le' }], format: { duration: '4.000000' } });
  assert.deepEqual(item, { codecName: 'prores', codec: 'Apple ProRes', width: 1920, height: 1080, fps: 25, duration: 4, frames: 100, hasAudio: true, pixFmt: 'yuva444p10le', alpha: 'channel' });
  assert.equal(cpp.probeItem({ streams: [{ codec_type: 'video', codec_name: 'zz', codec_long_name: 'Some Codec (thing)', pix_fmt: 'yuv420p', width: 8, height: 8, avg_frame_rate: '30/1', duration: '2' }], format: {} }).codec, 'Some Codec');
  assert.throws(() => cpp.probeItem({ streams: [{ codec_type: 'audio' }] }), /No video stream/);
  assert.throws(() => cpp.probeItem({ streams: [{ codec_type: 'video', width: 0 }] }), /Unknown frame size/);
  assert.equal(cpp.progressSeconds('out_time_us=2500000'), 2.5);
  assert.equal(cpp.progressSeconds('out_time=00:00:02.5'), null);
});

test('isf: the bundled ISF effects and generated shaders translate exactly as reference/fx/isf.js does', { skip }, async () => {
  const js = await import('../reference/fx/isf.js'), cpp = await import('../native/spec/isf.mjs');
  const { MANUAL_ISF_EFFECTS } = await import('../reference/fx/manual-effects.js');
  const corpus = MANUAL_ISF_EFFECTS.map(({ name, text, id }) => ({ text, options: { fileName: name, id } }));
  // Generated headers over a body that exercises the GLSL rewrites.
  const body = `#version 120
#extension GL_EXT_gpu_shader4 : enable
uniform float level; uniform vec3 extra;
varying vec2 uv;
const float k = 2.0;
vec2 center = RENDERSIZE * 0.5, other = vec2(1.0) /* c */;
float round(float x) { return floor(x + 0.5); }
float sample = 1.0;
vec4 texture;
void main() {
  vec4 c = texture2D(inputImage, isf_FragNormCoord) + IMG_THIS_PIXEL(inputImage);
  gl_FragData[0] = c * level * round(sample) + vec4(vv_FragNormCoord, center) * texture.x;
}`;
  const next = random(211);
  const pick = list => list[Math.floor(next() * list.length)];
  const inputs = () => Array.from({ length: Math.floor(next() * 6) }, (_, i) => pick([
    { NAME: `f${i}`, TYPE: 'float', MIN: pick([0, -2, undefined]), MAX: pick([1, 10, undefined]), DEFAULT: pick([0.5, 20, undefined, 'x']) },
    { NAME: `b${i}`, TYPE: pick(['bool', 'event']), DEFAULT: pick([true, 1, '1', 0]) },
    { NAME: `l${i}`, TYPE: 'long', VALUES: pick([[1, 2, 3], undefined]), LABELS: pick([['a', 'b', 7], undefined]), MIN: pick([0, 2, undefined]), MAX: pick([3, undefined]), DEFAULT: pick([2, 9, undefined]) },
    { NAME: `c${i}`, TYPE: 'color', DEFAULT: pick([[1, 0, 0.5, 1], [0.2, 0.4, 0.6], 'red', undefined]) },
    { NAME: `p${i}`, TYPE: 'point2D', DEFAULT: pick([[0.5, 0.5], [320, 240], undefined]), MIN: pick([[0, 0], [-10, -10], undefined]), MAX: pick([[1, 1], [1920, 1080], undefined]) },
    { NAME: `i${i}`, TYPE: 'image', LABEL: pick(['  Mask ', undefined]) },
    { NAME: `a${i}`, TYPE: pick(['audio', 'audioFFT']), MAX: pick([64, 9999, undefined]) },
  ]));
  for (let round = 0; round < 150; round++) {
    const header = { DESCRIPTION: pick(['  A shader ', undefined]), CREDIT: pick(['me', undefined]), CATEGORIES: pick([['Blur', ' ', 'Glitch'], undefined]),
      INPUTS: [{ NAME: 'inputImage', TYPE: 'image' }, { NAME: 'level', TYPE: 'float' }, ...inputs()],
      PASSES: pick([undefined, [{ TARGET: 'bufA', PERSISTENT: true, WIDTH: '$WIDTH/2', HEIGHT: 'floor($HEIGHT*0.5)' }, {}], [{ TARGET: 'bufB', FLOAT: 1, WIDTH: '$nope' }, { WIDTH: 'max($WIDTH, 4' }]]),
      PERSISTENT_BUFFERS: pick([undefined, ['bufB'], { bufB: { FLOAT: true, WIDTH: 64 } }]),
      IMPORTED: pick([undefined, [{ NAME: 'logo', PATH: 'logo.png' }], { tex: { PATH: 'a.png' } }]) };
    corpus.push({ text: `// lead comment\n/*${JSON.stringify(header, null, pick([0, 2]))}*/\n${body}`, options: { fileName: pick(['C:\\fx\\My_Shader v2.fs', 'x.frag', '']), vertex: pick(['', 'varying vec2 uv;\nvoid main() { vv_vertShaderInit(); uv = isf_FragNormCoord; }']) } });
  }
  let parsed = 0;
  for (const { text, options } of corpus) {
    let expected, error;
    try { expected = js.parseISF(text, options); } catch (problem) { error = problem.message; }
    if (error) { assert.throws(() => cpp.parseISF(text, options), problem => problem.message === error || error.startsWith('Invalid ISF JSON header'), error); continue; }
    same(cpp.parseISF(text, options), JSON.parse(JSON.stringify(expected)), options.fileName);
    parsed++;
  }
  assert.ok(parsed > 100, `only ${parsed} of ${corpus.length} shaders parsed`);
  const entry = cpp.isfCatalogEntry(js.parseISF(MANUAL_ISF_EFFECTS[0].text, { fileName: MANUAL_ISF_EFFECTS[0].name, id: MANUAL_ISF_EFFECTS[0].id }).definition);
  const catalog = JSON.parse(await (await import('node:fs/promises')).readFile(new URL('../engine/catalog/fx-catalog.json', import.meta.url), 'utf8'));
  const shipped = catalog.effects.find(effect => effect.id === MANUAL_ISF_EFFECTS[0].id);
  same({ ...entry, isf: { ...entry.isf, assets: undefined } }, { ...shipped, isf: { ...shipped.isf, assets: undefined } }, 'catalog entry');
});

test('shortcuts: random MIDI input, feedback and clock match ShortcutManager', { skip }, async () => {
  const js = await import('../reference/model.js');
  const { ShortcutManager, describeInput } = await import('../reference/ui/shortcuts.js');
  await import('../native/spec/model.mjs');
  const { call } = await import('../native/spec/binding.mjs');
  const next = random(727);
  const pick = list => list[Math.floor(next() * list.length)];
  let writes = 0, feedbackSent = 0;
  for (let round = 0; round < 6; round++) {
    const project = js.validateProject(js.createProject());
    const layer = pick(project.layers);
    const targets = ['composition/blackout', 'composition/crossfader', 'composition/masterOpacity', `layer/${layer.id}/opacity`, `layer/${layer.id}/solo`, 'action/column/1', 'composition/bpm'];
    project.shortcuts = Array.from({ length: 10 }, (_, i) => ({ id: 's' + i, source: 'midi', target: pick(targets), targetMode: 'fixed',
      mode: pick(['toggle', 'momentary', 'trigger', 'set', 'relative', 'value']),
      input: { type: pick(['note', 'cc', 'pitch']), channel: pick([0, 1]), number: pick([36, 37, 7]), device: pick(['', '', 'APC']) },
      min: pick([0, 0.25]), max: pick([1, 0.75]), invert: next() < 0.3, value: pick([1, 0.5]), enabled: next() < 0.9, feedback: next() < 0.6 }));
    const a = structuredClone(project), actions = [], sent = [];
    let b = structuredClone(project);
    const outputs = [{ name: 'APC', send: bytes => sent.push(['APC', ...bytes]) }, { name: 'Other', send: bytes => sent.push(['Other', ...bytes]) }];
    const manager = new ShortcutManager({ getProject: () => a, changed() {}, toast() {}, runAction: (path, pressed, inputId) => actions.push([path, pressed, inputId ?? '']) });
    manager.midiAccess = { outputs: new Map(outputs.map(output => [output.name, output])) };
    const engine = call('shortcutCreate');
    for (let step = 0; step < 80; step++) {
      const before = actions.length;
      const channel = pick([0, 1]), kind = pick([0x90, 0x80, 0xb0, 0xe0, 0xa0]);
      const data = [kind | channel, pick([36, 37, 7, 0]), pick([0, 1, 64, 65, 100, 127])];
      const device = pick(['APC', 'Keys', '']);
      manager.handleMidi(data, device);
      const native = call('shortcutMidi', engine, b, data, device);
      b = native.project;
      const where = `round ${round} step ${step} ${data}`;
      assert.deepEqual(native.actions, actions.slice(before), where);
      assert.deepEqual(b.layers, a.layers, where + ' layers');
      for (const k of ['blackout', 'crossfader', 'masterOpacity', 'bpm']) assert.deepEqual(b[k], a[k], where + ' ' + k);
      if (JSON.stringify(b.layers) !== JSON.stringify(project.layers) || b.blackout !== project.blackout) writes++;
      const sentBefore = sent.length;
      manager.syncFeedback();
      const expected = sent.slice(sentBefore);
      const nativeFeedback = call('shortcutFeedback', engine, b).flatMap(message => outputs.filter(output => !message.device || output.name === message.device).map(output => [output.name, ...message.bytes]));
      assert.deepEqual(nativeFeedback, expected, where + ' feedback');
      feedbackSent += expected.length;
    }
    for (const shortcut of project.shortcuts) assert.equal(call('describeMidi', shortcut.input), describeInput(shortcut));
  }
  assert.ok(writes > 30, `${writes} steps changed something`);
  assert.ok(feedbackSent > 10, `${feedbackSent} feedback messages`);
  // The clock: 24 pulses a quarter note at 120 BPM, with start and stop.
  const clock = new ShortcutManager({ getProject: () => js.createProject(), changed() {}, toast() {}, onClockBPM: bpm => tempos.push(bpm), onClockStart: () => tempos.push('start') });
  clock.clock.enabled = true;
  const tempos = [];
  const ticks = [[0xfa, 0], ...Array.from({ length: 60 }, (_, i) => [0xf8, i * (500 / 24) + (i % 3) * 0.1]), [0xfc, 1300], [0xf8, 1301]];
  const realNow = performance.now;
  let now = 0;
  Object.defineProperty(performance, 'now', { value: () => now, configurable: true, writable: true });
  try { for (const [status, time] of ticks) { now = time; clock.handleMidi([status], ''); } } finally { Object.defineProperty(performance, 'now', { value: realNow, configurable: true, writable: true }); }
  assert.deepEqual(call('midiClock', ticks).filter(value => value !== null), tempos);
  assert.ok(tempos.includes(120), JSON.stringify(tempos));
});
