// project.patch in the native engine (docs/engine-protocol.md, "Patch
// operations"): a patched project renders exactly like project.load of the
// same edited project, and a stale base or a path that names nothing is
// refused with a project.resync event.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { setTimeout as delay } from 'node:timers/promises';
import { compositionCases } from '../scripts/composition-cases.mjs';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary, EVENTS } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const skip = !binary && 'native engine not built';
const W = 64, H = 36;
const cases = new Map(compositionCases(W, H).map(item => [item.id, item]));

async function pixels(host, voices) {
  const rendered = await host.request('test.render', { now: 1.25, voices });
  assert.deepEqual(rendered.errors, []);
  return Buffer.from((await host.request('test.readPixels', {})).pixels, 'base64');
}

test('patched projects render like loaded ones; stale or unknown patches ask for a resync', { skip, timeout: 60000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') { t.skip('engine built without a GPU device'); return; }
  const resyncs = [];
  host.on('message', message => { if (message.type === EVENTS['project.resync']) resyncs.push(message.body); });
  const base = cases.get('layer-multiply');
  const voices = base.voices;
  const edits = [
    { op: 'set', path: 'layers/l1/opacity', value: 0.4 },
    { op: 'set', path: 'layers/l2/blend', value: 'difference' },
    { op: 'move', path: 'layers/l2', index: 0 },
  ];
  // The same edits applied to a copy, for project.load.
  const edited = structuredClone(base.project);
  edited.layers.find(layer => layer.id === 'l1').opacity = 0.4;
  edited.layers.find(layer => layer.id === 'l2').blend = 'difference';
  edited.layers.unshift(...edited.layers.splice(edited.layers.findIndex(layer => layer.id === 'l2'), 1));

  assert.deepEqual(await host.request('project.load', { project: edited, revision: 1 }), { revision: 1 });
  const expected = await pixels(host, voices);
  assert.deepEqual(await host.request('project.load', { project: base.project, revision: 7 }), { revision: 7 });
  const before = await pixels(host, voices);
  assert.notDeepEqual(before, expected, 'the edits change the picture');
  assert.deepEqual(await host.request('project.patch', { base: 7, revision: 8, ops: edits }), { revision: 8 });
  assert.deepEqual(await pixels(host, voices), expected);

  // Insert and remove: a layer added then removed leaves the picture as it was.
  const extra = { ...structuredClone(base.project.layers[0]), id: 'l9', opacity: 1, blend: 'normal' };
  await host.request('project.patch', { base: 8, revision: 9, ops: [{ op: 'insert', path: 'layers', index: 0, value: extra }, { op: 'remove', path: 'layers/l9' }] });
  assert.deepEqual(await pixels(host, voices), expected);

  // A stale base: refused, the engine keeps revision 9 and asks for project.load.
  await assert.rejects(host.request('project.patch', { base: 3, revision: 4, ops: [{ op: 'set', path: 'layers/l1/opacity', value: 0 }] }), /stale-base:3/);
  // A path that names nothing: refused as a whole, nothing applied.
  await assert.rejects(host.request('project.patch', { base: 9, revision: 10, ops: [{ op: 'set', path: 'layers/l1/opacity', value: 0 }, { op: 'remove', path: 'layers/nope' }] }),
    /patch-path:layers\/nope/);
  const end = Date.now() + 2000;
  while (resyncs.length < 2 && Date.now() < end) await delay(5);
  assert.deepEqual(resyncs, [{ revision: 9 }, { revision: 9 }]);
  assert.deepEqual(await pixels(host, voices), expected);
  assert.deepEqual(await host.request('project.patch', { base: 9, revision: 10, ops: [] }), { revision: 10 });
  await assert.rejects(host.request('project.patch', { base: 10 }), /needs "base", "revision" and "ops"/);
});
