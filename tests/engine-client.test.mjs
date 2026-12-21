// The UI may use only the engine interface in reference/engine-client.js, so the
// native engine can replace LiveEngine (docs/cpp-port-plan.md, stage 0.1).
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile, readdir } from 'node:fs/promises';
import { LiveEngine } from '../reference/engine.js';
import { ENGINE_METHODS, ENGINE_TEST_METHODS, ENGINE_PROPERTIES, missingEngineMethods, createEngine } from '../reference/engine-client.js';

test('LiveEngine implements the whole engine interface', () => {
  assert.deepEqual(missingEngineMethods(LiveEngine.prototype), []);
});

test('createEngine refuses engines this build does not have', () => {
  assert.throws(() => createEngine(null, {}, { kind: 'native' }), /not available/);
});

test('UI code calls only interface members on engines and builds them through createEngine', async () => {
  const allowed = new Set([...ENGINE_METHODS, ...ENGINE_TEST_METHODS, ...ENGINE_PROPERTIES]);
  const root = new URL('../reference/', import.meta.url);
  const files = (await readdir(root, { recursive: true })).filter(name => name.endsWith('.js') && !/^engine(-client)?\.js$/.test(name));
  const used = new Map(), constructed = [];
  for (const name of files) {
    const text = await readFile(new URL(name.replaceAll('\\', '/'), root), 'utf8');
    if (/new LiveEngine\(/.test(text)) constructed.push(name);
    for (const match of text.matchAll(/\b(?:engine|previewEngine)\??\.([A-Za-z_$][\w$]*)/g)) {
      if (/^(c|m)?js$/.test(match[1])) continue; // a file name such as engine.js in a comment
      if (!used.has(match[1])) used.set(match[1], name);
    }
  }
  assert.deepEqual(constructed, []);
  const outside = [...used].filter(([member]) => !allowed.has(member)).map(([member, file]) => `${member} (${file})`);
  assert.deepEqual(outside, []);
});
