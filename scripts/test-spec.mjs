// Runs the logic suites against the C++ ports through the spec binding
// (native/spec, PRISM_IMPL=native), plus the direct parity comparison.
// Build the binding first: node scripts/build-native.mjs spec (or node-gyp in
// native/spec for Node's own headers).
import { spawnSync } from 'node:child_process';

const SUITES = ['tests/output-geometry.test.mjs', 'tests/output-model.test.mjs', 'tests/dmx.test.mjs', 'tests/smpte.test.mjs', 'tests/track-triggers.test.mjs', 'tests/model.test.mjs', 'tests/composition.test.mjs', 'tests/groups-shortcuts.test.mjs', 'tests/persistent-clips.test.mjs', 'tests/animation.test.mjs', 'tests/dashboard.test.mjs', 'tests/controls.test.mjs', 'tests/controllers.test.mjs', 'tests/isf.test.mjs', 'tests/spec-parity.test.mjs', 'tests/prolink-parity.test.mjs'];
const result = spawnSync(process.execPath, ['--test', ...SUITES], { stdio: 'inherit', env: { ...process.env, PRISM_IMPL: 'native' } });
process.exit(result.status ?? 1);
