// reference/model.js on the C++ port: the data half (engine/src/logic/model.cpp and
// registry.cpp: create*, validateProject, serializeProject, crossfadeGain,
// effectiveTriggerStyle) with definitions from engine/catalog/fx-catalog.json.
// Transport runs in C++ (engine/src/logic/transport.cpp): each call sends the
// project and applies the changes the transport made back to the caller's
// objects; frames and states point at the caller's own layers and clips.
import { fileURLToPath } from 'node:url';
import { call } from './binding.mjs';

const constants = call('modelInit', fileURLToPath(new URL('../../engine/catalog/fx-catalog.json', import.meta.url)));
export const LIMITS = Object.freeze(constants.LIMITS);
export const CROSSFADER_CURVES = constants.CROSSFADER_CURVES;
export const CROSSFADER_BEHAVIOURS = constants.CROSSFADER_BEHAVIOURS;

// Layer clip maps are prototype-free objects, as Object.create(null) makes them.
function prototypeFree(project) {
  for (const layer of project?.layers || []) layer.clips = Object.assign(Object.create(null), layer.clips);
  return project;
}

const extensions = new Map();
export function registerProjectExtension(key, normalize) {
  if (!/^[a-zA-Z][a-zA-Z0-9]{0,40}$/.test(key) || typeof normalize !== 'function') throw new TypeError('Invalid project extension.');
  extensions.set(key, (value, project) => { try { return normalize(value, project); } catch { return undefined; } });
}
function withExtensions(input, result) {
  // Extension sections are owned by JavaScript modules (advanced output, DMX).
  for (const [key, normalize] of extensions) if (input && Object.prototype.hasOwnProperty.call(input, key)) result[key] = normalize(input[key], result);
  return result;
}

export const effectiveTriggerStyle = (project, clip) => call('effectiveTriggerStyle', project, clip);
export const createClip = (kind = 'source', options = {}) => call('createClip', kind, options);
export const createGroup = (name = 'Group') => call('createGroup', name);
export function createLayer(name = 'Layer') { const layer = call('createLayer', name); layer.clips = Object.create(null); return layer; }
export const createProject = () => prototypeFree(call('createProject'));
export const validateProject = input => withExtensions(input, prototypeFree(call('validateProject', input)));
export function serializeProject(project) {
  const serialized = prototypeFree(call('serializeProject', project));
  return withExtensions(project, serialized);
}
export const crossfadeGain = (group, value, curve = 'overlap') => call('crossfadeGain', group, value, curve);
const now = () => globalThis.performance.now() / 1000;

export class Transport {
  constructor(project) {
    this.project = project;
    this._id = call('transportCreate');
    this._bound = project;
    this._beat = 0;
  }

  get beat() { return this._beat; }

  _index() {
    const layers = new Map(), clips = new Map();
    for (const layer of this.project.layers || []) {
      layers.set(layer.id, layer);
      for (const deck of this.project.decks || []) for (const clip of layer.clips?.[deck.id] || []) if (clip) clips.set(clip.id, clip);
    }
    return { layers, clips };
  }

  _call(method, ...args) {
    const replaced = this._bound !== this.project;
    this._bound = this.project;
    const reply = call('transportCall', this._id, method, this.project, replaced, ...args);
    this._beat = reply.beat;
    if (reply.patches.length) {
      const { layers, clips } = this._index();
      for (const { owner, id, key, value } of reply.patches) {
        const target = owner === 'p' ? this.project : owner === 'l' ? layers.get(id) : clips.get(id);
        if (!target) continue;
        // Cue lists are changed in place, as setCue() does.
        if (key === 'cues' && Array.isArray(target.cues) && Array.isArray(value)) { target.cues.length = 0; target.cues.push(...value); }
        else target[key] = value;
      }
    }
    return reply.result;
  }

  tick(nowSeconds = now()) {
    const frames = this._call('tick', nowSeconds);
    const { layers, clips } = this._index();
    return frames.map(({ layerId, clipId, ...frame }) => ({ layer: layers.get(layerId), clip: clips.get(clipId), ...frame }));
  }

  trigger(layerId, clipId, nowSeconds, options = {}) { return !!this.triggerRouted(layerId, clipId, nowSeconds, options); }
  triggerRouted(sourceLayerId, clipId, nowSeconds = now(), options = {}) { return this._call('triggerRouted', sourceLayerId, clipId, nowSeconds, options); }
  isPiano(clip) { return effectiveTriggerStyle(this.project, clip) === 'piano'; }
  setGlobalDirection(mode, options = {}) { return this._call('setGlobalDirection', mode, options); }
  stop(layerId) { return this._call('stop', layerId); }
  release(layerId, clipId, options = {}) { return this._call('release', layerId, clipId, options); }
  seek(layerId, normalized) { return this._call('seek', layerId, normalized); }
  cue(layerId, index) { return this._call('cue', layerId, index); }
  setCue(layerId, index) { return this._call('setCue', layerId, index); }
  syncBeat(beat, quantum = 4, nowSeconds = now()) { return this._call('syncBeat', beat, quantum, nowSeconds); }
  setExternalRate(layerId, rate) { this._call('setExternalRate', layerId, rate === undefined ? null : rate); }
  resync(nowSeconds = now()) { this._call('resync', nowSeconds); }
  getState(layerId) {
    const state = this._call('getState', layerId);
    if (!state) return null;
    const { clipId, ...rest } = state;
    const clip = clipId ? this._index().clips.get(clipId) || null : null;
    return { clipId, clip, ...rest };
  }
}
