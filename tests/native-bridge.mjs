// Test-side half of tests/native-engine-shim.js: an HTTP handler that relays
// the shim's calls to a native engine in test mode. Mount it in a test server:
//
//   const bridge = await startNativeBridge();        // null if the engine is not built
//   server: if (await bridge.handle(request, response)) return;
//   after: await bridge.stop();
import { createRequire } from 'node:module';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';

const require = createRequire(import.meta.url);
const { EngineHost, resolveEngineBinary } = require('../electron/engine-host.cjs');

export const NATIVE = process.env.PRISM_TEST_ENGINE === 'native';
export const nativeBinary = () => resolveEngineBinary({ resourcesPath: null });

const readBody = request => new Promise((resolve, reject) => {
  let text = '';
  request.setEncoding('utf8');
  request.on('data', chunk => { text += chunk; });
  request.on('end', () => resolve(text));
  request.on('error', reject);
});

// resolve(url): a file path for a non-data: media URL the test server serves, or null.
export async function startNativeBridge({ resolve = () => null } = {}) {
  const binary = nativeBinary();
  if (!binary) return null;
  const host = new EngineHost({ binary, testMode: true });
  const hello = await host.start();
  const folder = await mkdtemp(path.join(os.tmpdir(), 'prism-native-media-'));
  let files = 0;
  const commands = {
    hello: async () => hello,
    request: async ({ type, body }) => host.request(type, body || {}),
    // data: URLs become files; the engine reads media from paths.
    media: async ({ url }) => {
      const match = /^data:image\/(png|jpe?g|gif|webp|bmp);base64,(.*)$/s.exec(url || '');
      if (!match) return { path: resolve(url) || null };
      const file = path.join(folder, `media-${++files}.${match[1].replace('jpeg', 'jpg')}`);
      await writeFile(file, Buffer.from(match[2], 'base64'));
      return { path: file };
    },
  };
  return {
    hello,
    async handle(request, response) {
      const match = /^\/native\/(\w+)$/.exec(request.url || '');
      if (!match || request.method !== 'POST') return false;
      let reply;
      try {
        const command = commands[match[1]];
        if (!command) throw new Error(`Unknown bridge command ${match[1]}`);
        reply = { result: await command(JSON.parse(await readBody(request) || '{}')) };
      } catch (error) { reply = { error: error.message }; }
      response.setHeader('Content-Type', 'application/json');
      response.end(JSON.stringify(reply));
      return true;
    },
    async stop() {
      await host.stop();
      await rm(folder, { recursive: true, force: true });
    },
  };
}
