// The engine interface the UI depends on (docs/cpp-port-plan.md, stage 0.1).
// Everything outside the engine creates engines through createEngine() and
// calls only the methods listed here, so the WebGL LiveEngine and the native
// engine client (stage 1, docs/engine-protocol.md) are interchangeable.
import { LiveEngine } from './engine.js';

// Called by the UI. Grouped by the protocol message each maps to in stage 1.
export const ENGINE_METHODS = Object.freeze([
  'render',                 // transport.frame (+ project.patch)
  'resize',                 // project.patch (width/height)
  'prepare', 'remove',      // media.prepare / media.remove
  'prepareMask', 'removeMask',
  'prewarm', 'flushPrograms', 'hasPendingPrograms', // fx.define; the native engine compiles on its own threads
  'setReadbacks', 'readback', 'readbackVersion',     // monitor.subscribe (layer:/group: views)
  'readRegion',             // dmx.output (sampling moves into the engine)
  'spectrum',               // spectrum.subscribe + status block
  'getStats',               // status block
  'getMedia', 'getAudio',   // media.ready events + status block voices
  'setExternalAudioInput',  // audio.config
  'capturePNG',             // snapshot
  'recordingStream',        // record.start / record.stop
  'dispose',
]);

// Backend-neutral test surface (docs/engine-protocol.md, "Test mode").
export const ENGINE_TEST_METHODS = Object.freeze(['readPixels', 'gpuError', 'simulateDeviceLoss', 'restoreDevice']);

// Properties the UI still reads or sets directly on the WebGL engine. Each
// goes away in stage 1: audio devices move to audio.config, capture and
// Spout/NDI into the engine, the canvas into monitor frames.
export const ENGINE_PROPERTIES = Object.freeze(['audioContext', 'captureProvider', 'videoShare', 'canvas', 'media']);

// Names of ENGINE_METHODS and ENGINE_TEST_METHODS an implementation lacks.
export function missingEngineMethods(engine) {
  return [...ENGINE_METHODS, ...ENGINE_TEST_METHODS].filter(name => typeof engine?.[name] !== 'function');
}

// Creates the engine for a canvas. `kind` is 'js' (WebGL, the only one so far)
// or 'native' once the engine process exists.
export function createEngine(canvas, options = {}, { kind = 'js' } = {}) {
  if (kind !== 'js') throw new Error(`The ${kind} engine is not available in this build.`);
  const engine = new LiveEngine(canvas, options);
  const missing = missingEngineMethods(engine);
  if (missing.length) throw new Error(`Engine is missing ${missing.join(', ')}.`);
  return engine;
}
