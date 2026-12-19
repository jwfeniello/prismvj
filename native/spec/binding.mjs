// Loads the spec binding (native/spec/spec.cc) and calls into it with JSON.
// PRISM_SPEC_PATH overrides the location of prism_spec.node.
import { createRequire } from 'node:module';
import { existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);
const candidates = [process.env.PRISM_SPEC_PATH, fileURLToPath(new URL('../../electron/native/prism_spec.node', import.meta.url)),
  fileURLToPath(new URL('./build/Release/prism_spec.node', import.meta.url))].filter(Boolean);
const location = candidates.find(file => existsSync(file));
if (!location) throw new Error('The spec binding is not built: run `node scripts/build-native.mjs spec`.');
const binding = require(location);

// Typed arrays travel as plain arrays; undefined arguments become null.
// Non-finite numbers would become null in JSON (and Number(null) is 0), so they travel tagged.
const tag = value => typeof value === 'number' && !Number.isFinite(value) ? { $number: String(value) } : value;
function replacer(key, value) {
  if (ArrayBuffer.isView(value)) return Array.from(value, tag);
  if (Array.isArray(value)) return value.map(tag);
  if (value && typeof value === 'object') { const out = {}; for (const [k, v] of Object.entries(value)) out[k] = tag(v); return out; }
  return tag(value);
}
const ERRORS = { TypeError, RangeError };

export const call = (name, ...args) => callWith(undefined, name, ...args);
// With a Uint8Array passed as raw bytes (pixels, DMX data) beside the JSON arguments.
export function callWith(bytes, name, ...args) {
  const raw = bytes === undefined ? binding.call(name, JSON.stringify(args, replacer)) : binding.call(name, JSON.stringify(args, replacer), bytes);
  const [text, buffer] = Array.isArray(raw) ? raw : [raw, null];
  const reply = JSON.parse(text);
  if (reply.error) throw new (ERRORS[reply.error.type] || Error)(reply.error.message);
  if (buffer && reply.result?.float32 !== undefined) return new Float32Array(buffer);
  return reply.result;
}
export const names = () => binding.names();
