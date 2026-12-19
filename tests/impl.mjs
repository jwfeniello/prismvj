// PRISM_IMPL=native runs a logic test against the C++ port through the spec
// binding (native/spec); the default is the JavaScript module.
export const NATIVE_IMPL = process.env.PRISM_IMPL === 'native';
const PORTS = { 'output/geometry.js': 'geometry.mjs', 'output/output-model.js': 'output-model.mjs', 'dmx.js': 'dmx.mjs', 'smpte.js': 'smpte.mjs', 'track-triggers.js': 'track-triggers.mjs', 'model.js': 'model.mjs', 'composition.js': 'composition.mjs', 'animation.js': 'animation.mjs', 'controls.js': 'controls.mjs', 'controllers/apc.js': 'apc.mjs', 'controllers/manager.js': 'controller-manager.mjs', 'automation.js': 'automation.mjs', 'dashboard.js': 'dashboard.mjs', 'persistent-clips.js': 'persistent-clips.mjs', '../public/ltc-worklet.js': 'ltc-worklet.mjs', 'fx/isf.js': 'isf.mjs' };

export async function load(name) {
  if (!NATIVE_IMPL) return import(new URL(`../src/${name}`, import.meta.url));
  if (!PORTS[name]) throw new Error(`${name} has no C++ port in the spec binding yet.`);
  return import(new URL(`../native/spec/${PORTS[name]}`, import.meta.url));
}
