// Shared Pro DJ Link test fixtures: real packet layouts (announce, CDJ status,
// beat, CDJ-3000 position) and a fake player database server, as in
// tests/prolink.test.mjs.
import net from 'node:net';
import { createRequire } from 'node:module';

const js = createRequire(import.meta.url)('../reference/node/prolink.cjs');

export function packet(type, length, fill) { const buffer = Buffer.alloc(length); js.HEADER.copy(buffer, 0); buffer[0x0a] = type; fill(buffer); return buffer; }
export const pitchBytes = (buffer, offset, percent) => { const value = Math.round(0x100000 + percent / 100 * 0x100000); buffer[offset] = value >> 16 & 255; buffer[offset + 1] = value >> 8 & 255; buffer[offset + 2] = value & 255; };
export const announcePacket = ({ number, name, ip, type = 1 }) => { const p = js.makeAnnounce({ number, name, mac: [1, 2, 3, 4, 5, number], ip }); p[0x34] = type; return p; };
export const statusPacket = ({ device, trackDevice, slot, type, trackId, playState, flags, bpm, pitch, beat, beatInBar, name = 'CDJ-3000' }) => packet(0x0a, 0xd4, buffer => {
  buffer.write(name, 0x0b, 'latin1');
  buffer[0x21] = device; buffer[0x28] = trackDevice; buffer[0x29] = slot; buffer[0x2a] = type; buffer.writeUInt32BE(trackId, 0x2c);
  buffer[0x7b] = playState; buffer[0x89] = flags; buffer.writeUInt16BE(bpm, 0x92); pitchBytes(buffer, 0x99, pitch);
  buffer.writeUInt32BE(beat, 0xa0); buffer[0xa6] = beatInBar; buffer.writeUInt32BE(7, 0xc8);
});
export const beatPacket = ({ device, bpm, pitch, beatInBar }) => packet(0x28, 0x60, buffer => { buffer.write('CDJ-3000', 0x0b, 'latin1'); buffer[0x21] = device; buffer.writeUInt32BE(468, 0x24); pitchBytes(buffer, 0x55, pitch); buffer.writeUInt16BE(bpm, 0x5a); buffer[0x5c] = beatInBar; });
export const positionPacket = ({ device, length, ms, pitch }) => packet(0x0b, 0x3c, buffer => { buffer[0x21] = device; buffer.writeUInt32BE(length, 0x24); buffer.writeUInt32BE(ms, 0x28); buffer.writeInt32BE(Math.round(pitch * 100), 0x2c); buffer.writeUInt32BE(1280, 0x38); });

// A fake player database (as in prolink.test.mjs): known track ids answer, others are not found.
const field = {
  u32: value => { const b = Buffer.alloc(5); b[0] = 0x11; b.writeUInt32BE(value >>> 0, 1); return b; },
  u16: value => { const b = Buffer.alloc(3); b[0] = 0x10; b.writeUInt16BE(value, 1); return b; },
  u8: value => Buffer.from([0x0f, value]),
  binary: data => { const b = Buffer.alloc(5); b[0] = 0x14; b.writeUInt32BE(data.length, 1); return Buffer.concat([b, data]); },
  string: text => { const data = Buffer.from(`${text}\0`, 'utf16le').swap16(); const b = Buffer.alloc(5); b[0] = 0x26; b.writeUInt32BE(data.length / 2, 1); return Buffer.concat([b, data]); },
};
function reply(transaction, type, args) {
  const kinds = Buffer.alloc(12);
  args.forEach((arg, index) => { kinds[index] = typeof arg === 'string' ? 0x02 : 0x06; });
  return Buffer.concat([field.u32(0x872349ae), field.u32(transaction), field.u16(type), field.u8(args.length), field.binary(kinds), ...args.map(arg => typeof arg === 'string' ? field.string(arg) : field.u32(arg))]);
}
const item = (kind, main, label) => [0, main, (label.length + 1) * 2, label, 2, '', kind, 0, 0, 0, 0, 0];
export async function fakeDatabase(tracks) {
  const db = net.createServer(socket => {
    socket.on('error', () => {});
    let buffer = Buffer.alloc(0), stage = 0, requested = null;
    socket.on('data', chunk => {
      buffer = Buffer.concat([buffer, chunk]);
      if (stage === 0 && buffer.length >= 5) { buffer = buffer.subarray(5); stage = 1; socket.write(field.u32(1)); }
      while (stage === 1 && buffer.length >= 20 + 12) {
        const type = buffer.readUInt16BE(11), count = buffer[14], total = 20 + 12 + count * 5;
        if (buffer.length < total) return;
        const args = Array.from({ length: count }, (_, index) => buffer.readUInt32BE(32 + index * 5 + 1));
        buffer = buffer.subarray(total);
        if (type === 0x0000) socket.write(reply(0xfffffffe, 0x4000, [0, 0]));
        else if (type === 0x2002) { requested = tracks[args[1]]; socket.write(requested ? reply(1, 0x4000, [0x2002, requested.length]) : reply(1, 0x4003, [0, 0])); }
        else if (type === 0x3000) { socket.write(reply(2, 0x4001, [])); for (const entry of requested) socket.write(reply(2, 0x4101, item(...entry))); socket.write(reply(2, 0x4201, [])); }
      }
    });
  });
  await new Promise(resolve => db.listen(0, '127.0.0.1', resolve));
  const dbPort = db.address().port;  // kept: a late lookup can arrive once db is closed
  const lookup = net.createServer(socket => socket.on('error', () => {}).once('data', () => { const port = Buffer.alloc(2); port.writeUInt16BE(dbPort); socket.end(port); }));
  await new Promise(resolve => lookup.listen(0, '127.0.0.1', resolve));
  return { port: lookup.address().port, close: () => { db.close(); lookup.close(); } };
}
export const TRACKS = {
  1234: [[0x04, 1234, 'Strobe'], [0x07, 77, 'deadmau5'], [0x0b, 637, ''], [0x0d, 12800, ''], [0x0f, 3, '7A']],
  42: [[0x04, 42, 'Ghosts ’n’ Stuff'], [0x0d, 12600, ''], [0x0e, 9, 'mau5trap']],
};
