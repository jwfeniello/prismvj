// Sound for the native audio tests.
import { writeFile } from 'node:fs/promises';

export const SAMPLE_RATE = 48000;

// A 16-bit stereo WAV; sample(i) gives the value of frame i on both channels.
export async function writeWav(file, seconds, sample) {
  const frames = Math.round(seconds * SAMPLE_RATE), data = Buffer.alloc(44 + frames * 4);
  data.write('RIFF', 0); data.writeUInt32LE(36 + frames * 4, 4); data.write('WAVEfmt ', 8); data.writeUInt32LE(16, 16); data.writeUInt16LE(1, 20); data.writeUInt16LE(2, 22);
  data.writeUInt32LE(SAMPLE_RATE, 24); data.writeUInt32LE(SAMPLE_RATE * 4, 28); data.writeUInt16LE(4, 32); data.writeUInt16LE(16, 34); data.write('data', 36); data.writeUInt32LE(frames * 4, 40);
  for (let i = 0; i < frames; i++) { const value = Math.round(32768 * Math.max(-1, Math.min(32767 / 32768, sample(i)))); data.writeInt16LE(value, 44 + i * 4); data.writeInt16LE(value, 46 + i * 4); }
  await writeFile(file, data);
  return file;
}
// Whether the engine can decode sound files (it is built with FFmpeg).
export async function decodesSound(host) {
  try { await host.request('media.prepare', { clip: { id: 'probe', kind: 'audio', path: 'missing.wav' } }); return true; }
  catch (error) { return !/without FFmpeg/.test(error.message); }
}
// The sum of [frequency, amplitude] sines.
export const tones = (...list) => i => list.reduce((sum, [freq, amp]) => sum + amp * Math.sin(2 * Math.PI * freq * i / SAMPLE_RATE), 0);
export const floats = base64 => { const bytes = Buffer.from(base64, 'base64'); return new Float32Array(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength)); };
