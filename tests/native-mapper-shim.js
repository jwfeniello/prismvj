// A stand-in for OutputMapper (reference/output/mapper.js) inside a test page that
// renders through the native engine's mapper (engine/src/output/mapper.cpp)
// with test.renderScreen. Served as /output/mapper.js when
// PRISM_TEST_ENGINE=native; tests/native-bridge.mjs relays the calls.
//
// Sources follow the original's upload rules: image and canvas sources are
// sent with every render (the original uploads them every frame), raw pixel
// sources ({ width, height, data, premultiplied }) only after setSource.
// `gl.readPixels` returns the engine's output, so test code reading the
// canvas works unchanged.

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
function encode(bytes) {
  let text = '';
  for (let i = 0; i < bytes.length; i += 0x8000) text += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(text);
}
const isRaw = source => ArrayBuffer.isView(source?.data) && !(typeof ImageData === 'function' && source instanceof ImageData);

// An image source's pixels, top row first, straight alpha.
function imagePixels(source) {
  const width = source.videoWidth || source.naturalWidth || source.width || 0, height = source.videoHeight || source.naturalHeight || source.height || 0;
  if (!width || !height) return null;
  if (typeof ImageData === 'function' && source instanceof ImageData) return { width, height, data: source.data };
  const canvas = document.createElement('canvas');
  canvas.width = width; canvas.height = height;
  const context = canvas.getContext('2d');
  context.drawImage(source, 0, 0);
  return { width, height, data: context.getImageData(0, 0, width, height).data };
}

export class OutputMapper {
  constructor(canvas, { onError = () => {} } = {}) {
    this.canvas = canvas;
    this.onError = onError;
    this.local = new Map();   // id -> { source, raw, dirty }
    this.sources = new Map(); // the shapes tests read: { ring, texture }
    this.stats = { slices: 0, uploads: 0, allocations: 0, copies: 0 };
    this.ringTextures = 0;
    this.reported = new Set();
    this.removed = [];
    this.pixels = null;
    this.width = canvas.width; this.height = canvas.height;
    this.lost = false;
    this.disposed = false;
    const mapper = this;
    // The WebGL calls tests make after render(): reading the output back.
    this.gl = {
      RGBA: 0x1908, UNSIGNED_BYTE: 0x1401,
      readPixels(x, y, width, height, format, type, out) {
        if (!mapper.pixels) return;
        for (let row = 0; row < height; row++) out.set(mapper.pixels.subarray(((y + row) * mapper.width + x) * 4, ((y + row) * mapper.width + x + width) * 4), row * width * 4);
      },
      isContextLost: () => false,
      getExtension: () => null,
    };
  }

  setSource(id, source) {
    if (!source) { this.removeSource(id); return; }
    this.local.set(id, { source, raw: isRaw(source), dirty: true });
    if (!this.sources.has(id)) this.sources.set(id, { ring: null, texture: { id } });
  }
  removeSource(id) { this.local.delete(id); this.sources.delete(id); this.removed.push(id); }
  invalidate() {}
  resize(width, height) { this.canvas.width = Math.max(1, Math.round(width)); this.canvas.height = Math.max(1, Math.round(height)); }

  render(screen, options = {}) {
    if (this.disposed) return { drawn: 0 };
    // Like _source(): only sources the screen's slices use are uploaded.
    const used = new Set((screen?.slices || []).map(slice => slice?.input?.source));
    const sources = {};
    for (const [id, entry] of this.local) {
      if (!used.has(id)) continue;
      if (entry.raw) {
        if (!entry.dirty) continue;
        const { width, height, data, premultiplied } = entry.source;
        const valid = Number.isInteger(width) && Number.isInteger(height) && (data instanceof Uint8Array || data instanceof Uint8ClampedArray) && data.length >= width * height * 4;
        sources[id] = { width, height, pixels: valid ? encode(new Uint8Array(data.buffer, data.byteOffset, width * height * 4)) : '', bottomUp: true, premultiplied: premultiplied !== false };
      } else {
        const image = imagePixels(entry.source);
        if (!image) continue;
        sources[id] = { width: image.width, height: image.height, pixels: encode(new Uint8Array(image.data.buffer, image.data.byteOffset, image.data.length)), bottomUp: false, premultiplied: false };
      }
      entry.dirty = false;
      this.stats.uploads++;
    }
    const reply = call('request', { type: 'test.renderScreen', body: { screen, options, sources, remove: this.removed.splice(0) } });
    this.pixels = decode(reply.pixels);
    this.width = reply.width; this.height = reply.height;
    this.stats.slices = reply.stats.slices;
    this.stats.allocations = reply.stats.allocations;
    this.stats.copies = reply.stats.copies;
    this.ringTextures = reply.ringTextures;
    for (const [id, entry] of this.sources) entry.ring = reply.rings[id] || null;
    for (const error of reply.errors) if (!this.reported.has(error)) { this.reported.add(error); this.onError(error); }
    return { drawn: reply.drawn };
  }

  readPixel(x, y) {
    const at = ((this.height - 1 - y) * this.width + x) * 4;
    return this.pixels ? [...this.pixels.subarray(at, at + 4)] : [0, 0, 0, 0];
  }
  dispose() { this.disposed = true; }
}

export function drawTestCard() { throw new Error('The test card needs native text drawing (not ported yet).'); }
