// reference/animation.js on the C++ port (engine/src/logic/animation.cpp). The
// Animator keeps state per animation object, as the original's WeakMap does:
// each object gets an id here and its state lives in C++.
import { call } from './binding.mjs';
import './model.mjs';

export const ANIMATION_MODES = Object.freeze(['timeline', 'bpm', 'clip', 'fft', 'dashboard']);
export const ANIMATION_LOOPS = Object.freeze(['loop', 'pingpong', 'once', 'random']);
export const ANIMATION_SHAPES = Object.freeze(['ramp', 'sine', 'triangle', 'square', 'random', 'envelope']);
export const FFT_SOURCES = Object.freeze(['composition', 'group', 'layer', 'clip', 'external']);
export const FFT_RESPONSES = Object.freeze(['up', 'down', 'speed+', 'speed-']);
export const BPM_SPEEDS = Object.freeze([0, 0.125, 0.25, 0.5, 1, 2, 4, 8, 16]);
export const FFT_BANDS = Object.freeze({ low: [0, 0.3], mid: [0.3, 0.7], high: [0.7, 1] });

export const createAnimation = (mode = 'timeline', param = {}) => call('createAnimation', mode, param);
export const normalizeAnimation = (input, param = {}) => call('normalizeAnimation', input, param);
export function normalizeAnimations(input, paramFor = () => ({})) {
  if (!input || typeof input !== 'object' || Array.isArray(input)) return {};
  const entries = Object.entries(input).slice(0, 128), params = {};
  for (const [key] of entries) params[key] = paramFor(key) || {};
  return call('normalizeAnimationsWith', Object.fromEntries(entries), params);
}
export const shapeValue = (animation, phase, cycle = 0) => call('shapeValue', animation, phase, cycle);
export const foldPhase = (animation, travel) => call('foldPhase', animation, travel);
export const outputValue = (animation, normalized) => call('outputValue', animation, normalized);
export const bandLevel = (spectrum, lo, hi) => call('bandLevel', spectrum?.length ? Array.from(spectrum) : [], lo, hi);

let nextAnimation = 0;
const animationIds = new WeakMap();
export const animationId = animation => {
  let id = animationIds.get(animation);
  if (id === undefined) { id = ++nextAnimation; animationIds.set(animation, id); }
  return id;
};

export class Animator {
  constructor() { this._id = call('animatorCreate'); }
  reset(animation) { call('animatorCall', this._id, 'reset', animationId(animation)); }
  phase(animation) { return call('animatorCall', this._id, 'phase', animationId(animation)); }
  level(animation) { return call('animatorCall', this._id, 'level', animationId(animation)); }
  evaluate(animation, context = {}) {
    // The callbacks run here; their values go to C++.
    const dial = typeof context.dial === 'function' ? context.dial(animation.dial) : undefined;
    const spectrum = animation.mode === 'fft' && typeof context.spectrum === 'function' ? context.spectrum(animation.fft?.source) || null : null;
    return call('animatorCall', this._id, 'evaluate', animationId(animation), animation,
      { dt: context.dt, beat: context.beat, clipPosition: context.clipPosition, dial: dial ?? null, spectrum: spectrum ? Array.from(spectrum) : null });
  }
}
