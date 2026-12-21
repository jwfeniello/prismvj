// The Windows release zip (docs/cpp-port-plan.md, milestone 3C): takes a
// folder from `cmake --install` of ui/ (prism-ui, Qt's DLLs, prism-engine,
// the catalog), adds ffmpeg and ffprobe in tools/ (the converter and the
// image-sequence import run them) and the licenses of everything in it, and
// writes PrismVJ-<version>-win-x64.zip.
//
//   node scripts/package-qt.mjs <install folder> [--out <folder>] [--diligent <DiligentCore source>] [--ffmpeg <FFmpeg folder>] [--tools <folder with ffmpeg and ffprobe>]
//
// The DiligentCore source defaults to PRISM_DILIGENT_DIR, then the engine
// build's _deps/diligentcore-src next to PRISM_ENGINE_PATH. The tools default
// to the folder of PRISM_FFMPEG_PATH. On CI a missing license or missing
// tools are an error.
import { copyFileSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync } from 'node:fs';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const args = process.argv.slice(2);
const option = name => { const at = args.indexOf(name); return at >= 0 ? args.splice(at, 2)[1] : undefined; };
const out = path.resolve(option('--out') || path.join(root, 'release'));
const diligentArg = option('--diligent');
const ffmpegArg = option('--ffmpeg');
const toolsArg = option('--tools');
const folder = args[0] && path.resolve(args[0]);
const strict = Boolean(process.env.CI) && !['0', 'false'].includes(String(process.env.CI).toLowerCase());
const missing = message => { if (strict) throw new Error(message); console.warn(`warning: ${message}`); };

if (!folder || !existsSync(path.join(folder, 'prism-ui.exe'))) throw new Error('Pass the folder `cmake --install` of ui/ wrote (it has prism-ui.exe).');
for (const required of ['prism-engine.exe', 'catalog/fx-catalog.json', 'Qt6Core.dll', 'Qt6Widgets.dll', 'plugins/platforms/qwindows.dll'])
  if (!existsSync(path.join(folder, required))) throw new Error(`The install folder has no ${required}.`);

const version = JSON.parse(readFileSync(path.join(root, 'package.json'), 'utf8')).version;
const licenses = path.join(folder, 'licenses');
rmSync(licenses, { recursive: true, force: true });
mkdirSync(licenses, { recursive: true });
const copy = (from, to) => { if (existsSync(from)) copyFileSync(from, path.join(licenses, to)); else missing(`Missing ${from}; ${to} is not in the zip.`); };

copy(path.join(root, 'LICENSE'), 'PrismVJ-LICENSE.txt');
copyFileSync(path.join(root, 'LICENSE'), path.join(folder, 'LICENSE'));
copy(path.join(root, 'ui', 'licenses', 'Qt-NOTICE.txt'), 'Qt-NOTICE.txt');
// Notices for code PrismVJ adapts (Spout, NDI, prolink-connect).
for (const file of readdirSync(path.join(root, 'licenses'))) copy(path.join(root, 'licenses', file), file);
// Ableton Link and the asio it brings, in prism-ui.
const link = path.join(process.env.PRISM_LINK_DIR || path.join(root, 'native', 'link', 'vendor'));
copy(path.join(link, 'LICENSE.md'), 'AbletonLink-LICENSE.md');
copy(path.join(link, 'GNU-GPL-v2.0.md'), 'AbletonLink-GNU-GPL-v2.0.md');
copy(path.join(link, 'modules', 'asio-standalone', 'asio', 'LICENSE_1_0.txt'), 'asio-LICENSE_1_0.txt');
// FFmpeg, when the engine was built with it (its DLLs are in the folder).
if (readdirSync(folder).some(file => /^avcodec-\d+\.dll$/i.test(file))) {
  const ffmpeg = [ffmpegArg, process.env.PRISM_FFMPEG_DIR].filter(Boolean).find(dir => existsSync(path.join(dir, 'LICENSE.txt')));
  if (ffmpeg) copy(path.join(ffmpeg, 'LICENSE.txt'), 'FFmpeg-LICENSE.txt');
  else missing('The engine uses FFmpeg but its LICENSE.txt was not found (pass --ffmpeg or set PRISM_FFMPEG_DIR).');
}
// ffmpeg and ffprobe (with any DLLs beside them) in tools/, where the app looks
// first, and FFmpeg's license from beside them or the folder above.
const toolsSource = [toolsArg, process.env.PRISM_FFMPEG_PATH && path.dirname(process.env.PRISM_FFMPEG_PATH)].filter(Boolean)
  .find(dir => existsSync(path.join(dir, 'ffmpeg.exe')) && existsSync(path.join(dir, 'ffprobe.exe')));
const tools = path.join(folder, 'tools');
rmSync(tools, { recursive: true, force: true });
if (!toolsSource) missing('ffmpeg.exe and ffprobe.exe not found (pass --tools or set PRISM_FFMPEG_PATH); the zip has no tools folder.');
else {
  mkdirSync(tools, { recursive: true });
  for (const file of readdirSync(toolsSource))
    if (/^(ffmpeg|ffprobe)\.exe$/i.test(file) || /\.dll$/i.test(file)) copyFileSync(path.join(toolsSource, file), path.join(tools, file));
  const license = [path.join(toolsSource, 'LICENSE.txt'), path.join(toolsSource, '..', 'LICENSE.txt'), path.join(toolsSource, '..', 'LICENSE')].find(existsSync);
  if (license) copyFileSync(license, path.join(licenses, 'FFmpeg-LICENSE.txt'));
  else missing(`No FFmpeg license found beside ${toolsSource}.`);
}
// The engine's GPU layer: Diligent Core and the third-party code it builds in.
const engine = process.env.PRISM_ENGINE_PATH ? path.dirname(process.env.PRISM_ENGINE_PATH) : null;
const diligent = [diligentArg, process.env.PRISM_DILIGENT_DIR, engine && path.join(engine, '_deps', 'diligentcore-src'), engine && path.join(engine, '..', '_deps', 'diligentcore-src')]
  .filter(Boolean).find(dir => existsSync(path.join(dir, 'License.txt')));
if (!diligent) missing('DiligentCore source not found (pass --diligent or set PRISM_DILIGENT_DIR); its licenses are not in the zip.');
else {
  copy(path.join(diligent, 'License.txt'), 'DiligentCore-LICENSE.txt');
  for (const [dir, file] of [['glslang', 'LICENSE.txt'], ['SPIRV-Cross', 'LICENSE'], ['SPIRV-Tools', 'LICENSE'], ['SPIRV-Headers', 'LICENSE'], ['xxHash', 'LICENSE'],
    ['GPUOpenShaderUtils', 'License.txt'], ['DirectXShaderCompiler', 'LICENSE.TXT']])
    copy(path.join(diligent, 'ThirdParty', dir, file), `${dir}-LICENSE.txt`);
}

mkdirSync(out, { recursive: true });
const name = `PrismVJ-${version}-win-x64`;
const zip = path.join(out, `${name}.zip`);
rmSync(zip, { force: true });
// Windows 10+ ships bsdtar, which writes zip archives with -a.
const tar = path.join(process.env.SystemRoot || 'C:\\Windows', 'System32', 'tar.exe');
const result = spawnSync(tar, ['-a', '-c', '-f', zip, '-C', folder, '.'], { stdio: 'inherit' });
if (result.status !== 0) throw new Error(`tar failed with exit code ${result.status}`);
const listing = spawnSync(tar, ['-t', '-f', zip], { encoding: 'utf8' }).stdout.split(/\r?\n/).map(entry => entry.replace(/^\.\//, ''));
for (const required of ['prism-ui.exe', 'prism-engine.exe', 'catalog/fx-catalog.json', 'licenses/PrismVJ-LICENSE.txt', 'licenses/Qt-NOTICE.txt', ...(toolsSource ? ['tools/ffmpeg.exe', 'tools/ffprobe.exe'] : [])])
  if (!listing.includes(required)) throw new Error(`${required} is missing from ${zip}.`);
console.log(`Wrote ${zip} (${(statSync(zip).size / 1048576).toFixed(0)} MB, ${listing.filter(Boolean).length} entries)`);
