// A stand-in for LiveEngine (reference/engine.js) inside a test page that forwards
// every call to the native engine (docs/cpp-port-plan.md, section 5). The page
// is served by a test whose server mounts tests/native-bridge.mjs at /native/.
// Calls are synchronous XHRs, so test code that renders and then reads pixels
// on the next line works unchanged.
//
// render(project, frames, now) sends the project (with each layer's clips
// filled in from the frames, since test projects keep clips only in frames)
// and the frames as transport voices. Images loaded from data: URLs are
// written to files by the bridge, because the engine reads media from paths.

// A blob: URL's bytes as a data: URL (synchronous, like the bridge calls).
function blobDataUrl(url) {
  const request = new XMLHttpRequest();
  request.open('GET', url, false);
  request.overrideMimeType('text/plain; charset=x-user-defined');
  request.send();
  let binary = '';
  for (let i = 0; i < request.responseText.length; i++) binary += String.fromCharCode(request.responseText.charCodeAt(i) & 255);
  const type = /\.gif$/i.test(url) || binary.startsWith('GIF8') ? 'image/gif' : binary.startsWith('\x89PNG') ? 'image/png' : 'image/jpeg';
  return `data:${type};base64,${btoa(binary)}`;
}

function call(path, body) {
  const request = new XMLHttpRequest();
  request.open('POST', `/native/${path}`, false);
  request.setRequestHeader('Content-Type', 'application/json');
  request.send(JSON.stringify(body));
  const reply = JSON.parse(request.responseText);
  if (reply.error) throw new Error(reply.error);
  return reply.result;
}
const decode = base64 => Uint8Array.from(atob(base64), c => c.charCodeAt(0));

export class LiveEngine {
  constructor(canvas, { onError = () => {} } = {}) {
    this.canvas = canvas;
    this.onError = onError;
    this.paths = new Map();   // media url -> file path from the bridge
    this.info = new Map();    // clip id -> { nativeWidth, nativeHeight, hasAlpha }
    this.unknown = new Set(); // URLs the bridge could not map to a file
    this.animations = new Map(); // media id -> GIF view (stable, like LiveEngine's objects)
    this.reported = new Set();
    this.lastProject = '';
    this.lost = false;
    // Direct3D 11 samples every BC format; tests that delete entries to force a
    // WebGL fallback change nothing here.
    this.gpuFormats = { dxt1: true, dxt5: true, ycocg: true, bc4: true, bc5: true, bc7: true, bc6u: true, bc6s: true };
    this.stats = { frames: 0, renderer: call('hello', {}).adapter, contextLost: false, mediaCount: 0 };
  }

  _withPaths(value) {
    if (Array.isArray(value)) return value.map(item => this._withPaths(item));
    if (!value || typeof value !== 'object') return value;
    const out = {};
    for (const [key, item] of Object.entries(value)) out[key] = this._withPaths(item);
    // The engine reads files: a bridged URL replaces whatever path the test made
    // up, also for media that was never prepared.
    if (typeof out.url === 'string' && !this.paths.has(out.url) && !this.unknown.has(out.url)) this._path(out);
    if (typeof out.url === 'string' && this.paths.has(out.url)) out.path = this.paths.get(out.url);
    return out;
  }

  _path(item) {
    const url = item?.url;
    if (typeof url === 'string' && !this.paths.has(url) && !this.unknown.has(url)) {
      // data: URLs become files; other URLs map to files if the test server
      // knows them. A blob: URL is read here and sent as a data: URL.
      const path = call('media', { url: url.startsWith('blob:') ? blobDataUrl(url) : url }).path;
      if (path) this.paths.set(url, path); else this.unknown.add(url);
    }
    return this.paths.get(url) || item?.path;
  }
  async prepare(clip, mediaId = clip.id) {
    const path = this._path(clip);
    if (!path) return null;
    const info = call('request', { type: 'media.prepare', body: { clip: { id: clip.id, key: mediaId, kind: clip.kind, path, name: clip.name, url: clip.url } } });
    this.info.set(clip.id, info);
    // LiveEngine records the decoded size, and an animation's length, on the clip.
    clip.nativeWidth = info.nativeWidth;
    clip.nativeHeight = info.nativeHeight;
    if (clip.kind === 'image' && info.duration > 0) { clip.videoDuration = info.duration; clip.duration = info.duration; }
    return info;
  }
  async prepareMask(owner) {
    const path = owner?.mask && this._path(owner.mask);
    return path ? call('request', { type: 'mask.prepare', body: { mask: { id: owner.mask.id, path } } }) : null;
  }
  remove(clipId) {
    call('request', { type: 'media.remove', body: { clipId } });
    this.info.delete(clipId);
    // Forget views whose decoder went; a later prepare makes a new one.
    const gifs = call('request', { type: 'test.state', body: {} }).gifs || {};
    for (const id of [...this.animations.keys()]) if (!gifs[id]) this.animations.delete(id);
  }
  removeMask(maskId) { call('request', { type: 'mask.remove', body: { maskId } }); }
  getMediaInfo(clip) {
    const info = this.info.get(clip.id);
    return info ? { nativeWidth: info.nativeWidth, nativeHeight: info.nativeHeight, hasAlpha: info.hasAlpha } : { nativeWidth: clip.nativeWidth || 0, nativeHeight: clip.nativeHeight || 0, hasAlpha: false };
  }

  render(project, frames = [], now = performance.now() / 1000, { beat } = {}) {
    this.stats.frames++;
    this.width = project.width;
    this.height = project.height;
    // LiveEngine resizes its canvas to the project.
    this.resize(project.width, project.height);
    const deck = 'native-shim';
    const layers = project.layers.map(layer => {
      const clips = [];
      for (const frame of frames) if (frame.layer?.id === layer.id && frame.clip && !clips.some(clip => clip.id === frame.clip.id)) clips.push(frame.clip);
      return { ...layer, clips: { [deck]: clips } };
    });
    const sent = this._withPaths({ ...project, layers, groups: project.groups || [], decks: [{ id: deck, name: deck }] });
    const text = JSON.stringify(sent);
    if (text !== this.lastProject) {
      call('request', { type: 'project.load', body: { project: sent } });
      this.lastProject = text;
    }
    // LiveEngine records detected alpha on image clips while it renders.
    for (const frame of frames) if (frame.clip?.kind === 'image' && this.info.has(frame.clip.id)) frame.clip.hasAlpha = this.info.get(frame.clip.id).hasAlpha;
    const voices = frames.filter(frame => frame.layer && frame.clip).map(frame => ({
      layerId: frame.layer.id, clipId: frame.clip.id, voiceId: frame.voiceId || frame.clip.id, time: frame.time, position: frame.position, weight: frame.weight,
      rate: frame.rate, direction: frame.direction, playing: frame.playing, transitionProgress: frame.transitionProgress, transitionIncoming: frame.transitionIncoming, transitionMode: frame.transitionMode,
    }));
    const reply = call('request', { type: 'test.render', body: { now, voices, beat } });
    this.stats.contextLost = reply.contextLost;
    for (const key of reply.errors) {
      if (this.reported.has(key)) continue;
      this.reported.add(key);
      this.onError(key);
    }
  }

  readPixels(x, y, width, height, { transparent = false } = {}) {
    return decode(call('request', { type: 'test.readPixels', body: { x, y, width, height, transparent } }).pixels);
  }
  gpuError() { return call('request', { type: 'test.gpuError', body: {} }).error; }
  async simulateDeviceLoss() { call('request', { type: 'test.deviceLoss', body: {} }); }
  async restoreDevice() { call('request', { type: 'test.deviceRestore', body: {} }); this.lastProject = ''; }
  getStats() { return { ...this.stats, mediaCount: call('request', { type: 'test.state', body: {} }).media ?? 0 }; }

  // The native compositor's state in the shapes tests read on LiveEngine.
  get feedback() { const ids = call('request', { type: 'test.state', body: {} }).feedback; return { has: id => ids.includes(id), get size() { return ids.length; } }; }
  get canvasSources() { const sources = call('request', { type: 'test.state', body: {} }).canvasSources || {}; return { size: Object.keys(sources).length, has: id => id in sources, get: id => sources[id] }; }
  get generatorClocks() { const clocks = call('request', { type: 'test.state', body: {} }).generatorClocks; return { get: id => clocks[id], has: id => id in clocks }; }

  // LiveEngine.media / getMedia() for movies, from the native player state.
  get media() {
    const state = call('request', { type: 'test.state', body: {} });
    const entry = id => {
      const video = state.videos?.[id], gif = state.gifs?.[id], info = this.info.get(id);
      if (gif) return { kind: 'image', failed: false, hasAlpha: !!this.info.get(gif.clipId)?.hasAlpha, animation: this._animation(id, gif) };
      if (!video) return info ? { kind: 'image', hasAlpha: info.hasAlpha, failed: false } : undefined;
      return { kind: 'gpu', failed: video.failed, hasAlpha: !!video.hasAlpha, wantIndex: video.wantIndex,
        element: { videoWidth: video.width || 0, videoHeight: video.height || 0, duration: video.duration || 0, currentTime: video.currentTime, paused: video.paused },
        player: { presented: video.presented >= 0 ? { index: video.presented } : null, wanted: new Set(video.wanted || []), decoded: video.decoded || [] } };
    };
    const ids = [...Object.keys(state.videos || {}), ...Object.keys(state.gifs || {})];
    return { get: entry, has: id => !!entry(id), keys: () => ids[Symbol.iterator](), values: () => ids.map(entry)[Symbol.iterator](), size: ids.length };
  }

  // A GifPlayback-shaped view of a native GIF decoder. Decoding is synchronous
  // in the engine, so nothing is ever pending; closed and the cached frames
  // read the engine's state when asked.
  _animation(id, gif) {
    if (this.animations.has(id)) return this.animations.get(id);
    const live = () => call('request', { type: 'test.state', body: {} }).gifs?.[id];
    const frame = index => ({ get codedWidth() { return live()?.frames.includes(index) ? gif.width : 0; } });
    const view = {
      pending: null, duration: gif.duration,
      get currentIndex() { return live()?.currentIndex ?? -1; },
      get closed() { return !live(); },
      get frames() { const now = live(); return new Map((now?.frames || []).map(index => [index, frame(index)])); },
    };
    this.animations.set(id, view);
    return view;
  }
  getMedia(id) { return this.media.get(id)?.element || null; }

  // Canvas coordinates (origin top left), rows bottom-up, like LiveEngine.readRegion.
  readRegion(x, y, width, height) {
    x = Math.max(0, Math.floor(x)); y = Math.max(0, Math.floor(y));
    width = Math.min(this.width - x, Math.ceil(width)); height = Math.min(this.height - y, Math.ceil(height));
    if (width <= 0 || height <= 0) return null;
    return this.readPixels(x, this.height - y - height, width, height);
  }
  // No native audio until milestone 1E: a silent 64-band spectrum.
  spectrum() { return new Float32Array(64); }
  get audioContext() { return null; }
  flushPrograms() { return false; }
  hasPendingPrograms() { return false; }
  prewarm() {}
  resize(width, height) { if (this.canvas && width && height) { if (this.canvas.width !== width) this.canvas.width = width; if (this.canvas.height !== height) this.canvas.height = height; } }
  dispose() {}
}
