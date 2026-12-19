// The native Text Animator (engine/src/media/text_animator.cpp) through the
// compositor: the same layout, alignment, animation and caching checks as the
// Text Animator case of tests/fx-sources.webgl.test.mjs, which drives the
// JavaScript class directly. Text pixels differ between rasterisers, so the
// checks are about layout and animation (docs/cpp-port-plan.md, section 8).
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('../electron/engine-host.cjs');
const binary = resolveEngineBinary({ resourcesPath: null });
const W = 320, H = 180;

test('the native Text Animator draws, aligns, animates and caches its layout', { skip: process.platform !== 'win32' ? 'DirectWrite only for now' : !binary && 'native engine not built', timeout: 60000 }, async t => {
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  t.after(() => host.stop());
  if (hello.backend === 'none') { t.skip('no GPU device'); return; }
  const frame = async (params, time = 0) => {
    const clip = { id: 't', name: 't', kind: 'source', source: 'text-animator', color: '#ffffff', params, duration: 8, opacity: 1, effects: [] };
    const project = { id: 'p', width: W, height: H, bpm: 120, masterOpacity: 1, crossfader: 0.5, decks: [{ id: 'd' }], groups: [], effects: [],
      layers: [{ id: 'l', opacity: 1, blend: 'normal', effects: [], clips: { d: [clip] } }] };
    await host.request('project.load', { project });
    const rendered = await host.request('test.render', { now: 1, voices: [{ layerId: 'l', clipId: 't', voiceId: 't', time, weight: 1 }] });
    assert.deepEqual(rendered.errors, []);
    // The composition before master opacity keeps the canvas transparency.
    const data = Buffer.from((await host.request('test.readPixels', { transparent: true })).pixels, 'base64');
    let count = 0, sumX = 0, sumA = 0, top = 0, bottom = 0, hash = 0;
    for (let row = 0; row < H; row++) {
      const y = H - 1 - row;  // readPixels rows run bottom-up
      for (let x = 0; x < W; x++) {
        const a = data[(row * W + x) * 4 + 3];
        hash = (hash * 31 + a) >>> 0;
        if (!a) continue;
        count++; sumX += x * a; sumA += a;
        if (y < H / 2) top++; else bottom++;
      }
    }
    return { count, top, bottom, hash, centroid: sumA ? sumX / sumA : -1, corner: data[(H - 1) * W * 4 + 3] };
  };
  const layouts = async () => (await host.request('test.state', {})).canvasSources.t.layoutCount;

  const base = { text: 'Hello\nWorld', size: 0.2 };
  const plain = await frame(base);
  const left = await frame({ ...base, alignment: 0 });
  const center = await frame({ ...base, alignment: 1 });
  const right = await frame({ ...base, alignment: 2 });
  assert.ok(plain.count > 200, `expected text pixels, got ${plain.count}`);
  assert.ok(plain.top > 50 && plain.bottom > 50, 'both lines are drawn');
  assert.equal(plain.corner, 0, 'background is transparent');
  assert.ok(left.centroid > center.centroid + 20, `left ${left.centroid} vs center ${center.centroid}`);
  assert.ok(center.centroid > right.centroid + 20, `center ${center.centroid} vs right ${right.centroid}`);
  assert.ok(Math.abs(center.centroid - 160) < 20, `centered text is centered (${center.centroid})`);

  const animated = { ...base, animate: true, delay: 0.1, speed: 1, animY: 0.5, animScale: 0.3, animRotation: 20 };
  const a1 = await frame(animated, 0.1), a2 = await frame(animated, 0.6), a1again = await frame(animated, 0.1);
  assert.notEqual(a1.hash, a2.hash, 'animation changes over time');
  assert.notEqual(a1.hash, plain.hash, 'animation moves characters');
  assert.equal(a1.hash, a1again.hash, 'animation is a pure function of time');

  await frame({ ...animated, text: 'Cache me\nplease' }, 0);
  const afterLayout = await layouts();
  for (const time of [0.25, 0.5, 1.75]) await frame({ ...animated, text: 'Cache me\nplease' }, time);
  await frame({ ...animated, text: 'Cache me\nplease', alignment: 0, color: '#ff0000', x: 0.3, y: 0.6, spacingY: 2 }, 2);
  assert.equal(await layouts(), afterLayout, 'time, colour, alignment and position reuse the layout');
  await frame({ ...animated, text: 'Changed' }, 2);
  assert.equal(await layouts(), afterLayout + 1, 'new text lays out again');
});
