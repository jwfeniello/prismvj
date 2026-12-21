// The packet half of reference/node/prolink.cjs on the C++ port
// (engine/src/logic/prolink.cpp). Packets come back as Buffers; binary
// database fields as Buffers too.
import { call, callWith } from './binding.mjs';

const bytes = value => value instanceof Uint8Array ? value : new Uint8Array(0);
export const parseAnnounce = buffer => callWith(bytes(buffer), 'parseAnnounce');
export const parseBeat = buffer => callWith(bytes(buffer), 'parseBeat');
export const parseStatus = buffer => callWith(bytes(buffer), 'parseStatus');
export const makeAnnounce = options => Buffer.from(call('makeAnnounce', options));
export const interfaceFor = (address, interfaces) => call('interfaceFor', address ?? null, Object.entries(interfaces || {}));
export const message = (transaction, type, args) => Buffer.from(call('dbMessage', transaction, type, args));
const revive = value => value && typeof value === 'object' && Array.isArray(value.$bytes) ? Buffer.from(value.$bytes) : value;
// One database message from a byte stream: { message, consumed }, or null when incomplete.
export function decodeMessage(buffer) {
  const decoded = callWith(bytes(buffer), 'decodeDbMessage');
  if (decoded) decoded.message.args = decoded.message.args.map(revive);
  return decoded;
}
export const trackFromItems = (trackId, items) => call('trackFromItems', trackId, items);
