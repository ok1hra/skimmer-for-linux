// puller.js — the waterfall's audio from NetEq (neteq.js) to the sound
// card: packets in (8 kHz, a timestamp each), and blocks out at the audio
// context's rate whenever the card asks — 10 ms of NetEq at a time, so its
// tick is the card's clock, as in a WebRTC call. One class for both
// drivers: the AudioWorklet (player-worklet.js) and, where a page is not a
// secure context (http on the LAN: no audioWorklet), a ScriptProcessorNode
// on the page's thread (player.js).
//
// A context at 8 kHz takes NetEq's samples as they are (the browser
// resamples for the device); at any other rate a windowed-sinc polyphase
// interpolator brings them up — a fixed ratio, the clocks' drift being
// NetEq's business (Accelerate / PreemptiveExpand).
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';
/* global NetEq */

const NeteqPuller = (() => {
  const TAPS = 16, PHASES = 128, CUT = 0.45;        // cutoff: 0.45 × 8 kHz = 3.6 kHz
  let table = null;                                 // [PHASES + 1][TAPS]
  function makeTable() {
    const t = [];
    for (let p = 0; p <= PHASES; p++) {
      const frac = p / PHASES, row = new Float32Array(TAPS);
      let sum = 0;
      for (let k = 0; k < TAPS; k++) {
        const x = k - (TAPS / 2 - 1) - frac;        // the input sample's distance
        const sinc = x === 0 ? 2 * CUT : Math.sin(2 * Math.PI * CUT * x) / (Math.PI * x);
        const w = 0.42 + 0.5 * Math.cos(Math.PI * x / (TAPS / 2)) + 0.08 * Math.cos(2 * Math.PI * x / (TAPS / 2));
        row[k] = Math.abs(x) >= TAPS / 2 ? 0 : sinc * w;
        sum += row[k];
      }
      for (let k = 0; k < TAPS; k++) row[k] /= sum;   // unity gain at DC
      t.push(row);
    }
    return t;
  }

  class Puller {
    constructor(outRate, opt = {}) {
      this.outRate = outRate;
      this.step = 8000 / outRate;                    // input samples per output sample
      this.opt = { minDelayMs: opt.minDelayMs || 0, maxDelayMs: opt.maxDelayMs || 2000 };
      if (outRate !== 8000 && !table) table = makeTable();
      this.reset();
    }
    reset() {
      this.neteq = new NetEq(this.opt);
      this.hist = new Float32Array(TAPS + 80);       // the interpolator's window + one frame
      this.have = TAPS - 1;                          // valid samples in hist (zeros at the start)
      this.pos = 0;                                  // read position in hist (fractional)
      this.frame = null; this.fi = 80;               // the 8 kHz frame being read (rate 8000)
      this.lastEnd = null;
      this.started = false;
    }
    push(ts, samples) {
      ts >>>= 0;
      // a new tuning starts at 0 again: a jump back is a new stream
      if (this.lastEnd != null && ((ts - this.lastEnd) | 0) < -8000) this.reset();
      this.neteq.insert(ts, samples);
      this.lastEnd = (ts + samples.length) >>> 0;
      this.started = true;
    }
    next() {                                         // NetEq's next 10 ms, ±1 floats
      const pcm = this.neteq.getAudio(), f = new Float32Array(80);
      for (let i = 0; i < 80; i++) f[i] = pcm[i] / 32768;
      return f;
    }
    // fill `out` (Float32Array) at the output rate; `muted` keeps NetEq
    // running (its buffer stays right) and writes silence
    fill(out, muted) {
      const n = out.length;
      if (!this.started) { out.fill(0); return; }    // nothing yet: no ticks before the stream
      if (this.outRate === 8000) {
        for (let i = 0; i < n; i++) {
          if (this.fi >= 80) { this.frame = this.next(); this.fi = 0; }
          out[i] = this.frame[this.fi++];
        }
      } else {
        const h = this.hist;
        for (let i = 0; i < n; i++) {
          let ip = Math.floor(this.pos);
          while (ip + TAPS > this.have) {            // need more: drop the used, add a frame
            const drop = ip;
            h.copyWithin(0, drop, this.have);
            this.have -= drop; this.pos -= drop; ip -= drop;
            h.set(this.next(), this.have);
            this.have += 80;
          }
          const fr = this.pos - ip, p = fr * PHASES, p0 = Math.floor(p), a = p - p0;
          const r0 = table[p0], r1 = table[p0 + 1];
          let y = 0;
          for (let k = 0; k < TAPS; k++) y += h[ip + k] * (r0[k] + a * (r1[k] - r0[k]));
          out[i] = y;
          this.pos += this.step;
        }
      }
      if (muted) out.fill(0);
    }
    stats() { return this.neteq.stats(); }
  }
  return Puller;
})();

if (typeof globalThis !== 'undefined') globalThis.NeteqPuller = NeteqPuller;
if (typeof module !== 'undefined' && module.exports) module.exports = NeteqPuller;
