// The codec half of reference/node/dmx-network.cjs on the C++ port
// (engine/src/output/dmx_packets.cpp). Packets come back as Buffers.
import { call, callWith } from './binding.mjs';

const isBytes = value => value instanceof Uint8Array || value instanceof Uint8ClampedArray;
const bytesOrNull = value => isBytes(value) ? Array.from(value) : null;
const packet = list => Buffer.from(list);
const withBytes = (object, keys) => { const out = { ...object }; for (const key of keys) if (key in out) out[key] = bytesOrNull(out[key]); return out; };

export const ARTNET_PORT = 6454, E131_PORT = 5568, OP_POLL = 0x2000, OP_POLL_REPLY = 0x2100, OP_DMX = 0x5000, ARTNET_VERSION = 14;
export const E131_PREVIEW = 0x80, E131_TERMINATED = 0x40, E131_FORCE_SYNC = 0x20;
export const portAddress = (net, subnet, universe) => call('portAddress', net, subnet, universe);
export const encodeArtDmx = (options = {}) => packet(call('encodeArtDmx', withBytes(options, ['data'])));
export const encodeArtPoll = (options = {}) => packet(call('encodeArtPoll', options));
export const encodeArtPollReply = (options = {}) => packet(call('encodeArtPollReply', withBytes(options, ['mac'])));
export function decodeArtNet(input) {
  if (!isBytes(input)) return null;
  const result = callWith(input, 'decodeArtNet');
  if (result?.data) result.data = Uint8Array.from(result.data);
  return result;
}
export const e131MulticastAddress = universe => call('e131MulticastAddress', universe);
export const encodeE131 = (options = {}) => packet(call('encodeE131', withBytes(options, ['cid', 'data'])));
export function decodeE131(input) {
  if (!isBytes(input)) return null;
  const result = callWith(input, 'decodeE131');
  if (result) { result.cid = Uint8Array.from(result.cid); result.data = Uint8Array.from(result.data); }
  return result;
}
