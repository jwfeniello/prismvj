// reference/smpte.js on the C++ port (engine/src/logic/smpte.cpp). TimecodeInput
// keeps the Web Audio plumbing here; its clock (locking, interpolation,
// jumps, unlock) runs in C++.
import { call } from './binding.mjs';

export const SMPTE_FRAME_RATES = Object.freeze([23.976, 24, 25, 29.97, 30]);
export const frameRate = (fps, dropFrame = false) => call('frameRate', fps, dropFrame);
export const timecodeToFrames = timecode => call('timecodeToFrames', timecode);
export const framesToTimecode = (count, fps = 25, dropFrame = false) => call('framesToTimecode', count, fps, dropFrame);
export const timecodeToSeconds = timecode => call('timecodeToSeconds', timecode);
export const secondsToTimecode = (seconds, fps = 25, dropFrame = false) => call('secondsToTimecode', seconds, fps, dropFrame);
export const parseTimecode = (text, fps = 25, dropFrame = false) => call('parseTimecode', text === undefined ? null : text, fps, dropFrame);
export const formatTimecode = (value, fps = 25, dropFrame = false) => call('formatTimecode', value === undefined ? null : value, fps, dropFrame);
export const ltcBits = (timecode, { userBits = 0 } = {}) => Uint8Array.from(call('ltcBits', timecode, { userBits }));
export const generateLTC = (options = {}) => call('generateLTC', options);
// One frame of LTC audio; concatenating consecutive frames yields a valid stream.
export function encodeLTC(timecode, fps = 25, sampleRate = 48000, { amplitude = 0.5, userBits = 0, dropFrame } = {}) {
  const drop = dropFrame ?? (typeof timecode === 'object' ? timecode?.dropFrame : false);
  return generateLTC({ start: timecode, frames: 1, fps, dropFrame: !!drop, sampleRate, amplitude, userBits });
}
export const clipTimeFromTimecode = (options = {}) => call('clipTimeFromTimecode', options);

const EVENTS = ['lock', 'unlock', 'timecode'];
const modules = new WeakMap();
function loadWorklet(context, url) {
  let urls = modules.get(context);
  if (!urls) modules.set(context, urls = new Map());
  if (!urls.has(url)) urls.set(url, context.audioWorklet.addModule(url).catch(error => { urls.delete(url); throw error; }));
  return urls.get(url);
}
const defaultWorkletURL = () => typeof location === 'undefined' ? 'ltc-worklet.js' : new URL('ltc-worklet.js', location.href).href;
const finite = (value, fallback = 0) => Number.isFinite(Number(value)) ? Number(value) : fallback;
const int = (value, lo, hi) => Math.min(hi, Math.max(lo, Math.trunc(finite(value))));

export class TimecodeInput {
  constructor(audioContext, { workletURL = defaultWorkletURL(), fps = 'auto', delayFrames = 0, offset = 0, lockFrames = 2, jumpThreshold = 0.25, timeout = 0.25 } = {}) {
    if (!audioContext || typeof audioContext.createGain !== 'function') throw new TypeError('TimecodeInput needs an AudioContext');
    this.context = audioContext;
    this.workletURL = String(workletURL);
    this.fps = fps;
    this.delayFrames = delayFrames;
    this.offset = offset;
    this.lockFrames = Math.max(1, int(lockFrames, 1, 25));
    this.jumpThreshold = Math.max(0.05, finite(jumpThreshold, 0.25));
    this.timeout = Math.max(0.05, finite(timeout, 0.25));
    this.listeners = new Map(EVENTS.map(name => [name, new Set()]));
    this.offline = typeof OfflineAudioContext !== 'undefined' && audioContext instanceof OfflineAudioContext;
    this._nodes = null;
    this._clockId = call('timecodeClockCreate');
  }

  _settings() {
    return { fps: this.fps, delayFrames: this.delayFrames, offset: this.offset, lockFrames: this.lockFrames, jumpThreshold: this.jumpThreshold, timeout: this.timeout, offline: this.offline };
  }

  on(event, callback) {
    const set = this.listeners.get(event);
    if (!set || typeof callback !== 'function') return () => {};
    set.add(callback);
    return () => set.delete(callback);
  }

  _emit(events) {
    for (const [event, detail] of events) for (const callback of this.listeners.get(event) || []) {
      try { callback(detail); } catch (error) { console.error(error); }
    }
  }

  _now() {
    const ct = this.context.currentTime;
    if (this.offline || typeof performance === 'undefined') return ct;
    const wall = performance.now() / 1000;
    if (ct !== this._ct) { this._ct = ct; this._wall = wall; return ct; }
    return ct + Math.min(0.03, Math.max(0, wall - this._wall));
  }

  _message(data) {
    if (!data || typeof data !== 'object') return;
    this._emit(call('timecodeClockCall', this._clockId, 'message', this._settings(), this._now(), data, this.context.sampleRate).events);
  }

  async start(source, { channel = 0 } = {}) {
    this.stop();
    const context = this.context;
    let input = source, owned = null;
    if (source && typeof source.getAudioTracks === 'function') {
      if (!source.getAudioTracks().length) throw new Error('MediaStream has no audio track');
      input = owned = context.createMediaStreamSource(source);
    }
    if (!input || typeof input.connect !== 'function') throw new TypeError('TimecodeInput.start needs an AudioNode or MediaStream');
    if (input.context && input.context !== context) throw new Error('Source belongs to a different AudioContext');
    await loadWorklet(context, this.workletURL);
    const ch = int(channel, 0, 31);
    const node = new AudioWorkletNode(context, 'prism-ltc', { numberOfInputs: 1, numberOfOutputs: 1, outputChannelCount: [1], channelCount: 1, channelCountMode: 'explicit', channelInterpretation: 'discrete' });
    const splitter = context.createChannelSplitter(ch + 1);
    const mute = context.createGain();
    mute.gain.value = 0;
    input.connect(splitter);
    splitter.connect(node, ch, 0);
    node.connect(mute).connect(context.destination);
    node.port.onmessage = event => this._message(event.data);
    this._nodes = { input, owned, splitter, node, mute };
    return this;
  }

  stop() {
    const nodes = this._nodes;
    this._nodes = null;
    if (nodes) {
      nodes.node.port.onmessage = null;
      try { nodes.node.port.postMessage({ type: 'stop' }); } catch {}
      for (const [from, to] of [[nodes.input, nodes.splitter], [nodes.splitter, null], [nodes.node, null], [nodes.mute, null]]) {
        try { to ? from.disconnect(to) : from.disconnect(); } catch {}
      }
    }
    this._emit(call('timecodeClockCall', this._clockId, 'stop', this._settings(), this._now()).events);
  }

  get running() { return !!this._nodes; }

  get state() {
    const reply = call('timecodeClockCall', this._clockId, 'state', this._settings(), this._now());
    this._emit(reply.events);
    return reply.state;
  }
}
