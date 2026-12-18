// Differential golden images (docs/cpp-port-plan.md, stage 0.4 and section 5).
//
// render: draws every catalog effect, generated source, blend mode (at five
// opacities) and transition (at five progress values) with fixed inputs,
// parameters and time, and writes one raw RGBA file plus a PNG per case and a
// manifest. compare: checks two such folders against each other, e.g. the
// WebGL engine against the native engine, or SwiftShader against a real GPU.
//
//   node scripts/golden-images.mjs render --out DIR [--engine js] [--gpu swiftshader|hardware] [--size 160x90] [--only TEXT]
//   node scripts/golden-images.mjs compare DIR_A DIR_B [--mean 0.5] [--max 3] [--tolerances FILE] [--write-tolerances FILE]
//
// Raw files are premultiplied RGBA8, rows bottom-up (LiveEngine.readPixels).
// A tolerances file maps case ids to { "mean": n, "max": n } or { "skip": "reason" }
// for shaders that use hash noise or time and so differ between GPUs.
// --write-tolerances records, for every case over the limits, its measured
// error plus headroom, merged into that file (seed it from a real comparison).
import { createServer } from 'node:http';
import { existsSync } from 'node:fs';
import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { join, resolve } from 'node:path';
import { createHash } from 'node:crypto';
import { sourceFile } from '../tests/src-server.mjs';

const TIME = 1.25;
const LEVELS = [0, 0.25, 0.5, 0.75, 1];

function option(args, name, fallback) {
  const index = args.indexOf(`--${name}`);
  return index >= 0 && index + 1 < args.length ? args[index + 1] : fallback;
}

async function render(args) {
  const out = resolve(option(args, 'out', 'test-results/golden/js'));
  const engineKind = option(args, 'engine', 'js');
  if (engineKind !== 'js') throw new Error(`The ${engineKind} engine is not available yet; only "js" can render.`);
  const gpu = option(args, 'gpu', 'swiftshader');
  const [width, height] = option(args, 'size', '160x90').split('x').map(Number);
  const only = option(args, 'only', '');
  const chrome = process.env.CHROME_PATH || 'C:/Program Files/Google/Chrome/Application/chrome.exe';
  if (!existsSync(chrome)) throw new Error(`Chrome not found at ${chrome}; set CHROME_PATH.`);
  const { chromium } = await import('@playwright/test');

  const server = createServer((request, response) => {
    const source = sourceFile(request.url);
    if (source) { response.setHeader('Content-Type', source.type); response.end(source.body); return; }
    response.setHeader('Content-Type', 'text/html');
    response.end(`<!doctype html><canvas width="${width}" height="${height}"></canvas>`);
  });
  await new Promise(done => server.listen(0, '127.0.0.1', done));
  const gpuArgs = gpu === 'hardware' ? ['--use-angle=d3d11', '--ignore-gpu-blocklist'] : ['--use-angle=swiftshader', '--enable-unsafe-swiftshader'];
  const browser = await chromium.launch({ executablePath: chrome, headless: true, args: ['--enable-webgl', ...gpuArgs] });
  try {
    const page = await browser.newPage();
    await page.goto(`http://127.0.0.1:${server.address().port}`);
    const result = await page.evaluate(async ({ width, height, TIME, LEVELS, only }) => {
      await import('/fx/builtins.js');
      const { createEngine } = await import('/engine-client.js');
      const registry = await import('/fx/registry.js');
      const { defaultParams } = await import('/fx/shader-template.js');
      const { BLEND_MODES } = await import('/blends.js');
      const errors = [];
      const engine = createEngine(document.querySelector('canvas'), { onError: message => errors.push(message) });
      const project = () => ({ id: 'golden', width, height, speed: 1, bpm: 120, masterOpacity: 1, masterVolume: 0, crossfader: 0.5, layers: [], groups: [], effects: [] });
      const layer = (id, extra = {}) => ({ id, opacity: 1, volume: 0, blend: 'normal', group: 'none', effects: [], ...extra });
      const clip = (id, source, extra = {}) => {
        const definition = registry.sourceDefinition(source);
        return { id, name: id, kind: 'source', source, color: '#ff6a38', params: definition ? defaultParams(definition) : {}, duration: 8, opacity: 1,
          volume: 0, useAudio: false, speed: 1, direction: 1, scale: 1, effects: [], ...extra };
      };
      const frame = (l, c, extra = {}) => ({ layer: l, clip: c, time: TIME, position: TIME / c.duration, weight: 1, ...extra });
      // Programs compile asynchronously: render until none is pending.
      const draw = (p, frames) => {
        for (let attempt = 0; attempt < 50; attempt++) {
          engine.render(p, frames, TIME);
          if (!engine.flushPrograms() && !engine.hasPendingPrograms()) break;
        }
        engine.render(p, frames, TIME);
        return engine.readPixels(0, 0, width, height);
      };
      const toPNG = async pixels => {
        const canvas = new OffscreenCanvas(width, height), context = canvas.getContext('2d');
        const image = context.createImageData(width, height), stride = width * 4;
        for (let y = 0; y < height; y++) image.data.set(pixels.subarray((height - 1 - y) * stride, (height - y) * stride), y * stride);
        context.putImageData(image, 0, 0);
        const bytes = new Uint8Array(await (await canvas.convertToBlob({ type: 'image/png' })).arrayBuffer());
        let text = ''; for (let i = 0; i < bytes.length; i += 0x8000) text += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
        return btoa(text);
      };
      const base64 = pixels => { let text = ''; for (let i = 0; i < pixels.length; i += 0x8000) text += String.fromCharCode(...pixels.subarray(i, i + 0x8000)); return btoa(text); };

      const cases = [];
      for (const definition of registry.listEffects()) cases.push({ id: `effect/${definition.id}`, run: () => {
        const p = project(), l = layer('l'), c = clip('c', 'color-bars');
        c.effects = [{ id: 'fx', type: definition.id, enabled: true, opacity: 1, blend: 'normal', params: defaultParams(definition), animations: {} }];
        p.layers = [l];
        return draw(p, [frame(l, c)]);
      } });
      for (const definition of registry.listSources()) {
        if (definition.hidden || !(definition.glsl || definition.isf || definition.kind === 'canvas')) continue;
        cases.push({ id: `source/${definition.id}`, run: () => { const p = project(), l = layer('l'), c = clip('c', definition.id); p.layers = [l]; return draw(p, [frame(l, c)]); } });
      }
      for (const mode of BLEND_MODES.filter(item => item.supported)) for (const level of LEVELS) cases.push({ id: `blend/${mode.id}@${level}`, run: () => {
        const p = project(), bottom = layer('bottom'), top = layer('top', { blend: mode.id, opacity: level });
        p.layers = [bottom, top];
        return draw(p, [frame(bottom, clip('bars', 'color-bars')), frame(top, clip('grid', 'grid'))]);
      } });
      for (const mode of BLEND_MODES.filter(item => item.supported && item.transition)) for (const level of LEVELS) cases.push({ id: `transition/${mode.id}@${level}`, run: () => {
        const p = project(), l = layer('l');
        p.layers = [l];
        return draw(p, [frame(l, clip('out', 'color-bars'), { weight: 1 - level }),
          frame(l, clip('in', 'grid'), { transitionProgress: level, transitionIncoming: true, transitionMode: mode.id })]);
      } });

      const results = [];
      for (const item of cases.filter(entry => !only || entry.id.includes(only))) {
        const before = errors.length;
        try {
          const pixels = item.run();
          results.push({ id: item.id, raw: base64(pixels), png: await toPNG(pixels), errors: errors.slice(before), gpuError: engine.gpuError() });
        } catch (error) { results.push({ id: item.id, failed: error.message }); }
      }
      return { renderer: engine.getStats().renderer, results };
    }, { width, height, TIME, LEVELS, only });

    await mkdir(out, { recursive: true });
    const manifest = { engine: engineKind, gpu, renderer: result.renderer, width, height, time: TIME, created: new Date().toISOString(), cases: [] };
    for (const item of result.results) {
      const file = item.id.replace(/[^A-Za-z0-9@._-]+/g, '_');
      if (item.failed) { manifest.cases.push({ id: item.id, failed: item.failed }); continue; }
      const raw = Buffer.from(item.raw, 'base64');
      await writeFile(join(out, `${file}.rgba`), raw);
      await writeFile(join(out, `${file}.png`), Buffer.from(item.png, 'base64'));
      manifest.cases.push({ id: item.id, file, sha256: createHash('sha256').update(raw).digest('hex'), errors: item.errors, gpuError: item.gpuError });
    }
    await writeFile(join(out, 'manifest.json'), `${JSON.stringify(manifest, null, 1)}\n`);
    const failed = manifest.cases.filter(item => item.failed || item.errors?.length || item.gpuError);
    console.log(`${manifest.cases.length} cases on ${result.renderer} -> ${out}${failed.length ? `; ${failed.length} with errors` : ''}`);
    for (const item of failed) console.log(`  ${item.id}: ${item.failed || item.errors.join('; ') || `GPU error ${item.gpuError}`}`);
  } finally {
    await browser.close();
    await new Promise(done => server.close(done));
  }
}

async function compare(args) {
  const [a, b] = args.filter((value, index) => !value.startsWith('--') && !args[index - 1]?.startsWith('--')).map(path => resolve(path));
  if (!a || !b) throw new Error('compare needs two folders.');
  const mean = Number(option(args, 'mean', 0.5)), max = Number(option(args, 'max', 3));
  const tolerancesFile = option(args, 'tolerances', null);
  const tolerances = tolerancesFile ? JSON.parse(await readFile(tolerancesFile, 'utf8')) : {};
  const [left, right] = await Promise.all([a, b].map(async dir => JSON.parse(await readFile(join(dir, 'manifest.json'), 'utf8'))));
  if (left.width !== right.width || left.height !== right.height) throw new Error('The two folders were rendered at different sizes.');
  const rightCases = new Map(right.cases.map(item => [item.id, item]));
  const report = { passed: 0, failed: [], skipped: [], missing: [] }, measured = {};
  for (const item of left.cases) {
    const other = rightCases.get(item.id);
    const limit = { mean, max, ...tolerances[item.id] };
    if (limit.skip) { report.skipped.push(`${item.id}: ${limit.skip}`); continue; }
    if (!other || other.failed || item.failed) { report.missing.push(`${item.id}: ${item.failed || other?.failed || 'not rendered'}`); continue; }
    const [x, y] = await Promise.all([readFile(join(a, `${item.file}.rgba`)), readFile(join(b, `${other.file}.rgba`))]);
    let total = 0, worst = 0;
    for (let i = 0; i < x.length; i++) { const d = Math.abs(x[i] - y[i]); total += d; if (d > worst) worst = d; }
    const average = total / x.length;
    if (average <= limit.mean && worst <= limit.max) report.passed++;
    else {
      measured[item.id] = { mean: Math.ceil(average * 1.5 * 100) / 100, max: Math.min(255, Math.ceil(worst * 1.5)) };
      report.failed.push(`${item.id}: mean ${average.toFixed(3)} (limit ${limit.mean}), worst ${worst} (limit ${limit.max})`);
    }
  }
  console.log(`${left.renderer} vs ${right.renderer}: ${report.passed} passed, ${report.failed.length} failed, ${report.skipped.length} skipped, ${report.missing.length} missing`);
  for (const line of [...report.failed, ...report.missing]) console.log(`  ${line}`);
  const tolerancesOut = option(args, 'write-tolerances', null);
  if (tolerancesOut) {
    const existing = existsSync(tolerancesOut) ? JSON.parse(await readFile(tolerancesOut, 'utf8')) : {};
    const merged = { ...existing };
    for (const [id, limit] of Object.entries(measured)) merged[id] = { mean: Math.max(limit.mean, existing[id]?.mean || 0), max: Math.max(limit.max, existing[id]?.max || 0), measured: `${left.renderer} vs ${right.renderer}` };
    await writeFile(tolerancesOut, `${JSON.stringify(Object.fromEntries(Object.entries(merged).sort()), null, 1)}\n`);
    console.log(`Wrote ${Object.keys(measured).length} tolerances to ${tolerancesOut}`);
    return;
  }
  if (report.failed.length || report.missing.length) process.exitCode = 1;
}

const [command, ...rest] = process.argv.slice(2);
if (command === 'render') await render(rest);
else if (command === 'compare') await compare(rest);
else { console.error('Usage: node scripts/golden-images.mjs render --out DIR | compare DIR_A DIR_B'); process.exitCode = 2; }
