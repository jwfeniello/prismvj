// Composition cases for the compositor comparison (docs/cpp-port-plan.md,
// milestone 1B): small projects in serializeProject's shape, with the voices
// Transport.tick() would return (by id). scripts/golden-images.mjs renders them
// on both engines. Plain data, so they cross into the browser page as JSON.
import { mkdir, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { encodePNG } from './png.mjs';

const DECK = 'deck-1';

const clip = (id, source, extra = {}) => ({ id, name: id, kind: 'source', source, color: '#ff6a38', params: {}, duration: 8, opacity: 1,
  volume: 0, useAudio: false, speed: 1, direction: 1, scale: 1, effects: [], ...extra });
const layer = (id, clips, extra = {}) => ({ id, name: id, opacity: 1, volume: 0, blend: 'normal', group: 'none', effects: [], clips: { [DECK]: clips }, ...extra });
const project = (width, height, layers, extra = {}) => ({ id: 'composition', width, height, speed: 1, bpm: 120, masterOpacity: 1, masterVolume: 0,
  crossfader: 0.5, decks: [{ id: DECK, name: 'Deck' }], selectedDeckId: DECK, layers, groups: [], effects: [], ...extra });
const voice = (layerId, clipId, extra = {}) => ({ layerId, clipId, voiceId: clipId, time: 1.25, position: 0.156, weight: 1, ...extra });

// Test images, referenced from clips and masks as path '@<name>'.
// scripts/golden-images.mjs writes each as a PNG and fills in the clip's path
// (native engine) and a data URL (WebGL engine). Straight alpha, top row first.
export function caseImages() {
  const make = (width, height, pixel) => {
    const rgba = new Uint8Array(width * height * 4);
    for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) rgba.set(pixel(x, y, width, height), (y * width + x) * 4);
    return { width, height, rgba };
  };
  return {
    // Wide, opaque, with an asymmetric corner so flips show.
    photo: make(48, 20, (x, y) => [x * 5, y * 12, x < 8 && y < 6 ? 255 : 90, 255]),
    // Tall, with a transparent hole: an alpha mask, and an image with alpha.
    cutout: make(16, 24, (x, y) => [255, 200, 40, (x - 8) ** 2 + (y - 12) ** 2 < 30 ? 0 : 255]),
    // Opaque horizontal ramp: a luminance (red) mask.
    ramp: make(32, 8, x => [x * 8, x * 8, x * 8, 255]),
  };
}

// Writes the case images as PNGs under `folder` and fills in every '@name'
// path with the file (native engine) plus a data URL (WebGL engine).
export async function withImages(cases, folder) {
  await mkdir(folder, { recursive: true });
  const files = {};
  for (const [name, image] of Object.entries(caseImages())) {
    const png = encodePNG(image.width, image.height, image.rgba);
    files[name] = { path: join(folder, `${name}.png`), url: `data:image/png;base64,${png.toString('base64')}` };
    await writeFile(files[name].path, png);
  }
  const fill = value => {
    if (Array.isArray(value)) return value.map(fill);
    if (!value || typeof value !== 'object') return value;
    const out = Object.fromEntries(Object.entries(value).map(([key, item]) => [key, fill(item)]));
    if (typeof out.path === 'string' && out.path.startsWith('@')) Object.assign(out, files[out.path.slice(1)]);
    return out;
  };
  return cases.map(fill);
}

export function compositionCases(width, height) {
  const grid = () => clip('grid', 'grid', { params: { cells: 6, transparent: true }, color: '#20c0ff' });
  const bars = () => clip('bars', 'stripes', { params: { count: 5 } });
  const rings = () => clip('rings', 'rings', { color: '#ffd040' });
  const solid = (id, color) => clip(id, 'solid', { color });
  const two = (topExtra = {}, bottom = bars, top = grid) => project(width, height, [layer('l1', [bottom()]), layer('l2', [top()], topExtra)]);
  const twoVoices = [voice('l1', 'bars'), voice('l2', 'grid')];
  const cases = [
    { id: 'single-source', project: project(width, height, [layer('l1', [rings()])]), voices: [voice('l1', 'rings')] },
    { id: 'transparent-source', project: project(width, height, [layer('l1', [grid()])]), voices: [voice('l1', 'grid')] },
    { id: 'layer-normal', project: two(), voices: twoVoices },
    { id: 'layer-opacity', project: two({ opacity: 0.45 }), voices: twoVoices },
    { id: 'layer-multiply', project: two({ blend: 'multiply', opacity: 0.8 }, bars, rings), voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'layer-screen-alias', project: two({ blend: 'Screen' }, bars, rings), voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'layer-difference', project: two({ blend: 'difference', opacity: 0.5 }, bars, rings), voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'clip-opacity-and-weight', project: project(width, height, [layer('l1', [bars(), clip('ring2', 'rings', { opacity: 0.6, color: '#40ff80' })])]),
      voices: [voice('l1', 'bars', { weight: 0.5 }), voice('l1', 'ring2', { weight: 0.5 })] },
    { id: 'clip-channels', project: project(width, height, [layer('l1', [clip('bars', 'stripes', { params: { count: 5 }, green: false })])]), voices: [voice('l1', 'bars')] },
    { id: 'transition-add', project: project(width, height, [layer('l1', [bars(), rings()])]),
      voices: [voice('l1', 'bars', { weight: 0.4 }), voice('l1', 'rings', { transitionProgress: 0.6, transitionIncoming: true, transitionMode: 'add' })] },
    { id: 'transition-faded-incoming', project: project(width, height, [layer('l1', [bars(), clip('rings', 'rings', { opacity: 0.5, color: '#ffd040' })])]),
      voices: [voice('l1', 'bars', { weight: 0.7 }), voice('l1', 'rings', { transitionProgress: 0.3, transitionIncoming: true, transitionMode: 'normal' })] },
    { id: 'mask-luma', project: two({ maskMode: 'luma' }, bars, rings), voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'mask-alpha-invert-opacity', project: two({ maskMode: 'alpha-invert', opacity: 0.7 }), voices: twoVoices },
    { id: 'group', project: project(width, height, [layer('l1', [bars()]), layer('l2', [rings()], { groupId: 'g1' }), layer('l3', [grid()], { groupId: 'g1', blend: 'add' })],
      { groups: [{ id: 'g1', name: 'Group', blend: 'screen', opacity: 0.8 }] }), voices: [voice('l1', 'bars'), voice('l2', 'rings'), voice('l3', 'grid')] },
    { id: 'solo-layer', project: two({ solo: true }), voices: twoVoices },
    { id: 'solo-group', project: project(width, height, [layer('l1', [bars()]), layer('l2', [rings()], { groupId: 'g1' })],
      { groups: [{ id: 'g1', name: 'Group', solo: true }] }), voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'bypass-layer', project: two({ bypass: true }), voices: twoVoices },
    { id: 'master-opacity', project: { ...two(), masterOpacity: 0.5 }, voices: twoVoices },
    { id: 'blackout', project: { ...two(), blackout: true }, voices: twoVoices },
    { id: 'crossfader-overlap', project: { ...project(width, height, [layer('l1', [bars()], { group: 'A' }), layer('l2', [rings()], { group: 'B' })]), crossfader: 0.3 },
      voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'crossfader-linear', project: { ...project(width, height, [layer('l1', [bars()], { group: 'A' }), layer('l2', [rings()], { group: 'B' })]), crossfader: 0.65, crossfaderCurve: 'linear' },
      voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'crossfader-blend', project: { ...project(width, height, [layer('l1', [solid('s', '#2040a0')]), layer('l2', [bars()], { group: 'A' }), layer('l3', [rings()], { group: 'B' })]),
      crossfader: 0.5, crossfaderCurve: 'smooth', crossfaderBlend: 'lighten' }, voices: [voice('l1', 's'), voice('l2', 'bars'), voice('l3', 'rings')] },
    { id: 'adjustment-clip', project: project(width, height, [layer('l1', [bars()]), layer('l2', [{ ...clip('adjust', 'none'), kind: 'effect' }], { opacity: 0.5, blend: 'add' })]),
      voices: [voice('l1', 'bars'), voice('l2', 'adjust')] },
    // Transforms (manual p. 60): clip, layer, group and composition scope.
    { id: 'clip-move-scale', project: project(width, height, [layer('l1', [bars()]), layer('l2', [clip('rings', 'rings', { color: '#ffd040', x: 0.2, y: -0.1, scale: 0.5 })])]),
      voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'clip-rotate', project: project(width, height, [layer('l1', [clip('bars', 'stripes', { params: { count: 5 }, rotation: 30, scale: 0.7 })])]), voices: [voice('l1', 'bars')] },
    { id: 'clip-rotate-3d-anchor', project: project(width, height, [layer('l1', [clip('bars', 'stripes', { params: { count: 5 }, rotationX: 25, rotationY: -35, anchorX: 40, anchorY: -20, anchorZ: 30 })])]),
      voices: [voice('l1', 'bars')] },
    { id: 'clip-size', project: project(width, height, [layer('l1', [clip('rings', 'rings', { color: '#ffd040', width: width * 0.5, height: height * 0.75 })])]), voices: [voice('l1', 'rings')] },
    { id: 'layer-transform', project: two({ x: -0.15, rotation: -12, scale: 0.8 }, bars, rings), voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'layer-dimensions', project: two({ widthEnabled: true, width: width * 0.5, heightEnabled: true, height: height * 0.5, y: 0.2 }, bars, rings),
      voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'group-transform', project: project(width, height, [layer('l1', [bars()]), layer('l2', [rings()], { groupId: 'g1' })],
      { groups: [{ id: 'g1', name: 'Group', blend: 'normal', opacity: 1, rotation: 45, scale: 0.6 }] }), voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'composition-transform', project: { ...two({ opacity: 0.7 }), rotationY: 20, x: 0.1 }, voices: twoVoices },
    { id: 'edge-on', project: project(width, height, [layer('l1', [clip('bars', 'stripes', { params: { count: 5 }, rotationY: 90 })])]), voices: [voice('l1', 'bars')] },
    // Video Router (manual p. 87): the composition below, or a cached layer or group.
    { id: 'router-below', project: project(width, height, [layer('l1', [bars()]), layer('l2', [rings()], { blend: 'add', opacity: 0.5 }), layer('l3', [clip('route', 'router', { params: { input: 'below' }, x: 0.25, scale: 0.5 })])]),
      voices: [voice('l1', 'bars'), voice('l2', 'rings'), voice('l3', 'route')] },
    { id: 'router-layer-above', project: project(width, height, [layer('l1', [bars()]), layer('l2', [clip('route', 'router', { params: { input: 'layer:l3' }, rotation: 20 })]), layer('l3', [rings()], { opacity: 0.6, x: 0.3, scale: 0.4 })]),
      voices: [voice('l1', 'bars'), voice('l2', 'route'), voice('l3', 'rings')] },
    { id: 'router-group-no-opacity', project: project(width, height, [layer('l1', [bars()]), layer('l2', [rings()], { groupId: 'g1' }), layer('l3', [clip('route', 'router', { params: { input: 'group:g1', inputOpacity: false }, scale: 0.5 })], { blend: 'difference' })],
      { groups: [{ id: 'g1', name: 'Group', opacity: 0.4 }] }), voices: [voice('l1', 'bars'), voice('l2', 'rings'), voice('l3', 'route')] },
    { id: 'router-bypassed-input', project: project(width, height, [layer('l1', [bars()]), layer('l2', [rings()], { bypass: true }), layer('l3', [clip('route', 'router', { params: { input: 'layer:l2' } })])]),
      voices: [voice('l1', 'bars'), voice('l2', 'rings'), voice('l3', 'route')] },
    // Effects (manual p. 63): chains, per-effect opacity and blend, render order,
    // layer, group and composition effects, legacy effect types.
    { id: 'clip-effect-chain', project: project(width, height, [layer('l1', [clip('bars', 'stripes', { params: { count: 5 }, effects: [
      { id: 'e1', type: 'hue-rotate', enabled: true, opacity: 1, blend: 'normal', params: { hue: 0.3 } },
      { id: 'e2', type: 'posterize', enabled: true, opacity: 0.6, blend: 'normal', params: {} },
      { id: 'e3', type: 'blur', enabled: false, params: {} }] })])]), voices: [voice('l1', 'bars')] },
    { id: 'effect-blend-mode', project: project(width, height, [layer('l1', [clip('rings', 'rings', { color: '#ffd040', effects: [
      { id: 'e1', type: 'invert-rgb', enabled: true, opacity: 0.8, blend: 'difference', params: {} }] })])]), voices: [voice('l1', 'rings')] },
    { id: 'render-order-transform-first', project: project(width, height, [layer('l1', [clip('bars', 'stripes', { params: { count: 5 }, rotation: 25, scale: 0.6, renderOrder: ['transform', 'effects'],
      effects: [{ id: 'e1', type: 'blur', enabled: true, opacity: 1, blend: 'normal', params: {} }] })])]), voices: [voice('l1', 'bars')] },
    { id: 'layer-group-composition-effects', project: { ...project(width, height, [layer('l1', [bars()], { effects: [{ id: 'e1', type: 'sepia', enabled: true, params: {} }] }),
      layer('l2', [rings()], { groupId: 'g1', effects: [{ id: 'e2', type: 'glow', enabled: true, params: {} }] })],
      { groups: [{ id: 'g1', name: 'Group', opacity: 0.8, effects: [{ id: 'e3', type: 'channel-swap', enabled: true, params: {} }] }] }),
      effects: [{ id: 'e4', type: 'brightness-contrast', enabled: true, params: {} }] }, voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'legacy-effects', project: project(width, height, [layer('l1', [clip('bars', 'stripes', { params: { count: 5 }, effects: [
      { id: 'e1', type: 'kaleidoscope', enabled: true, amount: 0.4 }, { id: 'e2', type: 'saturation', enabled: true, params: { amount: 0.8 } }] })])]), voices: [voice('l1', 'bars')] },
    { id: 'adjustment-clip-effects', project: project(width, height, [layer('l1', [bars()]), layer('l2', [{ ...clip('adjust', 'none'), kind: 'effect',
      effects: [{ id: 'e1', type: 'threshold', enabled: true, params: {} }] }], { opacity: 0.7 })]), voices: [voice('l1', 'bars'), voice('l2', 'adjust')] },
    // Image clips (fit modes) and masks (manual p. 58): luminance from the red
    // channel, or alpha when the image has transparency; inverted; per scope.
    { id: 'image-fit', project: project(width, height, [layer('l1', [bars()]), layer('l2', [{ ...clip('photo', 'none'), kind: 'image', path: '@photo' }])]), voices: [voice('l1', 'bars'), voice('l2', 'photo')] },
    { id: 'image-cover-stretch', project: project(width, height, [layer('l1', [{ ...clip('a', 'none'), kind: 'image', path: '@cutout', fit: 'cover', scale: 0.5, x: -0.25 }]),
      layer('l2', [{ ...clip('b', 'none'), kind: 'image', path: '@photo', fit: 'stretch', scale: 0.4, x: 0.25 }])]), voices: [voice('l1', 'a'), voice('l2', 'b')] },
    { id: 'image-alpha-ignored', project: project(width, height, [layer('l1', [bars()]), layer('l2', [{ ...clip('c', 'none'), kind: 'image', path: '@cutout', alpha: false, fit: 'height' }])]), voices: [voice('l1', 'bars'), voice('l2', 'c')] },
    { id: 'clip-luma-mask', project: project(width, height, [layer('l1', [clip('rings', 'rings', { color: '#ffd040', mask: { id: 'm1', path: '@ramp' } })])]), voices: [voice('l1', 'rings')] },
    { id: 'layer-alpha-mask-inverted', project: two({ mask: { id: 'm2', path: '@cutout', invert: true } }, bars, rings), voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'group-and-composition-masks', project: { ...project(width, height, [layer('l1', [bars()]), layer('l2', [rings()], { groupId: 'g1' })],
      { groups: [{ id: 'g1', name: 'Group', mask: { id: 'm3', path: '@cutout' } }] }), mask: { id: 'm4', path: '@ramp', invert: true } }, voices: [voice('l1', 'bars'), voice('l2', 'rings')] },
    { id: 'mask-before-transform', project: project(width, height, [layer('l1', [clip('bars', 'stripes', { params: { count: 5 }, rotation: 30, scale: 0.6, renderOrder: ['mask', 'transform'], mask: { id: 'm5', path: '@ramp' } })])]),
      voices: [voice('l1', 'bars')] },
    { id: 'generator-clock', project: project(width, height, [layer('l1', [rings()])]), voices: [voice('l1', 'rings', { rate: 1, direction: -1 })] },
  ];
  return cases;
}
