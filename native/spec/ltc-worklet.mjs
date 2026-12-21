// PrismLTCDecoder (reference/ltc-worklet.js) on the C++ port
// (engine/src/logic/smpte.cpp). Samples cross as raw Float32 bytes.
import { callWith, call } from './binding.mjs';

export class PrismLTCDecoder {
  constructor(sampleRate, { onFrame = null, onLoss = null, lossSeconds = 0.2 } = {}) {
    const created = call('ltcDecoderCreate', sampleRate, lossSeconds);
    this._id = created.id;
    this.sampleRate = created.sampleRate;
    this.onFrame = onFrame;
    this.onLoss = onLoss;
    this.errors = 0;
  }
  _run(reply) {
    this.errors = reply.errors;
    // One frame object reused for every frame, as in the original.
    this.frame ||= {};
    for (const frame of reply.frames) { Object.assign(this.frame, frame); if (this.onFrame) this.onFrame(this.frame); }
    for (let i = 0; i < reply.losses; i++) if (this.onLoss) this.onLoss();
  }
  process(samples, startSample = 0) {
    const floats = samples instanceof Float32Array ? samples : Float32Array.from(samples || []);
    this._run(callWith(new Uint8Array(floats.buffer, floats.byteOffset, floats.length * 4), 'ltcDecoderCall', this._id, 'process', startSample));
  }
  checkLoss(nowSample) { this._run(callWith(new Uint8Array(0), 'ltcDecoderCall', this._id, 'checkLoss', nowSample)); }
  reset() { this._run(callWith(new Uint8Array(0), 'ltcDecoderCall', this._id, 'reset')); }
}
