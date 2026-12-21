'use strict';

// The OSC packet codec (the Electron app's main process used it for OSC input and output).
// engine/src/logic/osc.cpp is its C++ port.
// OSC types intentionally supported by the initial contract: i, f, s, T, F, N.
// Reject malformed padding, nonfinite floats, unsupported types and scheduled bundles.
function parseOSC(buffer, depth = 0) {
  if (!Buffer.isBuffer(buffer) || buffer.length < 8 || buffer.length > 65507 || depth > 4) throw new Error('Invalid OSC packet.');
  let cursor = 0;
  const readString = () => {
    const end = buffer.indexOf(0, cursor);
    if (end < cursor || end - cursor > 4096) throw new Error('Invalid OSC string.');
    const value = buffer.toString('utf8', cursor, end);
    const next = (end + 4) & ~3;
    if (next > buffer.length || buffer.subarray(end, next).some(byte => byte !== 0)) throw new Error('Invalid OSC padding.');
    cursor = next; return value;
  };
  const address = readString();
  if (address === '#bundle') {
    if (cursor + 8 > buffer.length || buffer.readBigUInt64BE(cursor) > 1n) throw new Error('Scheduled OSC bundles are not supported.');
    cursor += 8;
    const messages = [];
    while (cursor < buffer.length) {
      if (cursor + 4 > buffer.length) throw new Error('Truncated OSC bundle.');
      const length = buffer.readUInt32BE(cursor); cursor += 4;
      if (!length || cursor + length > buffer.length) throw new Error('Invalid OSC bundle element.');
      messages.push(...parseOSC(buffer.subarray(cursor, cursor + length), depth + 1)); cursor += length;
      if (messages.length > 64) throw new Error('OSC bundle exceeds 64 messages.');
    }
    return messages;
  }
  if (!/^\/[a-zA-Z0-9_\/-]{1,255}$/.test(address)) throw new Error('Invalid OSC address.');
  const tags = readString();
  if (!/^,[ifsTFN]{0,32}$/.test(tags)) throw new Error('Unsupported OSC argument types.');
  const args = [];
  for (const tag of tags.slice(1)) {
    if (tag === 's') { args.push(readString()); continue; }
    if (tag === 'T' || tag === 'F' || tag === 'N') { args.push(tag === 'N' ? null : tag === 'T'); continue; }
    if (cursor + 4 > buffer.length) throw new Error('Truncated OSC argument.');
    const value = tag === 'i' ? buffer.readInt32BE(cursor) : buffer.readFloatBE(cursor);
    if (!Number.isFinite(value)) throw new Error('OSC values must be finite.');
    args.push(value); cursor += 4;
  }
  if (cursor !== buffer.length) throw new Error('Unexpected OSC payload.');
  return [{ address, args }];
}

function oscString(value) {
  const bytes = Buffer.from(`${value}\0`, 'utf8');
  return Buffer.concat([bytes, Buffer.alloc((4 - bytes.length % 4) % 4)]);
}

function encodeOSC(address, args) {
  if (typeof address !== 'string' || !/^\/[\x21-\x7e]{0,254}$/.test(address)) throw new Error('Invalid OSC address.');
  if (!Array.isArray(args) || args.length > 16) throw new Error('Invalid OSC arguments.');
  let tags = ',';
  const payload = args.map(arg => {
    if (typeof arg === 'boolean') { tags += arg ? 'T' : 'F'; return Buffer.alloc(0); }
    if (typeof arg === 'string') { tags += 's'; return oscString(arg.slice(0, 1024)); }
    if (typeof arg !== 'number' || !Number.isFinite(arg)) throw new Error('OSC values must be finite numbers, strings or booleans.');
    const buffer = Buffer.alloc(4);
    if (Number.isInteger(arg) && Math.abs(arg) < 2 ** 31) { tags += 'i'; buffer.writeInt32BE(arg); } else { tags += 'f'; buffer.writeFloatBE(arg); }
    return buffer;
  });
  return Buffer.concat([oscString(address), oscString(tags), ...payload]);
}

module.exports = { parseOSC, encodeOSC };
