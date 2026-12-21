// Builds the two Node-API addons the tests load and installs them in
// tests/native: `engine-client` (the engine's shared clock and status block,
// native/engine-client) and `spec` (the C++ ports of the logic modules,
// native/spec). Both use only Node-API, so they build against this Node's
// headers. Needs Python plus Visual Studio C++ build tools on Windows, or make
// and g++ on Linux. A loaded copy cannot be overwritten on Windows, so a
// locked file is moved aside first.
import { execFileSync } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, renameSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const MODULES = { 'engine-client': 'prism_engine_client', spec: 'prism_spec' };
const names = process.argv.slice(2).length ? process.argv.slice(2) : Object.keys(MODULES);
const unknown = names.filter(name => !MODULES[name]);
if (unknown.length) throw new Error(`Unknown native module: ${unknown.join(', ')} (expected ${Object.keys(MODULES).join(', ')})`);

const root = path.resolve(fileURLToPath(new URL('..', import.meta.url)));
const npx = process.platform === 'win32' ? 'npx.cmd' : 'npx';
const installDir = path.join(root, 'tests', 'native');
mkdirSync(installDir, { recursive: true });
for (const name of names) {
  const target = MODULES[name];
  execFileSync(npx, ['--yes', 'node-gyp@11', 'rebuild'], { cwd: path.join(root, 'native', name), stdio: 'inherit', shell: process.platform === 'win32' });
  const installed = path.join(installDir, `${target}.node`);
  if (existsSync(installed)) {
    try { renameSync(installed, path.join(installDir, `stale-${Date.now()}.node`)); } catch { /* not locked */ }
  }
  copyFileSync(path.join(root, 'native', name, 'build', 'Release', `${target}.node`), installed);
  console.log(`Installed ${installed}.`);
}
