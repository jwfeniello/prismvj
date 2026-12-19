// The installed Qt UI (docs/cpp-port-plan.md, milestone 3C): `cmake --install`
// of ui/ gives a folder that runs on its own (Qt's DLLs, the engine and the
// catalog beside prism-ui), follows the startup rules of startup.test.mjs
// (automated launches stay hidden, failures never wait on a dialog, logs go
// under the profile) and shows live engine frames.
//
//   PRISM_UI_PACKAGE=<install folder> node --test tests/qt-package.test.mjs
import test from 'node:test';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { existsSync } from 'node:fs';
import { mkdtemp, readFile, rm } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';

const folder = process.env.PRISM_UI_PACKAGE;
const exe = folder && path.join(folder, process.platform === 'win32' ? 'prism-ui.exe' : 'prism-ui');
const skip = !(exe && existsSync(exe)) && 'PRISM_UI_PACKAGE is not an installed prism-ui folder';

// The system PATH without any Qt folder, so only the deployed DLLs can load.
function cleanEnv(extra) {
  const env = { ...process.env, ...extra };
  for (const key of Object.keys(env)) if (/^(qt_|qml|prism_engine_path|prism_catalog)/i.test(key)) delete env[key];
  const pathKey = Object.keys(env).find(key => key.toLowerCase() === 'path');
  env[pathKey] = env[pathKey].split(path.delimiter).filter(entry => !/qt/i.test(entry)).join(path.delimiter);
  return env;
}

function run(args, env, ms = 60000) {
  return new Promise((resolve, reject) => {
    const child = spawn(exe, args, { env, windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'] });
    let stdout = '', stderr = '';
    child.stdout.on('data', chunk => { stdout += chunk; });
    child.stderr.on('data', chunk => { stderr = (stderr + chunk).slice(-20000); });
    const timer = setTimeout(() => { child.kill(); reject(new Error(`prism-ui did not exit within ${ms} ms (a dialog?): ${stderr}`)); }, ms);
    child.on('exit', code => { clearTimeout(timer); resolve({ code, stdout, stderr }); });
  });
}

test('the installed Qt UI starts on its own, shows live engine frames and logs under the profile', { skip, timeout: 120000 }, async t => {
  const data = await mkdtemp(path.join(os.tmpdir(), 'prism-ui-'));
  t.after(() => rm(data, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 }));
  for (const name of ['prism-engine', 'catalog/fx-catalog.json']) assert.ok(existsSync(path.join(folder, name + (name === 'prism-engine' && process.platform === 'win32' ? '.exe' : ''))), name);
  // The ISF Library reaches editor.isf.video over HTTPS: Qt's Schannel TLS backend.
  if (process.platform === 'win32') assert.ok(existsSync(path.join(folder, 'plugins/tls/qschannelbackend.dll')), 'TLS plugin');
  const adapter = process.env.PRISM_ENGINE_ADAPTER || 'software';
  const { code, stdout, stderr } = await run(['--smoke-test', '--adapter', adapter], cleanEnv({ PRISM_TEST_DATA: data }));
  assert.equal(code, 0, stderr);
  const result = JSON.parse(stdout.trim().split(/\r?\n/).pop());
  assert.equal(result.ok, true);
  assert.ok(result.frames >= 3, `frames ${result.frames}`);
  assert.deepEqual([result.width, result.height], [1280, 720]);
  assert.equal(path.resolve(path.dirname(result.enginePath)).toLowerCase(), path.resolve(folder).toLowerCase(), "the engine beside prism-ui");
  assert.equal(result.backend, 'd3d11');
  // The log is under PRISM_TEST_DATA, with the automated launch noted.
  assert.equal(path.resolve(result.log).toLowerCase(), path.join(data, 'logs', 'prism-ui.log').toLowerCase());
  const log = await readFile(result.log, 'utf8');
  assert.match(log, /\(automated launch\)/);
  assert.match(log, /smoke-test: \{"adapter"/);
});

test('an installed UI that cannot start exits with a logged error instead of a dialog', { skip, timeout: 60000 }, async t => {
  const data = await mkdtemp(path.join(os.tmpdir(), 'prism-ui-'));
  t.after(() => rm(data, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 }));
  const { code } = await run(['--catalog', path.join(data, 'missing.json')], cleanEnv({ PRISM_TEST_DATA: data }), 20000);
  assert.equal(code, 1);
  assert.match(await readFile(path.join(data, 'logs', 'prism-ui.log'), 'utf8'), /critical Cannot find the effect catalog/);
});
