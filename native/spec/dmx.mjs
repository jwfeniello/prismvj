// reference/dmx.js on the C++ port (engine/src/output/dmx.cpp).
import { call, callWith } from './binding.mjs';

const constants = call('dmxConstants');
const freeze = value => Object.freeze(Array.isArray(value) ? value.map(item => Array.isArray(item) ? Object.freeze(item) : item) : value);
export const DMX_LIMITS = Object.freeze(constants.DMX_LIMITS);
export const DMX_PROTOCOLS = freeze(constants.DMX_PROTOCOLS);
export const DMX_ORDERS = freeze(constants.DMX_ORDERS);
export const DMX_WHITE_MODES = freeze(constants.DMX_WHITE_MODES);
export const DMX_CHANNEL_LAYOUTS = freeze(constants.DMX_CHANNEL_LAYOUTS);
export const DMX_UNIVERSE_RANGE = Object.freeze({ artnet: Object.freeze(constants.DMX_UNIVERSE_RANGE.artnet), sacn: Object.freeze(constants.DMX_UNIVERSE_RANGE.sacn) });
export const DMX_DEFAULT_PORT = Object.freeze(constants.DMX_DEFAULT_PORT);

export const normalizeDmxConfig = input => call('normalizeDmxConfig', input);
export const fixtureFootprint = fixture => call('fixtureFootprint', fixture);
export const dmxUniverseRoutes = config => new Map(call('dmxUniverseRoutes', config));
export const findChannelOverlaps = config => call('findChannelOverlaps', config);
export const fixtureSampleRect = (config, size = {}) => call('fixtureSampleRect', config, size);

const bytes = value => value instanceof Uint8Array || value instanceof Uint8ClampedArray;

// The sampler lives in C++; this keeps the original's contract of returning
// the same Map and Uint8Array(512) objects every frame, and its stats object.
// The plan is rebuilt when the config object changes (identity, as before).
export function createDmxSampler() {
  const id = call('dmxSamplerCreate');
  const stats = { builds: 0, plans: 0, frames: 0 }, outputs = new Map();
  let planConfig;
  function sample(pixels, width, height, config, { flipY = true, region } = {}) {
    const reply = callWith(bytes(pixels) ? pixels : new Uint8Array(0), 'dmxSamplerSample', id, width, height, config, config !== planConfig, { flipY, region });
    planConfig = config;
    const present = new Set();
    for (const [universe, channels] of reply.universes) {
      let buffer = outputs.get(universe);
      if (!buffer) { buffer = new Uint8Array(512); outputs.set(universe, buffer); }
      buffer.set(channels);
      present.add(universe);
    }
    for (const universe of [...outputs.keys()]) if (!present.has(universe)) outputs.delete(universe);
    Object.assign(stats, reply.stats);
    return outputs;
  }
  return { sample, stats, clear() { call('dmxSamplerClear', id); outputs.clear(); planConfig = undefined; } };
}

const defaultSampler = createDmxSampler();
export const sampleFixtures = (pixels, width, height, config, options = {}) => defaultSampler.sample(pixels, width, height, config, options);

export const dmxInputToValue = (data, channel, options = {}) => bytes(data) ? callWith(data, 'dmxInputToValue', channel, options) : null;
export const dmxValueToIndex = (byte, count) => call('dmxValueToIndex', byte, count);
export const artnetPortAddress = (net, subnet, universe) => call('artnetPortAddress', net, subnet, universe);
export const splitArtnetPortAddress = address => call('splitArtnetPortAddress', address);
