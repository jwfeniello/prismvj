// The native engine compiles the catalog from engine/catalog/fx-catalog.json
// (scripts/export-catalog.mjs). It must match the JavaScript catalogs exactly.
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { buildCatalog } from '../scripts/export-catalog.mjs';

const committed = JSON.parse(await readFile(new URL('../engine/catalog/fx-catalog.json', import.meta.url), 'utf8'));

test('engine/catalog/fx-catalog.json is up to date with reference/ (run node scripts/export-catalog.mjs)', () => {
  assert.deepEqual(committed, JSON.parse(JSON.stringify(buildCatalog())));
});

test('every exported shader is a complete GLSL ES 3.00 program with unique ids', () => {
  const programs = [
    ...committed.effects.flatMap(entry => entry.kind === 'isf' ? [entry.isf.program.fragment] : entry.passes),
    ...committed.sources.filter(entry => entry.kind === 'shader').map(entry => entry.fragment),
    ...committed.sources.filter(entry => entry.kind === 'isf').map(entry => entry.isf.program.fragment),
    committed.blends.fragment, committed.gpuVideo.fragment, committed.vertexShader,
    ...['source', 'effect', 'transform', 'copy', 'channels', 'mask'].map(name => committed.compositor[name]),
  ];
  for (const program of programs) {
    assert.match(program, /^#version 300 es\n/);
    assert.match(program, /void main\(\)/);
  }
  for (const list of [committed.effects, committed.sources, committed.audioEffects]) {
    const ids = list.map(entry => entry.id);
    assert.equal(new Set(ids).size, ids.length);
  }
  assert.ok(committed.effects.length >= 100 && committed.sources.length >= 40 && committed.audioEffects.length === 19);
});
