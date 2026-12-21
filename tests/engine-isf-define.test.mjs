// fx.define and fx.remove (docs/engine-protocol.md): ISF shaders imported at
// runtime, translated by reference/fx/isf.js, render as layer effects and clip
// sources in the native engine and go away when removed.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { parseISF } from '../reference/fx/isf.js';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('./engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const W = 16, H = 8;

// isfEntry() of scripts/export-catalog.mjs.
const entry = ({ definition }) => ({ id: definition.id, name: definition.name, category: definition.category, kind: 'isf',
  params: definition.params.map(param => ({ ...param, uniform: `p_${param.key}` })),
  isf: { kind: definition.isf.kind, program: definition.isf.program, passes: definition.isf.passes, uniforms: definition.isf.uniforms, images: definition.isf.images, assets: null } });
const tint = parseISF(`/*{ "INPUTS": [{ "NAME": "inputImage", "TYPE": "image" }, { "NAME": "amount", "TYPE": "float", "DEFAULT": 1 }] }*/
void main() { vec4 c = IMG_THIS_PIXEL(inputImage); gl_FragColor = vec4(c.r, c.g * (1.0 - amount), 1.0, c.a); }`, { fileName: 'Tint Blue.fs' });
const stripes = parseISF(`/*{ "INPUTS": [{ "NAME": "level", "TYPE": "float", "DEFAULT": 0.5 }] }*/
void main() { gl_FragColor = vec4(isf_FragNormCoord.x < 0.5 ? 1.0 : 0.0, level, 0.0, 1.0); }`, { fileName: 'Stripes.fs' });

test('ISF shaders defined at runtime render as effects and sources, and can be removed', { skip: !binary && 'native engine not built', timeout: 60000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') return t.skip('no GPU device');
  const reply = await host.request('fx.define', { definitions: [entry(tint), entry(stripes), { id: 'not-isf', kind: 'isf' }, { ...entry(tint), id: 'isf:bad', isf: { ...entry(tint).isf, kind: 'other' } }] });
  assert.deepEqual(reply.defined, [{ id: 'isf:tint-blue', kind: 'effect' }, { id: 'isf:stripes', kind: 'source' }]);
  assert.deepEqual(reply.refused.map(item => item.id), ['not-isf', 'isf:bad']);
  const render = async (clip, layerEffects = []) => {
    const project = { id: 'p', width: W, height: H, bpm: 120, masterOpacity: 1, crossfader: 0.5, decks: [{ id: 'd' }], groups: [], effects: [],
      layers: [{ id: 'l', opacity: 1, blend: 'normal', effects: layerEffects, clips: { d: [{ name: 'c', opacity: 1, duration: 8, effects: [], ...clip }] } }] };
    await host.request('project.load', { project });
    const rendered = await host.request('test.render', { now: 1, voices: [{ layerId: 'l', clipId: clip.id, voiceId: clip.id, time: 0, weight: 1 }] });
    const pixels = Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64');
    return { errors: rendered.errors, at: x => [...pixels.subarray(((H / 2) * W + x) * 4, ((H / 2) * W + x) * 4 + 3)] };
  };
  const near = (actual, expected) => actual.every((value, i) => Math.abs(value - expected[i]) <= 3);
  // A generator clip: red on the left, green from its "level" param.
  let frame = await render({ id: 'g', kind: 'source', source: 'isf:stripes', params: { level: 1 } });
  assert.deepEqual(frame.errors, []);
  assert.ok(near(frame.at(2), [255, 255, 0]) && near(frame.at(W - 2), [0, 255, 0]), `${frame.at(2)} ${frame.at(W - 2)}`);
  // The effect on a white solid clip: blue replaces, green scaled by amount.
  const fx = amount => [{ id: 'e', type: 'isf:tint-blue', enabled: true, opacity: 1, blend: 'normal', params: { amount } }];
  frame = await render({ id: 'w', kind: 'source', source: 'solid', color: '#ffffff', params: {} }, fx(1));
  assert.deepEqual(frame.errors, []);
  assert.ok(near(frame.at(4), [255, 0, 255]), `${frame.at(4)}`);
  frame = await render({ id: 'w', kind: 'source', source: 'solid', color: '#ffffff', params: {} }, fx(0.5));
  assert.ok(near(frame.at(4), [255, 128, 255]), `${frame.at(4)}`);
  // Redefining replaces; removing makes the id unknown again.
  const solid = parseISF(`/*{ "INPUTS": [] }*/\nvoid main() { gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0); }`, { fileName: 'Stripes.fs' });
  assert.equal((await host.request('fx.define', { definitions: [entry(solid)] })).defined.length, 1);
  frame = await render({ id: 'g', kind: 'source', source: 'isf:stripes', params: {} });
  assert.ok(near(frame.at(2), [0, 0, 255]), `redefined ${frame.at(2)}`);
  assert.deepEqual((await host.request('fx.remove', { ids: ['isf:stripes', 'isf:never', 'invert-rgb'] })).removed, ['isf:stripes']);
  frame = await render({ id: 'g', kind: 'source', source: 'isf:stripes', params: {} });
  assert.ok(frame.errors.some(error => /unknown-source/.test(error)), JSON.stringify(frame.errors));
});

test('ISF transitions mix clips, layers and the crossfader buses', { skip: !binary && 'native engine not built', timeout: 60000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') return t.skip('no GPU device');
  // The next picture comes in from the left as progress rises.
  const wipe = parseISF(`/*{ "INPUTS": [{ "NAME": "startImage", "TYPE": "image" }, { "NAME": "endImage", "TYPE": "image" }, { "NAME": "progress", "TYPE": "float" }] }*/
void main() { gl_FragColor = isf_FragNormCoord.x < progress ? IMG_THIS_PIXEL(endImage) : IMG_THIS_PIXEL(startImage); }`, { fileName: 'Left Wipe.fs' });
  assert.equal(wipe.kind, 'transition');
  const id = wipe.definition.id;
  const solid = (clip, color) => ({ id: clip, name: clip, kind: 'source', source: 'solid', color, params: {}, opacity: 1, duration: 8, effects: [] });
  const layer = (name, clips, extra = {}) => ({ id: name, opacity: 1, blend: 'normal', effects: [], clips: { d: clips }, ...extra });
  const render = async (project, voices) => {
    await host.request('project.load', { project: { id: 'p', width: W, height: H, bpm: 120, masterOpacity: 1, crossfader: 0.5, decks: [{ id: 'd' }], groups: [], effects: [], ...project } });
    const rendered = await host.request('test.render', { now: 1, voices });
    const pixels = Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64');
    assert.deepEqual(rendered.errors, []);
    return x => [...pixels.subarray(((H / 2) * W + x) * 4, ((H / 2) * W + x) * 4 + 3)].map(value => value < 64 ? 0 : value > 191 ? 1 : 0.5);
  };
  const red = [1, 0, 0], blue = [0, 0, 1], purple = [0.5, 0, 0.5];
  const pair = progress => ['a', 'b'].map((clip, index) => ({ layerId: 'l', clipId: clip, voiceId: clip, time: 0, weight: index ? progress : 1 - progress, transitionMode: id, transitionProgress: progress, transitionIncoming: !!index }));
  const clips = { layers: [layer('l', [solid('a', '#ff0000'), solid('b', '#0000ff')])] };
  // Not defined yet: a crossfade, without an error.
  let at = await render(clips, pair(0.5));
  assert.deepEqual([at(2), at(W - 2)], [purple, purple]);
  assert.deepEqual((await host.request('fx.define', { definitions: [entry(wipe)] })).defined, [{ id, kind: 'transition' }]);
  at = await render(clips, pair(0.5));
  assert.deepEqual([at(2), at(W - 2)], [blue, red], 'between two clips');
  at = await render(clips, pair(0.75));
  assert.deepEqual([at(W / 2 + 1), at(W - 2)], [blue, red]);
  // As a layer's blend mode: its opacity is the progress.
  const voice = name => ({ layerId: name, clipId: `${name}c`, voiceId: name, time: 0, weight: 1 });
  at = await render({ layers: [layer('one', [solid('onec', '#ff0000')]), layer('two', [solid('twoc', '#0000ff')], { blend: id, opacity: 0.5 })] }, [voice('one'), voice('two')]);
  assert.deepEqual([at(2), at(W - 2)], [blue, red], 'a layer over another');
  // Between the crossfader's buses, also with the linear curve.
  at = await render({ crossfader: 0.5, crossfaderCurve: 'linear', crossfaderBlend: id, layers: [layer('one', [solid('onec', '#ff0000')], { group: 'A' }), layer('two', [solid('twoc', '#0000ff')], { group: 'B' })] }, [voice('one'), voice('two')]);
  assert.deepEqual(at(2), blue, 'bus B from the left');
  assert.notDeepEqual(at(W - 2), blue);
  // Removed again: back to the crossfade.
  assert.deepEqual((await host.request('fx.remove', { ids: [id] })).removed, [id]);
  at = await render(clips, pair(0.5));
  assert.deepEqual([at(2), at(W - 2)], [purple, purple]);
});
