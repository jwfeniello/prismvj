// parseOSC and encodeOSC of reference/node/osc.cjs on the C++ port (engine/src/logic/osc.cpp).
import { call, callWith } from './binding.mjs';

export function parseOSC(buffer) {
  if (!Buffer.isBuffer(buffer)) throw new Error('Invalid OSC packet.');
  return callWith(new Uint8Array(buffer.buffer, buffer.byteOffset, buffer.length), 'parseOSC');
}
export const encodeOSC = (address, args) => Buffer.from(call('encodeOSC', address, args));
