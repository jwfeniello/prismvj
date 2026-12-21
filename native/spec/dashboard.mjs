// reference/dashboard.js on the C++ port (normalizeDashboard in model.cpp, the dial
// operations in animation.cpp). Dial edits change the target in place.
import { call } from './binding.mjs';
import { mergeProject } from './merge.mjs';
import './model.mjs';

export const DASHBOARD_SIZE = 8;
export const DASHBOARD_PARAMETERS = Object.freeze({
  clip: [['opacity', 'Opacity', 0, 1], ['volume', 'Volume', 0, 4], ['speed', 'Speed', 0, 4], ['scale', 'Scale', 0, 10], ['rotation', 'Rotate Z', -180, 180], ['pan', 'Pan', -1, 1], ['x', 'Position X', -1, 1], ['y', 'Position Y', -1, 1]],
  layer: [['opacity', 'Video', 0, 1], ['volume', 'Audio', 0, 1], ['transition', 'Transition', 0, 10], ['scale', 'Scale', 0, 10], ['rotation', 'Rotate Z', -180, 180], ['pan', 'Pan', -1, 1], ['x', 'Position X', -1, 1], ['y', 'Position Y', -1, 1]],
  group: [['opacity', 'Video', 0, 1], ['volume', 'Audio', 0, 1], ['speed', 'Speed', 0, 4], ['scale', 'Scale', 0, 10], ['rotation', 'Rotate Z', -180, 180], ['pan', 'Pan', -1, 1], ['x', 'Position X', -1, 1], ['y', 'Position Y', -1, 1]],
  composition: [['masterOpacity', 'Video', 0, 1], ['masterVolume', 'Audio', 0, 4], ['crossfader', 'Crossfader', 0, 1], ['speed', 'Speed', 0, 4], ['scale', 'Scale', 0, 10], ['rotation', 'Rotate Z', -180, 180], ['pan', 'Pan', -1, 1], ['bpm', 'BPM', 20, 300]],
});
export const dashboardParameter = (scope, key) => DASHBOARD_PARAMETERS[scope]?.find(item => item[0] === key);
export const normalizeDashboard = (value, scope) => call('normalizeDashboard', value, scope);
function run(method, target, ...args) {
  const reply = call('dashboardCall', method, target, ...args);
  mergeProject(target, reply.target);
  return reply.result;
}
export const assignDashboard = (target, scope, index, key) => run('assign', target, scope, index, key);
export const moveDashboard = (target, scope, index, value) => run('move', target, scope, index, value);
export function syncDashboard(target, scope, key) { run('sync', target, scope, key); }
