// The launcher (scripts/launch.ps1, "Launch PrismVJ.cmd") starting the Qt UI
// (docs/cpp-port-plan.md, 3C): with PRISM_UI=qt it runs prism-ui from the
// installed folder with the profile beside the project, hidden and headless
// for automated launches, and refuses a missing build with a clear message.
// Runs when PRISM_UI_PACKAGE names an installed prism-ui folder.
import test from 'node:test';
import assert from 'node:assert/strict';
import { spawn, execFileSync } from 'node:child_process';
import { existsSync, realpathSync } from 'node:fs';
import { mkdtemp, mkdir, copyFile, readFile, rm } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const folder = process.env.PRISM_UI_PACKAGE;
const exe = folder && path.join(folder, process.platform === 'win32' ? 'prism-ui.exe' : 'prism-ui');
const skip = process.platform !== 'win32' ? 'the launcher is a Windows script' : !(exe && existsSync(exe)) && 'PRISM_UI_PACKAGE is not an installed prism-ui folder';
const script = fileURLToPath(new URL('../scripts/launch.ps1', import.meta.url));

// A copy of the launcher in a scratch "project", so its <project>-data folder lands there too.
async function project(t, stop = () => {}) {
  // The long form of the folder: the temp folder may be given as C:\Users\RUNNER~1.
  const root = realpathSync.native(await mkdtemp(path.join(os.tmpdir(), 'prism-launcher-')));
  // Stop what was launched first: its log stays open until it exits.
  t.after(async () => { await stop(); await rm(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }); });
  await mkdir(path.join(root, 'project', 'scripts'), { recursive: true });
  await copyFile(script, path.join(root, 'project', 'scripts', 'launch.ps1'));
  return root;
}
// The launcher's own exit, not the end of its output: the prism-ui it starts
// inherits the output pipes and keeps them open.
const launch = (root, env) => new Promise(resolve => {
  const clean = { ...process.env };
  for (const key of ['PRISM_UI', 'PRISM_UI_PACKAGE', 'PRISM_TEST_DATA', 'PRISM_HEADLESS', 'NODE_TEST_CONTEXT']) delete clean[key];
  const child = spawn('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', path.join(root, 'project', 'scripts', 'launch.ps1')],
    { env: { ...clean, ...env }, windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'] });
  let output = '';
  child.stdout.on('data', chunk => { output += chunk; });
  child.stderr.on('data', chunk => { output += chunk; });
  const timer = setTimeout(() => child.kill(), 60000);
  child.on('exit', code => {
    clearTimeout(timer);
    child.stdout.destroy();
    child.stderr.destroy();
    resolve({ code: code ?? 1, stdout: output, stderr: '' });
  });
});
// prism-ui processes started from `dir`, by id (only the ones this test launched).
function processesIn(dir) {
  const out = execFileSync('powershell.exe', ['-NoProfile', '-Command', `Get-CimInstance Win32_Process -Filter "Name = 'prism-ui.exe'" | ForEach-Object { "$($_.ProcessId)|$($_.ExecutablePath)|$($_.CommandLine)" }`], { encoding: 'utf8' });
  return out.split(/\r?\n/).filter(Boolean).map(line => line.split('|')).filter(([, file]) => file && path.resolve(path.dirname(file)).toLowerCase() === path.resolve(dir).toLowerCase());
}

test('PRISM_UI=qt launches the installed prism-ui with the project profile, headless when automated', { skip, timeout: 90000 }, async t => {
  const before = new Set(processesIn(folder).map(([id]) => id));
  const started = () => processesIn(folder).filter(([id]) => !before.has(id));
  const root = await project(t, async () => {
    for (const [id] of started()) try { process.kill(Number(id)); } catch { /* gone */ }
    for (const deadline = Date.now() + 10000; Date.now() < deadline && started().length;) await new Promise(resolve => setTimeout(resolve, 200));
  });
  const profile = path.join(root, 'profile');
  const result = await launch(root, { PRISM_UI: 'qt', PRISM_UI_PACKAGE: folder, PRISM_TEST_DATA: profile, PRISM_ENGINE_ADAPTER: process.env.PRISM_ENGINE_ADAPTER || 'software' });
  assert.equal(result.code, 0, result.stdout + result.stderr);
  // Running, with the profile and --headless on its command line, writing its log there.
  let mine = [];
  for (const deadline = Date.now() + 20000; Date.now() < deadline && !mine.length;) { mine = started(); if (!mine.length) await new Promise(resolve => setTimeout(resolve, 200)); }
  assert.equal(mine.length, 1, 'one prism-ui started');
  assert.match(mine[0][2], /--profile/);
  assert.ok(mine[0][2].includes(profile), mine[0][2]);
  assert.match(mine[0][2], /--headless/);
  const log = path.join(profile, 'logs', 'prism-ui.log');
  let text = '';
  for (const deadline = Date.now() + 20000; Date.now() < deadline && !/automated launch/.test(text);) { text = existsSync(log) ? await readFile(log, 'utf8') : ''; await new Promise(resolve => setTimeout(resolve, 200)); }
  assert.match(text, /prism-ui .*\(automated launch\)/);
  // The launcher's temp and logs folders sit beside the scratch project, not in the repository.
  assert.ok(existsSync(path.join(root, 'project-data', 'temp')));
});

test('PRISM_UI=qt without an installed build fails with a clear message', { skip: process.platform !== 'win32' && 'the launcher is a Windows script', timeout: 60000 }, async t => {
  const root = await project(t);
  const result = await launch(root, { PRISM_UI: 'qt', PRISM_UI_PACKAGE: path.join(root, 'missing'), PRISM_TEST_DATA: path.join(root, 'profile') });
  assert.equal(result.code, 1);
  assert.match(result.stdout + result.stderr, /PRISM_UI=qt, but .*prism-ui\.exe is missing/);
});
